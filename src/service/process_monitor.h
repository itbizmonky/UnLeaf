#pragma once
// UnLeaf - ETW Process Monitor
// Event-driven process creation and thread detection using Event Tracing for Windows

#include "../common/types.h"
#include <evntrace.h>
#include <evntcons.h>
// After evntrace.h: its StartTrace macro must apply to engine_logic.h the same way in every file
#include "../engine/engine_logic.h"
#include <functional>
#include <thread>
#include <atomic>
#include <mutex>
#include <string>

#pragma comment(lib, "advapi32.lib")

namespace unleaf {

// Callback type for process start events
// imageName: filename only (e.g. "chrome.exe")
// imagePath: full image path from ETW, hint only — may be empty, 8.3, or device-format
using ProcessStartCallback = std::function<void(DWORD pid, DWORD parentPid,
                                                 const std::wstring& imageName,
                                                 const std::wstring& imagePath)>;

// Callback type for thread start events (used to detect EcoQoS re-enablement triggers)
using ThreadStartCallback = std::function<void(DWORD threadId, DWORD ownerPid)>;

// Callback type for a lowered thread base priority (Kernel-Process CpuBasePriorityChange, id 7):
// the process and the thread from the payload. Called only when the new priority is below the old
// one: an application that puts EcoQoS on lowers a priority with it (see engine_logic).
using PriorityChangeCallback = std::function<void(DWORD pid, DWORD threadId)>;

// The settings of the monitor's ETW session: which Kernel-Process events it asks for, and how
// they are buffered and flushed. The delivery delay to a real-time consumer is set by these
// (a buffer is delivered when it is full or flushed), not by ETW itself.
struct EtwSessionSettings {
    const wchar_t* name;          // for the log
    ULONGLONG matchAnyKeyword;    // EnableTraceEx2 MatchAnyKeyword (0 = every event)
    ULONG     bufferSizeKb;       // multiple of 4 KB
    ULONG     minimumBuffers;
    ULONG     maximumBuffers;
    ULONG     extraLogFileMode;   // added to EVENT_TRACE_REAL_TIME_MODE
    ULONG     flushTimer;         // seconds, or ms with EVENT_TRACE_USE_MS_FLUSH_TIMER; 0 = ETW's default
};

// ETW-based process creation monitor
class ProcessMonitor {
public:
    // sessionPrefix: the ETW session is named "<prefix><PID>", and Start() stops the other
    // sessions with the same prefix (orphans of a previous instance). The service uses the
    // default; unit tests pass a prefix of their own so they never touch the service's session.
    explicit ProcessMonitor(const std::wstring& sessionPrefix = kSessionNamePrefix);
    ~ProcessMonitor();

    // Start monitoring with callbacks
    // processCallback: Called on process creation events
    // threadCallback: Optional, called on thread creation events for tracked processes
    // Start() and Stop() are serialized with each other. A consumer that ended by itself
    // (OpenTraceW failure, ProcessTrace returning) is reclaimed before a new one is started.
    // priorityCallback: Optional, called when a thread's base priority is lowered (any process;
    //   the low-latency settings ask for these events, the legacy ones receive every event)
    bool Start(ProcessStartCallback processCallback, ThreadStartCallback threadCallback = nullptr,
               PriorityChangeCallback priorityCallback = nullptr);

    // Stop monitoring. Safe to call any number of times and in any state: whatever is
    // left (consumer thread, trace handle, session) is reclaimed.
    void Stop();

    // Is monitoring active?
    bool IsRunning() const { return running_.load(); }

    // Name of this monitor's ETW session ("<prefix><PID>")
    const std::wstring& SessionName() const { return sessionName_; }

    // Health check - returns true if ETW session is healthy
    bool IsHealthy() const;

    // Get last event timestamp (for diagnostics)
    ULONGLONG GetLastEventTime() const { return lastEventTime_.load(); }

    // Get total event count (for diagnostics). Counts every callback but lost-event notices,
    // including events that are not from the Kernel-Process provider (e.g. trace headers).
    uint32_t GetEventCount() const { return eventCount_.load(); }

    // Events from the Kernel-Process provider only: the events the monitor acts on. The ETW
    // recovery check uses this, so that a session that delivers nothing but headers does not
    // count as recovered.
    uint32_t GetProviderEventCount() const { return providerEventCount_.load(); }

    // Get lost event count (non-zero indicates ETW buffer pressure)
    uint32_t GetLostEventCount() const { return lostEventCount_.load(); }

