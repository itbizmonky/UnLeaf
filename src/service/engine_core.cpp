// UnLeaf - Engine Core Implementation (Event-Driven Architecture)

#include "engine_core.h"
#include "../common/process_throttle.h"
#include "thread_throttle.h"
#include "process_list.h"
#include <algorithm>
#include <functional>
#include <chrono>
#include <cstdio>
#include <cassert>
#include <map>
#include <memory_resource>
#include <unordered_set>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")

#ifdef UNLEAF_RACE_DEBUG
#define LOG_RACE(fmt, ...) \
    do { wchar_t _rb[256]; swprintf_s(_rb, L"[RACE] " fmt, __VA_ARGS__); LOG_DEBUG(_rb); } while(0)
#else
#define LOG_RACE(fmt, ...) ((void)0)
#endif

namespace unleaf {

// Context structure for wait callback
struct WaitCallbackContext {
    EngineCore* engine;
    DWORD pid;
    std::shared_ptr<TrackedProcess> process;  // prevent premature destruction
};

namespace {

// §9.05: CountingResource — single definition to avoid ODR issues.
// Used in ProcessEnforcementQueue() and HandleSafetyNetCheck() PMR arenas.
class CountingResource : public std::pmr::memory_resource {
public:
    explicit CountingResource(std::pmr::memory_resource* up) : upstream_(up) {}
    size_t count() const { return count_; }
protected:
    void* do_allocate(size_t b, size_t a) override {
        count_++; return upstream_->allocate(b, a);
    }
    void do_deallocate(void* p, size_t b, size_t a) override {
        upstream_->deallocate(p, b, a);
    }
    bool do_is_equal(const std::pmr::memory_resource& o) const noexcept override {
        return this == &o;
    }
private:
    std::pmr::memory_resource* upstream_;
    size_t count_ = 0;
};

#ifdef _DEBUG
// §9.07 修正②: DEBUG-only helper to verify trackedCs_ ownership.
// CriticalSection wraps CRITICAL_SECTION as its sole member — reinterpret_cast is safe on MSVC.
// CRITICAL_SECTION::OwningThread stores the owning TID cast to HANDLE.
static bool IsCSHeldByCurrent(const CriticalSection& cs) noexcept {
    const CRITICAL_SECTION* native = reinterpret_cast<const CRITICAL_SECTION*>(&cs);
    return (DWORD)(ULONG_PTR)native->OwningThread == GetCurrentThreadId();
}
#endif

// §9.07 修正③ + §9.09 修正②③: Multi-candidate eviction — selects up to `count` distinct PIDs.
// Same priority order as SelectEvictionCandidate(): zombies first, then oldest phaseStartTime.
// PRECONDITION: trackedCs_ must be held by caller.
static std::vector<DWORD> SelectEvictionCandidates(
    const std::map<DWORD, std::shared_ptr<TrackedProcess>>& processes,
    size_t count)
{
    // §9.09 修正③: safety cap — prevent requesting more than exists
    count = std::min(count, processes.size());
    if (count == 0) return {};

    // §9.09 修正②: PMR arena for internal temporaries (picked, aged).
    // 16KB handles ~2000-entry aged vector (12 bytes/entry) without fallback under typical load.
    // result uses std::vector (standard allocator) — std::pmr::vector → std::vector 暗黙変換不可.
    CountingResource pmrCountingRes(std::pmr::get_default_resource());
    std::byte buf[16384];
    std::pmr::monotonic_buffer_resource arena(buf, sizeof(buf), &pmrCountingRes);

    std::vector<DWORD> result;
    result.reserve(count);
    // Use pmr::vector instead of unordered_set: monotonic_buffer cannot release rehash memory.
    // picked is typically 0-10 entries (zombie count), so O(N) linear search is acceptable.
    std::pmr::vector<DWORD> picked(&arena);

    // Priority 1: zombies (invalid handle)
    for (const auto& [p, tp] : processes) {
        if (result.size() >= count) break;
        if (!tp->processHandle.get()) {
            result.push_back(p);
            picked.push_back(p);
        }
    }

    // Priority 2: oldest phaseStartTime among non-picked
    if (result.size() < count) {
        std::pmr::vector<std::pair<DWORD, ULONGLONG>> aged(&arena);
        aged.reserve(processes.size());  // §9.08 修正③
        for (const auto& [p, tp] : processes) {
            bool inPicked = false;
            for (DWORD pk : picked) { if (pk == p) { inPicked = true; break; } }
            if (!inPicked) aged.push_back({p, tp->phaseStartTime});
        }
        // §9.08 修正②: partial_sort when we need fewer than all entries (O(N log K) vs O(N log N))
        size_t remain = count - result.size();
        if (aged.size() > remain) {
            std::partial_sort(
                aged.begin(),
                aged.begin() + static_cast<ptrdiff_t>(remain),
                aged.end(),
                [](const auto& a, const auto& b) { return a.second < b.second; });
        } else {
            std::sort(aged.begin(), aged.end(),
                [](const auto& a, const auto& b) { return a.second < b.second; });
        }
        for (const auto& [p, _] : aged) {
            if (result.size() >= count) break;
            result.push_back(p);
        }
    }

    if (pmrCountingRes.count() > 0) {
#ifdef _DEBUG
        wchar_t dbgBuf[128];
        swprintf_s(dbgBuf, L"[PMR] SelectEvictionCandidates fallback count=%zu", pmrCountingRes.count());
        LOG_DEBUG(dbgBuf);
#else
        static std::atomic<int> pmrWarnCount{0};
        if (pmrWarnCount.fetch_add(1, std::memory_order_relaxed) < 10) {
            LOG_INFO(L"[PMR] SelectEvictionCandidates fallback detected");
        }
#endif
    }

    return result;
}

} // anonymous namespace

EngineCore& EngineCore::Instance() {
    static EngineCore instance;
    return instance;
}

EngineCore::EngineCore()
    : running_(false)
    , stopRequested_(false)
    , stopEvent_(nullptr)
    , timerQueue_(nullptr)
    , configChangeHandle_(INVALID_HANDLE_VALUE)
    , configPlaceholderEvent_(nullptr)
    , safetyNetTimer_(nullptr)
    , enforcementRequestEvent_(nullptr)
    , hWakeupEvent_(nullptr)
    , totalViolations_(0)
    , lastStatsLogTime_(0)
    , totalRetries_(0)
    , totalHandleReopen_(0)
    , lastSafetyNetTime_(0)
    , lastProcessLivenessCheck_(0)
    , lastSuppressionCleanup_(0)
    , lastMemLogTime_(0)
    , ntdllHandle_(nullptr)
    , pfnNtSetInformationProcess_(nullptr)
    , pfnNtQueryInformationProcess_(nullptr)
    , ntApiAvailable_(false)
    , ntApiSuccessCount_(0)
    , ntApiFailCount_(0)
    , policyApplyCount_(0)
    , operationMode_(OperationMode::NORMAL)
    , lastEtwHealthCheck_(0)
    , lastDegradedScanTime_(0)
    , startTime_(0)
    , lastConfigCheckTime_(0)
    , configChangePending_(false)
    , configReloadWarned_(false)
    , hasPathTargets_(false) {
}

EngineCore::~EngineCore() {
    Stop();
}

bool EngineCore::Initialize(const std::wstring& baseDir) {
    baseDir_ = baseDir;

    // Create stop event
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        LOG_ERROR(L"Engine: Failed to create stop event");
        return false;
    }

    // Never-signaled stand-in for the config watch handle in the wait array
    // (WaitForMultipleObjects rejects duplicate handles and fails on closed ones)
    configPlaceholderEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!configPlaceholderEvent_) {
        LOG_ERROR(L"Engine: Failed to create config placeholder event");
        CleanupHandles();
        return false;
    }

    // Initialize config
    if (!UnLeafConfig::Instance().Initialize(baseDir, TrustCheck::Enforce)) {
        LOG_ERROR(L"Engine: Failed to initialize config");
        CleanupHandles();
        return false;
    }

    // Initialize logger
    if (!LightweightLogger::Instance().Initialize(baseDir)) {
        LOG_ERROR(L"Engine: Failed to initialize logger");
        CleanupHandles();
        return false;
    }

    // Apply log level from config
    LightweightLogger::Instance().SetLogLevel(UnLeafConfig::Instance().GetLogLevel());
    LightweightLogger::Instance().SetEnabled(UnLeafConfig::Instance().IsLogEnabled());

    // Load initial targets
    RefreshTargetSet();

    // Create Timer Queue for deferred verification and persistent enforcement timers
    timerQueue_ = CreateTimerQueue();
    if (!timerQueue_) {
        LOG_ERROR(L"Engine: Failed to create Timer Queue");
        CleanupHandles();
        return false;
    }

    // Create config change notification (event-driven)
    std::wstring configDir = baseDir_;
    configChangeHandle_ = FindFirstChangeNotificationW(
        configDir.c_str(),
        FALSE,  // Do not watch subtree
        // FILE_NAME: saves replace UnLeaf.ini by renaming a temp file over it
        // SECURITY: a file refused for its permissions is read again once they are fixed
        // (HasFileChanged is true while reloadPending_ is set, whatever the timestamp)
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SECURITY
    );
    if (configChangeHandle_ == INVALID_HANDLE_VALUE) {
        LOG_ALERT(L"Engine: FindFirstChangeNotification failed - config changes require restart");
    }

    // Create Safety Net waitable timer (10s periodic)
    // SAFETY NET: This is an insurance consistency check, NOT monitoring
    safetyNetTimer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    if (!safetyNetTimer_) {
        LOG_ERROR(L"Engine: Failed to create Safety Net timer");
        CleanupHandles();
        return false;
    }

    // Create enforcement request event (auto-reset)
    enforcementRequestEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!enforcementRequestEvent_) {
        LOG_ERROR(L"Engine: Failed to create enforcement request event");
        CleanupHandles();
        return false;
    }

    // Create wakeup event for process exit notifications (auto-reset)
    hWakeupEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!hWakeupEvent_) {
        LOG_ERROR(L"Engine: Failed to create wakeup event");
        CleanupHandles();
        return false;
    }

    // Load NT API functions from ntdll.dll
    ntdllHandle_ = GetModuleHandleW(L"ntdll.dll");
    if (ntdllHandle_) {
        pfnNtSetInformationProcess_ = reinterpret_cast<PFN_NtSetInformationProcess>(
            GetProcAddress(ntdllHandle_, "NtSetInformationProcess"));
        pfnNtQueryInformationProcess_ = reinterpret_cast<PFN_NtQueryInformationProcess>(
            GetProcAddress(ntdllHandle_, "NtQueryInformationProcess"));

        ntApiAvailable_ = (pfnNtSetInformationProcess_ != nullptr);
        if (ntApiAvailable_) {
            LOG_DEBUG(L"Engine: NtSetInformationProcess available");
        } else {
            LOG_ALERT(L"Engine: NtSetInformationProcess not found");
        }
    } else {
        LOG_ALERT(L"Engine: ntdll.dll not loaded");
    }

    // Detect Windows version for compatibility
    {
        typedef NTSTATUS(WINAPI* RtlGetVersionPtr)(PRTL_OSVERSIONINFOW);
        RtlGetVersionPtr RtlGetVersion = nullptr;
        if (ntdllHandle_) {
            RtlGetVersion = reinterpret_cast<RtlGetVersionPtr>(
                GetProcAddress(ntdllHandle_, "RtlGetVersion"));
        }

        if (RtlGetVersion) {
            RTL_OSVERSIONINFOW osvi = {};
            osvi.dwOSVersionInfoSize = sizeof(osvi);
            if (RtlGetVersion(&osvi) == 0) {
                winVersion_.major = osvi.dwMajorVersion;
                winVersion_.minor = osvi.dwMinorVersion;
                winVersion_.build = osvi.dwBuildNumber;
                winVersion_.isWindows11OrLater = (osvi.dwBuildNumber >= WINDOWS_11_BUILD_THRESHOLD);
            }
        }

        // Log detected version
        wchar_t osName[16];
        if (winVersion_.major >= 11) {
            // Windows 12 以降で major が繰り上がった場合は major.minor をそのまま表示
            swprintf_s(osName, L"%lu.%lu", winVersion_.major, winVersion_.minor);
        } else if (winVersion_.isWindows11OrLater) {
            // major=10 だが build >= 22000 → Windows 11
            wcscpy_s(osName, L"11");
        } else {
            // build < 22000 → Windows 10
            wcscpy_s(osName, L"10");
        }

        wchar_t verBuf[128];
        swprintf_s(verBuf, L"Engine: Windows %s (Build %lu) - %s",
                   osName, winVersion_.build,
                   winVersion_.isWindows11OrLater ? L"Full EcoQoS support" : L"Limited EcoQoS (Win10 compatibility mode)");
        LOG_INFO(verBuf);
    }

    // Initialize registry policy manager (centralized)
    RegistryPolicyManager::Instance().Initialize(baseDir);

    LOG_INFO(L"Engine: Initialized (Event-Driven Architecture)");
    return true;
}

void EngineCore::Start() {
    if (running_.load()) return;

    // Encourage the process heap to decommit idle pages more aggressively (Windows 8.1+).
    // Reduces Private Working Set growth from heap fragmentation over long runs.
    // Best-effort: failure is harmless and silently ignored.
    HEAP_OPTIMIZE_RESOURCES_INFORMATION heapOpt = {};
    heapOpt.Version = HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION;
    heapOpt.Flags = 0;
    HeapSetInformation(GetProcessHeap(), HeapOptimizeResources,
                       &heapOpt, sizeof(heapOpt));

    running_ = true;
    stopRequested_ = false;
    totalViolations_ = 0;
    ULONGLONG now = GetTickCount64();
    lastStatsLogTime_ = now;
    lastDiagLogTime_ = now;
    lastDiagLostCount_ = 0;
    QueryPerformanceFrequency(&qpcFreq_);
    lastEtwHealthCheck_ = now;
    lastSafetyNetTime_ = now;
    lastProcessLivenessCheck_ = now;
    lastDegradedScanTime_ = now;
    lastMemLogTime_ = now;
    startTime_ = now;
    ResetEvent(stopEvent_);

    // Thread-level EcoQoS: read before writing, so only where a thread's state can be read
    threadQosQueryable_ = CanQueryThreadThrottling();
    if (!threadQosQueryable_) {
        LOG_INFO(L"[THREAD_QOS] thread power throttling query unavailable, thread-level clearing limited to enforcement");
    }
    priorityRechecks_.clear();
    recheckRoundUnfinished_ = false;
    recheckCursor_ = 0;
    recheckCheckedPids_.clear();
    rescueLastPid_ = 0;

    // Start ETW with both process and thread callbacks
    bool etwStarted = processMonitor_.Start(
        [this](DWORD pid, DWORD parentPid, const std::wstring& imageName,
               const std::wstring& imagePath) {
            this->OnProcessStart(pid, parentPid, imageName, imagePath);
        },
        [this](DWORD threadId, DWORD ownerPid) {
            this->OnThreadStart(threadId, ownerPid);
        },
        [this](DWORD pid, DWORD threadId) {
            this->OnPriorityChange(pid, threadId);
        }
    );

    // Set operation mode based on ETW status
    if (etwStarted) {
        operationMode_ = OperationMode::NORMAL;
    } else {
        operationMode_ = OperationMode::DEGRADED_ETW;
        LOG_ALERT(L"ETW: Monitor failed to start - using DEGRADED mode");
    }

    // Proactive: apply registry policies from config BEFORE process detection
    ApplyProactivePolicies();

    InitialScan();

    // Set up Safety Net waitable timer (10s periodic)
    // SAFETY NET: Insurance consistency check - NOT monitoring
    LARGE_INTEGER dueTime;
    dueTime.QuadPart = -static_cast<LONGLONG>(SAFETY_NET_INTERVAL) * 10000LL;  // Relative time in 100ns units
    if (!SetWaitableTimer(safetyNetTimer_, &dueTime, static_cast<LONG>(SAFETY_NET_INTERVAL), nullptr, nullptr, FALSE)) {
        LOG_ERROR(L"Engine: Failed to set Safety Net timer");
    }

    // The counts for the log, read before the control thread starts (it can reload the config)
    size_t nameTargetCount = 0;
    size_t pathTargetCount = 0;
    {
        CSLockGuard lock(targetCs_);
        nameTargetCount = targetNameSet_.size();
        pathTargetCount = pathTargetCount_;
    }

    // Start single EngineControlThread
    engineControlThread_ = std::thread(&EngineCore::EngineControlLoop, this);

    wchar_t startBuf[128];
    swprintf_s(startBuf, L"EngineCore started: %zu name + %zu path targets, %s mode, Event-Driven, SafetyNet=10s",
               nameTargetCount, pathTargetCount,
               (operationMode_ == OperationMode::NORMAL ? L"NORMAL" : L"DEGRADED_ETW"));
    LOG_DEBUG(startBuf);
}

void EngineCore::Stop() {
    // Atomically claim the right to stop (prevents concurrent Stop() calls)
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false)) return;

    // Step-elapsed diagnostic: every [STOP] step logs cumulative ms since
    // Stop() entry. When WER/MiniDumpWriteDump fires during shutdown the
    // last logged step identifies the phase that took too long or died.
    const ULONGLONG stopT0 = GetTickCount64();
    auto elapsed = [stopT0]() -> unsigned long long {
        return GetTickCount64() - stopT0;
    };

    stopRequested_ = true;
    SetEvent(stopEvent_);
    {
        wchar_t b[96];
        swprintf_s(b, L"[STOP] Step 1: Stop signal sent (+%llums)", elapsed());
        LOG_DEBUG(b);
    }

    // Stop ETW monitor
    processMonitor_.Stop();
    {
        wchar_t b[96];
        swprintf_s(b, L"[STOP] Step 2: ETW monitor stopped (+%llums)", elapsed());
        LOG_DEBUG(b);
    }

    // Wait for single control thread
    if (engineControlThread_.joinable()) {
        engineControlThread_.join();
    }
    {
        wchar_t b[96];
        swprintf_s(b, L"[STOP] Step 3: Control thread joined (+%llums)", elapsed());
        LOG_DEBUG(b);
    }

    // Reclaim the ETW monitor once more: the control thread may have been restarting it
    // (RestartETW) while Step 2 ran. Stop() is serialized with Start() and does nothing
    // when nothing is left, so this always ends with no consumer and no session.
    processMonitor_.Stop();

    // Collect timer contexts before destroying timer queue
    std::vector<DeferredVerifyContext*> timerContextsToDelete;
    size_t deferredCount = 0, persistentCount = 0;
    {
        CSLockGuard lock(trackedCs_);
        for (auto& [pid, tp] : trackedProcesses_) {
            if (tp->persistentTimerContext) {
                timerContextsToDelete.push_back(tp->persistentTimerContext);
                tp->persistentTimerContext = nullptr;
                persistentCount++;
            }
            if (tp->deferredTimerContext) {
                timerContextsToDelete.push_back(tp->deferredTimerContext);
                tp->deferredTimerContext = nullptr;
                deferredCount++;
            }
            tp->persistentTimer = nullptr;
            tp->deferredTimer = nullptr;
        }
    }
    {
        wchar_t stepBuf[144];
        swprintf_s(stepBuf, L"[STOP] Step 4: Timer contexts collected (%zu deferred, %zu persistent) (+%llums)",
                   deferredCount, persistentCount, elapsed());
        LOG_DEBUG(stepBuf);
    }

    // Delete Timer Queue (waits for all timer callbacks to complete)
    if (timerQueue_) {
        if (!DeleteTimerQueueEx(timerQueue_, INVALID_HANDLE_VALUE)) {
            wchar_t alertBuf[96];
            swprintf_s(alertBuf, L"[STOP] DeleteTimerQueueEx failed (error=%lu)", GetLastError());
            LOG_ALERT(alertBuf);
            shutdownWarnings_.fetch_add(1);
        }
        timerQueue_ = nullptr;
    }
    {
        wchar_t b[96];
        swprintf_s(b, L"[STOP] Step 5: Timer Queue deleted (+%llums)", elapsed());
        LOG_DEBUG(b);
    }

    // Free persistent timer contexts after timer queue is destroyed
    for (auto* ctx : timerContextsToDelete) {
        delete ctx;
    }

    // Cleanup tracked processes with safe wait handle unregistration
    {
        std::vector<HANDLE> waitHandles;
        std::vector<WaitCallbackContext*> contextsToDelete;
        std::vector<ScopedHandle> releasedExited;   // the exited parents' handles, closed outside the lock

        {
            CSLockGuard lock(trackedCs_);
            exitedParents_.Clear(releasedExited);
            for (auto& pair : trackedProcesses_) {
                if (pair.second->waitHandle) {
                    waitHandles.push_back(pair.second->waitHandle);
                    pair.second->waitHandle = nullptr;
                }
            }
            for (auto& [pid, ctx] : waitContexts_) {
                contextsToDelete.push_back(ctx);
            }
            waitContexts_.clear();
            trackedProcesses_.clear();
        }

        for (HANDLE h : waitHandles) {
            if (!UnregisterWaitEx(h, INVALID_HANDLE_VALUE)) {
                shutdownWarnings_.fetch_add(1);
                waitUnregisterFailures_.fetch_add(1, std::memory_order_relaxed);
            } else {
                waitUnregisterCount_.fetch_add(1, std::memory_order_relaxed);
            }
        }

        for (auto* ctx : contextsToDelete) {
            delete ctx;
        }

        {
            wchar_t stepBuf[112];
            swprintf_s(stepBuf, L"[STOP] Step 6: Wait handles unregistered (%zu handles) (+%llums)",
                       waitHandles.size(), elapsed());
            LOG_DEBUG(stepBuf);
        }
    }

    // Cleanup all registry policies (both PowerThrottling + IFEO)
    RegistryPolicyManager::Instance().CleanupAllPolicies();
    {
        CSLockGuard lock(policySetCs_);
        policyCacheLru_.clear();
        policyCacheMap_.clear();
    }
    {
        wchar_t b[96];
        swprintf_s(b, L"[STOP] Step 7: Registry policies cleaned up (+%llums)", elapsed());
        LOG_DEBUG(b);
    }

    CleanupHandles();
    {
        wchar_t b[96];
        swprintf_s(b, L"[STOP] Step 8: Event handles closed (+%llums)", elapsed());
        LOG_DEBUG(b);
    }

    // running_ already set to false by compare_exchange_strong at entry

    {
        wchar_t stopBuf[256];
        swprintf_s(stopBuf, L"[STOP] Complete: ShutdownWarnings=%u TotalElapsed=%llums",
                   shutdownWarnings_.load(), elapsed());
        LOG_DEBUG(stopBuf);
    }

    wchar_t stopBuf[256];
    swprintf_s(stopBuf, L"EngineCore stopped. Violations=%u Retries=%u HandleReopen=%u NtApiSuccess=%u NtApiFail=%u PolicyApply=%u",
               totalViolations_.load(), totalRetries_.load(), totalHandleReopen_.load(),
               ntApiSuccessCount_.load(), ntApiFailCount_.load(), policyApplyCount_.load());
    LOG_DEBUG(stopBuf);
}

void EngineCore::CleanupHandles() {
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (timerQueue_) {
        DeleteTimerQueueEx(timerQueue_, nullptr);
        timerQueue_ = nullptr;
    }
    if (configChangeHandle_ != INVALID_HANDLE_VALUE) {
        FindCloseChangeNotification(configChangeHandle_);
        configChangeHandle_ = INVALID_HANDLE_VALUE;
    }
    if (configPlaceholderEvent_) {
        CloseHandle(configPlaceholderEvent_);
        configPlaceholderEvent_ = nullptr;
    }
    if (safetyNetTimer_) {
        CloseHandle(safetyNetTimer_);
        safetyNetTimer_ = nullptr;
    }
    if (enforcementRequestEvent_) {
        CloseHandle(enforcementRequestEvent_);
        enforcementRequestEvent_ = nullptr;
    }
    if (hWakeupEvent_) {
        CloseHandle(hWakeupEvent_);
        hWakeupEvent_ = nullptr;
    }
}

// === ETW Callbacks ===

void EngineCore::OnProcessStart(DWORD pid, DWORD parentPid,
                                 const std::wstring& imageName, const std::wstring& imagePath) {
    if (stopRequested_.load()) return;
    if (IsCriticalProcess(imageName)) return;

    // ETW callback thread: no blocking OS calls allowed.
    // IsTargetName/IsPendingStart/IsTrackedParent/HasPathTargets are atomic/read-only (μs).
    // Heavy work (OpenProcess, registry policies, etc.) is deferred to EngineControlLoop.
    // A parent whose own start request is still queued is not tracked yet: its child is queued too,
    // and the dispatch (after the parent's, in queue order) decides. The pending parent is read
    // before the tracked one (engine_logic::DecideProcessStart).
    // The tracked parent and the target generation are read together (under trackedCs_): a config
    // reload that changes the targets untracks first, then moves the generation on under trackedCs_,
    // so a parent seen as tracked here comes with the generation it was tracked in.
    // A parent removed on its exit a moment ago counts as tracked (exitedParents_): a child's start event
    // comes tens of ms late, after the exit of a parent that starts it and exits at once was handled.
    engine_logic::Lineage parentLineage;   // read with the tracked parent (for a child of an exiting one)
    bool parentExited = false;
    const auto reads = engine_logic::ReadProcessStart(
        [&] { return IsTargetName(imageName); },
        [&] { return IsPendingStart(parentPid); },
        [&](uint32_t& generation) {
            return IsTrackedParent(parentPid, &generation, &parentLineage, true, &parentExited);
        });
    const auto decision = engine_logic::DecideProcessStart(reads.targetName, reads.parentPending,
                                                           reads.parentTracked, HasPathTargets());
    if (decision.enqueue) {
        EnforcementRequest req(pid, parentPid, imageName, imagePath);
        req.earlyParent = decision.earlyParent;
        req.parentTracked = reads.parentTracked;
        req.targetGeneration = reads.targetGeneration;
        req.parentLineage = std::move(parentLineage);
        req.parentExited = reads.parentTracked && parentExited;
        EnqueueRequest(req);
    }
}

