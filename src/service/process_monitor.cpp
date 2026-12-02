// UnLeaf - ETW Process Monitor Implementation

#include "process_monitor.h"
#include "../common/logger.h"
#include "perf_trace.h"
#include <tdh.h>

// Fallback: EVENT_TRACE_TYPE_LOST_EVENT may not be defined in all SDK versions
#ifndef EVENT_TRACE_TYPE_LOST_EVENT
static constexpr UCHAR EVENT_TRACE_TYPE_LOST_EVENT = 0x20;
#endif

#include "../engine/engine_logic.h"
#include <cstring>

// FlushTimer in milliseconds instead of seconds (Windows 10+; not in every SDK)
#ifndef EVENT_TRACE_USE_MS_FLUSH_TIMER
#define EVENT_TRACE_USE_MS_FLUSH_TIMER 0x00000010
#endif

#pragma comment(lib, "tdh.lib")

namespace unleaf {

// Static instance for callback routing
std::atomic<ProcessMonitor*> ProcessMonitor::instance_{nullptr};

// Kernel-Process keywords (manifest): WINEVENT_KEYWORD_PROCESS 0x10, WINEVENT_KEYWORD_THREAD 0x20,
// WINEVENT_KEYWORD_CPU_PRIORITY 0x80 (CpuBasePriorityChange id 7, CpuPriorityChange id 8)
static constexpr ULONGLONG kKeywordProcess     = 0x10;
static constexpr ULONGLONG kKeywordThread      = 0x20;
static constexpr ULONGLONG kKeywordCpuPriority = 0x80;

// Only the process and thread events, in small buffers shared by all CPUs that are flushed every
// 25 ms. Measured on Windows 11 Build 26300 (2026-12, 60 s next to a legacy session): the same
// ProcessStart / ThreadStart events, delivered in p50 18-28 ms / p99 28-38 ms (legacy: p50
// 0.9-1.3 s, p99 ~2 s), 98% fewer Kernel-Process events, no lost events.
// The CPU priority events: an application that puts EcoQoS on lowers a priority at the same time
// (measured 2026-12: every one of 12 EcoQoS changes in real use came with a CpuBasePriorityChange of
// that process or thread). They add about 400 events/s (id 7 about 90/s); no lost events, and the
// idle cost stayed within the spread of the measurement.
const EtwSessionSettings ProcessMonitor::kLowLatencySettings = {
    L"low-latency",
    kKeywordProcess | kKeywordThread | kKeywordCpuPriority,
    16, 8, 64,   // 16 KB buffers, 8 to 64 (1 MB at most)
    EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING | EVENT_TRACE_USE_MS_FLUSH_TIMER,
    25,          // ms
};

// The settings before the low-latency ones: every Kernel-Process event, 128 KB per-CPU buffers,
// ETW's default flush (about 1 s, which sets the delivery delay when the buffers do not fill).
const EtwSessionSettings ProcessMonitor::kLegacySettings = {
    L"legacy",
    0,
    128, 8, 64,
    0,
    0,
};

void ProcessMonitor::FillSessionProperties(EVENT_TRACE_PROPERTIES* properties, const EtwSessionSettings& s) {
    std::memset(properties, 0, PROPERTIES_BUFFER_SIZE);
    properties->Wnode.BufferSize = static_cast<ULONG>(PROPERTIES_BUFFER_SIZE);
    properties->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    properties->Wnode.ClientContext = 1;  // QPC clock resolution
    properties->LogFileMode = EVENT_TRACE_REAL_TIME_MODE | s.extraLogFileMode;
    properties->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    properties->LogFileNameOffset = 0;
    properties->BufferSize     = s.bufferSizeKb;
    properties->MinimumBuffers = s.minimumBuffers;
    properties->MaximumBuffers = s.maximumBuffers;
    properties->FlushTimer     = s.flushTimer;
}

// Microsoft-Windows-Kernel-Process provider GUID
// {22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}
static const GUID KernelProcessProviderGuid = {
    0x22FB2CD6, 0x0E7B, 0x422B,
    {0xA0, 0xC7, 0x2F, 0xAD, 0x1F, 0xD0, 0xE7, 0x16}
};

// Event IDs
static constexpr USHORT EVENT_ID_PROCESS_START = 1;
static constexpr USHORT EVENT_ID_PROCESS_STOP = 2;
static constexpr USHORT EVENT_ID_THREAD_START = 3;
static constexpr USHORT EVENT_ID_CPU_BASE_PRIORITY_CHANGE = 7;

ProcessMonitor::ProcessMonitor(const std::wstring& sessionPrefix)
    : sessionHandle_(0)
    , traceHandle_(INVALID_PROCESSTRACE_HANDLE)
    , running_(false)
    , stopRequested_(false)
    , lastEventTime_(0)
    , startTime_(0)
    , eventCount_(0)
    , lostEventCount_(0)
    , lastLostLogTime_(0)
    , sessionHealthy_(false)
    , lastCheckedLost_(0)
    , lastTraceCheckTime_(0)
    , cachedTraceAlive_(true)
    , sessionPrefix_(sessionPrefix) {

    // Generate unique session name
    sessionName_ = sessionPrefix_ + std::to_wstring(GetCurrentProcessId());
}

// UnLeaf is a single-instance service, so any "UnLeafProcessMonitor_<pid>" ETW
// session other than our own was left running by a previous instance that exited
// without reaching Stop() — typically a crash (see Incident #2/#3, SESSION_CONTEXT
// §8: a crashed instance's session can outlive it indefinitely across OS sessions
// when Fast Startup is enabled, since only a full reboot clears it). Such a session
// occupies the buffer real-time consumers attach to; while it sits unread, its
// backing file fills up and further deliveries silently stop (Kernel-EventTracing
// event 1 in the System log), which shows up here as ETW cold-dead / DEGRADED_ETW
// (§9.18) even though the session we just created is healthy.
//
// This is read-only/idempotent apart from stopping OTHER sessions matching our own
// name prefix, and never touches sessions with a different name. QueryAllTracesW /
// ControlTraceW require administrator or LocalSystem privilege; UnLeaf_Service
// always runs as LocalSystem, so this succeeds in production (verified in an
// elevated lab session: orphaned sessions were detected and stopped while both our
// own session and unrelated ones were left untouched). If the caller lacks
// privilege (e.g. RunAsConsole under a normal account) QueryAllTracesW returns 0
// sessions rather than failing, so this degrades to a no-op rather than blocking
// startup.
//
// `prefix` is the instance's own prefix (kSessionNamePrefix for the service). A unit
// test passes a prefix of its own, so its cleanup never touches the service's sessions
// (and the service's cleanup never touches a test's).
void ProcessMonitor::CleanupOrphanedSessions(const std::wstring& selfSessionName,
                                             const std::wstring& prefix) {
    if (prefix.empty()) return;  // an empty prefix would match every session
    constexpr ULONG kMaxSessions = 256;  // generous headroom over typical system session counts (~50)
    const size_t each = sizeof(EVENT_TRACE_PROPERTIES) + (MAX_PATH + 1) * sizeof(wchar_t);
    std::vector<BYTE> buf(each * kMaxSessions, 0);
    std::vector<PEVENT_TRACE_PROPERTIES> props(kMaxSessions);
    for (ULONG i = 0; i < kMaxSessions; i++) {
        props[i] = reinterpret_cast<PEVENT_TRACE_PROPERTIES>(buf.data() + each * i);
        props[i]->Wnode.BufferSize = static_cast<ULONG>(each);
        props[i]->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    }

    ULONG count = 0;
    ULONG status = QueryAllTracesW(props.data(), kMaxSessions, &count);
    if (status != ERROR_SUCCESS) return;

    int stopped = 0;
    for (ULONG i = 0; i < count; i++) {
        const wchar_t* name = reinterpret_cast<const wchar_t*>(
            reinterpret_cast<const BYTE*>(props[i]) + props[i]->LoggerNameOffset);
        std::wstring sessionName(name);
        if (sessionName == selfSessionName) continue;
        if (sessionName.compare(0, prefix.size(), prefix) != 0) continue;

        std::vector<BYTE> stopBuf(PROPERTIES_BUFFER_SIZE, 0);
        auto* stopProps = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(stopBuf.data());
        stopProps->Wnode.BufferSize = static_cast<ULONG>(PROPERTIES_BUFFER_SIZE);
        stopProps->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
        if (ControlTraceW(0, sessionName.c_str(), stopProps, EVENT_TRACE_CONTROL_STOP) == ERROR_SUCCESS) {
            stopped++;
        }
    }
    if (stopped > 0) {
        LOG_INFO(L"[ETW] Cleaned up " + std::to_wstring(stopped) +
                  L" orphaned session(s) from a previous instance");
    }
}

ProcessMonitor::~ProcessMonitor() {
    Stop();
}

bool ProcessMonitor::Start(ProcessStartCallback processCallback, ThreadStartCallback threadCallback,
                           PriorityChangeCallback priorityCallback) {
    std::lock_guard<std::mutex> life(lifecycleMtx_);
    if (running_.load()) {
        return true;  // Already running
    }

    // A consumer that ended by itself (OpenTraceW failure, ProcessTrace returning) leaves a
    // joinable thread, and possibly the trace handle and the session: assigning a new
    // std::thread to a joinable one would call std::terminate.
    ReclaimLocked();

    lastStartStatus_ = 0;
    processCallback_ = processCallback;
    threadCallback_ = threadCallback;
    priorityCallback_ = priorityCallback;
    for (auto& slot : priorityLayouts_) slot = PriorityLayoutSlot{};  // no consumer thread runs here
    instance_.store(this, std::memory_order_release);
    stopRequested_ = false;

    // Reset session state for clean start (prevents false starvation after restart)
    eventCount_ = 0;
    providerEventCount_ = 0;
    processStartCount_ = 0;
    threadStartCount_ = 0;
    priorityEventCount_ = 0;
    priorityLoweredCount_ = 0;
    lostEventCount_ = 0;
    lastLostLogTime_ = 0;
    lastEventTime_ = 0;
    startTime_ = GetTickCount64();
    {
        // The health-check state is read by IsHealthy() (IPC thread) under stopMtx_
        std::lock_guard<std::mutex> lk(stopMtx_);
        lastCheckedLost_ = 0;
        lastTraceCheckTime_ = 0;
        cachedTraceAlive_ = true;
    }

    // Properties buffer (ControlTraceW and StartTraceW write into it, so it is filled again
    // before every StartTraceW)
    std::vector<BYTE> propertiesBuffer(PROPERTIES_BUFFER_SIZE, 0);
    auto* properties = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(propertiesBuffer.data());

    // Stop any existing session with the same name
    FillSessionProperties(properties, kLegacySettings);
    ControlTraceW(0, sessionName_.c_str(), properties, EVENT_TRACE_CONTROL_STOP);

    // Stop orphaned sessions left by a previous instance that never reached Stop()
    // (see CleanupOrphanedSessions for why this matters).
    CleanupOrphanedSessions(sessionName_, sessionPrefix_);

    // Start the session with the low-latency settings, or with the legacy ones once they were
    // chosen. When the low-latency settings fail to start or to enable (an older OS may reject
    // them), start once more with the legacy ones, for good (ShouldRetryEtwStartWithLegacy).
    const EtwSessionSettings* settings = nullptr;
    for (;;) {
        const bool legacy = legacySession_.load();
        settings = legacy ? &kLegacySettings : &kLowLatencySettings;
        FillSessionProperties(properties, *settings);

        TRACEHANDLE newSession = 0;
        ULONG status = StartTraceW(&newSession, sessionName_.c_str(), properties);
        if (status != ERROR_SUCCESS) {
            if (engine_logic::ShouldRetryEtwStartWithLegacy(!legacy, engine_logic::EtwStartStage::StartTrace,
                                                            status == ERROR_ACCESS_DENIED)) {
                LOG_ALERT(L"[ETW] StartTraceW with the low-latency settings failed (status=" +
                          std::to_wstring(status) + L") — starting with the legacy settings");
                legacySession_.store(true);
                continue;
            }
            // status=5: ERROR_ACCESS_DENIED (insufficient privilege — typically not LocalSystem)
            // status=183: ERROR_ALREADY_EXISTS (orphan session owned by another SID)
            LOG_ALERT(L"[ETW] StartTraceW failed (status=" + std::to_wstring(status) +
                      L") — likely insufficient privilege or session conflict");
            lastStartStatus_ = status;
            return false;
        }
        {
            // IsHealthy() reads sessionHandle_ under stopMtx_
            std::lock_guard<std::mutex> lk(stopMtx_);
            sessionHandle_ = newSession;
        }

        // Enable the Kernel-Process provider with the settings' keyword: PROCESS | THREAD |
        // CPU_PRIORITY for the low-latency settings, 0 (every event) for the legacy ones. An earlier note (seen on
        // Build 26200) said a non-zero MatchAnyKeyword excluded every event; measured on Windows
        // 11 Build 26300 (2026-12), 0x30 delivers the same ProcessStart / ThreadStart events as 0.
        // With the legacy buffers it adds about 0.5 s of delay (fewer events fill the buffers
        // more slowly), hence the low-latency buffers and flush. Where 0x30 delivers nothing,
        // the engine's reception check switches to the legacy settings.
        // No EventID filter: enabling EVENT_FILTER_TYPE_EVENT_ID delivered no events (root
        // cause not isolated). Events of other ids return from the callback at once.
        status = EnableTraceEx2(
            newSession,
            &KernelProcessProviderGuid,
            EVENT_CONTROL_CODE_ENABLE_PROVIDER,
            TRACE_LEVEL_INFORMATION,
            settings->matchAnyKeyword,
            0,
            0,
            nullptr
        );

        if (status != ERROR_SUCCESS) {
            // EnableTraceEx2 failure: provider attach rejected. Session was created
            // but Kernel-Process provider subscription not established → no events flow.
            {
                std::lock_guard<std::mutex> lk(stopMtx_);
                ControlTraceW(sessionHandle_, nullptr, properties, EVENT_TRACE_CONTROL_STOP);
                sessionHandle_ = 0;
            }
            if (engine_logic::ShouldRetryEtwStartWithLegacy(!legacy, engine_logic::EtwStartStage::EnableProvider,
                                                            false)) {
                LOG_ALERT(L"[ETW] EnableTraceEx2 with the low-latency settings failed (status=" +
                          std::to_wstring(status) + L") — starting again with the legacy settings");
                legacySession_.store(true);
                continue;
            }
            LOG_ALERT(L"[ETW] EnableTraceEx2 failed (status=" + std::to_wstring(status) +
                      L") — provider attach rejected, session will not deliver events");
            lastStartStatus_ = status;
            return false;
        }
        break;
    }

    // Start consumer thread
    running_ = true;
    // Reset per-session diagnostic flag immediately before launching the consumer
    // thread. Visibility to the callback is guaranteed by the atomic release/
    // acquire pairing alone: this release-store synchronizes-with the
    // memory_order_acq_rel CAS in EventRecordCallback, regardless of which
    // thread context dispatches the callback. The placement here is purely for
    // semantic clarity ("did this Start session deliver a callback?"), not
    // because thread-launch ordering is required for correctness.
    firstCallbackLogged_.store(false, std::memory_order_release);
    firstProviderEventLogged_.store(false, std::memory_order_release);
    consumerThread_ = std::thread(&ProcessMonitor::ConsumerThread, this);

    LOG_INFO(L"ETW: Process Monitor started (session settings: " + std::wstring(settings->name) + L")");
    return true;
}

void ProcessMonitor::Stop() {
    std::lock_guard<std::mutex> life(lifecycleMtx_);
    ReclaimLocked();
}

void ProcessMonitor::ReclaimLocked() {
    // === ETW shutdown contract — DO NOT REORDER ===
    // ProcessTrace() in the consumer thread only returns after CloseTrace()
    // (or ControlTrace(STOP)) is called. Joining the consumer thread BEFORE
    // closing the trace would deadlock permanently. The only safe order is:
    //   1. stopRequested_ = true           (callback early-return guard)
    //   2. CloseTrace()                    (unblock ProcessTrace)
    //   3. ControlTrace(STOP)              (terminate session)
    //   4. consumerThread_.join()          (wait for callback drain & exit)
    //   5. clear instance_ / running_      (only safe after join)
    // After step 4 the ETW runtime guarantees no further callback invocations.
    //
    // What is left decides whether there is anything to do, not running_: a consumer that
    // ended by itself has cleared running_ but leaves a joinable thread (and possibly the
    // trace handle and the session).
    {
        std::lock_guard<std::mutex> lk(stopMtx_);
        const bool anythingLeft = running_.load() || consumerThread_.joinable() ||
                                  sessionHandle_ != 0 ||
                                  traceHandle_ != INVALID_PROCESSTRACE_HANDLE;
        if (!anythingLeft) {
            return;
        }
    }

    {
        std::lock_guard<std::mutex> lk(stopMtx_);

        // Publish stop with release semantics; the callback loads with acquire.
        stopRequested_.store(true, std::memory_order_release);

        // Close trace handle to unblock ProcessTrace
        if (traceHandle_ != INVALID_PROCESSTRACE_HANDLE) {
            CloseTrace(traceHandle_);
            traceHandle_ = INVALID_PROCESSTRACE_HANDLE;
        }

        // Stop the session
        if (sessionHandle_ != 0) {
            std::vector<BYTE> propertiesBuffer(PROPERTIES_BUFFER_SIZE, 0);
            auto* properties = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(propertiesBuffer.data());
            properties->Wnode.BufferSize = static_cast<ULONG>(PROPERTIES_BUFFER_SIZE);
            properties->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

            ULONG stopStatus = ControlTraceW(sessionHandle_, nullptr, properties,
                                             EVENT_TRACE_CONTROL_STOP);
            // ERROR_SUCCESS             = stopped cleanly
            // ERROR_MORE_DATA           = buffer too small for return data (still stopped)
            // ERROR_WMI_INSTANCE_NOT_FOUND = already stopped (e.g. via CloseTrace path)
            // Anything else is worth logging for diagnostics. Next Start() will
            // issue a name-based STOP to reclaim any leftover session, so we do
            // not retry here.
            if (stopStatus != ERROR_SUCCESS &&
                stopStatus != ERROR_MORE_DATA &&
                stopStatus != ERROR_WMI_INSTANCE_NOT_FOUND) {
                LOG_DEBUG(L"[ETW] ControlTrace(STOP) returned unexpected status=" + std::to_wstring(stopStatus));
            }
            sessionHandle_ = 0;
        }

        // Invalidate cached health state so the next IsHealthy() after a
        // potential restart does not see stale "alive" readings.
        cachedTraceAlive_ = false;
        lastTraceCheckTime_ = 0;
    }

    // Join OUTSIDE the mutex: ProcessTrace drains remaining buffered events
    // and returns, then the consumer thread exits. Holding stopMtx_ across
    // join would block IsHealthy() callers unnecessarily (IPC thread).
    if (consumerThread_.joinable()) {
        consumerThread_.join();
    }

    running_ = false;
    instance_.store(nullptr, std::memory_order_release);

    LOG_INFO(L"ETW: Process Monitor stopped");
}

void ProcessMonitor::ConsumerThread() {
    PERF_ONLY(perf::ConsumerScope perfConsumer;)
    // Setup trace logfile structure
    EVENT_TRACE_LOGFILEW logfile = {};
    logfile.LoggerName = const_cast<LPWSTR>(sessionName_.c_str());
    logfile.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    logfile.EventRecordCallback = EventRecordCallback;

    // Open trace
    TRACEHANDLE handle = OpenTraceW(&logfile);
    const DWORD openError = (handle == INVALID_PROCESSTRACE_HANDLE) ? GetLastError() : ERROR_SUCCESS;
    // 戻り値を常に記録 — INVALID_PROCESSTRACE_HANDLE (64bit: 0xFFFFFFFFFFFFFFFF) か即判定可能にする
    LOG_INFO(L"[ETW] OpenTraceW handle=" + std::to_wstring((uintptr_t)handle));
    if (handle == INVALID_PROCESSTRACE_HANDLE) {
        LOG_ALERT(L"[ETW] OpenTraceW failed (error=" + std::to_wstring(openError)
                  + L") — ConsumerThread cannot deliver events");
        sessionHealthy_ = false;
        running_ = false;
        return;
    }

    {
        // Publish the handle under stopMtx_, so that a Stop() running at the same time either
        // sees it (and closes it, which makes ProcessTrace return) or has already asked to stop
        // (and then the handle is closed here, never published).
        std::lock_guard<std::mutex> lk(stopMtx_);
        if (stopRequested_.load(std::memory_order_acquire)) {
            CloseTrace(handle);
            running_ = false;
            return;
        }
        traceHandle_ = handle;
    }

    sessionHealthy_ = true;

    // Process events (blocks until trace is closed). A local copy is passed: traceHandle_ is
    // reset by the stopping thread.
    ULONGLONG enterMs = GetTickCount64();
    LOG_INFO(L"[ETW] ProcessTrace enter");
    ULONG status = ProcessTrace(&handle, 1, nullptr, nullptr);
    ULONGLONG elapsedMs = GetTickCount64() - enterMs;
    // elapsed で「即 return」(consumer loop 問題) か「長時間ブロック後停止」(provider 側) かを切り分ける
    LOG_INFO(L"[ETW] ProcessTrace exited status=" + std::to_wstring(status)
             + L", elapsed=" + std::to_wstring(elapsedMs) + L"ms");
    if (status != ERROR_SUCCESS && status != ERROR_CANCELLED && !stopRequested_.load()) {
        sessionHealthy_ = false;
    }

    running_ = false;
}

void WINAPI ProcessMonitor::EventRecordCallback(PEVENT_RECORD pEvent) {
    // Load instance_ once into a local to avoid repeated atomic reads and to
    // prevent a theoretical TOCTOU where instance_ could be re-checked at
    // different points. Acquire pairs with the release store in Start()/Stop().
    ProcessMonitor* self = instance_.load(std::memory_order_acquire);
    if (!self) return;
    PERF_ONLY(perf::OnEtwEvent(pEvent);)

    // Once Stop() has set stopRequested_, any events delivered by ETW during
    // the ProcessTrace drain phase are ignored, so no further callback side
    // effects occur before consumerThread_.join() completes.
    if (self->stopRequested_.load(std::memory_order_acquire)) {
        return;
    }

    // Updated once per callback (after stopRequested drain exclusion) to record
    // the last time the ETW session delivered any event, including overflow notices.
    self->lastEventTime_ = GetTickCount64();

    // One-shot per-session diagnostic: confirm callback delivery for the CURRENT
    // Start() session. Member flag (not static local) so RestartETW() rearmaments
    // re-enable the diagnostic for each new session. Placed after stopRequested
    // check to avoid logging from the prior session's teardown drain. Placed
    // before LOST_EVENT / provider filter so any callback type counts as proof
    // of delivery.
    bool expected = false;
    if (self->firstCallbackLogged_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) {
        LOG_INFO(L"[ETW] First callback received — session is delivering events");
    }

    // Detect ETW buffer overflow: lost event notification
    // ETW uses Opcode EVENT_TRACE_TYPE_LOST_EVENT (0x20) to signal dropped events
    if (pEvent->EventHeader.EventDescriptor.Opcode == EVENT_TRACE_TYPE_LOST_EVENT) {
        uint32_t count = ++self->lostEventCount_;
        // Rate-limit to at most 1 log/60s — ~1/sec structural noise would otherwise
        // flood DEBUG output and bury other diagnostics.
        ULONGLONG now = GetTickCount64();
        ULONGLONG lastLog = self->lastLostLogTime_.load(std::memory_order_relaxed);
        if (now - lastLog >= 60000ULL) {
            self->lastLostLogTime_.store(now, std::memory_order_relaxed);
            LOG_DEBUG(L"[ETW] Lost event detected (buffer overflow). Total lost: " + std::to_wstring(count));
        }
        return;
    }

    self->eventCount_.fetch_add(1, std::memory_order_relaxed);

    // Filter by provider
    if (!IsEqualGUID(pEvent->EventHeader.ProviderId, KernelProcessProviderGuid)) {
        return;
    }
    self->providerEventCount_.fetch_add(1, std::memory_order_relaxed);

    const USHORT eventId = pEvent->EventHeader.EventDescriptor.Id;

    // One-shot per-session diagnostic: the keyword bits and id of the first Kernel-Process event
    // (the first callback can be a trace header).
    bool firstProvider = false;
    if (self->firstProviderEventLogged_.compare_exchange_strong(
            firstProvider, true, std::memory_order_acq_rel)) {
        wchar_t kwBuf[24];
        swprintf_s(kwBuf, L"0x%016llX", pEvent->EventHeader.EventDescriptor.Keyword);
        LOG_DEBUG(L"[ETW] First Kernel-Process event: keyword=" + std::wstring(kwBuf)
                  + L" eventId=" + std::to_wstring(eventId));
    }

    // Handle process start event
    if (eventId == EVENT_ID_PROCESS_START) {
        self->processStartCount_.fetch_add(1, std::memory_order_relaxed);
        DWORD pid = 0;
        DWORD parentPid = 0;
        std::wstring imageName;
        std::wstring imagePath;

        if (ParseProcessStartEvent(pEvent, pid, parentPid, imageName, imagePath)) {
            if (self->processCallback_) {
                self->processCallback_(pid, parentPid, imageName, imagePath);
            }
        }
        return;
    }

    // Handle thread start event
    // Thread creation is a trigger point where OS may re-apply EcoQoS
    if (eventId == EVENT_ID_THREAD_START) {
        self->threadStartCount_.fetch_add(1, std::memory_order_relaxed);
        if (self->threadCallback_) {
            // The owner PID is in the event header (the process that owns the new thread)
            DWORD ownerPid = pEvent->EventHeader.ProcessId;
            // Thread ID can be extracted from user data, but we don't need it for our use case
            // We only care about which process is creating threads
            DWORD threadId = pEvent->EventHeader.ThreadId;
            self->threadCallback_(threadId, ownerPid);
        }
        return;
    }

    // A thread's base priority changed. Only a lowered one is passed on: the engine checks the
    // process and the thread for EcoQoS (an application lowers a priority when it puts EcoQoS on).
    if (eventId == EVENT_ID_CPU_BASE_PRIORITY_CHANGE) {
        self->priorityEventCount_.fetch_add(1, std::memory_order_relaxed);
        if (!self->priorityCallback_) return;
        engine_logic::PriorityChange change;
        if (!self->ReadPriorityChangeEvent(pEvent, change)) return;
        if (!engine_logic::IsPriorityLowered(change.oldPriority, change.newPriority)) return;
        self->priorityLoweredCount_.fetch_add(1, std::memory_order_relaxed);
        self->priorityCallback_(static_cast<DWORD>(change.pid), static_cast<DWORD>(change.tid));
        return;
    }
}

// The size of a plain integer field of a TDH description (0 for anything else)
static uint32_t PlainIntegerSize(const EVENT_PROPERTY_INFO& p) {
    if (p.Flags & (PropertyStruct | PropertyParamLength | PropertyParamCount |
                   PropertyParamFixedLength | PropertyParamFixedCount)) {
        return 0;
    }
    if (p.count != 1) return 0;
    switch (p.nonStructType.InType) {
        case TDH_INTYPE_INT8:  case TDH_INTYPE_UINT8:  return 1;
        case TDH_INTYPE_INT16: case TDH_INTYPE_UINT16: return 2;
        case TDH_INTYPE_INT32: case TDH_INTYPE_UINT32: case TDH_INTYPE_HEXINT32: return 4;
        default: return 0;
    }
}

bool ProcessMonitor::ReadPriorityChangeEvent(PEVENT_RECORD pEvent, engine_logic::PriorityChange& out) {
    const UCHAR version = pEvent->EventHeader.EventDescriptor.Version;
    const bool header32 = (pEvent->EventHeader.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) != 0;

    PriorityLayoutSlot* slot = nullptr;
    for (auto& s : priorityLayouts_) {
        if (s.used && s.version == version && s.header32 == header32) { slot = &s; break; }
    }
    if (!slot) {
        // The first event of this version: learn its layout from TDH once
        for (auto& s : priorityLayouts_) {
            if (!s.used) { slot = &s; break; }
        }
        if (!slot) return false;  // more versions than slots: not used
        slot->used = true;
        slot->version = version;
        slot->header32 = header32;
        slot->layout = engine_logic::PriorityChangeLayout{};

        std::vector<engine_logic::PriorityChangeField> fields;
        DWORD size = 0;
        if (TdhGetEventInformation(pEvent, 0, nullptr, nullptr, &size) == ERROR_INSUFFICIENT_BUFFER &&
            size > 0 && size <= 64 * 1024) {
            std::vector<BYTE> buf(size);
            auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(buf.data());
            if (TdhGetEventInformation(pEvent, 0, nullptr, info, &size) == ERROR_SUCCESS) {
                for (ULONG i = 0; i < info->TopLevelPropertyCount && i < 4; ++i) {
                    const EVENT_PROPERTY_INFO& p = info->EventPropertyInfoArray[i];
                    if (p.NameOffset >= size) break;
                    const wchar_t* name = reinterpret_cast<const wchar_t*>(buf.data() + p.NameOffset);
                    const size_t maxChars = (size - p.NameOffset) / sizeof(wchar_t);
                    fields.push_back({ std::wstring(name, wcsnlen(name, maxChars)), PlainIntegerSize(p) });
                }
            }
        }
        slot->layout = engine_logic::ParsePriorityChangeLayout(fields);
        if (!slot->layout.valid) {
            LOG_INFO(L"[ETW] CPU priority change events (version " + std::to_wstring(version) +
                     L") have an unexpected layout - not used");
        }
    }
    return engine_logic::ReadPriorityChange(slot->layout, static_cast<const uint8_t*>(pEvent->UserData),
                                            pEvent->UserDataLength, out);
}

bool ProcessMonitor::ParseProcessStartEvent(PEVENT_RECORD pEvent,
                                             DWORD& pid, DWORD& parentPid,
                                             std::wstring& imageName,
                                             std::wstring& imagePath) {
    // The process ID is in the event header
    pid = pEvent->EventHeader.ProcessId;

    // For Kernel-Process events, we need to parse the user data
    // Event structure varies by OS version, so we use TDH to parse it

    static constexpr DWORD MAX_TDH_BUFFER = 512 * 1024;  // 512KB上限
    DWORD bufferSize = 0;
    TDHSTATUS status = TdhGetEventInformation(pEvent, 0, nullptr, nullptr, &bufferSize);
    if (status != ERROR_INSUFFICIENT_BUFFER) {
        return false;
    }
    if (bufferSize == 0 || bufferSize > MAX_TDH_BUFFER) {
        return false;
    }

    // thread_local: ConsumerThread 専用。capacity は縮小しない（反復ヒープ確保を排除）
    thread_local std::vector<BYTE> s_tdhBuffer;
    if (s_tdhBuffer.capacity() < bufferSize)
        s_tdhBuffer.reserve(bufferSize);
    s_tdhBuffer.resize(bufferSize);

#ifdef _DEBUG
    // Debug: MAX_TDH_BUFFER を超える成長は現在の設計では発生しない。
    // 将来の cap 変更・スキーマ拡張を検知するためのセーフティネット。
    if (s_tdhBuffer.capacity() > MAX_TDH_BUFFER * 2) {
        LOG_DEBUG(L"[ETW] TDH buffer abnormal growth: "
                  + std::to_wstring(s_tdhBuffer.capacity()) + L" bytes");
    }
#endif

    auto* eventInfo = reinterpret_cast<TRACE_EVENT_INFO*>(s_tdhBuffer.data());

    status = TdhGetEventInformation(pEvent, 0, nullptr, eventInfo, &bufferSize);
    if (status != ERROR_SUCCESS) {
        return false;
    }

    // Parse properties
    BYTE* userData = static_cast<BYTE*>(pEvent->UserData);
    USHORT userDataLength = pEvent->UserDataLength;

    for (DWORD i = 0; i < eventInfo->TopLevelPropertyCount && userData < (static_cast<BYTE*>(pEvent->UserData) + userDataLength); i++) {
        EVENT_PROPERTY_INFO& propInfo = eventInfo->EventPropertyInfoArray[i];
        LPCWSTR propName = reinterpret_cast<LPCWSTR>(
            reinterpret_cast<BYTE*>(eventInfo) + propInfo.NameOffset);

        PROPERTY_DATA_DESCRIPTOR dataDesc = {};
        dataDesc.PropertyName = reinterpret_cast<ULONGLONG>(propName);
        dataDesc.ArrayIndex = ULONG_MAX;

        DWORD propSize = 0;
        status = TdhGetPropertySize(pEvent, 0, nullptr, 1, &dataDesc, &propSize);
        if (status != ERROR_SUCCESS) {
            continue;
        }

        thread_local std::vector<BYTE> s_propBuffer;
        if (s_propBuffer.capacity() < propSize)
            s_propBuffer.reserve(propSize);
        s_propBuffer.resize(propSize);

        status = TdhGetProperty(pEvent, 0, nullptr, 1, &dataDesc, propSize, s_propBuffer.data());
        if (status != ERROR_SUCCESS) {
            continue;
        }

        // Extract relevant properties
        if (_wcsicmp(propName, L"ProcessID") == 0 && propSize >= sizeof(DWORD)) {
            pid = *reinterpret_cast<DWORD*>(s_propBuffer.data());
        }
        else if (_wcsicmp(propName, L"ParentProcessID") == 0 && propSize >= sizeof(DWORD)) {
            parentPid = *reinterpret_cast<DWORD*>(s_propBuffer.data());
        }
        else if (_wcsicmp(propName, L"ImageName") == 0 || _wcsicmp(propName, L"ImageFileName") == 0) {
            // Image name is a null-terminated string. TDH usually returns a
            // terminated payload, but truncated events or malformed providers
            // can hand us an unterminated buffer. Always bound the read by
            // propSize to avoid reading past the heap allocation (AV risk).
            if (propSize > 0) {
                if (propInfo.nonStructType.InType == TDH_INTYPE_UNICODESTRING) {
                    // Bounded wide-string copy: stop at first L'\0' or propSize.
                    const wchar_t* wp = reinterpret_cast<const wchar_t*>(s_propBuffer.data());
                    size_t maxChars = propSize / sizeof(wchar_t);
                    size_t wlen = 0;
                    while (wlen < maxChars && wp[wlen] != L'\0') ++wlen;
                    imageName.assign(wp, wlen);
                } else if (propInfo.nonStructType.InType == TDH_INTYPE_ANSISTRING) {
                    // Bounded ANSI copy, then convert to wide.
                    const char* cp = reinterpret_cast<const char*>(s_propBuffer.data());
                    size_t alen = 0;
                    while (alen < propSize && cp[alen] != '\0') ++alen;
                    if (alen > 0) {
                        int wideLen = MultiByteToWideChar(CP_ACP, 0, cp,
                                                          static_cast<int>(alen),
                                                          nullptr, 0);
                        if (wideLen > 0) {
                            imageName.resize(wideLen);
                            int converted = MultiByteToWideChar(CP_ACP, 0, cp,
                                                                static_cast<int>(alen),
                                                                &imageName[0], wideLen);
                            if (converted == 0) imageName.clear();
                        }
                    }
                } else {
                    // Unknown InType — do NOT reinterpret as a string. Skip this
                    // property to avoid reading arbitrary bytes as wchar_t.
                    continue;
                }

                // Preserve full path before extracting filename
                size_t lastSlash = imageName.find_last_of(L"\\/");
                if (lastSlash != std::wstring::npos) {
                    imagePath = imageName;  // full path hint (may be 8.3/device format)
                    imageName = imageName.substr(lastSlash + 1);
                }
                // If no separator found, imagePath stays empty (filename only from ETW)
            }
        }
    }

    return pid != 0;
}

bool ProcessMonitor::IsHealthy() const {
    // Atomic fast paths — no lock needed
    if (!running_.load()) {
        return false;
    }
    if (!sessionHealthy_.load()) {
        return false;
    }

    ULONGLONG now = GetTickCount64();

    // Warmup grace period: unconditionally healthy for 120s after session start
    // Prevents false positives during boot storm → quiet transition
    if ((now - startTime_.load()) < WARMUP_PERIOD_MS) {
        return true;
    }

    ULONGLONG lastEvent = lastEventTime_.load();

    // Acquire stopMtx_ to serialize with Stop() and protect mutable health state.
    // Note: IsHealthy() callers (IPC thread) may briefly block if Stop() is in
    // progress — this is intentional, it prevents data races on sessionHandle_.
    std::lock_guard<std::mutex> lk(stopMtx_);

    // Re-check running_ under the lock — Stop() may have completed while we
    // were computing `now`, in which case there is nothing left to query.
    if (!running_.load()) {
        return false;
    }

    if (lastEvent == 0) {
        // No events ever received after warmup - check session liveness only
        return IsTraceSessionAliveLocked(now);
    }

    if ((now - lastEvent) > STARVATION_MS) {
        // Event starvation detected - check delta of lost events since last check
        uint32_t currentLost = lostEventCount_.load();
        uint32_t deltaLost = currentLost - lastCheckedLost_;
        lastCheckedLost_ = currentLost;

        if (deltaLost > LOST_EVENT_THRESHOLD) {
            return false;
        }
        // No significant lost event burst - check if ETW session is alive
        if (!IsTraceSessionAliveLocked(now)) {
            return false;
        }
    }

    return true;
}

bool ProcessMonitor::QuerySessionLoss(uint32_t& eventsLost, uint32_t& realTimeBuffersLost) const {
    std::lock_guard<std::mutex> lk(stopMtx_);
    if (sessionHandle_ == 0) return false;

    std::vector<BYTE> buf(PROPERTIES_BUFFER_SIZE, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
    props->Wnode.BufferSize = static_cast<ULONG>(PROPERTIES_BUFFER_SIZE);
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    if (ControlTraceW(sessionHandle_, nullptr, props, EVENT_TRACE_CONTROL_QUERY) != ERROR_SUCCESS) {
        return false;
    }
    eventsLost = props->EventsLost;
    realTimeBuffersLost = props->RealTimeBuffersLost;
    return true;
}

bool ProcessMonitor::IsTraceSessionAliveLocked(ULONGLONG now) const {
    // Caller must hold stopMtx_. Safe to read sessionHandle_ under the lock.
    if (lastTraceCheckTime_ > 0 && (now - lastTraceCheckTime_) < TRACE_CHECK_CACHE_MS) {
        return cachedTraceAlive_;
    }

    lastTraceCheckTime_ = now;

    if (sessionHandle_ == 0) {
        cachedTraceAlive_ = false;
        return false;
    }

    std::vector<BYTE> buf(PROPERTIES_BUFFER_SIZE, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
    props->Wnode.BufferSize = static_cast<ULONG>(PROPERTIES_BUFFER_SIZE);
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

    ULONG status = ControlTraceW(sessionHandle_, nullptr, props, EVENT_TRACE_CONTROL_QUERY);
    cachedTraceAlive_ = (status == ERROR_SUCCESS);
    return cachedTraceAlive_;
}

} // namespace unleaf