    // The current session's own losses (ControlTraceW query): events and real-time buffers it
    // could not deliver. False when there is no session or the query fails.
    bool QuerySessionLoss(uint32_t& eventsLost, uint32_t& realTimeBuffersLost) const;

    // ProcessStart / ThreadStart events received in the current session (reset by Start()).
    // Counted by event id, before any parsing or callback.
    uint32_t GetProcessStartCount() const { return processStartCount_.load(); }
    uint32_t GetThreadStartCount() const { return threadStartCount_.load(); }

    // CpuBasePriorityChange events received in the current session, and those with a lowered
    // priority that were passed to the callback (reset by Start()).
    uint32_t GetPriorityEventCount() const { return priorityEventCount_.load(); }
    uint32_t GetPriorityLoweredCount() const { return priorityLoweredCount_.load(); }

    // GetTickCount64() when the current session was started (0 before any Start())
    ULONGLONG GetSessionStartTime() const { return startTime_.load(); }

    // The session settings Start() uses: the low-latency ones until UseLegacySession() is
    // called, then the legacy ones (the settings before the low-latency ones) for good.
    // Start() switches by itself when the low-latency settings fail to start or enable (see
    // Start()); the engine switches when the low-latency session does not deliver.
    // Takes effect at the next Start().
    void UseLegacySession() { legacySession_.store(true); }
    bool UsesLegacySession() const { return legacySession_.load(); }

    static const EtwSessionSettings kLowLatencySettings;
    static const EtwSessionSettings kLegacySettings;

    bool IsSessionHealthy() const { return sessionHealthy_.load(); }

    // Status of the last failed StartTraceW / EnableTraceEx2 in Start(); 0 once Start()
    // got past them (or before any Start()). ERROR_ACCESS_DENIED means no privilege to
    // start an ETW session, which a retry cannot fix.
    ULONG LastStartStatus() const { return lastStartStatus_.load(); }

private:
    // ETW event callback (static for C API compatibility)
    static void WINAPI EventRecordCallback(PEVENT_RECORD pEvent);

    // Process the ETW consumer loop
    void ConsumerThread();

    // Parse process start event data
    static bool ParseProcessStartEvent(PEVENT_RECORD pEvent,
                                        DWORD& pid, DWORD& parentPid,
                                        std::wstring& imageName,
                                        std::wstring& imagePath);

    // Stops any pre-existing "<prefix>*" ETW session other than `selfSessionName`
    // (a stale session from a previous instance that exited without calling Stop(),
    // e.g. a crash). See process_monitor.cpp for details.
    // Never throws/blocks Start(): failures are logged at DEBUG and ignored.
    static void CleanupOrphanedSessions(const std::wstring& selfSessionName,
                                        const std::wstring& prefix);

    // Reclaims whatever a previous session left: the consumer thread (joined), the trace
    // handle and the session. Does nothing when nothing is left. Caller MUST hold lifecycleMtx_.
    void ReclaimLocked();

    // ETW handles. Written under stopMtx_ (sessionHandle_ by Start()/ReclaimLocked(),
    // traceHandle_ by the consumer thread when it publishes the handle OpenTraceW returned,
    // and by ReclaimLocked()). Read under stopMtx_ by IsHealthy() and ReclaimLocked().
    TRACEHANDLE sessionHandle_;
    TRACEHANDLE traceHandle_;

    // Serializes Start() and Stop() as a whole (including the consumer join). Never taken by
    // IsHealthy(). Lock order: lifecycleMtx_ -> stopMtx_. The consumer thread never takes it,
    // so joining the consumer while holding it cannot deadlock.
    std::mutex lifecycleMtx_;

    // Serializes teardown vs. IsHealthy()/IsTraceSessionAlive() from the IPC thread, and the
    // consumer's publication of traceHandle_. Also protects mutable health-check state below.
    mutable std::mutex stopMtx_;

    // Consumer thread
    std::thread consumerThread_;
    std::atomic<bool> running_;
    std::atomic<bool> stopRequested_;