// ETW callback for thread creation events
// Thread creation is a trigger point where OS may re-apply EcoQoS
void EngineCore::OnThreadStart(DWORD threadId, DWORD ownerPid) {
    (void)threadId;  // Not used, we only care about the owner PID

    if (stopRequested_.load()) return;

    // Quick filter: only process tracked PIDs (O(1) lookup)
    bool isTracked = false;
    ProcessPhase currentPhase = ProcessPhase::STABLE;
    {
        CSLockGuard lock(trackedCs_);
        auto it = trackedProcesses_.find(ownerPid);
        if (it != trackedProcesses_.end()) {
            isTracked = true;
            currentPhase = it->second->phase;
        }
    }

    if (!isTracked) return;

    // Queue check for STABLE and PERSISTENT phase processes
    // AGGRESSIVE already has active deferred verification
    // PERSISTENT has 5s timer but ETW boost provides instant response on tab switch
    if (currentPhase == ProcessPhase::STABLE || currentPhase == ProcessPhase::PERSISTENT) {
        EnqueueRequest(EnforcementRequest(ownerPid, EnforcementRequestType::ETW_THREAD_START));
    }
}

// ETW callback for a lowered thread priority (any phase)
void EngineCore::OnPriorityChange(DWORD pid, DWORD threadId) {
    if (stopRequested_.load()) return;
    if (pid == 0 || pid == 4) return;   // Idle, System
    if (!IsTracked(pid)) return;

    EnforcementRequest req(pid, EnforcementRequestType::ETW_PRIORITY_CHANGE);
    req.tid = threadId;
    EnqueueRequest(req);
}

// === Event-Driven Engine Control Loop ===

void EngineCore::EngineControlLoop() {
#ifdef _DEBUG
    engineControlThreadId_.store(GetCurrentThreadId(), std::memory_order_relaxed);
#endif
    LOG_INFO(L"Engine: Event-driven control loop started (SafetyNet=10s, Event-triggered)");

    // Build wait handle array
    HANDLE waitHandles[WAIT_COUNT];
    waitHandles[WAIT_STOP] = stopEvent_;
    waitHandles[WAIT_CONFIG_CHANGE] = (configChangeHandle_ != INVALID_HANDLE_VALUE)
                                          ? configChangeHandle_ : configPlaceholderEvent_;
    waitHandles[WAIT_SAFETY_NET] = safetyNetTimer_;
    waitHandles[WAIT_ENFORCEMENT_REQUEST] = enforcementRequestEvent_;
    waitHandles[WAIT_PROCESS_EXIT] = hWakeupEvent_;

    // Spin detection: last line of defense against event misfire or future bugs
    static thread_local uint32_t spinCount = 0;

    while (!stopRequested_.load()) {
        // The re-checks after a lowered priority set the wait (INFINITE when there are none): no
        // timer or handle of their own
        const DWORD waitMs = engine_logic::PriorityRecheckWaitMs(
            priorityRechecks_.empty(), recheckRoundUnfinished_, GetTickCount64(), nextRecheckTickMs_);
        DWORD waitResult = WaitForMultipleObjects(WAIT_COUNT, waitHandles, FALSE,
                                                  waitMs == engine_logic::kWaitForever ? INFINITE : waitMs);

        if (waitResult == WAIT_OBJECT_0 + WAIT_STOP)
            break;

        if (waitResult == WAIT_FAILED) {
            wchar_t errBuf[96];
            swprintf_s(errBuf, L"Engine: WaitForMultipleObjects failed (error=%lu)", GetLastError());
            LOG_ERROR(errBuf);
            break;
        }

        ULONGLONG now = GetTickCount64();

        // Spin detection on hWakeupEvent_ consecutive fires
        if (waitResult == WAIT_OBJECT_0 + WAIT_PROCESS_EXIT) {
            if (++spinCount > 10000) {
                LOG_ALERT(L"[SPIN DETECTED] excessive wakeups");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                spinCount = 0;
            }
        } else {
            spinCount = 0;
        }

        switch (waitResult) {
            case WAIT_OBJECT_0 + WAIT_CONFIG_CHANGE:
                wakeupConfigChange_.fetch_add(1);
                configChangeDetected_.fetch_add(1);
                // Debounce: notification fires for ALL file changes in directory
                // (including log writes). Defer actual check to reduce unnecessary file stats.
                configChangePending_ = true;
                if (configChangeHandle_ != INVALID_HANDLE_VALUE) {
                    if (!FindNextChangeNotification(configChangeHandle_)) {
                        LOG_ALERT(L"[CONFIG] FindNextChangeNotification failed - "
                                  L"config change detection disabled");
                        FindCloseChangeNotification(configChangeHandle_);
                        configChangeHandle_ = INVALID_HANDLE_VALUE;
                        // Keep the loop alive: a closed handle would make the next wait fail
                        waitHandles[WAIT_CONFIG_CHANGE] = configPlaceholderEvent_;
                    }
                }
                break;

            case WAIT_OBJECT_0 + WAIT_SAFETY_NET:
                wakeupSafetyNet_.fetch_add(1);
                HandleSafetyNetCheck();
                lastSafetyNetTime_ = now;
                break;

            case WAIT_OBJECT_0 + WAIT_ENFORCEMENT_REQUEST:
                wakeupEnforcementRequest_.fetch_add(1);
                ProcessEnforcementQueue();
                // The wait returns the lowest signalled index: while enforcement requests keep
                // coming (requests left over the per-pass limit, or new ones queued during this
                // pass), a process exit waiting behind them would never be picked. A zero wait
                // takes its signal here (auto-reset); ProcessPendingRemovals handles up to its
                // per-pass limit and signals again itself when some are left. A child's start request
                // queued before its parent's removal is still dispatched as a child (removedParents_).
                // Not a wakeup: wakeupProcessExit_ counts the waits only.
                if (WaitForSingleObject(hWakeupEvent_, 0) == WAIT_OBJECT_0) {
                    ProcessPendingRemovals();
                }
                break;

            case WAIT_OBJECT_0 + WAIT_PROCESS_EXIT:
                wakeupProcessExit_.fetch_add(1);
                ProcessPendingRemovals();
                break;

            default:
                // WAIT_TIMEOUT: a re-check round is due (handled below)
                break;
        }

        // The re-checks after a lowered priority, on every pass whatever woke the loop: a busy queue
        // that keeps signalling never holds them back
        ProcessPriorityRechecks();

        // Process debounced config change
        if (configChangePending_ && now - lastConfigCheckTime_ >= CONFIG_DEBOUNCE_MS) {
            // Stays pending while the file is being written by another process; the next
            // wakeup (at the latest the 10 s Safety Net) retries after the debounce interval.
            configChangePending_ = HandleConfigChange();
            lastConfigCheckTime_ = now;
        }

        PerformPeriodicMaintenance(now);
    }

    // Final drain: process ALL remaining before loop exit (no cap — service stopping)
    for (;;) {
        std::queue<DWORD> pending;
        {
            CSLockGuard lock(pendingRemovalCs_);
            if (pendingRemovalPids_.empty()) break;
            std::swap(pending, pendingRemovalPids_);
        }
        while (!pending.empty()) {
            RemoveTrackedProcess(pending.front());
            pending.pop();
        }
    }

    LOG_INFO(L"Engine: Event-driven control loop ended");
#ifdef _DEBUG
    engineControlThreadId_.store(0, std::memory_order_relaxed);  // Prevent stale ID after loop exit / restart
#endif
}

// Enqueue enforcement request (called from ETW callbacks and timer callbacks)
// §9.14-A: 2-queue CRITICAL/NON-CRITICAL split with TOTAL_LIMIT absolute guarantee.
// ETW_THREAD_START, ETW_PRIORITY_CHANGE = NON-CRITICAL (droppable at SOFT_LIMIT).
// All other types = CRITICAL (eviction from nonCritical first, then oldest-CRITICAL rotation).
bool EngineCore::EnqueueRequest(const EnforcementRequest& req) {
    const bool isCritical = (req.type != EnforcementRequestType::ETW_THREAD_START &&
                             req.type != EnforcementRequestType::ETW_PRIORITY_CHANGE);
    bool wasEmpty;
    {
        CSLockGuard lock(queueCs_);
        wasEmpty = criticalQueue_.empty() && nonCriticalQueue_.empty();

        const size_t total = criticalQueue_.size() + nonCriticalQueue_.size();

        if (!isCritical) {
            // NON-CRITICAL: 個別 OR 合計上限でドロップ（高頻度のためログなし）
            if (nonCriticalQueue_.size() >= ENFORCEMENT_QUEUE_SOFT_LIMIT ||
                total >= ENFORCEMENT_QUEUE_TOTAL_LIMIT) {
                enforcementDropCount_.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            nonCriticalQueue_.push_back(req);
            nonCriticalQueue_.back().queueSeq = enqueueSeq_.fetch_add(1) + 1;
        } else {
            // CRITICAL: 個別上限チェック
            if (criticalQueue_.size() >= ENFORCEMENT_QUEUE_HARD_LIMIT) {
                uint32_t cnt = criticalDropCount_.fetch_add(1, std::memory_order_relaxed);
                if ((cnt & 0xFF) == 0)
                    LOG_ALERT(L"[QUEUE] CRITICAL HARD drop=" + std::to_wstring(cnt + 1));
                return false;   // not queued: not pending either
            }

            // CRITICAL: 合計上限超過時の処理（TOTAL_LIMIT 絶対保証）
            if (total >= ENFORCEMENT_QUEUE_TOTAL_LIMIT) {
                if (!nonCriticalQueue_.empty()) {
                    // NON-CRITICAL を追い出して空きを確保 (O(1))
                    nonCriticalQueue_.pop_front();
                    enforcementDropCount_.fetch_add(1, std::memory_order_relaxed);
                } else if (!criticalQueue_.empty()) {
                    // nonCritical 空 + TOTAL_LIMIT 到達 → 最古 CRITICAL を evict して新規を受け入れる
                    // TOTAL_LIMIT は pop_front 1 + push_back 1 で維持（O(1)）
                    // 完全喪失より最古イベントの破棄を優先する設計
                    uint32_t cnt = criticalEvictCount_.fetch_add(1, std::memory_order_relaxed);
                    if ((cnt & 0xFF) == 0)
                        LOG_ALERT(L"[QUEUE] TOTAL-LIMIT evict oldest CRITICAL evict=" + std::to_wstring(cnt + 1));
                    if (criticalQueue_.front().type == EnforcementRequestType::ETW_PROCESS_START)
                        pendingStarts_.Remove(criticalQueue_.front().pid, criticalQueue_.front().parentPid);
                    criticalQueue_.pop_front();
                } else {
                    // criticalQueue_ も空 = TOTAL_LIMIT=0 設定など異常構成 → 受け入れ不能
                    criticalDropCount_.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
            }
            criticalQueue_.push_back(req);
            criticalQueue_.back().queueSeq = enqueueSeq_.fetch_add(1) + 1;
            if (req.type == EnforcementRequestType::ETW_PROCESS_START) pendingStarts_.Add(req.pid, req.parentPid);
        }
    }
    if (wasEmpty) {
        SetEvent(enforcementRequestEvent_);
    }
    return true;
}

// Process all queued enforcement requests
// §9.14-A: CRITICAL を先に処理（バースト制限付き）、NON-CRITICAL は PMR dedup 適用。
void EngineCore::ProcessEnforcementQueue() {
    std::deque<EnforcementRequest> critical, nonCritical;
    engine_logic::RunCriticalTick(
        [&] {
            CSLockGuard lock(queueCs_);
            // CRITICAL: バースト制限あり（CPU 安定化のため）。残件は criticalQueue_ に留まる。
            // A process start request taken out here stays in pendingStarts_ until its dispatch is done
            // (engine_logic::DispatchProcessStart): do not remove it here, or a child that comes between
            // here and the parent's tracking is missed again (§12.7).
            auto taken = engine_logic::TakeCriticalBatch(
                criticalQueue_, static_cast<size_t>(ENFORCEMENT_CRITICAL_PER_TICK));
            critical = std::move(taken.batch);
            // NON-CRITICAL: 全量スワップ
            std::swap(nonCritical, nonCriticalQueue_);
            return taken.remaining;
        },
        [&] {
            // Requests left over the per-pass limit: the auto-reset event is signalled again only
            // here (EnqueueRequest signals on empty -> non-empty), so the next wakeup handles them.
            // Outside the queue lock.
            SetEvent(enforcementRequestEvent_);
        },
        [&] { DispatchQueuedRequests(critical, nonCritical); });
}

void EngineCore::DispatchQueuedRequests(const std::deque<EnforcementRequest>& critical,
                                        std::deque<EnforcementRequest>& nonCritical) {
    // CRITICAL を先に処理（フェーズ遷移・プロセス検出を優先）
    for (const auto& req : critical) {
        if (stopRequested_.load()) return;
        DispatchEnforcementRequest(req);
    }

    // NON-CRITICAL: 既存の PMR arena デデュプ処理を適用
    // Deduplicate: merge same-PID ETW_THREAD_START requests to prevent
    // O(N^2) CreateToolhelp32Snapshot storms during thread burst
    //
    // §9.00: Local PMR arena — temporary containers allocated from stack buffer.
    // §9.05: CountingResource defined in anonymous namespace; fallback visible in Debug and Release.
    CountingResource counting(std::pmr::get_default_resource());
    std::byte arenaBuf[8 * 1024];
    std::pmr::monotonic_buffer_resource arena(arenaBuf, sizeof(arenaBuf), &counting);

    // Thread starts: one per PID; priority changes: one per (PID, TID). Each kept request carries
    // the latest queueSeq of its key (a check that covers the first may not cover a later one:
    // IsThreadEventCoveredByCheck).
    std::pmr::vector<engine_logic::NonCriticalItem> items(&arena);
    items.reserve(nonCritical.size());
    for (const auto& req : nonCritical) {
        items.push_back({ req.type == EnforcementRequestType::ETW_THREAD_START
                              ? engine_logic::NonCriticalKind::ThreadStart
                              : engine_logic::NonCriticalKind::PriorityChange,
                          req.pid, req.tid, req.queueSeq });
    }
    std::pmr::vector<engine_logic::KeptRequest> kept(&arena);
    engine_logic::DedupCounts merged;
    engine_logic::DedupNonCritical(items.data(), items.size(), kept, merged, &arena);
    etwThreadDeduped_.fetch_add(merged.threadStartMerged, std::memory_order_relaxed);
    prioDeduped_.fetch_add(merged.priorityChangeMerged, std::memory_order_relaxed);

    for (const auto& k : kept) {
        if (stopRequested_.load()) break;
        EnforcementRequest& req = nonCritical[k.index];
        req.queueSeq = k.seq;
        DispatchEnforcementRequest(req);
    }

    if (counting.count() > 0) {
#ifdef _DEBUG
        wchar_t dbgBuf[128];
        swprintf_s(dbgBuf, L"[PMR] ProcessEnforcementQueue arena fallback count=%zu", counting.count());
        LOG_DEBUG(dbgBuf);
#else
        static std::atomic<int> pmrWarnCount{0};
        if (pmrWarnCount.fetch_add(1, std::memory_order_relaxed) < 10) {
            LOG_INFO(L"[PMR] ProcessEnforcementQueue fallback detected");
        }
#endif
    }
}

// Dispatch a single enforcement request
void EngineCore::DispatchEnforcementRequest(const EnforcementRequest& req) {
    LOG_RACE(L"DISP-start pid=%lu tid=%lu type=%d", req.pid, GetCurrentThreadId(), (int)req.type);
    PERF_ONLY(perf::ReqTypeScope perfReqType(static_cast<int>(req.type));)
    // ETW_PROCESS_START: new process detected — not yet in trackedProcesses_.
    // ApplyOptimization acquires trackedCs_ internally; call outside any lock.
    if (req.type == EnforcementRequestType::ETW_PROCESS_START) {
        if (stopRequested_.load()) return;
        PERF_ONLY(perf::TrackBegin(req.pid, req.perfEventFt, req.perfRecvFt);)
        // Track it first, then no longer pending: a callback that sees this pid as no longer pending
        // then sees it as tracked (if it was tracked). engine_logic::DispatchProcessStart keeps the order.
        engine_logic::DispatchProcessStart(
            [&] {
                // A child of a tracked parent: tracked now, or at the callback, or removed after this
                // request was queued (the result it would have had if dispatched before the removal)
                // (a parent removed on its exit within the grace counts as tracked now: exitedParents_)
                engine_logic::Lineage trackedNow;
                bool parentExitedNow = false;
                const bool parentNow = IsTrackedParent(req.parentPid, nullptr, &trackedNow, true,
                                                       &parentExitedNow);
                const bool sameGeneration = req.targetGeneration == targetGeneration_.load();
                const bool covered = removedParents_.Covers(req.parentPid, req.queueSeq);
                if (engine_logic::IsChildOfTrackedParent(parentNow, req.parentTracked, sameGeneration, covered)) {
                    const bool wasTracked = IsTracked(req.pid);
                    ApplyOptimization(req.pid, req.imageName, true, req.parentPid, req.imagePath,
                                      engine_logic::ChildAncestorLineage(req.parentLineage, sameGeneration,
                                                                         removedParents_.LineageOf(req.parentPid),
                                                                         covered, trackedNow));
                    // A child the callback queued only because its parent was still pending (before the
                    // pending parents were checked it was missed until a scan), now newly tracked.
                    // ApplyOptimization's result is the first enforcement's, not the tracking.
                    if (req.earlyParent && !wasTracked && IsTracked(req.pid)) {
                        wchar_t logBuf[256];
                        _snwprintf_s(logBuf, _TRUNCATE, L"[TRACK] Early child: %s (PID: %lu) parent=%lu",
                                     req.imageName.c_str(), req.pid, req.parentPid);
                        LOG_DEBUG(logBuf);
                    }
                    // A child whose parent was seen only as an exited one (its start event came after
                    // the parent's removal; before exitedParents_ it was missed for good), now newly tracked
                    const bool parentLive = (parentNow && !parentExitedNow) ||
                                            (req.parentTracked && !req.parentExited && sameGeneration);
                    if (!parentLive && !covered && (parentExitedNow || req.parentExited) &&
                        !wasTracked && IsTracked(req.pid)) {
                        wchar_t logBuf[256];
                        _snwprintf_s(logBuf, _TRUNCATE, L"[TRACK] Child of exited parent: %s (PID: %lu) parent=%lu",
                                     req.imageName.c_str(), req.pid, req.parentPid);
                        LOG_DEBUG(logBuf);
                    }
                } else if (IsTargetName(req.imageName)) {
                    ApplyOptimization(req.pid, req.imageName, false, 0, req.imagePath);
                } else if (HasPathTargets()) {
                    TryApplyByPath(req.pid, req.imageName);
                }
            },
            [&] {
                bool childQueued = false;
                {
                    CSLockGuard lock(queueCs_);
                    pendingStarts_.Remove(req.pid, req.parentPid);
                    childQueued = pendingStarts_.ContainsChildOf(req.parentPid);
                }
                removedParents_.OnChildDone(req.parentPid, childQueued);
            });
        PERF_ONLY(perf::TrackEnd();)
        return;
    }

    // Accumulators for timer cleanup: filled inside lock, deleted outside lock
    // (DeleteTimerQueueTimer(INVALID_HANDLE_VALUE) must not be called while holding trackedCs_)
    std::vector<HANDLE>               timersToDelete;
    std::vector<DeferredVerifyContext*> ctxToDelete;

    {
    CSLockGuard lock(trackedCs_);
    auto it = trackedProcesses_.find(req.pid);
    if (it == trackedProcesses_.end()) return;
    auto& tp = *it->second;

    if (!tp.processHandle.get()) return;

    ULONGLONG now = GetTickCount64();

    switch (req.type) {
        case EnforcementRequestType::ETW_THREAD_START:
            // Thread created in tracked process - check for EcoQoS violation (STABLE; PERSISTENT: ETW
            // boost, an instant response on tab switch without waiting for the 5s timer)
            if (tp.phase == ProcessPhase::STABLE || tp.phase == ProcessPhase::PERSISTENT) {
                // A check (the re-check, processed ahead of the thread start requests) read the state
                // after this event was queued: nothing left to check
                if (engine_logic::IsThreadEventCoveredByCheck(req.queueSeq, tp.threadEventCheckSeq)) {
                    break;
                }
                // Rate limit to prevent CPU burst during thread storms. An event within the limit is
                // re-checked once when the limit ends (one per process: later events join it), so an
                // EcoQoS put on right after a check is not left to the 5s timer or the safety net.
                const ULONGLONG limit = (tp.phase == ProcessPhase::STABLE)
                    ? ETW_STABLE_RATE_LIMIT : ETW_BOOST_RATE_LIMIT;
                const uint32_t waitMs = engine_logic::ThreadEventRecheckDelayMs(
                    now - tp.lastEtwEnforceTime, limit);
                if (waitMs != 0) {
                    // The slot is empty or holds the re-check here (STABLE / PERSISTENT)
                    if (!tp.deferredTimer) {
                        ScheduleDeferredVerification(req.pid, engine_logic::kThreadEventRecheckStep, waitMs);
                    }
                    break;
                }
                DetachDeferredTimer(tp, timersToDelete, ctxToDelete);  // a waiting re-check: this check covers it
                CheckOnThreadEvent(tp, req.pid, now, false, timersToDelete, ctxToDelete);
            }
            break;

        case EnforcementRequestType::ETW_PRIORITY_CHANGE: {
            // A thread of this process lowered its priority: an application that puts EcoQoS on does
            // it at the same time. Checked in every phase, with no rate limit (the check is cheap and
            // enforcement happens only when EcoQoS is on). The cached state is used only when it was
            // read after this request was queued (after the priority was lowered).
            if (!engine_logic::IsThreadEventCoveredByCheck(req.queueSeq, tp.ecoQosCacheQueueSeq)) {
                tp.ecoQosCached = false;
            }
            const ProcessPhase phaseBefore = tp.phase;
            const bool ecoQoSOn = IsEcoQoSEnabledCached(tp, now);
            prioEvents_.fetch_add(1, std::memory_order_relaxed);
            bool processEnforced = false;
            if (ecoQoSOn) {
                prioOn_.fetch_add(1, std::memory_order_relaxed);
                // The enforcement goes over every thread of the process too
                processEnforced = EnforceOnPriorityChange(tp, req.pid, now, L"priority change",
                                                          timersToDelete, ctxToDelete);
            }
            if (!processEnforced) {
                // EcoQoS off, or an enforcement held back after a failed one: this thread only
                CheckThreadOnPriorityChange(req.pid, req.tid, false);
            }
            // Whatever was found: EcoQoS may come a little later, or on the other level right after
            // one was cleared. Both levels are checked again for a while.
            AddPriorityRecheck(req.pid, req.tid, now);
            tp.lastCheckTime = now;
            // STABLE / PERSISTENT: this is a check of the state as the thread event checks are (a
            // waiting re-check of a thread start stays, and reads the state again when it comes).
            // Not when EcoQoS was found on and the enforcement was held back: the thread start
            // requests then go their own way (enforcement, or the re-check of the rate limit).
            const bool heldOn = ecoQoSOn && !processEnforced;
            if (phaseBefore != ProcessPhase::AGGRESSIVE && !heldOn) {
                tp.lastEtwEnforceTime = now;
                tp.threadEventCheckSeq = tp.ecoQosCacheQueueSeq;
            }
            break;
        }

        case EnforcementRequestType::DEFERRED_VERIFICATION:
            // A request that does not belong to the current timer (the process was re-tracked,
            // or its timers were cancelled or replaced while the request waited in the queue)
            // must not touch the timers or the phase.
            if (!engine_logic::IsCurrentDeferredRequest(
                    tp.deferredTimerContext != nullptr,
                    tp.deferredTimerContext ? tp.deferredTimerContext->seq : 0u,
                    req.timerSeq)) {
                break;
            }
            // The re-check of a thread start event that came within the rate limit (STABLE,
            // PERSISTENT). Every move to AGGRESSIVE schedules step 1 with a new timer, so a current
            // step-0 request never comes in AGGRESSIVE (nothing to do then).
            if (req.verifyStep == engine_logic::kThreadEventRecheckStep) {
                DetachDeferredTimer(tp, timersToDelete, ctxToDelete);  // the timer that fired
                if (tp.phase == ProcessPhase::STABLE || tp.phase == ProcessPhase::PERSISTENT) {
                    CheckOnThreadEvent(tp, req.pid, now, true, timersToDelete, ctxToDelete);
                }
                break;
            }
            // Timer-based verification during AGGRESSIVE phase
            if (tp.phase == ProcessPhase::AGGRESSIVE) {
                // The one-shot timer that fired stays in the timer queue until it is deleted:
                // detach it here and delete it (then its context) outside the lock, like the
                // other timers (DeleteTimerQueueTimer waits for a callback still running).
                DetachDeferredTimer(tp, timersToDelete, ctxToDelete);

                bool ecoQoSOn = IsEcoQoSEnabled(tp.processHandle.get());
                PERF_ONLY(perf::Verify(req.pid, req.verifyStep, ecoQoSOn);)

                if (ecoQoSOn) {
                    // Violation detected
                    tp.violationCount++;
                    totalViolations_.fetch_add(1);
                    if (PulseEnforceV6(tp.processHandle.get(), req.pid, true)) {
                        tp.prioEnforceFailTime = 0;   // cleared: a priority change may enforce again at once
                    }
                    tp.ecoQosCached = false;  // the state read before this enforcement is stale
                }
                const engine_logic::AggressiveStep step = engine_logic::StepAggressiveVerification(
                    ecoQoSOn, req.verifyStep, tp.firstTrackingVerify, now - tp.firstVerifyStartTime,
                    tp.violationCount, policy_);

                switch (step.kind) {
                    case engine_logic::AggressiveStepKind::ScheduleNext:
                        ScheduleDeferredVerification(req.pid, step.nextStep, step.delayMs);
                        break;

                    case engine_logic::AggressiveStepKind::ToStable: {
                        // Final verification passed -> transition to STABLE
                        tp.phase = ProcessPhase::STABLE;
                        tp.phaseStartTime = now;
                        CancelProcessTimers(tp, timersToDelete, ctxToDelete);
                        wchar_t logBuf[256];
                        _snwprintf_s(logBuf, _TRUNCATE, L"[PHASE] %s (PID:%lu) -> STABLE", tp.name.c_str(), req.pid);
                        LOG_DEBUG(logBuf);
                        break;
                    }

                    case engine_logic::AggressiveStepKind::ToPersistent: {
                        tp.phase = ProcessPhase::PERSISTENT;
                        CancelProcessTimers(tp, timersToDelete, ctxToDelete);
                        StartPersistentTimer(req.pid);
                        wchar_t logBuf[256];
                        _snwprintf_s(logBuf, _TRUNCATE, L"[PERSISTENT] %s (PID:%lu) violations=%u",
                                   tp.name.c_str(), req.pid, tp.violationCount);
                        LOG_DEBUG(logBuf);
                        break;
                    }

                    case engine_logic::AggressiveStepKind::RestartAggressive:
                        // Restart AGGRESSIVE with fresh verification sequence (the one after a violation)
                        tp.phase = ProcessPhase::AGGRESSIVE;
                        tp.phaseStartTime = now;
                        CancelProcessTimers(tp, timersToDelete, ctxToDelete);
                        tp.firstTrackingVerify = false;
                        ScheduleDeferredVerification(req.pid, 1);
                        break;
                }
                tp.lastCheckTime = now;
            }
            break;

        case EnforcementRequestType::PERSISTENT_ENFORCE:
            // Periodic enforcement for PERSISTENT phase (5s interval)
            if (tp.phase == ProcessPhase::PERSISTENT) {
                bool ecoQoSOn = IsEcoQoSEnabled(tp.processHandle.get());
                if (ecoQoSOn) {
                    // EcoQoS re-enabled -> enforce and mark violation
                    if (PulseEnforceV6(tp.processHandle.get(), req.pid, true)) {
                        tp.prioEnforceFailTime = 0;   // cleared: a priority change may enforce again at once
                    }
                    tp.ecoQosCached = false;  // the state read before this enforcement is stale
                    tp.lastViolationTime = now;
                    persistentEnforceApplied_.fetch_add(1);
                } else {
                    persistentEnforceSkipped_.fetch_add(1);
                }
                tp.lastCheckTime = now;

                // Check if process has been clean long enough to exit PERSISTENT
                // (60 seconds without violation)
                if (!ecoQoSOn) {
                    ULONGLONG timeSinceLastViolation = (tp.lastViolationTime > 0) ?
                        (now - tp.lastViolationTime) : (now - tp.phaseStartTime);
                    if (engine_logic::ShouldExitPersistent(
                            static_cast<uint64_t>(timeSinceLastViolation),
                            static_cast<uint64_t>(PERSISTENT_CLEAN_THRESHOLD))) {
                        tp.phase = ProcessPhase::STABLE;
                        tp.phaseStartTime = now;
                        CancelProcessTimers(tp, timersToDelete, ctxToDelete);
                        wchar_t logBuf[256];
                        _snwprintf_s(logBuf, _TRUNCATE, L"[PHASE] %s (PID:%lu) PERSISTENT -> STABLE (clean 60s)",
                                   tp.name.c_str(), req.pid);
                        LOG_DEBUG(logBuf);
                    }
                }
            }
            break;

        case EnforcementRequestType::SAFETY_NET:
            // SAFETY NET: Insurance consistency check for this specific process
            if (tp.processHandle.get()) {
                bool ecoQoSOn = IsEcoQoSEnabled(tp.processHandle.get());
                if (ecoQoSOn && tp.phase == ProcessPhase::STABLE) {
                    // Violation detected via safety net
                    if (PulseEnforceV6(tp.processHandle.get(), req.pid, true)) {
                        tp.prioEnforceFailTime = 0;   // cleared: a priority change may enforce again at once
                    }
                    tp.ecoQosCached = false;  // the state read before this enforcement is stale
                    tp.violationCount++;
                    totalViolations_.fetch_add(1);
                    tp.lastViolationTime = now;

                    // A waiting thread-event re-check: this check covers it, and the slot must be
                    // empty before ScheduleDeferredVerification below (no timer deletion under the lock)
                    DetachDeferredTimer(tp, timersToDelete, ctxToDelete);
                    tp.phase = engine_logic::NextPhaseOnViolation(tp.violationCount, policy_);
                    if (tp.phase == ProcessPhase::PERSISTENT) {
                        StartPersistentTimer(req.pid);
                    } else {
                        tp.phaseStartTime = now;
                        tp.firstTrackingVerify = false;
                        ScheduleDeferredVerification(req.pid, 1);
                    }
                    wchar_t logBuf[256];
                    _snwprintf_s(logBuf, _TRUNCATE, L"[SAFETY_NET] %s (PID:%lu) violation detected",
                               tp.name.c_str(), req.pid);
                    LOG_DEBUG(logBuf);
                }
                tp.lastCheckTime = now;
            }
            break;

        default:
            break;
    }
    }  // end CSLockGuard scope

    // Delete accumulated timers outside lock: INVALID_HANDLE_VALUE blocks until
    // any in-flight callback completes, then we free the context.
    for (size_t i = 0; i < timersToDelete.size(); ++i) {
        if (!DeleteTimerQueueTimer(timerQueue_, timersToDelete[i], INVALID_HANDLE_VALUE)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) { shutdownWarnings_.fetch_add(1); }
        }
        delete ctxToDelete[i];
    }
}

// Handle config file change notification
bool EngineCore::HandleConfigChange() {
    // Confirm INI file specifically changed (notification is for any file in directory)
    if (!UnLeafConfig::Instance().HasFileChanged()) {
        return false;  // False positive - not our file
    }

    const ConfigLoadResult loadResult = UnLeafConfig::Instance().Reload();
    if (loadResult != ConfigLoadResult::Ok) {
        // Keep running on the previous settings: no re-apply, no target cleanup.
        if (!configReloadWarned_) {
            configReloadWarned_ = true;
            LOG_ALERT(loadResult == ConfigLoadResult::Retry
                ? L"[CONFIG] Config file is being written by another process - keeping previous settings, will retry"
                : L"[CONFIG] Config file could not be read - keeping previous settings");
        }
        return loadResult == ConfigLoadResult::Retry;
    }
    if (configReloadWarned_) {
        configReloadWarned_ = false;
        LOG_INFO(L"[CONFIG] Config file readable again");
    }

    LOG_INFO(L"Config: Reloading (event-driven notification)");
    configReloadCount_.fetch_add(1, std::memory_order_relaxed);

    // Apply logger settings from reloaded config
    LightweightLogger::Instance().SetLogLevel(UnLeafConfig::Instance().GetLogLevel());
    LightweightLogger::Instance().SetEnabled(UnLeafConfig::Instance().IsLogEnabled());

    {
        CSLockGuard lock(policySetCs_);
        policyCacheLru_.clear();
        policyCacheMap_.clear();
    }

    // The match sets before and after (ApplyProactivePolicies adds the real paths): a reload that leaves
    // them equal (the log settings or the Manager's window only, or the file's time only) changes no target
    const engine_logic::TargetMatchSets targetsBefore = CopyTargetMatchSets();

    RefreshTargetSet();

    // Proactive: sync registry policies with updated config
    ApplyProactivePolicies();

    const engine_logic::TargetMatchSets targetsAfter = CopyTargetMatchSets();
    const bool targetsChanged = targetsAfter != targetsBefore;

    wchar_t cfgBuf[128];
    swprintf_s(cfgBuf, L"[CONFIG] Reloaded: %zu name + %zu path targets%s",
               targetNameSet_.size(), pathTargetCount_, targetsChanged ? L"" : L" (targets unchanged)");
    LOG_DEBUG(cfgBuf);

    // Remove tracked processes that are no longer targets
    CleanupRemovedTargets();

    if (targetsChanged) {
        // A child's start request queued before this point is judged by the parents tracked under the
        // new config: what the callback saw tracked and the removed parents recorded no longer count.
        // Moved on under trackedCs_, after the removals (done outside it): the callback reads the
        // tracked parent and the generation together (IsTrackedParent). The exited parents are judged
        // by their lineage in the same hold, as the tracked ones are (CleanupRemovedTargets): a child of
        // one taken off the targets is not picked up; one still a target keeps counting.
        std::vector<ScopedHandle> releasedExited;   // closed outside the lock (declared before it)
        {
            CSLockGuard lock(trackedCs_);
            targetGeneration_.fetch_add(1);
            exitedParents_.RetainMatching(targetsAfter, releasedExited);
        }
        removedParents_.Clear();
    }

    // Tracked processes (children) that became targets get the registry policies they lack
    ApplyPoliciesToTrackedTargets();

    // Re-scan for new targets that might already be running
    InitialScan();

    LOG_INFO(L"Config: Reload complete");
    return false;
}

// SAFETY NET - Insurance consistency check (NOT monitoring)
// This is NOT polling - it's a last-resort check for event misses and OS quirks
// Only checks already-tracked processes, never scans all processes
void EngineCore::HandleSafetyNetCheck() {
    // SAFETY NET: Insurance consistency check - NOT monitoring
    // Checks only tracked processes for EcoQoS re-enablement

    // §9.00: Local PMR arena for temporary PID snapshot.
    // §9.05: CountingResource defined in anonymous namespace; fallback visible in Debug and Release.
    CountingResource counting(std::pmr::get_default_resource());
    std::byte arenaBuf[8 * 1024];
    std::pmr::monotonic_buffer_resource arena(arenaBuf, sizeof(arenaBuf), &counting);

    std::pmr::vector<DWORD> pidsToCheck(&arena);
    {
        CSLockGuard lock(trackedCs_);
        for (const auto& [pid, tp] : trackedProcesses_) {
            if (tp->processHandle.get() && tp->phase == ProcessPhase::STABLE) {
                pidsToCheck.push_back(pid);
            }
        }
    }

    // §9.14: Policy recovery — retry path resolution for tracked processes with empty fullPath
    struct PolicyRetryInfo {
        DWORD pid;
        HANDLE hProcess;     // borrowed (owned by TrackedProcess::processHandle)
        std::wstring name;
    };
    std::pmr::vector<PolicyRetryInfo> policyRetries(&arena);

    {
        CSLockGuard lock(trackedCs_);
        for (const auto& [pid, tp] : trackedProcesses_) {
            if (tp->needsPolicyRetry && tp->processHandle.get()) {
                policyRetries.push_back({pid, tp->processHandle.get(), tp->name});
            }
        }
    }

    for (auto& info : policyRetries) {
        if (stopRequested_.load()) break;

        std::wstring resolved = ResolveProcessPath(info.hProcess);
        if (!resolved.empty()) {
            resolved = CanonicalizePath(resolved);
        }
        if (resolved.empty()) continue;  // retry on next SafetyNet cycle (10s)

        // Same rule as at detection: only configured targets get registry policies.
        if (ApplyTargetRegistryPolicy(info.name, resolved, /*nameTargetWithoutCheck=*/false)) {
            LOG_INFO(L"[REGISTRY] SafetyNet policy recovery: " + FoldCase(info.name) + L" path=" + resolved);
        }

        {
            CSLockGuard lock(trackedCs_);
            auto it = trackedProcesses_.find(info.pid);
            if (it != trackedProcesses_.end()) {
                it->second->fullPath = resolved;
                it->second->needsPolicyRetry = false;
                // Its own image with the path now known, for the children it starts from now on (the
                // only change a lineage gets after the registration: no other process is added)
                it->second->lineage = engine_logic::ExtendLineage(it->second->lineage,
                                                                  {FoldCase(info.name), resolved});
            }
        }
    }

    // The registry checks below run whether or not any process is tracked: they also retry
    // removals that failed after the last target was taken out of the config.
    // §9.14-B: PendingRemoval overflow → immediate VerifyAndRepair
    // overflow flag は EnqueuePendingRemoval がセット → SafetyNet 10秒以内に即発火
    if (RegistryPolicyManager::Instance().ConsumePendingOverflowFlag()) {
        if (verifyRunning_.exchange(1, std::memory_order_acquire) == 0) {
            ULONGLONG now = GetTickCount64();
            lastPolicyVerifyTime_ = now;
            LOG_INFO(L"[SAFETY] PendingRemoval overflow — VerifyAndRepair immediate");
            RegistryPolicyManager::Instance().VerifyAndRepair();
            verifyRunning_.store(0, std::memory_order_release);
        }
    }

    // Registry policy integrity verification (30min periodic)
    {
        constexpr ULONGLONG POLICY_VERIFY_INTERVAL_MS = 30ULL * 60 * 1000;
        ULONGLONG now = GetTickCount64();
        if (now - lastPolicyVerifyTime_ >= POLICY_VERIFY_INTERVAL_MS) {
            if (verifyRunning_.exchange(1, std::memory_order_acquire) == 0) {
                lastPolicyVerifyTime_ = now;
                RegistryPolicyManager::Instance().VerifyAndRepair();
                verifyRunning_.store(0, std::memory_order_release);
            }
        }
    }

    // Thread-level EcoQoS that no priority change pointed to (an event lost, or EcoQoS put on a
    // thread without lowering its priority)
    RescueThreadThrottling();

    // One-shot deferred timers whose request never came (a full queue drops it and the timer does not
    // fire again): the same request queued again, or the sequence scheduled again when no timer could
    // be created. Before the return below: a process in AGGRESSIVE is not among pidsToCheck.
    RecoverLostDeferredRequests();

    if (pidsToCheck.empty() && policyRetries.empty()) return;

    // Queue safety net checks for each tracked process
    for (DWORD pid : pidsToCheck) {
        if (stopRequested_.load()) break;
        EnqueueRequest(EnforcementRequest(pid, EnforcementRequestType::SAFETY_NET));
    }

    // Process the queue immediately (we're already in the control loop)
    ProcessEnforcementQueue();

    if (counting.count() > 0) {
#ifdef _DEBUG
        wchar_t dbgBuf[128];
        swprintf_s(dbgBuf, L"[PMR] HandleSafetyNetCheck arena fallback count=%zu", counting.count());
        LOG_DEBUG(dbgBuf);
#else
        static std::atomic<int> pmrWarnCount{0};
        if (pmrWarnCount.fetch_add(1, std::memory_order_relaxed) < 10) {
            LOG_INFO(L"[PMR] HandleSafetyNetCheck fallback detected");
        }
#endif
    }

    // §9.14-E: SafetyNet missed-target scan trigger
    // トリガ1: CRITICAL ドロップ差分検出
    // トリガ2: 30 秒バックストップ（ETW silent drop 対策）
    {
        ULONGLONG now = GetTickCount64();
        const uint32_t currentDrops = criticalDropCount_.load(std::memory_order_relaxed);
        const bool hasCriticalDrop = (currentDrops != lastCheckedDropCount_);

        if (hasCriticalDrop) {
            // CRITICAL ドロップ検出 — drop count 基準値を更新してスキャン
            lastCheckedDropCount_ = currentDrops;
            lastSafetyScanTime_   = now;
            ScanRunningProcessesForMissedTargets(MAX_SAFETY_SCAN_PER_TICK);
        } else if ((now - lastSafetyScanTime_) >= SAFETY_SCAN_BACKSTOP_MS) {
            // バックストップ（30 秒周期フェイルセーフ、ETW silent drop 対策）
            // hasCriticalDrop=false のため lastCheckedDropCount_ は更新不要
            lastSafetyScanTime_ = now;
            ScanRunningProcessesForMissedTargets(MAX_SAFETY_SCAN_PER_TICK);
        }
    }
}

void EngineCore::RecoverLostDeferredRequests() {
    std::vector<engine_logic::DeferredRecovery> actions;
    std::wstring firstName;
    {
        const ULONGLONG now = GetTickCount64();
        CSLockGuard lock(trackedCs_);
        for (const auto& [pid, tp] : trackedProcesses_) {
            // Without the control handle a deferred request does nothing (DispatchEnforcementRequest)
            if (!tp->processHandle.get()) continue;
            const DeferredVerifyContext* ctx = tp->deferredTimerContext;
            const engine_logic::DeferredRecovery r = engine_logic::DecideDeferredRecovery(
                pid, tp->phase, ctx != nullptr, ctx ? ctx->step : 0, ctx ? ctx->seq : 0,
                tp->deferredDueTime, tp->phaseStartTime, now, DEFERRED_VERIFY_OVERDUE_MS);
            if (r.kind == engine_logic::DeferredRecoveryKind::None) continue;
            if (actions.empty()) firstName = tp->name;
            actions.push_back(r);
        }
    }
    if (actions.empty()) return;
    // Outside the lock: ScheduleDeferredVerification takes it and may wait for a timer to be deleted
    size_t done = 0;
    for (const engine_logic::DeferredRecovery& r : actions) {
        if (stopRequested_.load()) break;
        // Counted only when taken (queue full, no timer: the next pass of the Safety Net tries again)
        const bool taken = (r.kind == engine_logic::DeferredRecoveryKind::Requeue)
            ? EnqueueRequest(EnforcementRequest(r.pid, EnforcementRequestType::DEFERRED_VERIFICATION,
                                                r.step, r.seq))
            : ScheduleDeferredVerification(r.pid, r.step);
        if (taken) ++done;
    }
    if (done == 0) return;
    deferredRecoveredCount_.fetch_add(static_cast<uint32_t>(done), std::memory_order_relaxed);
    // One line per pass, only when some were taken (not a line per process every 10 s)
    wchar_t logBuf[256];
    _snwprintf_s(logBuf, _TRUNCATE,
                 L"[SAFETY] Deferred verification requests that never came, queued again: %zu of %zu (first found: %s PID:%lu step=%u)",
                 done, actions.size(), firstName.c_str(), static_cast<unsigned long>(actions.front().pid),
                 static_cast<unsigned>(actions.front().step));
    LOG_INFO(logBuf);
}

// §9.14-E: SafetyNet 2-pass round-robin scan for missed target processes.
// Triggered by CRITICAL drop detection or 30s backstop. Budget = scan count (not apply count).
// lastScannedPid_ is monotonically increasing (std::max) to prevent permanent starvation.
void EngineCore::ScanRunningProcessesForMissedTargets(int maxScan) {
    PERF_ONLY(perf::ScanBegin(L"backstop");)
    std::vector<ListedProcess> processes;
    if (ListProcesses(processes) == ProcessListMethod::None) return;
    PERF_ONLY(perf::ScanMark(perf::kScanSnapshot);)

    // The walk below is the former walk of the Toolhelp snapshot, over the list in the same order
    size_t idx = 0;
    int scanned = 0;
    // lastScannedPid_ = 0 の場合は先頭からスキャン（初回 or pass2 折り返し後）
    // PID wrap（UINT32_MAX 到達）は実用上発生しないが、仮に起きても
    // 全エントリが <= lastScannedPid_ となり passedOffset 未到達 → pass2 発火で全件カバーされる
    bool passedOffset = (lastScannedPid_ == 0);

    // パス1: lastScannedPid_ 以降のエントリを処理
    do {
        const ListedProcess& pe = processes[idx];
        DWORD pid = pe.pid;
        if (!passedOffset) {
            if (pid > lastScannedPid_) passedOffset = true;
            else continue;
        }
        // std::max で単調増加を保証。snapshot が降順（高 PID 優先）の場合、
        // lastScannedPid_ = pid だと後退してループが永続するバグを防ぐ
        lastScannedPid_ = std::max(lastScannedPid_, pid);
        bool alreadyTracked;
        { CSLockGuard lk(trackedCs_); alreadyTracked = trackedProcesses_.count(pid) > 0; }
        if (!alreadyTracked && TryApplyIfMissedTarget(pid, pe.name.c_str(), pe.parentPid))
            safetyRecoveredCount_.fetch_add(1, std::memory_order_relaxed);
        scanned++;  // budget はスキャン数で消費（追跡済みを含む全エントリ）
    } while (scanned < maxScan && ++idx < processes.size());

    // パス2: パス1で offset 未到達 かつ budget 残あり → 先頭から折り返し
    if (!passedOffset && scanned < maxScan) {
        lastScannedPid_ = 0;
        idx = 0;
        do {
            const ListedProcess& pe = processes[idx];
            DWORD pid = pe.pid;
            lastScannedPid_ = pid;
            bool alreadyTracked;
            { CSLockGuard lk(trackedCs_); alreadyTracked = trackedProcesses_.count(pid) > 0; }
            if (!alreadyTracked && TryApplyIfMissedTarget(pid, pe.name.c_str(), pe.parentPid))
                safetyRecoveredCount_.fetch_add(1, std::memory_order_relaxed);
            scanned++;
        } while (scanned < maxScan && ++idx < processes.size());
    }

    // §9.18 #1: 全走査完了時は lastScannedPid_=0 にリセット
    // scanned < maxScan で抜けた = 一覧の末尾に到達 = 次 tick は先頭から再開すべき。
    // 既存の単調増加 round-robin (lastScannedPid_ = std::max(...)) では、
    // 高 PID の短命プロセスが現れると低 PID の chrome が永続的に scan 対象外となるため、
    // 全走査完了を契機に強制リセットする。
    if (scanned < maxScan) {
        lastScannedPid_ = 0;
    }
    PERF_ONLY(perf::ScanEnd(static_cast<size_t>(scanned));)
}

// §9.18 #4: Lightweight process-list probe for ETW stall detection.
// Returns true if any running process matches targetNameSet_ or pathTargetFileNames_.
// No descendant collection, no policy work, no handle opening. Bails out at first hit.
bool EngineCore::HasAnyTargetRunning() const {
    // Fast path: 追跡済みプロセスが存在すれば即 true（Toolhelp32 スキャン不要）
    {
        CSLockGuard lock(trackedCs_);
        if (!trackedProcesses_.empty()) return true;
    }

    std::set<std::wstring> localNames;
    std::set<std::wstring> localPathFileNames;
    {
        CSLockGuard lock(targetCs_);
        if (targetNameSet_.empty() && pathTargetFileNames_.empty()) {
            return false;
        }
        localNames         = targetNameSet_;
        localPathFileNames = pathTargetFileNames_;
    }

    std::vector<ListedProcess> processes;
    if (ListProcesses(processes) == ProcessListMethod::None) return false;

    for (const ListedProcess& pe : processes) {
        if (IsCriticalProcess(pe.name)) continue;
        std::wstring lowerName = FoldCase(pe.name);
        if (localNames.count(lowerName) > 0 ||
            localPathFileNames.count(lowerName) > 0) {
            return true;
        }
    }

    return false;
}

// §9.14-E: Check if a process is a missed target; apply optimization if so.
bool EngineCore::TryApplyIfMissedTarget(DWORD pid, const wchar_t* exeName, DWORD parentPid) {
    if (!exeName || !*exeName) return false;
    if (IsCriticalProcess(exeName)) return false;

    std::wstring lowerName = FoldCase(exeName);
    bool isNameTarget   = false;
    bool maybePathTarget = false;
    {
        CSLockGuard lock(targetCs_);
        isNameTarget    = (targetNameSet_.count(lowerName) > 0);
        maybePathTarget = hasPathTargets_.load(std::memory_order_relaxed) &&
                          (pathTargetFileNames_.count(lowerName) > 0);
    }

    if (!isNameTarget && !maybePathTarget) return false;

    // A target whose parent (in the list) is tracked keeps the parent's lineage too, as it would have
    // as its child: taking its own target off later keeps it while the parent's is configured
    engine_logic::Lineage parentLineage;
    if (parentPid != 0) IsTrackedParent(parentPid, nullptr, &parentLineage);

    // Delegate to existing ApplyOptimization — handles IsTracked check + path resolution
    return ApplyOptimizationFromScan(pid, exeName, false, 0, parentLineage);
}

// Drain pending process removal queue (called from EngineControlLoop thread only)
void EngineCore::ProcessPendingRemovals() {
#ifdef _DEBUG
    {
        DWORD tid = engineControlThreadId_.load(std::memory_order_relaxed);
        assert(tid != 0 &&
               GetCurrentThreadId() == tid &&
               "Must be called from EngineControlLoop thread");
    }
#endif
    constexpr size_t MAX_DRAIN_PER_TICK = 256;

    std::vector<uint32_t> pending;
    bool hasRemaining = false;
    {
        CSLockGuard lock(pendingRemovalCs_);

        // §9.09 修正④: Backlog runaway detection
        size_t backlogSize = pendingRemovalPids_.size();
        if (backlogSize > 8192) {
            static std::atomic<int> runawayWarn{0};
            if (runawayWarn.fetch_add(1, std::memory_order_relaxed) < 20) {
                LOG_ALERT(L"[EVICT] pendingRemoval runaway growth");
            }
        }

        // Take up to MAX_DRAIN_PER_TICK items per tick (load leveling)
        size_t toTake = std::min(backlogSize, MAX_DRAIN_PER_TICK);
        for (size_t i = 0; i < toTake; ++i) {
            pending.push_back(pendingRemovalPids_.front());
            pendingRemovalPids_.pop();
        }

        // Snapshot remaining-items flag under lock.
        // Design: auto-reset event does NOT stay signaled — hasRemaining
        // ensures the next drain is scheduled when items remain after partial drain.
        // Push side (P1/P2/P3) guarantees SetEvent on empty→non-empty
        // transition under the same lock, so no item can be stranded.
        hasRemaining = !pendingRemovalPids_.empty();
    }

    // Whether a child's start request naming each of them is queued, and the last queue number, read
    // together before the removals: a request queued up to that number is still dispatched as a child
    // after its parent's removal (removedParents_). One queued later is not.
    std::vector<uint8_t> childQueued(pending.size(), 0);
    uint64_t lastSeq = 0;
    if (!pending.empty()) {
        CSLockGuard lock(queueCs_);
        lastSeq = enqueueSeq_.load();
        for (size_t i = 0; i < pending.size(); ++i) {
            childQueued[i] = pendingStarts_.ContainsChildOf(pending[i]) ? 1 : 0;
        }
    }

    // Signal OUTSIDE lock — minimizes lock hold time for push-side contention.
    // This guarantees: while items remain, the next drain is always scheduled.
    if (hasRemaining) {
        SetEvent(hWakeupEvent_);
    }

    for (size_t i = 0; i < pending.size(); ++i) {
        // Only a process tracked until now (the control thread is the only one that removes)
        engine_logic::Lineage lineage;
        const bool wasTracked = childQueued[i] && IsTrackedParent(pending[i], nullptr, &lineage);
        RemoveTrackedProcess(pending[i], /*keepIfExited=*/true);
        if (wasTracked) removedParents_.OnRemoved(pending[i], true, lastSeq, lineage);
    }
}

// Schedule deferred verification timer (AGGRESSIVE phase)
// §9.14-C: std::exchange pattern ensures old timer/context are cancelled outside lock.
// Previous implementation overwrote deferredTimer/deferredTimerContext without cancellation,
// leaking the old handle and context when the same PID was re-scheduled.
bool EngineCore::ScheduleDeferredVerification(DWORD pid, uint8_t step, DWORD givenDelayMs) {
    LOG_RACE(L"SDV-enter pid=%lu tid=%lu step=%u lock=%d",
             pid, GetCurrentThreadId(), (unsigned)step, (int)trackedCs_.IsHeldByCurrentThread());
    if (!timerQueue_) return false;

    HANDLE oldTimer = nullptr;
    bool created = false;
    DeferredVerifyContext* oldCtx = nullptr;

    {
        CSLockGuard lock(trackedCs_);
        auto it = trackedProcesses_.find(pid);
        if (it == trackedProcesses_.end()) return false;

        // The delay given, else the step's in the schedule of the sequence: the longer one after the
        // first enforcement, else the one after a violation
        const DWORD delayMs = (givenDelayMs != 0) ? givenDelayMs : static_cast<DWORD>(
            it->second->firstTrackingVerify
                ? engine_logic::FirstTrackingVerifyDelayMs(step, policy_)
                : engine_logic::DeferredVerifyDelayMs(step, policy_));
        if (delayMs == 0) return false;

        LOG_RACE(L"SDV-inner pid=%lu tid=%lu lock=%d sz=%zu tp=%p timer=%p",
                 pid, GetCurrentThreadId(), (int)trackedCs_.IsHeldByCurrentThread(),
                 trackedProcesses_.size(), (void*)it->second.get(),
                 (void*)it->second->deferredTimer);
        // Exchange: atomically swap out old timer/context, insert new ones
        // Old handles are deleted outside the lock (DeleteTimerQueueTimer may block)
        oldTimer = std::exchange(it->second->deferredTimer, nullptr);
        oldCtx   = std::exchange(it->second->deferredTimerContext, nullptr);

        const uint32_t seq = deferredTimerSeq_.fetch_add(1, std::memory_order_relaxed) + 1;
        auto* context = new DeferredVerifyContext{this, pid, step, seq, it->second};
        HANDLE timer = nullptr;
        if (CreateTimerQueueTimer(&timer, timerQueue_, DeferredVerifyTimerCallback,
                                  context, delayMs, 0, WT_EXECUTEONLYONCE)) {
            it->second->deferredTimer        = timer;
            it->second->deferredTimerContext = context;
            it->second->deferredDueTime      = GetTickCount64() + delayMs;
            created = true;
        } else {
            delete context;
            it->second->deferredDueTime = 0;   // no timer: in AGGRESSIVE the Safety Net schedules again
        }
    }

    // Cancel old timer outside lock — INVALID_HANDLE_VALUE waits for in-flight callbacks
    // DeferredVerifyTimerCallback only calls EnqueueRequest (lock-free), so μs completion
    if (oldTimer) {
        if (!DeleteTimerQueueTimer(timerQueue_, oldTimer, INVALID_HANDLE_VALUE)) {
            DWORD _dterr = GetLastError();
            if (_dterr == ERROR_INVALID_HANDLE) {
                wchar_t _sb[128];
                swprintf_s(_sb, L"[TIMER] stale-handle pid=%lu timer=%p err=%lu",
                           pid, (void*)oldTimer, _dterr);
                LOG_ALERT(_sb);
            }
        }
    }
    if (oldCtx)   delete oldCtx;
    return created;
}

// Cancel all timers for a process
// Extracts handles into caller-supplied vectors; caller deletes outside any lock.
void EngineCore::CancelProcessTimers(TrackedProcess& tp,
                                     std::vector<HANDLE>& timersToDelete,
                                     std::vector<DeferredVerifyContext*>& ctxToDelete) {
    if (tp.deferredTimer && timerQueue_) {
        timersToDelete.push_back(tp.deferredTimer);
        ctxToDelete.push_back(tp.deferredTimerContext);
        tp.deferredTimerContext = nullptr;
        tp.deferredTimer        = nullptr;
        tp.deferredDueTime      = 0;
    }
    if (tp.persistentTimer && timerQueue_) {
        timersToDelete.push_back(tp.persistentTimer);
        ctxToDelete.push_back(tp.persistentTimerContext);
        tp.persistentTimerContext = nullptr;
        tp.persistentTimer        = nullptr;
    }
}

// Detach the one-shot timer: the handle and context go to the accumulators (deleted outside the lock;
// DeleteTimerQueueTimer waits for a callback still running)
void EngineCore::DetachDeferredTimer(TrackedProcess& tp,
                                     std::vector<HANDLE>& timersToDelete,
                                     std::vector<DeferredVerifyContext*>& ctxToDelete) {
    if (tp.deferredTimer && timerQueue_) {
        timersToDelete.push_back(tp.deferredTimer);
        ctxToDelete.push_back(tp.deferredTimerContext);
    } else {
        delete tp.deferredTimerContext;
    }
    tp.deferredTimerContext = nullptr;
    tp.deferredTimer        = nullptr;
    tp.deferredDueTime      = 0;
}

// The check of a thread start event, or its re-check once the rate limit ended (trackedCs_ held)
void EngineCore::CheckOnThreadEvent(TrackedProcess& tp, DWORD pid, ULONGLONG now, bool recheck,
                                    std::vector<HANDLE>& timersToDelete,
                                    std::vector<DeferredVerifyContext*>& ctxToDelete) {
    if (recheck) tp.ecoQosCached = false;  // read the state again (the event came after the last read)
    const bool ecoQoSOn = IsEcoQoSEnabledCached(tp, now);
    if (recheck) {
        PERF_ONLY(perf::Verify(pid, engine_logic::kThreadEventRecheckStep, ecoQoSOn);)
    }
    const wchar_t* via = recheck ? L"thread event re-check" : L"thread event";

    if (tp.phase == ProcessPhase::STABLE) {
        if (ecoQoSOn) {
            HandleStableViolation(tp, pid, now, via, timersToDelete, ctxToDelete);
        }
    } else if (tp.phase == ProcessPhase::PERSISTENT) {
        {
            wchar_t logBuf[256];
            _snwprintf_s(logBuf, _TRUNCATE, L"[ETW_BOOST] %s (PID:%lu)%s EcoQoS=%s",
                       tp.name.c_str(), pid, recheck ? L" re-check" : L"",
                       ecoQoSOn ? L"ON->enforce" : L"OFF->skip");
            LOG_DEBUG(logBuf);
        }
        if (ecoQoSOn) {
            if (PulseEnforceV6(tp.processHandle.get(), pid, true)) {
                tp.prioEnforceFailTime = 0;   // cleared: a priority change may enforce again at once
            }
            tp.ecoQosCached = false;  // Invalidate cache after enforcement
            tp.lastViolationTime = now;
        }
    }
    tp.lastCheckTime = now;
    tp.lastEtwEnforceTime = now;
    tp.threadEventCheckSeq = tp.ecoQosCacheQueueSeq;  // when the state used here was read
}

// A violation found in STABLE by an event check (trackedCs_ held)
bool EngineCore::HandleStableViolation(TrackedProcess& tp, DWORD pid, ULONGLONG now, const wchar_t* via,
                                       std::vector<HANDLE>& timersToDelete,
                                       std::vector<DeferredVerifyContext*>& ctxToDelete) {
    const bool cleared = PulseEnforceV6(tp.processHandle.get(), pid, true);
    if (cleared) tp.prioEnforceFailTime = 0;   // a priority change may enforce again at once
    tp.ecoQosCached = false;  // Invalidate cache after enforcement
    tp.violationCount++;
    totalViolations_.fetch_add(1);
    tp.lastViolationTime = now;

    // The slot must be empty before the next one-shot timer is scheduled (no timer deletion
    // under the lock)
    DetachDeferredTimer(tp, timersToDelete, ctxToDelete);
    tp.phase = engine_logic::NextPhaseOnViolation(tp.violationCount, policy_);
    if (tp.phase == ProcessPhase::PERSISTENT) {
        StartPersistentTimer(pid);
        wchar_t logBuf[256];
        _snwprintf_s(logBuf, _TRUNCATE, L"[PERSISTENT] %s (PID:%lu) via %s (violations=%u)",
                   tp.name.c_str(), pid, via, tp.violationCount);
        LOG_DEBUG(logBuf);
    } else {
        tp.phaseStartTime = now;
        tp.firstTrackingVerify = false;
        ScheduleDeferredVerification(pid, 1);
        wchar_t logBuf[256];
        _snwprintf_s(logBuf, _TRUNCATE, L"[VIOLATION] %s (PID:%lu) via %s -> AGGRESSIVE",
                   tp.name.c_str(), pid, via);
        LOG_DEBUG(logBuf);
    }
    return cleared;
}

// EcoQoS found ON by the check of a priority change (trackedCs_ held)
bool EngineCore::EnforceOnPriorityChange(TrackedProcess& tp, DWORD pid, ULONGLONG now, const wchar_t* via,
                                         std::vector<HANDLE>& timersToDelete,
                                         std::vector<DeferredVerifyContext*>& ctxToDelete) {
    // A process whose EcoQoS the last one could not clear (an access refused, for example): each
    // event or re-check would walk every thread again for the same EcoQoS. They wait a while; the
    // thread-level check and the phase's own checks go on.
    if (engine_logic::IsPriorityEnforceHeld(tp.prioEnforceFailTime, now,
                                            engine_logic::kPriorityEnforceRetryHoldMs)) {
        prioEnforceHeld_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bool cleared = false;
    switch (tp.phase) {
        case ProcessPhase::STABLE:
            // As a violation found by a thread start event
            cleared = HandleStableViolation(tp, pid, now, via, timersToDelete, ctxToDelete);
            break;

        case ProcessPhase::AGGRESSIVE: {
            // As a violation found by a deferred verification: the verification starts again from
            // step 1, or PERSISTENT
            {
                wchar_t logBuf[256];
                _snwprintf_s(logBuf, _TRUNCATE, L"[ETW_BOOST] %s (PID:%lu) %s EcoQoS=ON",
                           tp.name.c_str(), pid, via);
                LOG_DEBUG(logBuf);
            }
            tp.violationCount++;
            totalViolations_.fetch_add(1);
            cleared = PulseEnforceV6(tp.processHandle.get(), pid, true);
            tp.ecoQosCached = false;
            tp.phase = engine_logic::NextPhaseOnViolation(tp.violationCount, policy_);
            CancelProcessTimers(tp, timersToDelete, ctxToDelete);
            if (tp.phase == ProcessPhase::PERSISTENT) {
                StartPersistentTimer(pid);
                wchar_t logBuf[256];
                _snwprintf_s(logBuf, _TRUNCATE, L"[PERSISTENT] %s (PID:%lu) violations=%u",
                           tp.name.c_str(), pid, tp.violationCount);
                LOG_DEBUG(logBuf);
            } else {
                tp.phaseStartTime = now;
                tp.firstTrackingVerify = false;
                ScheduleDeferredVerification(pid, 1);
            }
            break;
        }

        case ProcessPhase::PERSISTENT: {
            // As a violation found by the 5 s enforcement (no rate limit here: enforcement happens
            // only when EcoQoS is on, so its count is the count of the application's changes)
            wchar_t logBuf[256];
            _snwprintf_s(logBuf, _TRUNCATE, L"[ETW_BOOST] %s (PID:%lu) %s EcoQoS=ON",
                       tp.name.c_str(), pid, via);
            LOG_DEBUG(logBuf);
            cleared = PulseEnforceV6(tp.processHandle.get(), pid, true);
            tp.ecoQosCached = false;
            tp.lastViolationTime = now;
            break;
        }
    }
    if (cleared) {
        tp.prioEnforceFailTime = 0;
    } else {
        tp.prioEnforceFailTime = now;
        prioEnforceFailed_.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

// The thread-level check of a priority change (trackedCs_ may be held)
void EngineCore::CheckThreadOnPriorityChange(DWORD pid, DWORD tid, bool recheck) {
    if (!threadQosQueryable_ || tid == 0) return;
    switch (ClearThreadThrottlingIfOn(pid, tid)) {
        case ThreadQosCheck::Cleared:
            prioThreadCleared_.fetch_add(1, std::memory_order_relaxed);
            if (recheck) prioRecheckFound_.fetch_add(1, std::memory_order_relaxed);
            break;
        case ThreadQosCheck::QueryFailed:
            prioQueryFailed_.fetch_add(1, std::memory_order_relaxed);
            break;
        case ThreadQosCheck::SetFailed:
            prioSetFailed_.fetch_add(1, std::memory_order_relaxed);
            break;
        default:
            break;
    }
}

// Adds (pid, tid) to the re-checks (control thread)
void EngineCore::AddPriorityRecheck(DWORD pid, DWORD tid, ULONGLONG now) {
    if (priorityRechecks_.empty() && !recheckRoundUnfinished_) {
        nextRecheckTickMs_ = now + engine_logic::kPriorityRecheckTickMs;
    }
    const size_t dropped = engine_logic::MergePriorityRecheck(
        priorityRechecks_, pid, tid, now, engine_logic::kPriorityRecheckWindowMs,
        engine_logic::kPriorityRecheckMaxEntries);
    if (dropped != engine_logic::kNoEntryDropped) {
        prioRecheckDropped_.fetch_add(1, std::memory_order_relaxed);
        // An unfinished round goes on from the same entry
        if (recheckRoundUnfinished_ && dropped < recheckCursor_) --recheckCursor_;
    }
}

// One round of the re-checks (control thread)
void EngineCore::ProcessPriorityRechecks() {
    ULONGLONG now = GetTickCount64();
    if (!recheckRoundUnfinished_) {
        if (priorityRechecks_.empty() || now < nextRecheckTickMs_) return;
        recheckRoundUnfinished_ = true;
        recheckCursor_ = 0;
        recheckRoundMs_ = now;
        recheckCheckedPids_.clear();
    }

    std::vector<HANDLE>               timersToDelete;
    std::vector<DeferredVerifyContext*> ctxToDelete;
    uint32_t enforced = 0;
    bool stoppedAtLimit = false;
    {
        CSLockGuard lock(trackedCs_);
        while (recheckCursor_ < priorityRechecks_.size()) {
            if (stopRequested_.load()) break;
            engine_logic::PriorityRecheck& e = priorityRechecks_[recheckCursor_];
            auto it = trackedProcesses_.find(e.pid);
            if (it == trackedProcesses_.end() || !it->second->processHandle.get()) {
                e.endMs = 0;   // no longer tracked: removed at the end of the round, unchecked
                ++recheckCursor_;
                continue;
            }
            TrackedProcess& tp = *it->second;

            // The process level: once per process in a round, read again (not from the cache)
            bool processEnforced = false;
            bool processChecked = false;
            for (const auto& c : recheckCheckedPids_) {
                if (c.first == e.pid) { processChecked = true; processEnforced = c.second; break; }
            }
            if (!processChecked) {
                tp.ecoQosCached = false;
                const ProcessPhase phaseBefore = tp.phase;
                const bool ecoQoSOn = IsEcoQoSEnabledCached(tp, now);
                const bool held = ecoQoSOn && engine_logic::IsPriorityEnforceHeld(
                    tp.prioEnforceFailTime, now, engine_logic::kPriorityEnforceRetryHoldMs);
                if (ecoQoSOn && !held && enforced >= engine_logic::kPriorityRecheckMaxEnforcePerTick) {
                    stoppedAtLimit = true;   // this entry and the rest: the next round, after the queue
                    break;
                }
                prioRechecks_.fetch_add(1, std::memory_order_relaxed);
                if (ecoQoSOn) {
                    prioOn_.fetch_add(1, std::memory_order_relaxed);
                    prioRecheckFound_.fetch_add(1, std::memory_order_relaxed);
                    // Held back after a failed one: nothing done, the thread level is checked below
                    if (EnforceOnPriorityChange(tp, e.pid, now, L"priority change re-check",
                                                timersToDelete, ctxToDelete)) {
                        ++enforced;
                        processEnforced = true;
                    }
                }
                tp.lastCheckTime = now;
                // Thread start requests queued before this read are covered by it (not when EcoQoS was
                // found on and the enforcement was held back). The rate limit of the thread start
                // checks is left alone: rounds come every kPriorityRecheckTickMs, and would keep putting
                // those checks off to their re-check timers.
                if (phaseBefore != ProcessPhase::AGGRESSIVE && !(ecoQoSOn && !processEnforced)) {
                    tp.threadEventCheckSeq = tp.ecoQosCacheQueueSeq;
                }
                recheckCheckedPids_.emplace_back(e.pid, processEnforced);
            } else {
                prioRechecks_.fetch_add(1, std::memory_order_relaxed);
            }

            // The thread level: unless the enforcement just cleared every thread of the process
            if (!processEnforced) {
                CheckThreadOnPriorityChange(e.pid, e.tid, true);
            }
            ++recheckCursor_;
        }
    }

    if (!stoppedAtLimit && recheckCursor_ >= priorityRechecks_.size()) {
        // Every entry was checked in this round: the ones whose end has come had their last check
        engine_logic::PruneExpiredPriorityRechecks(priorityRechecks_, recheckRoundMs_);
        recheckRoundUnfinished_ = false;
        recheckCursor_ = 0;
        nextRecheckTickMs_ = recheckRoundMs_ + engine_logic::kPriorityRecheckTickMs;
    }

    for (size_t i = 0; i < timersToDelete.size(); ++i) {
        if (!DeleteTimerQueueTimer(timerQueue_, timersToDelete[i], INVALID_HANDLE_VALUE)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) { shutdownWarnings_.fetch_add(1); }
        }
        delete ctxToDelete[i];
    }
}

// The thread-level rescue of the safety net (control thread)
void EngineCore::RescueThreadThrottling() {
    if (!threadQosQueryable_) return;
    CSLockGuard lock(trackedCs_);
    std::vector<uint32_t> pids;
    pids.reserve(trackedProcesses_.size());
    for (const auto& [pid, tp] : trackedProcesses_) {   // std::map: ascending pids
        if (tp->processHandle.get()) pids.push_back(pid);
    }
    const std::vector<uint32_t> batch =
        engine_logic::NextRescueBatch(pids, rescueLastPid_, kRescueProcessesPerSafetyNet);
    // Under the lock: the tracked process's handle keeps its pid from being reused meanwhile
    for (uint32_t pid : batch) {
        if (stopRequested_.load()) break;
        const ThreadRescueResult r = ClearThreadThrottlingForProcessIfOn(pid);
        prioRescued_.fetch_add(static_cast<uint64_t>(r.cleared), std::memory_order_relaxed);
        prioQueryFailed_.fetch_add(static_cast<uint64_t>(r.queryFailed), std::memory_order_relaxed);
        prioSetFailed_.fetch_add(static_cast<uint64_t>(r.setFailed), std::memory_order_relaxed);
        rescueLastPid_ = pid;
    }
}

// Start persistent enforcement timer (5s recurring)
void EngineCore::StartPersistentTimer(DWORD pid) {
    if (!timerQueue_) return;

    HANDLE               oldTimerToDelete = nullptr;
    DeferredVerifyContext* oldCtxToDelete = nullptr;

    {
        CSLockGuard lock(trackedCs_);
        auto it = trackedProcesses_.find(pid);
        if (it == trackedProcesses_.end()) {
            return;
        }

        // Cancel existing persistent timer if any (extract handle; delete outside lock)
        if (it->second->persistentTimer) {
            oldTimerToDelete = it->second->persistentTimer;
            oldCtxToDelete   = it->second->persistentTimerContext;
            it->second->persistentTimer        = nullptr;
            it->second->persistentTimerContext = nullptr;
        }

        auto* context = new DeferredVerifyContext{this, pid, 0, 0, it->second};

        HANDLE timer = nullptr;
        if (CreateTimerQueueTimer(
                &timer,
                timerQueue_,
                PersistentEnforceTimerCallback,
                context,
                static_cast<DWORD>(PERSISTENT_ENFORCE_INTERVAL),  // Initial delay
                static_cast<DWORD>(PERSISTENT_ENFORCE_INTERVAL),  // Period (recurring)
                WT_EXECUTEDEFAULT)) {
            it->second->persistentTimer = timer;
            it->second->persistentTimerContext = context;
        } else {
            delete context;
        }
    }

    // INVALID_HANDLE_VALUE: block until callback completes before freeing context
    if (oldTimerToDelete) {
        DeleteTimerQueueTimer(timerQueue_, oldTimerToDelete, INVALID_HANDLE_VALUE);
        delete oldCtxToDelete;
    }
}

// Timer callback for deferred verification
// Context lifetime managed by TrackedProcess::deferredTimerContext (not self-deleted)
void CALLBACK EngineCore::DeferredVerifyTimerCallback(PVOID lpParameter, BOOLEAN timerOrWaitFired) {
    (void)timerOrWaitFired;
    auto* context = static_cast<DeferredVerifyContext*>(lpParameter);
    if (context && context->engine) {
        LOG_RACE(L"DVC-enter pid=%lu tid=%lu step=%u",
                 context->pid, GetCurrentThreadId(), (unsigned)context->step);
    }
    if (context && context->engine && !context->engine->stopRequested_.load()) {
        context->engine->EnqueueRequest(
            EnforcementRequest(context->pid, EnforcementRequestType::DEFERRED_VERIFICATION,
                               context->step, context->seq));
    }
}

// Timer callback for persistent enforcement
void CALLBACK EngineCore::PersistentEnforceTimerCallback(PVOID lpParameter, BOOLEAN timerOrWaitFired) {
    (void)timerOrWaitFired;
    auto* context = static_cast<DeferredVerifyContext*>(lpParameter);
    if (context && context->engine && !context->engine->stopRequested_.load()) {
        context->engine->EnqueueRequest(
            EnforcementRequest(context->pid, EnforcementRequestType::PERSISTENT_ENFORCE));
    }
    // Note: Do NOT delete context for recurring timer - it's reused
}

// §9.18: ETW restart helper — Stop / Sleep(50ms) / Start / state update.
// ★ etwState_ と operationMode_ は常に同時更新する。
bool EngineCore::RestartETW() {
    // The engine is stopping: EngineCore::Stop() stops the monitor and reclaims it again after
    // the control thread has ended. Starting a new session here would race with that.
    if (stopRequested_.load()) return false;

    processMonitor_.Stop();
    Sleep(50);  // ETW セッション teardown race 対策（30s ループ内で無視可能）

    if (stopRequested_.load()) return false;

    bool ok = processMonitor_.Start(
        [this](DWORD pid, DWORD parentPid, const std::wstring& imageName,
               const std::wstring& imagePath) {
            this->OnProcessStart(pid, parentPid, imageName, imagePath);
        },
        [this](DWORD threadId, DWORD ownerPid) {
            this->OnThreadStart(threadId, ownerPid);
        },
        [this](DWORD pid, DWORD threadId) {
            this->OnPriorityChange(pid, threadId);
        }
    );

    lastEtwRestartTime_ = GetTickCount64();  // ★ unsigned 差分は wrap-safe
    etwLostTrend_ = {};  // a new session: its loss counts start at 0

    if (ok) {
        // ★ Start() はカウンタをリセットするため、直後の GetProviderEventCount() を
        //   verification ベースラインとして固定する（lastEtwEventCount_ 汚染回避）。
        //   通常は 0 が返るが、実値取得で race 時の部分カウントも正確に扱う。
        //   Kernel-Process のイベントだけを数える: ヘッダーなどだけが届くセッションを、
        //   復帰と見なさない。
        etwVerificationBaseCount_       = processMonitor_.GetProviderEventCount();
        etwState_                       = EtwState::VERIFYING_RECOVERY;
        etwRestartVerificationDeadline_ = lastEtwRestartTime_ + ETW_RECOVERY_VERIFY_MS;
        LOG_INFO(L"ETW: Restart attempted - monitoring recovery for " +
                 std::to_wstring(ETW_RECOVERY_VERIFY_MS / 1000) + L"s");
    } else {
        // ★ etwState_ / operationMode_ は必ず同時更新する
        etwState_      = EtwState::DEGRADED;
        operationMode_ = OperationMode::DEGRADED_ETW;
        LOG_ERROR(L"ETW: Restart failed - transitioning to DEGRADED_ETW");
    }
    return ok;
}

bool EngineCore::CheckLowLatencyEtwSession(ULONGLONG now) {
    const bool lowLatency = !processMonitor_.UsesLegacySession();
    engine_logic::EtwReceptionInput in{};
    in.lowLatencySettings = lowLatency;
    const ULONGLONG sessionStart = processMonitor_.GetSessionStartTime();
    in.sessionAgeMs  = (sessionStart > 0 && now >= sessionStart) ? now - sessionStart : 0;
    in.processStarts = processMonitor_.GetProcessStartCount();
    in.threadStarts  = processMonitor_.GetThreadStartCount();
    const engine_logic::EtwReception reception = engine_logic::CheckEtwReception(
        in, ETW_RECEPTION_THREAD_WINDOW_MS, ETW_RECEPTION_PROCESS_WINDOW_MS);
    // Losses from the session's own statistics: lost-event notices to the consumer do not report
    // lost real-time buffers. A failed query leaves the trend as it is.
    engine_logic::EtwSessionLoss loss{};
    engine_logic::EtwLossStep lossStep = engine_logic::EtwLossStep::None;
    if (processMonitor_.QuerySessionLoss(loss.eventsLost, loss.realTimeBuffersLost)) {
        lossStep = engine_logic::UpdateEtwLostTrend(etwLostTrend_, lowLatency, loss, ETW_LOST_GROWING_CHECKS);
    }
    const bool lostGrowing = lossStep == engine_logic::EtwLossStep::FallBack;

    if (reception == engine_logic::EtwReception::NoThreadStart) {
        LOG_ALERT(L"ETW: No thread start received in " +
                  std::to_wstring(ETW_RECEPTION_THREAD_WINDOW_MS / 1000) +
                  L"s with the low-latency session settings - restarting with the legacy settings");
    } else if (reception == engine_logic::EtwReception::NoProcessStart) {
        // Also what a PC where no process starts for this long looks like: not an error
        LOG_INFO(L"ETW: No process start received in " +
                 std::to_wstring(ETW_RECEPTION_PROCESS_WINDOW_MS / 1000) +
                 L"s with the low-latency session settings - restarting with the legacy settings");
    } else if (lostGrowing) {
        LOG_ALERT(L"ETW: Real-time buffers lost in " + std::to_wstring(ETW_LOST_GROWING_CHECKS) +
                  L" checks in a row with the low-latency session settings (events=" +
                  std::to_wstring(loss.eventsLost) + L", real-time buffers=" +
                  std::to_wstring(loss.realTimeBuffersLost) + L") - restarting with the legacy settings");
    } else {
        // Lost events alone keep the low-latency settings (the legacy ones lost about as many in
        // the measured spells): only the start and the end of a spell are logged. Not logged in a
        // check that switches to the legacy settings (the restart clears the trend).
        if (lossStep == engine_logic::EtwLossStep::LossBegan) {
            LOG_INFO(L"ETW: Events are being lost (" + std::to_wstring(loss.eventsLost) +
                     L" so far in this session) - keeping the low-latency session settings; running "
                     L"targets are found again by the periodic scan");
        } else if (lossStep == engine_logic::EtwLossStep::LossEnded) {
            LOG_INFO(L"ETW: Events are no longer being lost (" +
                     std::to_wstring(loss.eventsLost - etwLostTrend_.eventsLostAtBegin) +
                     L" lost while it lasted)");
        }
        return false;
    }
    processMonitor_.UseLegacySession();
    RestartETW();
    return true;
}

// Periodic maintenance (piggybacks on wakeups)
void EngineCore::PerformPeriodicMaintenance(ULONGLONG now) {
    // Exited parents past the grace: their handles closed (outside the lock). Found only within the
    // grace in any case (IsTrackedParent), so a late pass does not lengthen it. No wakeup of its own.
    {
        std::vector<ScopedHandle> releasedExited;   // closed outside the lock (declared before it)
        CSLockGuard lock(trackedCs_);
        exitedParents_.Prune(now, releasedExited);
    }

    // ETW health check (every 30s). The restart goes through RestartETW(), so etwState_ and
    // operationMode_ change together and the recovery check (Phase A) follows; no restart
    // while a recovery check is running.
    if (now - lastEtwHealthCheck_ >= ETW_HEALTH_CHECK_INTERVAL) {
        if (operationMode_ == OperationMode::NORMAL &&
            etwState_ != EtwState::VERIFYING_RECOVERY &&
            !processMonitor_.IsHealthy()) {
            LOG_ALERT(L"ETW: Session unhealthy - attempting restart");
            RestartETW();
        }
        lastEtwHealthCheck_ = now;
    }

    // §9.18 #4 + #5: ETW 障害検知（cold-dead/hot-stall の 2 系統 + 復帰確認）
    // 2 系統の再起動トリガー:
    //   Hot stall:  ETW が一時動作 (>=100 events) 後に停止 → delta=0 検知
    //   Cold dead:  起動/再起動後から一切イベントなし → time-based 検知
    // IsHealthy() は lastEvent=0 時に ControlTrace(QUERY) のみ確認するため cold dead を見逃す。
    // 本ブロックがその補完。Phase A (復帰確認) / Phase B (障害検知) の 2 フェーズ構成。
    if (now - lastEtwStallCheckTime_ >= ETW_STALL_CHECK_INTERVAL) {
        uint32_t currentEvents = processMonitor_.GetEventCount();

        // ── Phase A: VERIFYING_RECOVERY 専用ブロック ─────────────────────────────
        // VERIFYING_RECOVERY 中は Phase B（stall 検知）を else で skip する。
        // これにより、復帰確認中の再起動競合を構造的に排除する。
        if (etwState_ == EtwState::VERIFYING_RECOVERY) {
            // A retry from DEGRADED_ETW keeps the mode DEGRADED_ETW (and its fallback scan)
            // until events are confirmed.
            engine_logic::EtwRecoveryInput in{};
            // Kernel-Process のイベントの増加確認（Start() 直後ベース基準で単純 >0 より厳密）。
            // ヘッダーなど、監視が処理しないイベントだけでは復帰と見なさない。
            const uint32_t providerEvents = processMonitor_.GetProviderEventCount();
            in.eventsIncreased = (providerEvents > etwVerificationBaseCount_);
            in.deadlinePassed  = (now >= etwRestartVerificationDeadline_);
            in.fromDegraded    = (operationMode_ == OperationMode::DEGRADED_ETW);
            in.retryCount      = etwRecoveryRetryCount_;
            in.lowLatencySettings = !processMonitor_.UsesLegacySession();
            // Only asked when it decides the outcome (it walks the tracked processes)
            in.targetRunning   = !in.eventsIncreased && in.deadlinePassed && !in.fromDegraded &&
                                 HasAnyTargetRunning();

            switch (engine_logic::DecideEtwRecoveryStep(in)) {
                case engine_logic::EtwRecoveryStep::Confirmed:
                    LOG_INFO(L"ETW: Recovery confirmed (eventCount=" +
                             std::to_wstring(providerEvents) + L")");
                    etwState_              = EtwState::HEALTHY;
                    etwRecoveryRetryCount_ = 0;
                    if (in.fromDegraded) {
                        operationMode_ = OperationMode::NORMAL;
                        LOG_INFO(L"ETW: Recovered from DEGRADED_ETW");
                    }
                    break;

                case engine_logic::EtwRecoveryStep::RestartAgain:
                    etwRecoveryRetryCount_++;
                    LOG_ALERT(L"ETW: Recovery failed - retry restart (#" +
                              std::to_wstring(etwRecoveryRetryCount_) + L")");
                    RestartETW();
                    break;

                case engine_logic::EtwRecoveryStep::FallBackToDegraded:
                    if (in.fromDegraded) {
                        // The next retry is ETW_DEGRADED_RETRY_INTERVAL_MS after this attempt
                        LOG_ALERT(L"ETW: Retry from DEGRADED_ETW failed");
                    } else {
                        LOG_ALERT(L"ETW: Recovery failed twice (retryCount=" +
                                  std::to_wstring(etwRecoveryRetryCount_ + 1) +
                                  L") - transitioning to DEGRADED_ETW");
                    }
                    // ★ etwState_ / operationMode_ は必ず同時更新する
                    etwState_              = EtwState::DEGRADED;
                    operationMode_         = OperationMode::DEGRADED_ETW;
                    etwRecoveryRetryCount_ = 0;
                    break;

                case engine_logic::EtwRecoveryStep::AssumeHealthy:
                    // 対象プロセス消滅 → 誤降格防止のため HEALTHY に戻す
                    etwState_ = EtwState::HEALTHY;
                    break;

                case engine_logic::EtwRecoveryStep::RetryWithLegacySession:
                    // Before restarting again or giving up, the legacy session settings (for
                    // good). The retry count is kept: the usual rules follow if this fails too.
                    LOG_ALERT(L"ETW: Recovery failed with the low-latency session settings"
                              L" - restarting with the legacy settings");
                    processMonitor_.UseLegacySession();
                    RestartETW();
                    break;

                case engine_logic::EtwRecoveryStep::Wait:
                    // 確認ウィンドウ内、待機継続
                    break;
            }
        } else {
            // ── Phase B: 障害検知・再起動トリガー ─────────────────────────────────
            // A low-latency session that does not receive, or keeps losing real-time buffers, goes
            // back to the legacy settings first (no stall restart in the same pass).
            const bool switchedToLegacy = operationMode_ == OperationMode::NORMAL &&
                                          !processMonitor_.UsesLegacySession() &&
                                          CheckLowLatencyEtwSession(now);

            bool hotStall = (currentEvents >= ETW_MIN_EVENTS_FOR_CHECK &&
                             currentEvents == lastEtwEventCount_);

            // ★ now - lastXxx 差分は unsigned wrap-safe（GetTickCount64 は単調増加）
            ULONGLONG etwAge = (lastEtwRestartTime_ > 0)
                ? (now - lastEtwRestartTime_)
                : (now - startTime_);
            bool coldDead = (currentEvents == 0 && etwAge >= ETW_COLD_DEAD_THRESHOLD_MS);

            if (!switchedToLegacy && lastEtwStallCheckTime_ > 0 &&
                operationMode_ == OperationMode::NORMAL &&
                (hotStall || coldDead) &&
                (now - lastEtwRestartTime_) >= ETW_RESTART_COOLDOWN_MS &&
                HasAnyTargetRunning()) {

                ULONGLONG ageSeconds = etwAge / 1000;
                if (coldDead) {
                    LOG_ALERT(L"ETW: Cold-dead detected (count=0, age=" +
                              std::to_wstring(ageSeconds) + L"s) - forcing restart");
                } else {
                    LOG_ALERT(L"ETW: Event stall detected (count=" +
                              std::to_wstring(currentEvents) + L", age=" +
                              std::to_wstring(ageSeconds) + L"s) - forcing restart");
                }
                RestartETW();
            }
        }

        lastEtwStallCheckTime_ = now;
        lastEtwEventCount_     = currentEvents;
    }

    // DEGRADED_ETW: try ETW again every ETW_DEGRADED_RETRY_INTERVAL_MS (from the last attempt,
    // or from the engine start when ETW never started). No privilege to start a session
    // (ERROR_ACCESS_DENIED) is permanent and never retried. A successful restart leaves the
    // mode DEGRADED_ETW; Phase A switches it to NORMAL once events are confirmed.
    if (operationMode_ == OperationMode::DEGRADED_ETW &&
        etwState_ != EtwState::VERIFYING_RECOVERY) {
        const ULONGLONG base = (lastEtwRestartTime_ > 0) ? lastEtwRestartTime_ : startTime_;
        const bool permanent = (processMonitor_.LastStartStatus() == ERROR_ACCESS_DENIED);
        if (engine_logic::ShouldRetryEtwFromDegraded(now, base, ETW_DEGRADED_RETRY_INTERVAL_MS,
                                                     permanent)) {
            LOG_ALERT(L"ETW: Retrying from DEGRADED_ETW");
            etwRecoveryRetryCount_ = 0;
            RestartETW();  // success: etwState_ = VERIFYING_RECOVERY; failure: stays DEGRADED
        }
    }

    // §9.18 #2: 周期 InitialScan（NORMAL モードで 20 秒毎に発火）
    // ETW silent drop / cold-dead 中の新規 Chrome プロセス取りこぼしを補正。
    // EcoQoS 検知遅延上限を ETW 状態によらず 20s に抑制する。
    // DEGRADED_ETW モードは InitialScanForDegradedMode (20s 周期) があるため対象外。
    if (operationMode_ == OperationMode::NORMAL &&
        now - lastFullScanTime_ >= PERIODIC_FULL_SCAN_INTERVAL) {
        InitialScan();
        lastFullScanTime_ = now;
    }

    // DEGRADED_ETW mode fallback scan (every 30s)
    if (operationMode_ == OperationMode::DEGRADED_ETW) {
        if (now - lastDegradedScanTime_ >= DEGRADED_SCAN_INTERVAL) {
            InitialScanForDegradedMode();
            lastDegradedScanTime_ = now;
        }
    }

    // Process liveness check (every 60s) - detect zombie TrackedProcess entries
    // When OpenProcess(SYNCHRONIZE) fails in ApplyOptimization, no exit callback is registered.
    // These entries become zombies when the process exits. This scan detects and removes them.
    if (now - lastProcessLivenessCheck_ >= LIVENESS_CHECK_INTERVAL) {
        std::vector<DWORD> zombiePids;
        {
            CSLockGuard lock(trackedCs_);
            for (const auto& [pid, tp] : trackedProcesses_) {
                // Only check entries without a wait handle (no exit notification registered)
                if (tp->waitHandle != nullptr) continue;

                // Check if process is still alive
                HANDLE hProbe = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (hProbe) {
                    DWORD exitCode = 0;
                    bool exited = GetExitCodeProcess(hProbe, &exitCode) && exitCode != STILL_ACTIVE;
                    CloseHandle(hProbe);
                    if (exited) {
                        zombiePids.push_back(pid);
                    }
                } else {
                    // Cannot open process - it has exited
                    zombiePids.push_back(pid);
                }
            }
        }

        if (!zombiePids.empty()) {
            // Use pendingRemovalPids_ to safely remove via the normal path
            bool wasEmpty;
            {
                CSLockGuard lock(pendingRemovalCs_);
                wasEmpty = pendingRemovalPids_.empty();
                for (DWORD pid : zombiePids) {
                    pendingRemovalPids_.push(pid);
                }
            }
            if (wasEmpty) {
                SetEvent(hWakeupEvent_);
            }

            wchar_t logBuf[128];
            swprintf_s(logBuf, L"[LIVENESS] Detected %zu zombie entries - queued for removal",
                       zombiePids.size());
            LOG_DEBUG(logBuf);
        }
        lastProcessLivenessCheck_ = now;
    }

    // errorLogSuppression_ TTL cleanup (every 60s)
    if (now - lastSuppressionCleanup_ >= SUPPRESSION_CLEANUP_INTERVAL) {
        CSLockGuard lock(trackedCs_);
        const size_t before = errorLogSuppression_.size();
        for (auto it = errorLogSuppression_.begin(); it != errorLogSuppression_.end(); ) {
            if (now - it->second > SUPPRESSION_TTL) {
                it = errorLogSuppression_.erase(it);
            } else {
                ++it;
            }
        }
        // Emergency size cap: oldest-first eviction (clear() would cause log storm)
        while (errorLogSuppression_.size() > SUPPRESSION_MAX_SIZE) {
            errorLogSuppression_.erase(errorLogSuppression_.begin());
        }
        if (errorLogSuppression_.size() != before) {
            wchar_t buf[80];
            swprintf_s(buf, L"[MAINT] errSup: %zu -> %zu", before, errorLogSuppression_.size());
            LOG_DEBUG(buf);
        }
        lastSuppressionCleanup_ = now;
    }

    // Stats logging (every 60s)
    if (now - lastStatsLogTime_ >= STATS_LOG_INTERVAL) {
        size_t count = GetActiveProcessCount();
        size_t aggressiveCount = 0, stableCount = 0, persistentCount = 0;
        {
            CSLockGuard lock(trackedCs_);
            for (const auto& [pid, tp] : trackedProcesses_) {
                switch (tp->phase) {
                    case ProcessPhase::AGGRESSIVE: aggressiveCount++; break;
                    case ProcessPhase::STABLE: stableCount++; break;
                    case ProcessPhase::PERSISTENT: persistentCount++; break;
                }
            }
        }
        if (count > 0 && (aggressiveCount > 0 || persistentCount > 0)) {
            uint32_t enfTotal = enforceCount_.load(std::memory_order_relaxed);
            uint32_t enfOk = enforceSuccessCount_.load(std::memory_order_relaxed);
            uint32_t enfFail = enforceFailCount_.load(std::memory_order_relaxed);
            uint32_t enfMaxUs = enforceLatencyMaxUs_.load(std::memory_order_relaxed);
            uint32_t enfAvgUs = (enfTotal > 0)
                ? static_cast<uint32_t>(enforceLatencySumUs_.load(std::memory_order_relaxed) / enfTotal)
                : 0;

            wchar_t statsBuf[512];
            swprintf_s(statsBuf,
                L"Stats: %zu tracked (A:%zu S:%zu P:%zu), viol=%u, "
                L"wakeup(cfg:%u sn:%u enf:%u exit:%u), persist(apply:%u skip:%u), "
                L"enforce(total:%u ok:%u fail:%u avg:%uus max:%uus)",
                count, aggressiveCount, stableCount, persistentCount,
                totalViolations_.load(),
                wakeupConfigChange_.load(), wakeupSafetyNet_.load(),
                wakeupEnforcementRequest_.load(), wakeupProcessExit_.load(),
                persistentEnforceApplied_.load(), persistentEnforceSkipped_.load(),
                enfTotal, enfOk, enfFail, enfAvgUs, enfMaxUs);
            LOG_DEBUG(statsBuf);

            // PERSISTENT list: only built when DEBUG output is on, and length-bounded by
            // FormatPersistentList (a fixed buffer with swprintf_s ended the process once the
            // names no longer fit).
            if (persistentCount > 0 &&
                LightweightLogger::Instance().IsEnabled() &&
                LightweightLogger::Instance().GetLogLevel() >= LogLevel::LOG_DEBUG) {
                std::vector<std::pair<std::wstring, uint32_t>> items;
                {
                    CSLockGuard lock2(trackedCs_);
                    for (const auto& [p, t] : trackedProcesses_) {
                        if (t->phase == ProcessPhase::PERSISTENT) {
                            items.emplace_back(t->name, static_cast<uint32_t>(p));
                        }
                    }
                }
                constexpr size_t kPersistentListMaxChars = 511;   // same as the former 512-char buffer
                LOG_DEBUG(engine_logic::FormatPersistentList(items, kPersistentListMaxChars));
            }
        }
        // The checks of priority changes (cumulative), in every phase: also while all are STABLE
        if (count > 0) {
            wchar_t prioBuf[512];   // 13 counters of up to 20 digits and the labels
            swprintf_s(prioBuf,
                       L"Stats: prio(ev:%llu on:%llu thr:%llu noq:%llu setf:%llu re:%llu reOn:%llu "
                       L"drop:%llu rescue:%llu efail:%llu held:%llu dedup:%u list:%zu)",
                       prioEvents_.load(std::memory_order_relaxed),
                       prioOn_.load(std::memory_order_relaxed),
                       prioThreadCleared_.load(std::memory_order_relaxed),
                       prioQueryFailed_.load(std::memory_order_relaxed),
                       prioSetFailed_.load(std::memory_order_relaxed),
                       prioRechecks_.load(std::memory_order_relaxed),
                       prioRecheckFound_.load(std::memory_order_relaxed),
                       prioRecheckDropped_.load(std::memory_order_relaxed),
                       prioRescued_.load(std::memory_order_relaxed),
                       prioEnforceFailed_.load(std::memory_order_relaxed),
                       prioEnforceHeld_.load(std::memory_order_relaxed),
                       prioDeduped_.load(std::memory_order_relaxed),
                       priorityRechecks_.size());
            LOG_DEBUG(prioBuf);
        }
        lastStatsLogTime_ = now;
    }

    // --- Leak diagnostics (interval: DIAG_LOG_INTERVAL_MS — 30s Debug / 120s Release) ---
    if (now - lastDiagLogTime_ >= DIAG_LOG_INTERVAL_MS) {
        size_t trackedSz   = 0;
        size_t watchMapSz  = 0;
        size_t deferCtxCnt = 0;
        size_t errSupSz    = 0;
        {
            CSLockGuard lock(trackedCs_);
            trackedSz  = trackedProcesses_.size();
            watchMapSz = waitContexts_.size();
            for (const auto& [pid, tp] : trackedProcesses_) {
                if (tp->deferredTimerContext != nullptr) ++deferCtxCnt;
            }
            errSupSz = errorLogSuppression_.size();
        }

        DWORD handleCount = 0;
        if (!GetProcessHandleCount(GetCurrentProcess(), &handleCount)) {
            handleCount = 0;
        }

        uint64_t regCnt    = waitRegisterCount_.load(std::memory_order_relaxed);
        uint64_t unregCnt  = waitUnregisterCount_.load(std::memory_order_relaxed);
        uint64_t unregFail = waitUnregisterFailures_.load(std::memory_order_relaxed);
        int64_t  waitDelta = static_cast<int64_t>(regCnt) - static_cast<int64_t>(unregCnt);

        // §9.18 #3: etwEvents（累計）を DIAG 出力に追加
        // ETW silent drop / stall 状態の後追い検証を可能にする。判定ロジックには使わない。
        uint32_t  etwEvents   = processMonitor_.GetEventCount();
        uint32_t  etwLostNow  = processMonitor_.GetLostEventCount();
        uint32_t  etwLostDelta = etwLostNow - lastDiagLostCount_;
        lastDiagLostCount_ = etwLostNow;
        ULONGLONG lastEvtMs = processMonitor_.GetLastEventTime();
        // etwAge=never disambiguates "no event ever received" from "event just
        // arrived (age=0ms)". Numeric value ms-resolved when at least one event
        // has been seen.
        wchar_t etwAgeBuf[24];
        if (lastEvtMs == 0) {
            wcscpy_s(etwAgeBuf, L"never");
        } else if (now >= lastEvtMs) {
            swprintf_s(etwAgeBuf, L"%llums", now - lastEvtMs);
        } else {
            // Defensive: GetTickCount64 is monotonic, so this is unreachable in
            // practice. Cheaper than asserting in a hot log path.
            wcscpy_s(etwAgeBuf, L"skew");
        }
        const wchar_t* modeStr = (operationMode_ == OperationMode::NORMAL)
                                 ? L"NORMAL" : L"DEGRADED_ETW";

        wchar_t diagBuf[480];
        swprintf_s(diagBuf,
            L"[DIAG] wait(reg:%llu unreg:%llu fail:%llu delta:%lld) "
            L"tracked=%zu watchMap=%zu deferCtx=%zu errSup=%zu handles=%u "
            L"etwEvents=%u etwLost=%u etwAge=%s mode=%s twFallback=%u prioEv=%u prioLow=%u",
            regCnt, unregCnt, unregFail, waitDelta,
            trackedSz, watchMapSz, deferCtxCnt, errSupSz, handleCount,
            etwEvents, etwLostDelta, etwAgeBuf, modeStr,
            threadWalkFallbackCount_.load(std::memory_order_relaxed),
            processMonitor_.GetPriorityEventCount(), processMonitor_.GetPriorityLoweredCount());
        LOG_DEBUG(diagBuf);

        lastDiagLogTime_ = now;
    }

    // §9.14-H: Queue + memory counters (60s cadence, piggybacks on DIAG_LOG_INTERVAL_MS)
    if (now - lastStatsLogTime_ < 1000) {  // Only emit if stats log just fired this tick (avoid double-log storm)
        // No-op: combined with stats above
    }
    {
        static ULONGLONG lastQueueDiagTime = 0;
        if (now - lastQueueDiagTime >= 60000) {
            lastQueueDiagTime = now;
            size_t critSz = 0, nonCritSz = 0;
            {
                CSLockGuard lock(queueCs_);
                critSz    = criticalQueue_.size();
                nonCritSz = nonCriticalQueue_.size();
            }
            wchar_t qBuf[320];
            swprintf_s(qBuf,
                L"[DIAG] crit=%zu nc=%zu pending=%d drop=%u critDrop=%u critEvict=%u recovered=%u "
                L"deferredRequeued=%u tracked=%zu",
                critSz, nonCritSz,
                RegistryPolicyManager::Instance().GetPendingQueueSize(),
                enforcementDropCount_.load(std::memory_order_relaxed),
                criticalDropCount_.load(std::memory_order_relaxed),
                criticalEvictCount_.load(std::memory_order_relaxed),
                safetyRecoveredCount_.load(std::memory_order_relaxed),
                deferredRecoveredCount_.load(std::memory_order_relaxed),
                GetActiveProcessCount());
            LOG_DEBUG(qBuf);
        }
    }

    // [MEM] memory diagnostics (10s warmup / 60s steady)
    {
        ULONGLONG memInterval = (now - startTime_ < MEM_LOG_WARMUP_MS)
            ? MEM_LOG_INTERVAL_SHORT : MEM_LOG_INTERVAL_LONG;

        if (now - lastMemLogTime_ >= memInterval) {
            PROCESS_MEMORY_COUNTERS_EX pmc = {};
            pmc.cb = sizeof(pmc);
            DWORD handleCount = 0;
            bool pmcOk = GetProcessMemoryInfo(GetCurrentProcess(),
                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)) != FALSE;
            bool hcOk = GetProcessHandleCount(GetCurrentProcess(), &handleCount) != FALSE;
            (void)pmcOk; (void)hcOk;

            // コンテナサイズ（短時間ロック）
            size_t policySz = 0;
            size_t errSupSz = 0;
            {
                CSLockGuard lock(policySetCs_);
                policySz = policyCacheMap_.size();
            }
            {
                CSLockGuard lock(trackedCs_);
                errSupSz = errorLogSuppression_.size();
            }

            wchar_t memBuf[256];
            swprintf_s(memBuf,
                L"[MEM] pid=%u priv=%zu rss=%zu commit=%zu handles=%u policy=%zu errSup=%zu",
                GetCurrentProcessId(),
                pmc.PrivateUsage,
                pmc.WorkingSetSize,
                pmc.PagefileUsage,
                handleCount,
                policySz,
                errSupSz);
            LOG_DEBUG(memBuf);
            lastMemLogTime_ = now;
        }
    }

    // Measurement trace only (UNLEAF_PERF_TRACE): thread CPU times, ETW events by id, delivery delays
    PERF_ONLY(perf::Periodic(now, processMonitor_.GetLostEventCount());)
}

// === v6.0 Enhanced Pulse Enforcement with NtSetInformationProcess ===

bool EngineCore::PulseEnforceV6(HANDLE hProcess, DWORD pid, bool isIntensive) {
    // Multi-layer defense strategy:
    // Layer 1: Registry policy (configured targets only, not their children - handled in ApplyOptimization)
    // Layer 2: NtSetInformationProcess (low-level, more resistant to OS override) - Win11 only
    // Layer 3: SetProcessInformation (fallback / Win10 primary)
    // Layer 4: Priority class enforcement
    // Layer 5: Thread-level throttling (INTENSIVE mode only)

    // Enforcement telemetry: start timing
    LARGE_INTEGER qpcStart, qpcEnd, qpcFreq;
    QueryPerformanceCounter(&qpcStart);
    QueryPerformanceFrequency(&qpcFreq);
    PERF_ONLY(perf::EnforceBegin();)

    // Step 1: Exit background mode (unconditional)
    SetPriorityClass(hProcess, PROCESS_MODE_BACKGROUND_END);

    bool ecoQoSSuccess = false;

    // Determine control mask based on Windows version
    // IGNORE_TIMER (0x4) is Windows 11 specific - causes errors on Windows 10
    ULONG controlMask = UNLEAF_THROTTLE_EXECUTION_SPEED;
    if (winVersion_.isWindows11OrLater) {
        controlMask |= UNLEAF_THROTTLE_IGNORE_TIMER;
    }

    // Step 2: Try NtSetInformationProcess first (Windows 11+ only)
    if (winVersion_.isWindows11OrLater && ntApiAvailable_ && pfnNtSetInformationProcess_) {
        UnleafThrottleState state;
        state.Version = UNLEAF_THROTTLE_VERSION;
        state.ControlMask = controlMask;
        state.StateMask = 0;  // Force OFF

        NTSTATUS status = pfnNtSetInformationProcess_(
            hProcess,
            NT_PROCESS_POWER_THROTTLING_STATE,
            &state,
            sizeof(state)
        );

        if (status == STATUS_SUCCESS) {
            ntApiSuccessCount_.fetch_add(1, std::memory_order_relaxed);
            ecoQoSSuccess = true;
        } else {
            ntApiFailCount_.fetch_add(1, std::memory_order_relaxed);
            // Fall through to SetProcessInformation
        }
    }

    // Step 3: SetProcessInformation (primary path for Win10, fallback for Win11)
    // The error code is taken right after the call: Steps 4-5 overwrite the last error
    // (the thread walk ends with ERROR_NO_MORE_FILES).
    DWORD enforceError = ERROR_SUCCESS;
    if (!ecoQoSSuccess) {
        const ThrottleResult r = SetProcessThrottleOff(hProcess, controlMask);
        ecoQoSSuccess = r.ok;
        enforceError  = r.error;
    }
    PERF_ONLY(perf::ProcessCleared(ecoQoSSuccess);)

    // Step 4: Set HIGH priority (unconditional - critical for OS resistance)
    // Even if EcoQoS control failed, priority helps prevent OS auto-EcoQoS
    SetPriorityClass(hProcess, UNLEAF_TARGET_PRIORITY);

    // Step 5: Thread throttling (INTENSIVE phase only)
    if (isIntensive) {
        PERF_ONLY(perf::WalkBegin();)
        const int walkedThreads = DisableThreadThrottling(pid, true);
        PERF_ONLY(perf::WalkEnd(walkedThreads);)
        (void)walkedThreads;
    }

    // Error handling
    if (!ecoQoSSuccess) {
        HandleEnforceError(hProcess, pid, enforceError);

        // Enforcement telemetry: record latency and failure
        QueryPerformanceCounter(&qpcEnd);
        uint64_t elapsedUs = ((qpcEnd.QuadPart - qpcStart.QuadPart) * 1000000ULL) / qpcFreq.QuadPart;
        enforceLatencySumUs_.fetch_add(elapsedUs, std::memory_order_relaxed);
        enforceCount_.fetch_add(1, std::memory_order_relaxed);
        uint32_t elapsed32 = static_cast<uint32_t>((std::min)(elapsedUs, static_cast<uint64_t>(UINT32_MAX)));
        uint32_t prevMax = enforceLatencyMaxUs_.load(std::memory_order_relaxed);
        while (elapsed32 > prevMax &&
               !enforceLatencyMaxUs_.compare_exchange_weak(prevMax, elapsed32, std::memory_order_relaxed)) {}
        enforceFailCount_.fetch_add(1, std::memory_order_relaxed);
        PERF_ONLY(perf::EnforceEnd(pid, false);)

        return false;
    }

    // Enforcement telemetry: record latency and success
    QueryPerformanceCounter(&qpcEnd);
    uint64_t elapsedUs = ((qpcEnd.QuadPart - qpcStart.QuadPart) * 1000000ULL) / qpcFreq.QuadPart;
    enforceLatencySumUs_.fetch_add(elapsedUs, std::memory_order_relaxed);
    enforceCount_.fetch_add(1, std::memory_order_relaxed);
    uint32_t elapsed32 = static_cast<uint32_t>((std::min)(elapsedUs, static_cast<uint64_t>(UINT32_MAX)));
    uint32_t prevMax = enforceLatencyMaxUs_.load(std::memory_order_relaxed);
    while (elapsed32 > prevMax &&
           !enforceLatencyMaxUs_.compare_exchange_weak(prevMax, elapsed32, std::memory_order_relaxed)) {}
    enforceSuccessCount_.fetch_add(1, std::memory_order_relaxed);

    // Record last enforcement timestamp (Unix Epoch milliseconds)
    {
        auto now = std::chrono::system_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        lastEnforceTimeMs_.store(static_cast<uint64_t>(ms), std::memory_order_relaxed);
    }
    PERF_ONLY(perf::EnforceEnd(pid, true);)

    return true;
}

// === v7.0 EcoQoS State Check ===

bool EngineCore::IsEcoQoSEnabled(HANDLE hProcess) const {
    UnleafThrottleState state = {};
    state.Version = UNLEAF_THROTTLE_VERSION;

    // Try NtQueryInformationProcess first (if available)
    if (ntApiAvailable_ && pfnNtQueryInformationProcess_) {
        ULONG returnLength = 0;
        NTSTATUS status = pfnNtQueryInformationProcess_(
            hProcess,
            NT_PROCESS_POWER_THROTTLING_STATE,
            &state,
            sizeof(state),
            &returnLength
        );
        if (status == STATUS_SUCCESS) {
            return (state.StateMask & UNLEAF_THROTTLE_EXECUTION_SPEED) != 0;
        }
    }

    // Fallback to GetProcessInformation
    BOOL result = GetProcessInformation(
        hProcess,
        static_cast<PROCESS_INFORMATION_CLASS>(UNLEAF_PROCESS_POWER_THROTTLING),
        &state,
        sizeof(state)
    );
    if (result) {
        return (state.StateMask & UNLEAF_THROTTLE_EXECUTION_SPEED) != 0;
    }

    return false;  // Unable to determine, assume not enabled
}

// Cached version: avoids repeated NtQueryInformationProcess during thread burst
bool EngineCore::IsEcoQoSEnabledCached(TrackedProcess& tp, ULONGLONG now) {
    if (engine_logic::IsCacheValid(tp.ecoQosCached,
            static_cast<uint64_t>(now),
            static_cast<uint64_t>(tp.ecoQosCacheTime),
            static_cast<uint64_t>(ECOQOS_CACHE_DURATION))) {
        return tp.ecoQosCachedValue;
    }
    const uint64_t queuedBefore = enqueueSeq_.load();  // requests queued up to here come before the read
    bool result = IsEcoQoSEnabled(tp.processHandle.get());
    tp.ecoQosCached = true;
    tp.ecoQosCacheQueueSeq = queuedBefore;
    tp.ecoQosCachedValue = result;
    tp.ecoQosCacheTime = now;
    return result;
}

// === Registry Policy Application ===

bool EngineCore::ApplyRegistryPolicy(const std::wstring& exePath, const std::wstring& exeName) {
    UNLEAF_ASSERT_CANONICAL(exePath);

    // LRU cache check with registry validation
    {
        CSLockGuard lock(policySetCs_);
        auto it = policyCacheMap_.find(exePath);
        if (it != policyCacheMap_.end()) {
            if (RegistryPolicyManager::Instance().IsPolicyValid(exePath)) {
                policyCacheLru_.splice(policyCacheLru_.begin(), policyCacheLru_, it->second);
                return true;
            } else {
                policyCacheLru_.erase(it->second);
                policyCacheMap_.erase(it);
                LOG_DEBUG(L"[POLICY] LRU invalidated due to external drift: " + exePath);
            }
        }
    }

    bool success = RegistryPolicyManager::Instance().ApplyPolicy(exeName, exePath);

    if (success) {
        CSLockGuard lock(policySetCs_);
        // Evict LRU if at capacity
        if (policyCacheMap_.size() >= POLICY_CACHE_MAX_SIZE) {
            auto& oldest = policyCacheLru_.back();
            policyCacheMap_.erase(oldest);
            policyCacheLru_.pop_back();
        }
        policyCacheLru_.push_front(exePath);
        policyCacheMap_[exePath] = policyCacheLru_.begin();
        policyApplyCount_.fetch_add(1, std::memory_order_relaxed);

        wchar_t logBuf[256];
        _snwprintf_s(logBuf, _TRUNCATE, L"[REGISTRY] Policy applied for: %s", exeName.c_str());
        LOG_DEBUG(logBuf);
    }

    return success;
}

// === Stateless Pulse Enforcement (fallback) ===

bool EngineCore::PulseEnforce(HANDLE hProcess, DWORD pid, bool isIntensive) {
    // Zero-Trust: Never check current state - always force desired state

    // Step 1: Exit background mode (unconditional)
    SetPriorityClass(hProcess, PROCESS_MODE_BACKGROUND_END);

    // Step 2: Force EcoQoS OFF (no Get, only Set). The error code is taken right after the
    // call, before Steps 3-4 overwrite the last error.
    const ThrottleResult eco = SetProcessThrottleOff(hProcess,
        UNLEAF_THROTTLE_EXECUTION_SPEED | UNLEAF_THROTTLE_IGNORE_TIMER);

    // Step 3: Set HIGH priority (unconditional - critical for OS resistance)
    // Even if SetProcessInformation fails (e.g. Chrome sandbox),
    // setting HIGH_PRIORITY_CLASS prevents OS from reapplying EcoQoS
    SetPriorityClass(hProcess, UNLEAF_TARGET_PRIORITY);

    // Step 4: Thread throttling (INTENSIVE phase only - more expensive operation)
    if (isIntensive) {
        DisableThreadThrottling(pid, false);
    }

    // Handle errors after priority has been set
    if (!eco.ok) {
        HandleEnforceError(hProcess, pid, eco.error);
        return false;
    }

    return true;
}

// Thread-level throttling off and priority boost for the threads of `pid` (A5). The threads come from
// the process's own list (NtGetNextThread), not from a PC-wide snapshot, which cost ~30 ms per call
// with ~6,000 threads on the PC; the snapshot is kept as the fallback. Every caller (PulseEnforceV6,
// PulseEnforce) holds a handle to the process, so its pid cannot be reused meanwhile.
int EngineCore::DisableThreadThrottling(DWORD pid, bool aggressive) {
    const ThreadWalkResult r = DisableThreadThrottlingForProcess(pid, aggressive);
    if (r.method == ThreadWalkMethod::Toolhelp) {
        threadWalkFallbackCount_.fetch_add(1, std::memory_order_relaxed);
    }
    return r.threads;
}

void EngineCore::UpdateEnforceState(DWORD pid, ULONGLONG now, bool success) {
    CSLockGuard lock(trackedCs_);
    auto it = trackedProcesses_.find(pid);
    if (it == trackedProcesses_.end()) return;

    auto& tp = it->second;
    tp->lastCheckTime = now;

    if (success) {
        tp->consecutiveFailures = 0;
    }
}

void EngineCore::SetProcessPhase(DWORD pid, ProcessPhase phase) {
    CSLockGuard lock(trackedCs_);
    auto it = trackedProcesses_.find(pid);
    if (it != trackedProcesses_.end()) {
        it->second->phase = phase;
        it->second->phaseStartTime = GetTickCount64();
    }
}

// === Self-Healing Error Handling ===

void EngineCore::HandleEnforceError(HANDLE hProcess, DWORD pid, DWORD error) {
    totalRetries_.fetch_add(1, std::memory_order_relaxed);

    // Error-code-specific counters (always increment, independent of log suppression)
    if (error == ERROR_ACCESS_DENIED) error5Count_.fetch_add(1);
    else if (error == ERROR_INVALID_PARAMETER) error87Count_.fetch_add(1);

    // Check if process is still alive before retrying
    DWORD exitCode = 0;
    bool processAlive = (hProcess && GetExitCodeProcess(hProcess, &exitCode) && exitCode == STILL_ACTIVE);

    CSLockGuard lock(trackedCs_);
    auto it = trackedProcesses_.find(pid);
    if (it == trackedProcesses_.end()) return;

    auto& tp = it->second;
    tp->consecutiveFailures++;
    tp->lastErrorCode = error;

    // Error log suppression (same PID × error code within 60s window)
    auto suppressKey = std::make_pair(pid, error);
    bool shouldLog = true;
    ULONGLONG now = GetTickCount64();
    auto suppIt = errorLogSuppression_.find(suppressKey);
    if (suppIt != errorLogSuppression_.end() && now - suppIt->second < ERROR_LOG_SUPPRESS_MS) {
        shouldLog = false;
    } else {
        errorLogSuppression_[suppressKey] = now;
        // §9.14-G: Immediate size cap — oldest-first eviction on insert to bound map growth.
        // errorLogSuppression_ は std::map<pair<DWORD,DWORD>, ULONGLONG>（順序付き）
        // erase(begin()) は最小キー（最古 PID+errorCode ペア）を O(log N) で削除
        while (errorLogSuppression_.size() > SUPPRESSION_MAX_SIZE / 2)
            errorLogSuppression_.erase(errorLogSuppression_.begin());
    }

    // If process has exited, cleanup immediately (no retry)
    if (!processAlive) {
        if (shouldLog) {
            wchar_t logBuf[256];
            _snwprintf_s(logBuf, _TRUNCATE, L"[CLEANUP] %s (PID:%lu) process exited (exitCode=%lu)",
                       tp->name.c_str(), pid, exitCode);
            LOG_DEBUG(logBuf);
        }
        tp->processHandle.reset();
        return;
    }

    // The process is alive: it stays tracked and keeps its handle whatever the error.
    // There is no retry schedule; the next regular enforcement (ETW event, timer, Safety Net)
    // tries again. Resetting the handle here would end the protection of a live process until
    // it exits (enforcement skips a tracked process without a handle, and nothing reopens it).
    if (shouldLog) {
        const uint32_t giveUpAfter = (error == ERROR_ACCESS_DENIED) ? 2u : MAX_RETRY_COUNT;
        if (tp->consecutiveFailures > giveUpAfter) {
            wchar_t logBuf[256];
            if (error == ERROR_ACCESS_DENIED) {
                _snwprintf_s(logBuf, _TRUNCATE, L"[GIVE_UP] %s (PID:%lu) access denied - giving up after 2 retries",
                           tp->name.c_str(), pid);
            } else {
                _snwprintf_s(logBuf, _TRUNCATE, L"[GIVE_UP] %s (PID:%lu) error=%lu - max retries reached",
                           tp->name.c_str(), pid, error);
            }
            LOG_DEBUG(logBuf);
        }
    }
}

// Dead code as of v1.1.5 — no callers exist.
// Preserved in case handle-reopen logic is needed in future.
// Do NOT call without reviewing the UnregisterWaitEx / waitProcessHandle ordering.
bool EngineCore::ReopenProcessHandle(DWORD pid) {
    totalHandleReopen_.fetch_add(1, std::memory_order_relaxed);

    HANDLE hProcess = OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION,
        FALSE, pid);

    if (!hProcess) return false;

    HANDLE oldWaitHandle = nullptr;
    WaitCallbackContext* oldContext = nullptr;
    ScopedHandle oldWaitProcessHandle;  // moved out; closed after UnregisterWaitEx (MSDN compliance)

    {
        CSLockGuard lock(trackedCs_);
        auto it = trackedProcesses_.find(pid);
        if (it == trackedProcesses_.end()) {
            CloseHandle(hProcess);
            return false;
        }

        auto& tp = it->second;

        // Collect old wait handle for out-of-lock cleanup
        if (tp->waitHandle) {
            oldWaitHandle = tp->waitHandle;
            tp->waitHandle = nullptr;
        }
        // Move SYNCHRONIZE handle out instead of closing here.
        // MSDN: closing hObject while wait is still pending is undefined behaviour.
        // oldWaitProcessHandle is closed after UnregisterWaitEx returns below.
        oldWaitProcessHandle = std::move(tp->waitProcessHandle);

        // Free old context
        auto oldCtxIt = waitContexts_.find(pid);
        if (oldCtxIt != waitContexts_.end()) {
            oldContext = oldCtxIt->second;
            waitContexts_.erase(oldCtxIt);
        }

        // Replace handle
        tp->processHandle = MakeScopedHandle(hProcess);
        tp->consecutiveFailures = 0;

        // Re-register wait callback with separate SYNCHRONIZE handle
        HANDLE hWaitProcess = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (hWaitProcess) {
            auto context = new WaitCallbackContext{this, pid, it->second};
            HANDLE waitHandle = nullptr;

            if (RegisterWaitForSingleObject(
                    &waitHandle,
                    hWaitProcess,
                    OnProcessExit,
                    context,
                    INFINITE,
                    WT_EXECUTEONLYONCE)) {
                tp->waitHandle = waitHandle;
                tp->waitProcessHandle = MakeScopedHandle(hWaitProcess);
                waitContexts_[pid] = context;
                waitRegisterCount_.fetch_add(1, std::memory_order_relaxed);
            } else {
                delete context;
                CloseHandle(hWaitProcess);
            }
        }
    }

    // Unregister old wait outside lock (blocks until callback completes)
    if (oldWaitHandle) {
        if (!UnregisterWaitEx(oldWaitHandle, INVALID_HANDLE_VALUE)) {
            shutdownWarnings_.fetch_add(1);
            waitUnregisterFailures_.fetch_add(1, std::memory_order_relaxed);
        } else {
            waitUnregisterCount_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // Close old SYNCHRONIZE handle after wait is cancelled/completed (MSDN compliance).
    oldWaitProcessHandle.reset();
    delete oldContext;

    wchar_t logBuf[64];
    swprintf_s(logBuf, L"Engine: Reopened handle for PID %lu", pid);
    LOG_DEBUG(logBuf);
    return true;
}

void EngineCore::UpdatePhase(DWORD pid, ULONGLONG now) {
    CSLockGuard lock(trackedCs_);
    auto it = trackedProcesses_.find(pid);
    if (it == trackedProcesses_.end()) return;

    auto& tp = it->second;
    tp->lastCheckTime = now;
}

// === Process Management ===

// InitialScanForDegradedMode is used only in DEGRADED_ETW mode as fallback

void EngineCore::InitialScanForDegradedMode() {
    // DEGRADED_ETW mode fallback: scan all processes
    // This is only called when ETW is unavailable
    PERF_ONLY(perf::ScanBegin(L"degraded");)
    std::vector<ListedProcess> processes;
    if (ListProcesses(processes) == ProcessListMethod::None) return;
    PERF_ONLY(perf::ScanMark(perf::kScanSnapshot);)

    std::set<std::wstring> localNameTargets;
    std::set<std::wstring> localPathTargets;
    std::set<std::wstring> localPathFileNames;
    std::set<std::wstring> localPathAliasNames;
    bool pathTargetsActive = false;
    {
        CSLockGuard lock(targetCs_);
        localNameTargets    = targetNameSet_;
        localPathTargets    = targetPathSet_;
        localPathFileNames  = pathTargetFileNames_;
        localPathAliasNames = pathTargetAliasNames_;
        pathTargetsActive   = !localPathTargets.empty();
    }
    // Pre-filter of the path check: a registered file name, or the name of a real file a registered
    // link points to (the exact path match below decides)
    auto maybePathTarget = [&](const std::wstring& lowerName) {
        return localPathFileNames.count(lowerName) > 0 || localPathAliasNames.count(lowerName) > 0;
    };

    PERF_ONLY(size_t perfProcesses = 0;)

    for (const ListedProcess& entry : processes) {
        PERF_ONLY(++perfProcesses;)
        DWORD pid = entry.pid;
        const std::wstring& name = entry.name;
        DWORD parentPid = entry.parentPid;

        if (IsTracked(pid)) continue;
        if (IsCriticalProcess(name)) continue;

        std::wstring lowerName = FoldCase(name);
        bool isNameTarget = (localNameTargets.count(lowerName) > 0);
        engine_logic::Lineage parentLineage;
        bool isChild = IsTrackedParent(parentPid, nullptr, &parentLineage);

        if (isNameTarget || isChild) {
            ApplyOptimizationFromScan(pid, name, isChild, parentPid, parentLineage);
            continue;
        }

        // Path-based check
        if (pathTargetsActive && maybePathTarget(lowerName)) {
            DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION;
            HANDLE hProc = OpenProcess(access, FALSE, pid);
            if (hProc) {
                ScopedHandle scoped = MakeScopedHandle(hProc);
                std::wstring fullPath = ResolveProcessPath(scoped.get());
                if (!fullPath.empty() && localPathTargets.count(fullPath) > 0) {
                    ApplyOptimizationWithHandle(pid, name, false, 0,
                                                 std::move(scoped), fullPath);
                }
            }
        }
    }
    PERF_ONLY(perf::ScanEnd(perfProcesses);)
}

void EngineCore::InitialScan() {
    // Scan for existing target processes at startup
    PERF_ONLY(perf::ScanBegin(L"full");)
    std::vector<ListedProcess> processes;
    if (ListProcesses(processes) == ProcessListMethod::None) return;

    // Build process map
    struct ProcessInfo {
        std::wstring name;
        DWORD parentPid;
    };
    std::map<DWORD, ProcessInfo> processMap;

    for (ListedProcess& entry : processes) {
        processMap[entry.pid] = { std::move(entry.name), entry.parentPid };
    }
    PERF_ONLY(perf::ScanMark(perf::kScanSnapshot);)

    // Collect descendants recursively.
    // Cycle guard: th32ParentProcessID is not validated by Toolhelp, so PID reuse can make
    // the parent links circular (a target whose exited parent's PID was reused by its own
    // child). Without a visited set that recursed until the stack overflowed. The set is
    // per root so each root keeps collecting its full subtree exactly as before.
    // The walk uses a parent -> children index built once, on the first root, instead of reading
    // the whole snapshot at every level (engine_logic::CollectDescendantPids: same result and
    // order, iterative). Critical processes are left out of the index: neither collected nor
    // walked through, as before.
    std::vector<engine_logic::ProcessNode> nodes;   // the processes of the index (no critical ones)
    engine_logic::ChildIndex childIndex;
    bool childIndexBuilt = false;
    auto ensureIndex = [&]() {
        if (childIndexBuilt) return;
#ifdef UNLEAF_PERF_TRACE
        perf::IndexBegin();
#endif
        nodes.reserve(processMap.size());
        for (const auto& [pid, info] : processMap) {
            if (!IsCriticalProcess(info.name)) nodes.push_back({ pid, info.parentPid });
        }
        childIndex = engine_logic::BuildChildIndex(nodes);
        childIndexBuilt = true;
#ifdef UNLEAF_PERF_TRACE
        perf::IndexEnd();
#endif
    };

    // Find and optimize target processes
    std::set<std::wstring> localNameTargets;
    std::set<std::wstring> localPathTargets;
    std::set<std::wstring> localPathFileNames;
    std::set<std::wstring> localPathAliasNames;
    bool pathTargetsActive = false;
    {
        CSLockGuard lock(targetCs_);
        localNameTargets    = targetNameSet_;
        localPathTargets    = targetPathSet_;
        localPathFileNames  = pathTargetFileNames_;
        localPathAliasNames = pathTargetAliasNames_;
        pathTargetsActive   = !localPathTargets.empty();
    }
    // Pre-filter of the path check: a registered file name, or the name of a real file a registered
    // link points to (the exact path match below decides)
    auto maybePathTarget = [&](const std::wstring& lowerName) {
        return localPathFileNames.count(lowerName) > 0 || localPathAliasNames.count(lowerName) > 0;
    };
    PERF_ONLY(perf::ScanMark(perf::kScanPrep);)

    // The roots first, then their descendants, then the registrations: the lineage each process is
    // tracked with comes from the whole walk, whatever the order (engine_logic::ScanAncestorLineages).
    struct ScanRoot {
        DWORD pid = 0;
        ScopedHandle handle;     // an untracked path root: opened to resolve, handed to its registration
        std::wstring path;       // an untracked root's resolved path (a name root's only when it may
                                 // also be a path target)
    };
    std::vector<ScanRoot> nameRoots;
    std::vector<ScanRoot> pathRoots;   // only when path targets configured
    // Whether anything below is left to track (in a steady state nothing is)
    bool anyUntracked = false;

    for (const auto& [pid, info] : processMap) {
        const std::wstring lowerName = FoldCase(info.name);

        if (localNameTargets.count(lowerName) > 0) {
            ScanRoot root;
            root.pid = pid;
            if (!IsCriticalProcess(info.name) && !IsTracked(pid)) {
                anyUntracked = true;
                // A name that is also a path target's file name or real file name: the path goes into
                // the lineage of the descendants, whichever root reaches them first (it matters when
                // only the path target is kept). Its own registration resolves it again, as before.
                if (pathTargetsActive && maybePathTarget(lowerName)) {
                    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                    if (hProc) {
                        ScopedHandle scoped = MakeScopedHandle(hProc);
                        root.path = ResolveProcessPath(scoped.get());
                        if (!root.path.empty()) root.path = CanonicalizePath(root.path);
                    }
                }
            }
            nameRoots.push_back(std::move(root));
            continue;
        }

        // Pre-filter: skip if exe name not in any path target
        if (!pathTargetsActive || !maybePathTarget(lowerName) || IsCriticalProcess(info.name)) continue;

        ScanRoot root;
        root.pid = pid;
        std::wstring trackedPath;
        if (GetTrackedPath(pid, trackedPath)) {
            // Tracked: a root by its stored path (its descendants are walked, as a name root's)
            if (localPathTargets.count(trackedPath) == 0) continue;
        } else {
            // Open with full permissions needed for optimization
            DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION;
            HANDLE hProc = OpenProcess(access, FALSE, pid);
            if (!hProc) continue;
            ScopedHandle scoped = MakeScopedHandle(hProc);

            std::wstring fullPath = ResolveProcessPath(scoped.get());
            if (fullPath.empty() || localPathTargets.count(fullPath) == 0) continue;
            root.handle = std::move(scoped);
            root.path = std::move(fullPath);
            anyUntracked = true;
        }
        pathRoots.push_back(std::move(root));
    }

    // The roots of the config, then the tracked processes none of them reaches (a target that started
    // them has exited): their untracked descendants are those whose start events were lost
    std::vector<uint32_t> rootPids;
    for (const std::vector<ScanRoot>* roots : { &nameRoots, &pathRoots }) {
        for (const ScanRoot& root : *roots) rootPids.push_back(root.pid);
    }
    std::unordered_set<uint32_t> trackedInList;
    {
        CSLockGuard lock(trackedCs_);
        for (const auto& [pid, tp] : trackedProcesses_) {
            // Only while a handle keeps the tracked process: its pid cannot have passed to another one
            if (processMap.count(pid) == 0) continue;
            if (tp->processHandle.get() || tp->waitProcessHandle.get()) trackedInList.insert(pid);
        }
    }
    PERF_ONLY(perf::DescBegin();)
    if (!rootPids.empty() || !trackedInList.empty()) ensureIndex();
    std::vector<uint32_t> trackedRoots;
    if (!trackedInList.empty()) {
        std::unordered_set<uint32_t> covered(rootPids.begin(), rootPids.end());
        for (const uint32_t root : rootPids) {
            for (const uint32_t pid : engine_logic::CollectDescendantPids(childIndex, root)) covered.insert(pid);
        }
        bool allCovered = true;
        for (const uint32_t pid : trackedInList) {
            if (covered.count(pid) == 0) { allCovered = false; break; }
        }
        if (!allCovered) trackedRoots = engine_logic::SelectTrackedScanRoots(nodes, childIndex, trackedInList, covered);
    }
    std::vector<uint32_t> allRoots = rootPids;
    allRoots.insert(allRoots.end(), trackedRoots.begin(), trackedRoots.end());

    std::unordered_map<uint32_t, const std::wstring*> rootPaths;
    for (const std::vector<ScanRoot>* roots : { &nameRoots, &pathRoots }) {
        for (const ScanRoot& root : *roots) {
            if (!root.path.empty()) rootPaths.emplace(root.pid, &root.path);
        }
    }
    const engine_logic::ScanDescendantPlan plan = engine_logic::PlanScanDescendants(
        childIndex, allRoots, anyUntracked,
        [&](uint32_t pid) { return IsTracked(pid); },
        [&](uint32_t pid) {
            engine_logic::Lineage tracked;
            std::wstring path;
            if (!GetTrackedPath(pid, path, &tracked)) {
                const auto resolved = rootPaths.find(pid);
                if (resolved != rootPaths.end()) path = *resolved->second;
            }
            const auto it = processMap.find(pid);
            if (it == processMap.end()) return tracked;
            return engine_logic::ExtendLineage(tracked, {FoldCase(it->second.name), path});
        });
    PERF_ONLY(perf::DescEnd();)
    auto ancestorsOf = [&](DWORD pid) {
        const auto it = plan.ancestors.find(pid);
        return it != plan.ancestors.end() ? it->second : engine_logic::Lineage{};
    };

    // Optimize the descendants of a root (the parent pid handed on is the root's, as before). Their
    // ancestors also get the root as it is tracked now: its path, resolved by its registration just
    // before, is not in the walk's set when it was not tracked before this scan (a name root)
    auto applyDescendants = [&](const engine_logic::ScanDescendantGroup& group) {
        engine_logic::Lineage rootNow;
        std::wstring rootPath;
        if (GetTrackedPath(group.rootPid, rootPath, &rootNow)) {
            rootNow = engine_logic::ExtendLineage(rootNow,
                                                  {FoldCase(processMap.at(group.rootPid).name), rootPath});
        }
        for (const auto& [childPid, ancestors] : group.descendants) {
            if (!IsTracked(childPid)) {
                ApplyOptimizationFromScan(childPid, processMap.at(childPid).name, true, group.rootPid,
                                          engine_logic::MergeLineage(ancestors, rootNow));
            }
        }
    };

    // Name targets and their descendants, then path targets and theirs, then the descendants of the
    // tracked roots (nothing to do when all of them are tracked: the usual periodic scan)
    if (!anyUntracked && !plan.anyUntracked) {
        PERF_ONLY(perf::ScanEnd(processMap.size());)
        return;
    }
    size_t g = 0;   // plan.groups follow allRoots: the name roots, the path roots, the tracked roots
    for (const ScanRoot& root : nameRoots) {
        const std::wstring& name = processMap.at(root.pid).name;
        if (!IsCriticalProcess(name) && !IsTracked(root.pid)) {
            ApplyOptimizationFromScan(root.pid, name, false, 0, ancestorsOf(root.pid));
        }
        applyDescendants(plan.groups[g++]);
    }
    for (ScanRoot& root : pathRoots) {
        // Hand off handle — no second OpenProcess (a no-op when tracked meanwhile)
        if (root.handle) {
            ApplyOptimizationWithHandle(root.pid, processMap.at(root.pid).name, false, 0,
                                        std::move(root.handle), root.path, ancestorsOf(root.pid));
        }
        applyDescendants(plan.groups[g++]);
    }
    for (; g < plan.groups.size(); ++g) {
        applyDescendants(plan.groups[g]);
    }
    PERF_ONLY(perf::ScanEnd(processMap.size());)
}

bool EngineCore::ApplyOptimization(DWORD pid, const std::wstring& name, bool isChild,
                                    DWORD parentPid, const std::wstring& preResolvedPath,
                                    const engine_logic::Lineage& ancestors) {
    // Skip if already tracked, or exited and still held as an exited parent (its own start event that
    // comes after its exit was handled must not track it again: the held handle lets OpenProcess succeed)
    if (IsTrackedOrExited(pid)) {
        return false;
    }

    // Skip critical processes
    if (IsCriticalProcess(name)) {
        return false;
    }

    // Use minimal permissions (0x1200) for Chrome sandbox process compatibility
    DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION;
    HANDLE hProcess = OpenProcess(access, FALSE, pid);
    if (!hProcess) {
        wchar_t logBuf[256];
        _snwprintf_s(logBuf, _TRUNCATE, L"[SKIP] %s (PID:%lu) OpenProcess failed (error=%lu)",
                   name.c_str(), pid, GetLastError());
        LOG_DEBUG(logBuf);
        return false;
    }

    ScopedHandle scopedHandle = MakeScopedHandle(hProcess);
    PERF_ONLY(perf::Mark(perf::kOpen);)

    // Resolve full path: detect NT device paths from ETW and route appropriately
    auto isNtDevicePath = [](const std::wstring& p) {
        return p.size() > 8 &&
               (p.rfind(L"\\Device\\", 0) == 0 ||
                p.rfind(L"\\??\\", 0) == 0);
    };

    std::wstring resolvedPath;

    if (!preResolvedPath.empty() && !isNtDevicePath(preResolvedPath)) {
        // Safe Win32 path — CanonicalizePath で正規化
        resolvedPath = CanonicalizePath(preResolvedPath);
    } else {
        // NT デバイスパスまたは preResolvedPath 空 → ハンドルベース解決
        resolvedPath = ResolveProcessPath(scopedHandle.get());
        if (!resolvedPath.empty()) {
            resolvedPath = CanonicalizePath(resolvedPath);
        }

        if (resolvedPath.empty()) {
            wchar_t diagBuf[512];
            _snwprintf_s(diagBuf, _TRUNCATE,
                L"[DIAG] ApplyOptimization: path resolution failed for %s (PID:%lu) hint=%s",
                name.c_str(), pid,
                preResolvedPath.empty() ? L"(empty)" : L"(NT device path)");
            LOG_DEBUG(diagBuf);
        }
    }
    PERF_ONLY(perf::Mark(perf::kPath);)

    return ApplyOptimizationWithHandle(pid, name, isChild, parentPid,
                                        std::move(scopedHandle), resolvedPath, ancestors);
}

bool EngineCore::ApplyOptimizationWithHandle(DWORD pid, const std::wstring& name,
                                              bool isChild, DWORD parentPid,
                                              ScopedHandle&& scopedHandle,
                                              const std::wstring& resolvedPath,
                                              const engine_logic::Lineage& ancestors) {
    // Guard: skip if already tracked (or exited and held: IsTrackedOrExited) or critical (may be called
    // directly from TryApplyByPath)
    if (IsTrackedOrExited(pid)) return false;
    if (IsCriticalProcess(name)) return false;

    ULONGLONG now = GetTickCount64();

    // DESIGN CONTRACT:
    // EngineCore guarantees canonicalized paths via CanonicalizePath().
    // RegistryPolicyManager assumes canonical input.
    // NormalizePath is defensive only and must not be relied upon for primary normalization.
    //
    // DO NOT:
    // - Rely on NormalizePath as primary normalization
    // - Pass raw/unresolved paths into RegistryPolicyManager
    //
    // Registry policy application strategy (§9.14, §10.5). Only configured targets get registry
    // policies, the same records ReconcileWithConfig keeps; tracking and enforcement (below) also
    // cover the children of a target. See ApplyTargetRegistryPolicy.
    {
        if (!resolvedPath.empty()) {
            ApplyTargetRegistryPolicy(name, resolvedPath, /*nameTargetWithoutCheck=*/true);
        } else {
            wchar_t diagBuf[256];
            _snwprintf_s(diagBuf, _TRUNCATE,
                L"[DIAG] ApplyOptimizationWithHandle: empty path, policy deferred for %s (PID:%lu)",
                name.c_str(), pid);
            LOG_DEBUG(diagBuf);
        }
    }
    PERF_ONLY(perf::Mark(perf::kRegistry);)

    bool success = PulseEnforceV6(scopedHandle.get(), pid, true);
    PERF_ONLY(perf::Mark(perf::kEnforce);)

    // Log the optimization with path
    wchar_t optBuf[512];
    _snwprintf_s(optBuf, _TRUNCATE, L"[TRACK] %s %s (PID: %lu) Child=%d path=%s",
               isChild ? L"[CHILD]" : L"[TARGET]", name.c_str(), pid, isChild ? 1 : 0,
               resolvedPath.empty() ? L"(unresolved)" : resolvedPath.c_str());
    LOG_DEBUG(optBuf);

    // Create tracked process entry
    auto tracked = std::make_shared<TrackedProcess>();
    tracked->pid = pid;
    tracked->parentPid = parentPid;
    tracked->name = name;
    tracked->fullPath = resolvedPath;  // cached path (empty if unresolved)
    tracked->needsPolicyRetry = resolvedPath.empty();
    tracked->processHandle = std::move(scopedHandle);
    tracked->isChild = isChild;
    tracked->lineage = engine_logic::ExtendLineage(ancestors, {FoldCase(name), resolvedPath});
    tracked->phase = ProcessPhase::AGGRESSIVE;
    tracked->phaseStartTime = now;
    tracked->lastCheckTime = now;
    tracked->lastPriorityCheck = now;
    tracked->violationCount = 0;
    // The longer deferred verification after this first enforcement makes up for the low-latency
    // delivery's early first enforcement; with the legacy settings (after a fallback) the first
    // enforcement is as late as before, and so are the three checks of before
    tracked->firstTrackingVerify = !processMonitor_.UsesLegacySession();
    tracked->firstVerifyStartTime = tracked->firstTrackingVerify ? GetTickCount64() : 0;  // its times count from here (scheduled below)
    tracked->waitHandle = nullptr;

    tracked->consecutiveFailures = 0;
    tracked->lastErrorCode = 0;

    // Register wait for process exit using separate SYNCHRONIZE handle
    // Main handle (0x1200) doesn't have SYNCHRONIZE, so we open another handle
    HANDLE hWaitProcess = OpenProcess(SYNCHRONIZE, FALSE, pid);
    WaitCallbackContext* context = nullptr;
    if (hWaitProcess) {
        context = new WaitCallbackContext{this, pid, tracked};
        HANDLE waitHandle = nullptr;

        if (RegisterWaitForSingleObject(
                &waitHandle,
                hWaitProcess,
                OnProcessExit,
                context,
                INFINITE,
                WT_EXECUTEONLYONCE)) {
            tracked->waitHandle = waitHandle;
            tracked->waitProcessHandle = MakeScopedHandle(hWaitProcess);
            waitRegisterCount_.fetch_add(1, std::memory_order_relaxed);
        } else {
            delete context;
            context = nullptr;
            CloseHandle(hWaitProcess);
        }
    }
    // If SYNCHRONIZE fails, process exit will be detected by handle invalidation
    PERF_ONLY(perf::Mark(perf::kWait);)

    // Add to tracked map
    // §9.02: Candidate selection only; all cleanup delegated to RemoveTrackedProcess().
    // §8.38 compliance: no timer deletion inside lock. No erase of trackedProcesses_ or waitContexts_.
    std::vector<DWORD> evictList;
    {
        CSLockGuard lock(trackedCs_);

        size_t currentSize = trackedProcesses_.size();
        // §9.14-F: Simplified eviction — always select candidates when cap is reached.
        // Evict up to 16 per insertion (+1 accounts for the process being inserted this call).
        // Eliminates the period-skew counter; SelectEvictionCandidates handles N distinct PIDs.
        if (currentSize >= MAX_TRACKED_PROCESSES) {
            size_t excess  = currentSize - MAX_TRACKED_PROCESSES + 1;
            size_t toEvict = std::min(excess, static_cast<size_t>(16));
            evictList = SelectEvictionCandidates(trackedProcesses_, toEvict);
        }

        LOG_RACE(L"MAP-insert pid=%lu tid=%lu lock=%d sz=%zu",
                 pid, GetCurrentThreadId(), (int)trackedCs_.IsHeldByCurrentThread(),
                 trackedProcesses_.size());
        trackedProcesses_[pid] = std::move(tracked);
        if (context) {
            waitContexts_[pid] = context;
        }
    }

    // Queue evicted PIDs for full cleanup via RemoveTrackedProcess() (outside trackedCs_ — §8.38)
    if (!evictList.empty()) {
        // §9.03: Throttle log to avoid spam under sustained eviction pressure
        static std::atomic<int> evictLogCount{0};
        for (DWORD evictPid : evictList) {
            if (evictLogCount.fetch_add(1, std::memory_order_relaxed) < 50) {
                wchar_t logBuf[128];
                swprintf_s(logBuf, L"[EVICT] cap reached, evicting PID:%lu", evictPid);
                LOG_DEBUG(logBuf);
            }
        }

        bool wasEmpty;
        {
            CSLockGuard lock(pendingRemovalCs_);
            wasEmpty = pendingRemovalPids_.empty();
            for (DWORD evictPid : evictList) {
                size_t pendingSize = pendingRemovalPids_.size();
                if (pendingSize >= MAX_PENDING_REMOVALS) {
                    // §9.09 修正①: Drop 禁止 — eviction 作業を絶対に失わない
                    static std::atomic<int> dropWarnCount{0};
                    if (dropWarnCount.fetch_add(1, std::memory_order_relaxed) < 20) {
                        LOG_ALERT(L"[EVICT] pendingRemoval overflow (no drop)");
                    }
                } else if (pendingSize >= (MAX_PENDING_REMOVALS * 3 / 4)) {
                    // §9.04: Critical backlog — warn only (still push to ensure RemoveTrackedProcess runs)
                    static std::atomic<int> criticalWarnCount{0};
                    if (criticalWarnCount.fetch_add(1, std::memory_order_relaxed) < 20) {
                        LOG_ALERT(L"[EVICT] backlog critical");
                    }
                } else if (pendingSize >= (MAX_PENDING_REMOVALS / 2)) {
                    static std::atomic<int> backlogWarnCount{0};
                    if (backlogWarnCount.fetch_add(1, std::memory_order_relaxed) < 20) {
                        LOG_INFO(L"[EVICT] pendingRemoval backlog high");
                    }
                }
                // §9.06追加: Always push unconditionally — dedup removed (O(N) lock contention risk).
                // RemoveTrackedProcess() is idempotent; duplicate calls are safe.
                pendingRemovalPids_.push(evictPid);
            }
        }
        if (wasEmpty) {
            SetEvent(hWakeupEvent_);
        }
    }
    PERF_ONLY(perf::Mark(perf::kMap);)

    // Schedule deferred verification
    ScheduleDeferredVerification(pid, 1);
    PERF_ONLY(perf::Mark(perf::kDeferred);)

    return success;
}

// §9.00: Select eviction candidate from trackedProcesses_.
// Must be called while holding trackedCs_.
// Priority 1: invalid processHandle (zombie/terminated).
// Priority 2: oldest phaseStartTime (longest-resident process).
DWORD EngineCore::SelectEvictionCandidate() const {
#ifdef _DEBUG
    assert(IsCSHeldByCurrent(trackedCs_) &&
           "SelectEvictionCandidate() must be called with trackedCs_ held");
#endif
    if (trackedProcesses_.empty()) return 0;

    // Priority 1: zombie (handle already closed)
    for (const auto& [pid, tp] : trackedProcesses_) {
        if (!tp->processHandle.get()) return pid;
    }

    // Priority 2: oldest phaseStartTime
    auto it = std::min_element(
        trackedProcesses_.begin(),
        trackedProcesses_.end(),
        [](const auto& a, const auto& b) {
            return a.second->phaseStartTime < b.second->phaseStartTime;
        });

    return (it != trackedProcesses_.end()) ? it->first : 0;
}

void CALLBACK EngineCore::OnProcessExit(PVOID lpParameter, BOOLEAN timerOrWaitFired) {
    (void)timerOrWaitFired;
    auto* context = static_cast<WaitCallbackContext*>(lpParameter);
    if (!context || !context->engine) return;

    EngineCore* engine = context->engine;
    const DWORD pid = context->pid;

    // RAII concurrent guard — entered = callback開始時点の並行度
    struct ConcurrentGuard {
        std::atomic<uint32_t>& c;
        uint32_t entered;
        explicit ConcurrentGuard(std::atomic<uint32_t>& c) : c(c) {
            entered = c.fetch_add(1, std::memory_order_relaxed) + 1;
        }
        ~ConcurrentGuard() { c.fetch_sub(1, std::memory_order_relaxed); }
    } guard(engine->callbackConcurrent_);

    // QPC start — engine->qpcFreq_ を参照: callback内ロックゼロ
    LARGE_INTEGER qpcStart;
    QueryPerformanceCounter(&qpcStart);

    // 本体 — 例外安全性は設計で保証 (CSLockGuard は RAII, queue::push は noexcept 相当)
    bool wasEmpty;
    {
        CSLockGuard lock(engine->pendingRemovalCs_);
        wasEmpty = engine->pendingRemovalPids_.empty();
        engine->pendingRemovalPids_.push(pid);
    }
    if (wasEmpty && !engine->stopRequested_.load(std::memory_order_acquire)) {
        HANDLE h = engine->hWakeupEvent_;
        if (h) SetEvent(h);
    }

    // 閾値超過時のみログ — 正常パスはゼロコスト
    if (engine->qpcFreq_.QuadPart > 0) {
        LARGE_INTEGER qpcEnd;
        QueryPerformanceCounter(&qpcEnd);
        const uint64_t elapsedUs = static_cast<uint64_t>(
            (qpcEnd.QuadPart - qpcStart.QuadPart) * 1000000LL / engine->qpcFreq_.QuadPart);
        if (elapsedUs > CALLBACK_LATENCY_WARN_US) {
            wchar_t buf[128];
            swprintf_s(buf,
                L"[CB_SLOW] pid=%lu elapsed=%lluus concurrent=%u",
                pid, elapsedUs, guard.entered);
            LOG_DEBUG(buf);
        }
    }
}

// Safely remove tracked process with proper wait handle cleanup
void EngineCore::RemoveTrackedProcess(DWORD pid, bool keepIfExited) {
#ifdef _DEBUG
    {
        DWORD tid = engineControlThreadId_.load(std::memory_order_relaxed);
        assert(tid != 0 &&
               GetCurrentThreadId() == tid &&
               "Must be called from EngineControlLoop thread");
    }
#endif
    HANDLE waitHandleToUnregister  = nullptr;
    WaitCallbackContext* contextToDelete   = nullptr;
    DeferredVerifyContext* timerCtxToDelete    = nullptr;
    DeferredVerifyContext* deferredCtxToDelete = nullptr;
    HANDLE deferredTimerToDelete   = nullptr;
    HANDLE persistentTimerToDelete = nullptr;
    std::vector<ScopedHandle> releasedExited;   // closed outside the lock (declared before it)

    {
        CSLockGuard lock(trackedCs_);

        auto it = trackedProcesses_.find(pid);
        if (it != trackedProcesses_.end()) {
            // Exited (not one evicted while running): kept as an exited parent in the same hold that
            // takes it out of the table, so a child's start callback sees it as one or the other. It
            // takes over a handle to the process (its pid is not reused while held). Both checks are
            // zero-wait calls. Without a handle it is not kept (its pid could be reused).
            if (keepIfExited) {
                TrackedProcess& tp = *it->second;
                bool hasExited = false;
                if (tp.waitProcessHandle.get()) {
                    hasExited = WaitForSingleObject(tp.waitProcessHandle.get(), 0) == WAIT_OBJECT_0;
                } else if (tp.processHandle.get()) {
                    DWORD code = 0;
                    hasExited = GetExitCodeProcess(tp.processHandle.get(), &code) && code != STILL_ACTIVE;
                }
                if (hasExited) {
                    ScopedHandle held = tp.processHandle.get() ? std::move(tp.processHandle)
                                                               : std::move(tp.waitProcessHandle);
                    exitedParents_.Add(pid, std::move(held),
                                       engine_logic::ExtendLineage(tp.lineage, {FoldCase(tp.name), tp.fullPath}),
                                       GetTickCount64(), releasedExited);
                }
            }
            // Extract timer handles for deletion outside lock
            if (it->second->deferredTimer && timerQueue_) {
                deferredTimerToDelete            = it->second->deferredTimer;
                deferredCtxToDelete              = it->second->deferredTimerContext;
                it->second->deferredTimerContext = nullptr;
                it->second->deferredTimer        = nullptr;
            }
            if (it->second->persistentTimer && timerQueue_) {
                persistentTimerToDelete             = it->second->persistentTimer;
                timerCtxToDelete                    = it->second->persistentTimerContext;
                it->second->persistentTimerContext  = nullptr;
                it->second->persistentTimer         = nullptr;
            }

            waitHandleToUnregister = it->second->waitHandle;
            it->second->waitHandle = nullptr;
            LOG_RACE(L"MAP-erase pid=%lu tid=%lu lock=%d sz=%zu",
                     pid, GetCurrentThreadId(), (int)trackedCs_.IsHeldByCurrentThread(),
                     trackedProcesses_.size());
            trackedProcesses_.erase(it);
        }

        auto ctxIt = waitContexts_.find(pid);
        if (ctxIt != waitContexts_.end()) {
            contextToDelete = ctxIt->second;
            waitContexts_.erase(ctxIt);
        }
    }

    // Delete timers outside lock: INVALID_HANDLE_VALUE blocks until in-flight
    // callback completes, then context is freed — must not hold trackedCs_ here.
    if (deferredTimerToDelete) {
        if (!DeleteTimerQueueTimer(timerQueue_, deferredTimerToDelete, INVALID_HANDLE_VALUE)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) { shutdownWarnings_.fetch_add(1); }
        }
    }
    if (persistentTimerToDelete) {
        if (!DeleteTimerQueueTimer(timerQueue_, persistentTimerToDelete, INVALID_HANDLE_VALUE)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) { shutdownWarnings_.fetch_add(1); }
        }
    }

    // Unregister outside lock with INVALID_HANDLE_VALUE to wait for callback completion.
    // Blocks until OnProcessExit returns, ensuring WaitCallbackContext is not freed mid-callback.
    if (waitHandleToUnregister) {
        if (!UnregisterWaitEx(waitHandleToUnregister, INVALID_HANDLE_VALUE)) {
            shutdownWarnings_.fetch_add(1);
            waitUnregisterFailures_.fetch_add(1, std::memory_order_relaxed);
        } else {
            waitUnregisterCount_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    // Clean up error suppression entries for this PID
    {
        CSLockGuard lock(trackedCs_);
        for (auto it = errorLogSuppression_.begin(); it != errorLogSuppression_.end(); ) {
            if (it->first.first == pid) {
                it = errorLogSuppression_.erase(it);
            } else {
                ++it;
            }
        }
    }

    delete contextToDelete;
    delete timerCtxToDelete;
    delete deferredCtxToDelete;
}

bool EngineCore::IsTracked(DWORD pid) const {
    CSLockGuard lock(trackedCs_);
    return trackedProcesses_.find(pid) != trackedProcesses_.end();
}

bool EngineCore::IsTrackedOrExited(DWORD pid) const {
    CSLockGuard lock(trackedCs_);
    return trackedProcesses_.find(pid) != trackedProcesses_.end() || exitedParents_.Holds(pid);
}

bool EngineCore::IsTargetName(const std::wstring& name) const {
    CSLockGuard lock(targetCs_);
    return engine_logic::IsTargetProcess(FoldCase(name), targetNameSet_);
}

bool EngineCore::IsTargetPath(const std::wstring& fullPathLower) const {
    CSLockGuard lock(targetCs_);
    return engine_logic::IsTargetByPath(fullPathLower, targetPathSet_, targetNameSet_);
}

bool EngineCore::HasPathTargets() const {
    return hasPathTargets_.load(std::memory_order_acquire);
}

// static — delegates to unleaf::CanonicalizePath (types.h)
std::wstring EngineCore::CanonicalizePath(const std::wstring& rawPath) {
    return unleaf::CanonicalizePath(rawPath);
}

// static
bool EngineCore::FileExistsW(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES);
}

std::wstring EngineCore::ResolveProcessPath(HANDLE hProcess) const {
    wchar_t rawBuf[MAX_PATH + 1] = {};
    DWORD rawSize = MAX_PATH;
    if (!QueryFullProcessImageNameW(hProcess, 0, rawBuf, &rawSize)) {
        DWORD err = GetLastError();
        // error=31 (ERROR_GEN_FAILURE): 毎 SafetyNet tick で発生する定常ノイズ — 抑制
        // error=87 (ERROR_INVALID_PARAMETER): PID 無効化済み (プロセス終了) — 期待値
        if (err != ERROR_GEN_FAILURE && err != ERROR_INVALID_PARAMETER) {
            LOG_DEBUG(L"[DIAG] ResolveProcessPath: QueryFullProcessImageNameW failed, error="
                      + std::to_wstring(err));
        }
        return L"";
    }

    std::wstring rawPath(rawBuf, rawSize);

    // The final path (symbolic links and junctions resolved), the same resolution as a registered
    // path's real path. The file cannot be opened, or the path is too long: the reported path as it is.
    std::wstring resolved = ResolveFinalPath(rawPath);
    return resolved.empty() ? CanonicalizePath(rawPath) : resolved;
}

void EngineCore::TryApplyByPath(DWORD pid, const std::wstring& name) {
    if (IsTracked(pid)) return;
    if (IsCriticalProcess(name)) return;

    DWORD access = PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION;
    HANDLE hProc = OpenProcess(access, FALSE, pid);
    if (!hProc) {
        LOG_DEBUG(L"[PATH] TryApplyByPath: OpenProcess failed for " + name);
        return;
    }
    ScopedHandle scoped = MakeScopedHandle(hProc);

    std::wstring resolvedPath = ResolveProcessPath(scoped.get());
    if (!resolvedPath.empty()) {
        resolvedPath = CanonicalizePath(resolvedPath);
    }
    if (resolvedPath.empty()) {
        LOG_DEBUG(L"[PATH] TryApplyByPath: path resolution failed for " + name);
        return;
    }

    if (!IsTargetPath(resolvedPath)) {
        // Symlink/junction で CanonicalizePath と GetFinalPathNameByHandleW が
        // 異なるパスを返す場合のフォールバック。
        // ファイル名が pathTargetFileNames_ に含まれていれば続行。
        // HasPolicy fallback in ApplyOptimizationWithHandle が正しいパスで PT を作成する。
        std::wstring lowerName = FoldCase(name);
        bool fileNameMatch = false;
        {
            CSLockGuard lock(targetCs_);
            fileNameMatch = (pathTargetFileNames_.count(lowerName) > 0);
        }
        if (!fileNameMatch) return;
        LOG_DEBUG(L"[PATH] TryApplyByPath: exact path mismatch, filename fallback: " + resolvedPath);
    }

    // Delegate with the already-open handle (no second OpenProcess)
    ApplyOptimizationWithHandle(pid, name, false, 0,
                                 std::move(scoped), resolvedPath);
}

bool EngineCore::IsTrackedParent(DWORD parentPid, uint32_t* targetGeneration,
                                 engine_logic::Lineage* lineage, bool includeExited, bool* exited) const {
    if (exited) *exited = false;
    CSLockGuard lock(trackedCs_);
    if (targetGeneration) *targetGeneration = targetGeneration_.load();
    auto it = trackedProcesses_.find(parentPid);
    if (it != trackedProcesses_.end()) {
        if (lineage) *lineage = it->second->lineage;
        return true;
    }
    if (includeExited && exitedParents_.Find(parentPid, GetTickCount64(), lineage)) {
        if (exited) *exited = true;
        return true;
    }
    return false;
}

bool EngineCore::GetTrackedPath(DWORD pid, std::wstring& fullPath, engine_logic::Lineage* lineage) const {
    CSLockGuard lock(trackedCs_);
    auto it = trackedProcesses_.find(pid);
    if (it == trackedProcesses_.end()) return false;
    fullPath = it->second->fullPath;
    if (lineage) *lineage = it->second->lineage;
    return true;
}

engine_logic::TargetMatchSets EngineCore::CopyTargetMatchSets() const {
    CSLockGuard lock(targetCs_);
    return {targetNameSet_, targetPathSet_, pathTargetFileNames_, pathTargetAliasNames_};
}

bool EngineCore::IsPendingStart(DWORD parentPid) const {
    CSLockGuard lock(queueCs_);
    return pendingStarts_.Contains(parentPid);
}

bool EngineCore::ApplyOptimizationFromScan(DWORD pid, const std::wstring& name, bool isChild,
                                           DWORD parentPid, const engine_logic::Lineage& ancestors) {
    const bool wasTracked = IsTracked(pid);
    const bool result = ApplyOptimization(pid, name, isChild, parentPid, L"", ancestors);
    if (!wasTracked && IsTracked(pid)) {
        wchar_t logBuf[256];
        _snwprintf_s(logBuf, _TRUNCATE, L"[SCAN] Picked up: %s (PID: %lu) Child=%d",
                     name.c_str(), pid, isChild ? 1 : 0);
        LOG_DEBUG(logBuf);
    }
    return result;
}

void EngineCore::RefreshTargetSet() {
    // Collect path targets outside the lock
    struct ResolvedEntry {
        std::wstring normalized;
        std::wstring fileName;
    };
    std::vector<ResolvedEntry> pathEntries;
    std::vector<std::wstring> nameEntries;

    {
        const auto& targets = UnLeafConfig::Instance().GetTargets();
        for (const auto& target : targets) {
            if (!target.enabled) continue;
            if (IsPathEntry(target.name)) {
                std::wstring norm = CanonicalizePath(target.name);
                if (norm.empty()) {
                    wchar_t logBuf[512];
                    _snwprintf_s(logBuf, _TRUNCATE,
                               L"[REGISTRY] Target path canonicalization failed, skipping: %s",
                               target.name.c_str());
                    LOG_ALERT(logBuf);
                } else {
                    ResolvedEntry e;
                    e.normalized = norm;
                    e.fileName   = ExtractFileName(norm);
                    pathEntries.push_back(std::move(e));
                }
            } else {
                nameEntries.push_back(FoldCase(target.name));
            }
        }
    }

    // Update sets under lock
    // The registered paths and names only: the real paths are added by ApplyProactivePolicies (this
    // runs in Initialize, before the Service reports RUNNING, and opens no file)
    CSLockGuard lock(targetCs_);
    targetNameSet_.clear();
    targetPathSet_.clear();
    pathTargetFileNames_.clear();
    pathTargetAliasNames_.clear();
    pathTargetCount_ = pathEntries.size();

    for (auto& name : nameEntries) {
        targetNameSet_.insert(std::move(name));
    }
    for (auto& e : pathEntries) {
        targetPathSet_.insert(e.normalized);
        pathTargetFileNames_.insert(e.fileName);
    }

    hasPathTargets_.store(!targetPathSet_.empty(), std::memory_order_release);
}

void EngineCore::ApplyProactivePolicies() {
    const auto& targets = UnLeafConfig::Instance().GetTargets();

    std::set<std::wstring> desiredNames;
    std::set<std::wstring> desiredNameTargets;   // name-only targets (they cover every path of that name)
    std::vector<engine_logic::RegisteredPath> registeredPaths;  // the path targets (canonical path, exe name)
    std::map<std::wstring, std::wstring> realPaths;  // registered path -> its real path (files that exist)

    for (const auto& target : targets) {
        if (!target.enabled) continue;

        if (IsPathEntry(target.name)) {
            // Path target: canonicalize path (no file handle needed)
            std::wstring resolved = CanonicalizePath(target.name);
            if (resolved.empty()) {
                LOG_ALERT(L"[REGISTRY] Proactive: path canonicalization failed, skipping: " + target.name);
                continue;
            }

            std::wstring exeName = ExtractFileName(resolved);
            std::wstring lowerName = FoldCase(exeName);

            if (FileExistsW(resolved)) {
                // File exists: apply full policy (IFEO + PowerThrottle)
                // NOTE: IFEO is exe-name-based and applies globally to ALL instances of this exe name,
                // not just the specific path. This is by design — IFEO operates at the OS level
                // per executable name. Path-specific differentiation is handled by PowerThrottle only.
                RegistryPolicyManager::Instance().ApplyPolicy(lowerName, resolved);
                // When the registered path goes through a junction or a symbolic link, a process
                // of this target reports the real path, and its PowerThrottling record (applied
                // when the process is detected) belongs to the target too, if the real file has
                // the registered file name (BuildPolicyPaths leaves out others). Resolved here only
                // (config load, Service start), never at detection: a link target that changes
                // later is picked up at the next config load or Service start.
                const std::wstring realPath = ResolveFinalPath(resolved);
                if (!realPath.empty()) {
                    realPaths[resolved] = realPath;
                }
            } else {
                // File does not exist (not yet installed, portable app not plugged in, etc.)
                // Apply IFEO only — PowerThrottle requires a valid path in registry.
                // Full policy will be applied via ETW fallback (修正③) when the process starts
                // from the registered path.
                RegistryPolicyManager::Instance().ApplyIFEOOnly(lowerName);
                LOG_ALERT(L"[REGISTRY] Proactive: file not found, IFEO only: " + resolved);
            }
            registeredPaths.push_back({ resolved, lowerName });   // still configured: keep an earlier PowerThrottle record
            desiredNames.insert(lowerName);
        } else {
            // Name-only target: apply IFEO only (no path for PowerThrottle)
            std::wstring lowerName = FoldCase(target.name);
            RegistryPolicyManager::Instance().ApplyIFEOOnly(lowerName);
            desiredNames.insert(lowerName);
            desiredNameTargets.insert(lowerName);
        }
    }

    // The paths that may get registry policies: the registered paths and their real paths. The
    // same paths decide what detection writes (policyPaths_) and what Reconcile keeps.
    std::map<std::wstring, std::wstring> policyPaths = engine_logic::BuildPolicyPaths(
        registeredPaths, [&realPaths](const std::wstring& registered) {
            const auto it = realPaths.find(registered);
            return (it != realPaths.end()) ? it->second : std::wstring();
        });
    std::set<std::wstring> desiredPaths;
    for (const auto& entry : policyPaths) {
        desiredPaths.insert(entry.first);
    }
    // The match sets for tracking: the same registered paths and real paths, a real path of a link to
    // a differently named file included (tracked and enforced, never written to the registry). Set
    // here, after the Service reports RUNNING, with the real paths already resolved above (one open
    // per registered file), and before the InitialScan that follows every call.
    engine_logic::PathMatchSets matchSets = engine_logic::BuildPathMatchSets(
        registeredPaths, [&realPaths](const std::wstring& registered) {
            const auto it = realPaths.find(registered);
            return (it != realPaths.end()) ? it->second : std::wstring();
        });
    {
        CSLockGuard lock(targetCs_);
        policyPaths_ = std::move(policyPaths);
        targetPathSet_ = std::move(matchSets.paths);
        pathTargetFileNames_ = std::move(matchSets.fileNames);
        pathTargetAliasNames_ = std::move(matchSets.aliasFileNames);
        hasPathTargets_.store(!targetPathSet_.empty(), std::memory_order_release);
    }

    // Reconcile: remove policies no longer in config
    RegistryPolicyManager::Instance().ReconcileWithConfig(desiredNames, desiredPaths, desiredNameTargets);

    wchar_t buf[128];
    swprintf_s(buf, L"[REGISTRY] Proactive policies applied: %zu names + %zu paths",
               desiredNames.size(), desiredPaths.size());
    LOG_INFO(buf);
}

bool EngineCore::ApplyTargetRegistryPolicy(const std::wstring& name, const std::wstring& path,
                                           bool nameTargetWithoutCheck) {
    if (path.empty()) return false;
    const std::wstring lowerName = FoldCase(name);
    engine_logic::RegistryPolicyDecision decision;
    {
        CSLockGuard lock(targetCs_);
        decision = engine_logic::DecideRegistryPolicy(lowerName, path, targetNameSet_, policyPaths_);
    }

    switch (decision.action) {
    case engine_logic::RegistryPolicyAction::Apply: {
        // name-only: proactive had no path, apply full policy now (IFEO idempotent + PT new).
        // At detection without HasPolicy: it would always be false, but we make intent explicit.
        if (!nameTargetWithoutCheck && RegistryPolicyManager::Instance().HasPolicy(path)) return false;
        const bool ok = RegistryPolicyManager::Instance().ApplyPolicy(decision.exeName, path);
        if (ok) LOG_DEBUG(L"[REGISTRY] Name-only policy applied: " + decision.exeName);
        return ok;
    }
    case engine_logic::RegistryPolicyAction::ApplyIfMissing: {
        // path-based fallback: the file didn't exist at startup, or the process reports the real
        // path (same file name) of a registered junction or link. Applied with the registered name.
        if (RegistryPolicyManager::Instance().HasPolicy(path)) return false;
        const bool ok = RegistryPolicyManager::Instance().ApplyPolicy(decision.exeName, path);
        if (ok) LOG_DEBUG(L"[REGISTRY] Path-based fallback policy applied: " + decision.exeName);
        return ok;
    }
    case engine_logic::RegistryPolicyAction::None:
        // not a configured target (a child that is not a target, a process that only shares the
        // file name of a path target): per-process enforcement only
        return false;
    }
    return false;
}

void EngineCore::ApplyPoliciesToTrackedTargets() {
    // A tracked child that was not a target got no registry policy; once its name or path is
    // added to the config it gets them here, without waiting for its next start. Paths are the
    // ones stored at tracking time: no file I/O.
    std::set<std::pair<std::wstring, std::wstring>> tracked;   // (name, canonical path)
    {
        CSLockGuard lock(trackedCs_);
        for (const auto& [pid, tp] : trackedProcesses_) {
            if (!tp->fullPath.empty()) tracked.emplace(tp->name, tp->fullPath);
        }
    }
    size_t applied = 0;
    for (const auto& [name, path] : tracked) {
        if (stopRequested_.load()) break;
        if (ApplyTargetRegistryPolicy(name, path, /*nameTargetWithoutCheck=*/false)) ++applied;
    }
    if (applied > 0) {
        wchar_t buf[128];
        swprintf_s(buf, L"[REGISTRY] Policies applied for %zu name/path pairs of tracked processes that became targets",
                   applied);
        LOG_INFO(buf);
    }
}

void EngineCore::CleanupRemovedTargets() {
    const engine_logic::TargetMatchSets targets = CopyTargetMatchSets();

    // Processes nothing they are tracked for matches any more: neither the lineage (its own image and
    // the ancestors' when it was tracked, whether they are still there or not) nor its image as it is
    // now (the path may have been resolved since). Roots and children alike. Every process was tracked
    // for one of these, so a reload that leaves the sets equal removes nothing.
    std::vector<DWORD> toRemove;

    {
        CSLockGuard lock(trackedCs_);
        for (const auto& [pid, tp] : trackedProcesses_) {
            if (!engine_logic::LineageMatchesTargets(tp->lineage, targets) &&
                !engine_logic::ImageMatchesTargets({FoldCase(tp->name), tp->fullPath}, targets)) {
                toRemove.push_back(pid);
            }
        }
    }

    // Remove collected processes (delegates to RemoveTrackedProcess for proper cleanup)
    if (!toRemove.empty()) {
        for (DWORD pid : toRemove) {
            RemoveTrackedProcess(pid);
        }
        wchar_t logBuf[128];
        swprintf_s(logBuf, L"Removed %zu tracked processes (targets changed)",
                   toRemove.size());
        LOG_DEBUG(logBuf);
    }
}

size_t EngineCore::GetActiveProcessCount() const {
    CSLockGuard lock(trackedCs_);
    return trackedProcesses_.size();
}

// Health check info
HealthInfo EngineCore::GetHealthInfo() const {
    HealthInfo info = {};  // zero-initialize all fields
    info.engineRunning = running_.load();
    info.mode = operationMode_;
    info.activeProcesses = GetActiveProcessCount();
    info.totalViolations = totalViolations_.load();
    info.etwHealthy = processMonitor_.IsHealthy();
    info.etwEventCount = processMonitor_.GetEventCount();
    info.uptimeMs = (startTime_ > 0) ? (GetTickCount64() - startTime_) : 0;

    // Phase breakdown + active process details
    {
        CSLockGuard lock(trackedCs_);
        for (const auto& [pid, tp] : trackedProcesses_) {
            switch (tp->phase) {
                case ProcessPhase::AGGRESSIVE: info.aggressiveCount++; break;
                case ProcessPhase::STABLE:     info.stableCount++; break;
                case ProcessPhase::PERSISTENT: info.persistentCount++; break;
            }

            ActiveProcessDetail detail;
            detail.pid = tp->pid;
            detail.name = tp->name;
            switch (tp->phase) {
                case ProcessPhase::AGGRESSIVE: detail.phase = "AGGRESSIVE"; break;
                case ProcessPhase::STABLE:     detail.phase = "STABLE"; break;
                case ProcessPhase::PERSISTENT: detail.phase = "PERSISTENT"; break;
            }
            detail.violations = tp->violationCount;
            detail.isChild = tp->isChild;
            info.activeProcessDetails.push_back(std::move(detail));
        }
    }

    // Wakeup counters
    info.wakeupConfigChange = wakeupConfigChange_.load();
    info.wakeupSafetyNet = wakeupSafetyNet_.load();
    info.wakeupEnforcementRequest = wakeupEnforcementRequest_.load();
    info.wakeupProcessExit = wakeupProcessExit_.load();

    // PERSISTENT enforce counters
    info.persistentEnforceApplied = persistentEnforceApplied_.load();
    info.persistentEnforceSkipped = persistentEnforceSkipped_.load();

    // Enforcement telemetry
    {
        uint32_t count = enforceCount_.load(std::memory_order_relaxed);
        info.totalEnforcements = count;
        info.enforceSuccessCount = enforceSuccessCount_.load(std::memory_order_relaxed);
        info.enforceFailCount = enforceFailCount_.load(std::memory_order_relaxed);
        info.enforceLatencyMaxUs = enforceLatencyMaxUs_.load(std::memory_order_relaxed);
        info.enforceLatencyAvgUs = (count > 0)
            ? static_cast<uint32_t>(enforceLatencySumUs_.load(std::memory_order_relaxed) / count)
            : 0;
    }

    // Shutdown warnings
    info.shutdownWarnings = shutdownWarnings_.load();

    // Error counters
    info.error5Count = error5Count_.load();
    info.error87Count = error87Count_.load();

    // Config monitoring
    info.configChangeDetected = configChangeDetected_.load();
    info.configReloadCount = configReloadCount_.load();

    // Queue optimization
    info.etwThreadDeduped = etwThreadDeduped_.load(std::memory_order_relaxed);

    // Last enforcement timestamp
    info.lastEnforceTimeMs = lastEnforceTimeMs_.load(std::memory_order_relaxed);

    return info;
}

} // namespace unleaf