    std::atomic<ULONGLONG> lastEventTime_;    // Last event received timestamp
    std::atomic<ULONGLONG> startTime_;        // Session start timestamp (for warmup grace period)
    std::atomic<uint32_t> eventCount_;        // Total events received
    std::atomic<uint32_t> providerEventCount_{0};  // Kernel-Process provider events (see GetProviderEventCount)
    std::atomic<uint32_t> processStartCount_{0};   // see GetProcessStartCount
    std::atomic<uint32_t> threadStartCount_{0};    // see GetThreadStartCount
    std::atomic<uint32_t> priorityEventCount_{0};   // see GetPriorityEventCount
    std::atomic<uint32_t> priorityLoweredCount_{0}; // see GetPriorityLoweredCount
    std::atomic<bool>     legacySession_{false};   // see UseLegacySession
    // One-shot diagnostic: the keyword and id of the session's first Kernel-Process event
    std::atomic<bool>     firstProviderEventLogged_{false};
    std::atomic<uint32_t>  lostEventCount_;    // ETW lost event count (buffer overflow indicator)
    std::atomic<ULONGLONG> lastLostLogTime_;  // Last timestamp a lost-event DEBUG line was emitted (rate limiter)
    std::atomic<bool> sessionHealthy_;        // Session health flag
    // One-shot diagnostic: confirms callback delivery for the CURRENT Start() session.
    // Reset to false in Start() only after EnableTraceEx2 success, so the flag
    // semantically tracks "did this viable session deliver a callback?".
    std::atomic<bool> firstCallbackLogged_{false};

    // See LastStartStatus()
    std::atomic<ULONG> lastStartStatus_{0};

    // Health check state (mutable: updated by const IsHealthy/IsTraceSessionAliveLocked)
    // All fields below are protected by stopMtx_.
    mutable uint32_t  lastCheckedLost_;       // lostEventCount_ snapshot at last health check
    mutable ULONGLONG lastTraceCheckTime_;    // Last IsTraceSessionAliveLocked() call timestamp
    mutable bool      cachedTraceAlive_;      // Cached result of IsTraceSessionAliveLocked()

    // Callbacks
    ProcessStartCallback processCallback_;
    ThreadStartCallback threadCallback_;
    PriorityChangeCallback priorityCallback_;

    // The payload layout of CpuBasePriorityChange, learned from TDH once per event version and
    // header kind (32/64-bit). Touched only by the consumer thread; cleared by Start() before the
    // consumer thread is created. A version that does not fit (or a fifth one) is not used.
    struct PriorityLayoutSlot {
        bool used = false;
        UCHAR version = 0;
        bool header32 = false;
        engine_logic::PriorityChangeLayout layout;
    };
    static constexpr size_t kPriorityLayoutSlots = 4;
    PriorityLayoutSlot priorityLayouts_[kPriorityLayoutSlots];
    // Reads a CpuBasePriorityChange event; false when its layout is not usable
    bool ReadPriorityChangeEvent(PEVENT_RECORD pEvent, engine_logic::PriorityChange& out);

    // Session name prefix of this instance (kSessionNamePrefix for the service)
    std::wstring sessionPrefix_;

    // Session name (unique per instance)
    std::wstring sessionName_;

    // Query whether the underlying ETW trace session is still alive (1s cached).
    // Caller MUST hold stopMtx_.
    bool IsTraceSessionAliveLocked(ULONGLONG now) const;

    // Static instance pointer for callback routing.
    // Atomic as a defensive measure: current synchronization (thread start/join
    // + ETW's "no callback after ProcessTrace returns" contract) already makes
    // non-atomic safe, but atomic hardens against future modifications that
    // might introduce additional readers on other threads.
    static std::atomic<ProcessMonitor*> instance_;

    // ETW session properties buffer
    static constexpr size_t PROPERTIES_BUFFER_SIZE =
        sizeof(EVENT_TRACE_PROPERTIES) + (256 * sizeof(wchar_t)) * 2;

    // Session name prefix shared by every UnLeaf_Service instance (see sessionName_).
    // Used by CleanupOrphanedSessions() to recognize this service's own sessions
    // regardless of which PID created them. Test prefixes must not start with it.
    static constexpr const wchar_t* kSessionNamePrefix = L"UnLeafProcessMonitor_";

    // Fills a properties buffer (PROPERTIES_BUFFER_SIZE bytes) for StartTraceW with `s`
    static void FillSessionProperties(EVENT_TRACE_PROPERTIES* properties, const EtwSessionSettings& s);

    // Health check thresholds
    static constexpr ULONGLONG WARMUP_PERIOD_MS   = 120000;  // 120s grace period after session start
    static constexpr ULONGLONG STARVATION_MS      = 60000;   // 60s without events = potential starvation
    static constexpr uint32_t  LOST_EVENT_THRESHOLD = 10;    // Lost events (delta) above this = unhealthy
    static constexpr ULONGLONG TRACE_CHECK_CACHE_MS = 1000;  // IsTraceSessionAlive cache duration
};

} // namespace unleaf
