#pragma once
// UnLeaf - Engine Core (Event-Driven Architecture)

#include "../common/types.h"
#include "../common/scoped_handle.h"
#include "../common/config.h"
#include "../common/logger.h"
#include "process_monitor.h"
#include "perf_trace.h"
#include "../common/registry_manager.h"
#include "../engine/engine_logic.h"
#include <tlhelp32.h>
#include <map>
#include <set>
#include <list>
#include <unordered_map>
#include <vector>
#include <atomic>
#include <thread>
#include <queue>
#include <deque>
#include <memory>
#include <utility>
#include <chrono>
#include <string>

// Linker-level guard against accidental timeBeginPeriod usage
#pragma detect_mismatch("UnLeaf_NoHighResTimer", "enforced")

namespace unleaf {

// Process monitoring phase — imported from engine_logic (pure C++ module)
using ProcessPhase = engine_logic::ProcessPhase;

// Enforcement request type (queued from ETW callbacks and timers)
enum class EnforcementRequestType : uint8_t {
    ETW_PROCESS_START,       // New target process detected via ETW
    ETW_THREAD_START,        // Thread created in tracked process (EcoQoS trigger)
    DEFERRED_VERIFICATION,   // Timer-based verification during AGGRESSIVE phase
    PERSISTENT_ENFORCE,      // Periodic enforcement for PERSISTENT phase
    SAFETY_NET,              // Insurance consistency check (not monitoring)
    ETW_PRIORITY_CHANGE      // A thread of a tracked process lowered its priority (EcoQoS trigger; NON-CRITICAL)
};

// Enforcement request structure (queued for processing by EngineControlLoop)
struct EnforcementRequest {
    DWORD pid;
    EnforcementRequestType type;
    uint8_t verifyStep;      // For DEFERRED_VERIFICATION: 1=200ms, 2=1s, 3=3s (after the first enforcement of a new process: 1..6; after a violation during those, more steps at their remaining times); 0 = the re-check of a thread start event that came within the rate limit (kThreadEventRecheckStep)
    uint32_t timerSeq;       // For DEFERRED_VERIFICATION: sequence number of the timer that sent it
    uint64_t queueSeq = 0;   // The order it was queued in (EngineCore::enqueueSeq_; 1 from the first)
    DWORD tid = 0;           // ETW_PRIORITY_CHANGE: the thread whose priority was lowered (0 = none)
    DWORD parentPid;         // ETW_PROCESS_START: parent PID (0 if none)
    std::wstring imageName;  // ETW_PROCESS_START: process image name
    std::wstring imagePath;  // ETW_PROCESS_START: full image path
    bool parentTracked = false; // ETW_PROCESS_START: the parent was tracked at the callback
    uint32_t targetGeneration = 0; // ETW_PROCESS_START: EngineCore::targetGeneration_ at the callback
    engine_logic::Lineage parentLineage; // ETW_PROCESS_START: the parent's, if it was tracked at the callback
    bool earlyParent = false; // ETW_PROCESS_START: queued only because its parent's start request was still
                              // pending (not yet tracked) at the callback (engine_logic::DecideProcessStart)
    bool parentExited = false; // ETW_PROCESS_START: the parent seen at the callback was an exited one
                               // (exitedParents_), not one in the tracked table
#ifdef UNLEAF_PERF_TRACE
    // Measurement trace only: the times of the ETW event this request was built for (0 if not in a callback)
    uint64_t perfEventFt = perf::tl_eventFt;
    uint64_t perfRecvFt  = perf::tl_recvFt;
#endif

    EnforcementRequest() : pid(0), type(EnforcementRequestType::ETW_PROCESS_START),
                           verifyStep(0), timerSeq(0), parentPid(0) {}
    EnforcementRequest(DWORD p, EnforcementRequestType t, uint8_t step = 0, uint32_t seq = 0)
        : pid(p), type(t), verifyStep(step), timerSeq(seq), parentPid(0) {}
    EnforcementRequest(DWORD p, DWORD parent, const std::wstring& name, const std::wstring& path)
        : pid(p), type(EnforcementRequestType::ETW_PROCESS_START),
          verifyStep(0), timerSeq(0), parentPid(parent), imageName(name), imagePath(path) {}
};

// Wait handle indices for WaitForMultipleObjects
enum WaitIndex : DWORD {
    WAIT_STOP = 0,               // stopEvent_ - service stop signal
    WAIT_CONFIG_CHANGE = 1,      // configChangeHandle_ - FindFirstChangeNotification
    WAIT_SAFETY_NET = 2,         // safetyNetTimer_ - Waitable Timer (10s)
    WAIT_ENFORCEMENT_REQUEST = 3, // enforcementRequestEvent_ - queue has items
    WAIT_PROCESS_EXIT = 4,       // hWakeupEvent_ - process exit pending removal
    WAIT_COUNT = 5
};

// Deferred verification timer context (forward declaration - defined after TrackedProcess)
struct DeferredVerifyContext;

// Operation mode for graceful degradation
enum class OperationMode {
    NORMAL,         // ETW + QuickRescan (full functionality)
    DEGRADED_ETW    // QuickRescan only (ETW failed)
};

// Active process detail for structured JSON output
struct ActiveProcessDetail {
    DWORD pid;
    std::wstring name;
    std::string phase;       // "AGGRESSIVE", "STABLE", "PERSISTENT"
    uint32_t violations;
    bool isChild;
};

// Health check info structure
struct HealthInfo {
    // Existing
    bool engineRunning;
    OperationMode mode;
    size_t activeProcesses;
    uint32_t totalViolations;
    bool etwHealthy;
    uint32_t etwEventCount;
    uint64_t uptimeMs;

    // Phase breakdown
    uint32_t aggressiveCount;
    uint32_t stableCount;
    uint32_t persistentCount;

    // Wakeup counters
    uint32_t wakeupConfigChange;
    uint32_t wakeupSafetyNet;
    uint32_t wakeupEnforcementRequest;
    uint32_t wakeupProcessExit;

    // PERSISTENT enforce applied/skipped
    uint32_t persistentEnforceApplied;
    uint32_t persistentEnforceSkipped;

    // Enforcement telemetry
    uint32_t totalEnforcements;      // Total PulseEnforceV6 calls
    uint32_t enforceSuccessCount;    // Successful enforcements
    uint32_t enforceFailCount;       // Failed enforcements
    uint32_t enforceLatencyAvgUs;    // Average latency (microseconds)
    uint32_t enforceLatencyMaxUs;    // Maximum latency (microseconds)

    // Shutdown warnings
    uint32_t shutdownWarnings;

    // Error counters
    uint32_t error5Count;
    uint32_t error87Count;

    // Config monitoring
    uint32_t configChangeDetected;
    uint32_t configReloadCount;

    // Queue optimization
    uint32_t etwThreadDeduped;

    // Last enforcement timestamp (Unix Epoch milliseconds, system_clock based)
    uint64_t lastEnforceTimeMs;

    // Active process details (structured)
    std::vector<ActiveProcessDetail> activeProcessDetails;
};

// Windows version information for compatibility
struct WindowsVersionInfo {
    DWORD major;
    DWORD minor;
    DWORD build;
    bool isWindows11OrLater;  // Build >= 22000

    WindowsVersionInfo() : major(0), minor(0), build(0), isWindows11OrLater(false) {}
};

// Forward declaration for wait callback context
struct WaitCallbackContext;

// NtSetInformationProcess function pointer type
typedef NTSTATUS(NTAPI* PFN_NtSetInformationProcess)(
    HANDLE ProcessHandle,
    ULONG ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength
);

// NtQueryInformationProcess function pointer type (for diagnostics)
typedef NTSTATUS(NTAPI* PFN_NtQueryInformationProcess)(
    HANDLE ProcessHandle,
    ULONG ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength,
    PULONG ReturnLength
);

// Tracked process information
struct TrackedProcess {
    DWORD pid;
    DWORD parentPid;
    std::wstring name;
    std::wstring fullPath;            // Normalized absolute path (GetFinalPathNameByHandleW); empty if unresolved
    ScopedHandle processHandle;       // Control handle (0x1200)
    ScopedHandle waitProcessHandle;   // Exit detection handle (SYNCHRONIZE)
    HANDLE waitHandle;                // RegisterWaitForSingleObject handle
    bool isChild;
    // Why it is tracked: its image and those of the ancestors it was tracked under. Set when it is
    // tracked; afterwards only its own image with a path resolved later (Safety Net) is added. A config
    // reload keeps it while one of them matches a target (engine_logic::Lineage). Under trackedCs_.
    engine_logic::Lineage lineage;

    // Phase-based enforcement
    ProcessPhase phase;           // Current monitoring phase
    ULONGLONG phaseStartTime;     // When current phase started
    ULONGLONG lastCheckTime;      // Last EcoQoS check time
    ULONGLONG lastPriorityCheck;  // Last priority check time
    uint32_t violationCount;      // EcoQoS re-enablement count

    // Self-healing (counted for diagnostics; there is no retry schedule)
    uint8_t consecutiveFailures;
    DWORD lastErrorCode;

    ULONGLONG lastViolationTime;     // Last violation timestamp (0 = never)

    // ETW boost for PERSISTENT phase (rate-limited instant response)
    ULONGLONG lastEtwEnforceTime;    // Last ETW-triggered enforce time (for rate limiting)
    // enqueueSeq_ just before that check read the state (0 = never): a thread start request queued
    // up to it came before the read (IsThreadEventCoveredByCheck)
    uint64_t threadEventCheckSeq;
    // When an enforcement of a priority change last failed to clear the process's EcoQoS (0 = the
    // last one did not): the next ones wait kPriorityEnforceRetryHoldMs (IsPriorityEnforceHeld)
    ULONGLONG prioEnforceFailTime;

    // EcoQoS state micro-cache (reduces NtQueryInformationProcess calls during burst)
    bool ecoQosCached;               // Cache valid flag
    bool ecoQosCachedValue;          // Cached EcoQoS state
    ULONGLONG ecoQosCacheTime;       // Cache timestamp
    uint64_t ecoQosCacheQueueSeq;    // enqueueSeq_ just before the cached state was read

    // Timer handles for deferred verification and persistent enforcement
    // One-shot timer: AGGRESSIVE = deferred verification (steps 1..); STABLE / PERSISTENT = empty, or
    // the re-check of a thread start event that came within the rate limit (step 0) and nothing else
    HANDLE deferredTimer;
    HANDLE persistentTimer;          // PERSISTENT phase periodic enforcement timer
    DeferredVerifyContext* persistentTimerContext;  // Recurring timer context (owned pointer)
    DeferredVerifyContext* deferredTimerContext;    // One-shot timer context (owned pointer)
    // When the one-shot timer is due to fire (0 = no timer): its request lost in a full queue is
    // queued again by the Safety Net (engine_logic::DecideDeferredRecovery)
    ULONGLONG deferredDueTime;

    bool needsPolicyRetry;               // true = fullPath unresolved at tracking time, SafetyNet will retry

    // The current deferred verification is the one after the first enforcement (the longer schedule,
    // FIRST_TRACKING_VERIFY_AT_MS; not with the legacy ETW settings). A violation restarts it with the
    // shorter one, which then goes on at the remaining times of the longer one (counted from
    // firstVerifyStartTime).
    bool firstTrackingVerify;
    ULONGLONG firstVerifyStartTime;  // When that longer one was scheduled (0 = it was not)

    TrackedProcess()
        : pid(0), parentPid(0), fullPath(), waitHandle(nullptr), isChild(false)
        , phase(ProcessPhase::AGGRESSIVE), phaseStartTime(0)
        , lastCheckTime(0), lastPriorityCheck(0), violationCount(0)
        , consecutiveFailures(0), lastErrorCode(0)
        , lastViolationTime(0)
        , lastEtwEnforceTime(0), threadEventCheckSeq(0), prioEnforceFailTime(0)
        , ecoQosCached(false), ecoQosCachedValue(false), ecoQosCacheTime(0), ecoQosCacheQueueSeq(0)
        , deferredTimer(nullptr), persistentTimer(nullptr)
        , persistentTimerContext(nullptr)
        , deferredTimerContext(nullptr)
        , deferredDueTime(0)
        , needsPolicyRetry(false)
        , firstTrackingVerify(false), firstVerifyStartTime(0) {}
};

// Deferred verification timer context (defined after TrackedProcess for shared_ptr)
struct DeferredVerifyContext {
    class EngineCore* engine;
    DWORD pid;
    uint8_t step;  // Deferred verification: 1.. (0 = the re-check of a thread start event); persistent: 0
    // Deferred verification timers: a sequence number unique to this timer, carried by the
    // request it sends so that a stale request is told apart from the current timer's.
    // Persistent timers: 0 (not used).
    uint32_t seq;
    std::shared_ptr<TrackedProcess> process;  // prevent premature destruction
};

class EngineCore {
public:
    // Singleton access
    static EngineCore& Instance();

    // Initialize engine with base directory
    bool Initialize(const std::wstring& baseDir);

    // Start all monitoring threads
    void Start();

    // Stop all monitoring
    void Stop();

    // Is engine running?
    bool IsRunning() const { return running_.load(); }

    // Get active tracked process count
    size_t GetActiveProcessCount() const;

    // Get health check info
    HealthInfo GetHealthInfo() const;

private:
    EngineCore();
    ~EngineCore();
    EngineCore(const EngineCore&) = delete;
    EngineCore& operator=(const EngineCore&) = delete;

    // === Event-Driven Architecture ===

    // ETW callback: called immediately when a process starts (~1ms)
    // imagePath: full path hint from ETW (may be empty/8.3/device-format — hint only)
    void OnProcessStart(DWORD pid, DWORD parentPid,
                        const std::wstring& imageName, const std::wstring& imagePath);

    // ETW callback for thread creation events (triggers for tracked processes in STABLE and
    // PERSISTENT; a check is rate-limited, and an event within the limit is re-checked when it ends)
    void OnThreadStart(DWORD threadId, DWORD ownerPid);

    // ETW callback for a lowered thread priority (any phase): an application that puts EcoQoS on
    // lowers a priority at the same time. Queues a check for a tracked process.
    void OnPriorityChange(DWORD pid, DWORD threadId);

    // Main event-driven control loop
    // Waits on: stopEvent, configChangeHandle, safetyNetTimer, enforcementRequestEvent
    void EngineControlLoop();

    // Enqueue an enforcement request (called from ETW callbacks and timers)
    bool EnqueueRequest(const EnforcementRequest& req);   // false: dropped (queue full)

    // Process the queued enforcement requests: up to ENFORCEMENT_CRITICAL_PER_TICK CRITICAL ones (the
    // event is signalled again when some are left) and all NON-CRITICAL ones
    void ProcessEnforcementQueue();
    // The second half of ProcessEnforcementQueue: dispatches a batch taken out of the queues
    void DispatchQueuedRequests(const std::deque<EnforcementRequest>& critical,
                                std::deque<EnforcementRequest>& nonCritical);

    // Dispatch a single enforcement request
    void DispatchEnforcementRequest(const EnforcementRequest& req);

    // Handle config file change notification.
    // Returns true when the file could not be read yet (being written) and should be retried.
    bool HandleConfigChange();

    // SAFETY NET - Insurance consistency check (NOT monitoring)
    // Checks only tracked processes for EcoQoS re-enablement
    void HandleSafetyNetCheck();
    // Safety Net: one-shot deferred timers whose request was dropped by a full queue
    // (engine_logic::DecideDeferredRecovery). Control thread.
    void RecoverLostDeferredRequests();

    // Process pending removal queue (called from EngineControlLoop only)
    void ProcessPendingRemovals();

    // Schedule deferred verification timer (AGGRESSIVE phase). givenDelayMs: the delay when not 0
    // (NextDeferredVerifyDelayMs), else the step's delay in the schedule of the sequence
    bool ScheduleDeferredVerification(DWORD pid, uint8_t step, DWORD givenDelayMs = 0);   // true: timer set

    // Cancel all timers for a process (cleanup)
    // timersToDelete / ctxToDelete are accumulator vectors; deletion happens outside lock
    void CancelProcessTimers(TrackedProcess& tp,
                             std::vector<HANDLE>& timersToDelete,
                             std::vector<DeferredVerifyContext*>& ctxToDelete);

    // Detach the one-shot timer (deferredTimer) and its context into the accumulators, deleted
    // outside the lock. Call it before scheduling another one-shot timer while holding trackedCs_
    // (so that ScheduleDeferredVerification never deletes a timer under the lock).
    void DetachDeferredTimer(TrackedProcess& tp,
                             std::vector<HANDLE>& timersToDelete,
                             std::vector<DeferredVerifyContext*>& ctxToDelete);

    // The check of a thread start event (STABLE, PERSISTENT), or its re-check once the rate limit
    // ended (recheck: reads the state again, not from the cache). STABLE: a violation goes to
    // AGGRESSIVE or PERSISTENT; PERSISTENT: enforces. Call with trackedCs_ held.
    void CheckOnThreadEvent(TrackedProcess& tp, DWORD pid, ULONGLONG now, bool recheck,
                            std::vector<HANDLE>& timersToDelete,
                            std::vector<DeferredVerifyContext*>& ctxToDelete);

    // A violation found in STABLE by an event check (thread start, priority change): enforce,
    // count it, then AGGRESSIVE (deferred verification from step 1) or PERSISTENT. `via` names the
    // check for the log. Returns whether the process's EcoQoS was cleared. Call with trackedCs_ held.
    bool HandleStableViolation(TrackedProcess& tp, DWORD pid, ULONGLONG now, const wchar_t* via,
                               std::vector<HANDLE>& timersToDelete,
                               std::vector<DeferredVerifyContext*>& ctxToDelete);

    // EcoQoS found ON by the check of a priority change, in any phase, handled as the phase's own
    // checks handle a violation: STABLE as a thread event, AGGRESSIVE as a deferred verification,
    // PERSISTENT as the 5 s enforcement. Returns false when it waits for a failed one of the process
    // (IsPriorityEnforceHeld; nothing done then), true when it enforced (cleared or not: the
    // enforcement went over every thread either way). Call with trackedCs_ held.
    bool EnforceOnPriorityChange(TrackedProcess& tp, DWORD pid, ULONGLONG now, const wchar_t* via,
                                 std::vector<HANDLE>& timersToDelete,
                                 std::vector<DeferredVerifyContext*>& ctxToDelete);

    // The thread-level check of a priority change: the thread's EcoQoS off if it is on (no priority
    // change). Nothing when the state cannot be read here (threadQosQueryable_). recheck: counted as
    // found by a re-check.
    void CheckThreadOnPriorityChange(DWORD pid, DWORD tid, bool recheck);

    // Adds (pid, tid) to the re-checks after a lowered priority (control thread)
    void AddPriorityRecheck(DWORD pid, DWORD tid, ULONGLONG now);

    // One round of the re-checks when its tick is due, or the rest of an unfinished round (control
    // thread, every pass of the control loop whatever woke it)
    void ProcessPriorityRechecks();

    // The thread-level rescue of the safety net: the threads of the next tracked processes
    // (kRescueProcessesPerSafetyNet), EcoQoS off where it is on (control thread)
    void RescueThreadThrottling();

    // Start persistent enforcement timer
    void StartPersistentTimer(DWORD pid);

    // Timer callback for deferred verification (thread pool)
    static void CALLBACK DeferredVerifyTimerCallback(PVOID lpParameter, BOOLEAN timerOrWaitFired);

    // Timer callback for persistent enforcement (thread pool)
    static void CALLBACK PersistentEnforceTimerCallback(PVOID lpParameter, BOOLEAN timerOrWaitFired);

    // Periodic maintenance (ETW health, scans, stats - piggybacks on wakeups)
    void PerformPeriodicMaintenance(ULONGLONG now);

    // === Process management ===

    // Apply optimization to a single process
    // `ancestors`: the lineage handed on by the processes it is tracked under (a child's; null for a root)
    bool ApplyOptimization(DWORD pid, const std::wstring& name, bool isChild,
                           DWORD parentPid = 0, const std::wstring& preResolvedPath = L"",
                           const engine_logic::Lineage& ancestors = {});

    // Inner implementation: receives an already-opened process handle + resolved path
    bool ApplyOptimizationWithHandle(DWORD pid, const std::wstring& name, bool isChild,
                                     DWORD parentPid, ScopedHandle&& scopedHandle,
                                     const std::wstring& resolvedPath,
                                     const engine_logic::Lineage& ancestors = {});

    // Update phase for a tracked process
    void UpdatePhase(DWORD pid, ULONGLONG now);

    // Callback when a tracked process exits
    static void CALLBACK OnProcessExit(PVOID lpParameter, BOOLEAN timerOrWaitFired);

    // Remove tracking for a process. `keepIfExited` (ProcessPendingRemovals only): a process that has
    // exited is kept in exitedParents_ for its children's late start events
    void RemoveTrackedProcess(DWORD pid, bool keepIfExited = false);

    // Stateless pulse enforcement (Set-only, no Get)
    bool PulseEnforce(HANDLE hProcess, DWORD pid, bool isIntensive);

    // Enhanced pulse enforcement with NtSetInformationProcess
    bool PulseEnforceV6(HANDLE hProcess, DWORD pid, bool isIntensive);

    // Apply registry policy for a target process
    bool ApplyRegistryPolicy(const std::wstring& exePath, const std::wstring& exeName);

    // Consolidated thread throttling
    // @param aggressive: true for aggressive boost, false for conservative
    int DisableThreadThrottling(DWORD pid, bool aggressive);

    // Centralized state update after enforcement
    void UpdateEnforceState(DWORD pid, ULONGLONG now, bool success);

    // Self-healing error handling
    void HandleEnforceError(HANDLE hProcess, DWORD pid, DWORD error);
    bool ReopenProcessHandle(DWORD pid);

    // Set process phase externally
    void SetProcessPhase(DWORD pid, ProcessPhase phase);

    // === State checks ===

    // Check if EcoQoS (Efficiency Mode) is currently enabled
    bool IsEcoQoSEnabled(HANDLE hProcess) const;

    // Cached version: avoids repeated NtQueryInformationProcess during burst
    bool IsEcoQoSEnabledCached(TrackedProcess& tp, ULONGLONG now);

    // Phase-based enforcement handler
    void ProcessPhaseEnforcement(DWORD pid, HANDLE hProcess, ProcessPhase phase, ULONGLONG now);

    // Phase-specific enforcement handlers
    void HandleAggressivePhase(TrackedProcess& tp, DWORD pid, HANDLE hProcess, ULONGLONG now);
    void HandleStablePhase(TrackedProcess& tp, DWORD pid, HANDLE hProcess, ULONGLONG now);
    void HandlePersistentPhase(TrackedProcess& tp, DWORD pid, HANDLE hProcess, ULONGLONG now);

    // Check if PID is being tracked
    bool IsTracked(DWORD pid) const;
    // Tracked, or an exited process still held in exitedParents_ (its pid is still that process): not
    // to be tracked again (a late start event or a scan of a process that has exited)
    bool IsTrackedOrExited(DWORD pid) const;

    // Check if this is a target process name (name-only set)
    bool IsTargetName(const std::wstring& name) const;

    // Check if fullPathLower matches any path target (with name fallback)
    bool IsTargetPath(const std::wstring& fullPathLower) const;

    // lock-free check: true when any path-based targets are configured
    bool HasPathTargets() const;

    // Resolve process image path via QueryFullProcessImageNameW + GetFinalPathNameByHandleW
    // Returns normalized lowercase absolute path, or empty string on failure (no fallback)
    std::wstring ResolveProcessPath(HANDLE hProcess) const;

    // Normalize a file path via GetFullPathNameW (no file handle needed — works for non-existent files)
    // Returns lowercase absolute path with prefixes stripped, or empty string on failure
    static std::wstring CanonicalizePath(const std::wstring& rawPath);

    // Check if a file exists on disk (GetFileAttributesW)
    static bool FileExistsW(const std::wstring& path);

    // Try to apply optimization by resolving and matching full path (path-target branch)
    // Opens handle, resolves path, checks targetPathSet_, delegates to ApplyOptimizationWithHandle
    void TryApplyByPath(DWORD pid, const std::wstring& name);

    // §9.14-E: SafetyNet 2-pass round-robin scan for missed targets
    void ScanRunningProcessesForMissedTargets(int maxScan);
    // Try to apply optimization for a single process if it matches a target (SafetyNet recovery)
    // Returns true if optimization was applied (new tracking started)
    // `parentPid`: its parent in the list; when tracked, its lineage is handed on
    bool TryApplyIfMissedTarget(DWORD pid, const wchar_t* exeName, DWORD parentPid = 0);
    // ApplyOptimization from a scan (InitialScan, InitialScanForDegradedMode, TryApplyIfMissedTarget).
    // A process it newly tracks is logged ("[SCAN] Picked up:", DEBUG): one the ETW path did not
    // track first. Returns ApplyOptimization's result.
    bool ApplyOptimizationFromScan(DWORD pid, const std::wstring& name, bool isChild, DWORD parentPid,
                                   const engine_logic::Lineage& ancestors = {});

    // §9.18: Lightweight Toolhelp32 probe used by ETW stall detection.
    // Returns true if at least one running process matches targetNameSet_ /
    // pathTargetFileNames_. No descendant collection, no policy work.
    bool HasAnyTargetRunning() const;

    // §9.18: ETW restart helper — Stop / Sleep(50ms) / Start / state update.
    // Sets etwState_ = VERIFYING_RECOVERY (Start success) or DEGRADED (Start failure).
    // ★ etwState_ と operationMode_ は常に同時更新する。
    bool RestartETW();

    // Phase B checks of a low-latency ETW session (see ETW_RECEPTION_THREAD_WINDOW_MS). When one
    // fails: the legacy session settings for good, and RestartETW(). Returns true when it restarted.
    bool CheckLowLatencyEtwSession(ULONGLONG now);

    // Check if parent is being tracked. `targetGeneration` (if given): targetGeneration_, read under the
    // same trackedCs_ hold; `lineage` (if given): the tracked parent's (left as it is when not tracked).
    // `includeExited`: a parent removed on its exit within the grace (exitedParents_) counts too, read
    // under the same hold; `exited` (if given) tells it was one of those.
    bool IsTrackedParent(DWORD parentPid, uint32_t* targetGeneration = nullptr,
                         engine_logic::Lineage* lineage = nullptr, bool includeExited = false,
                         bool* exited = nullptr) const;
    // The stored path (and lineage, if asked) of a tracked process; false when not tracked
    bool GetTrackedPath(DWORD pid, std::wstring& fullPath, engine_logic::Lineage* lineage = nullptr) const;
    // Check if a process start request of the parent is queued and not yet dispatched (pendingStarts_)
    bool IsPendingStart(DWORD parentPid) const;

    // === Configuration ===

    // Release all kernel handles (idempotent - safe for multiple calls)
    void CleanupHandles();

    // Build target set from config
    void RefreshTargetSet();

    // Proactive policy generation from config (IFEO for name targets, IFEO+PT for path targets)
    void ApplyProactivePolicies();

    // Registry policy of a detected or tracked process: configured targets only (§10.5). A process
    // that is not a configured target (a child that is not a target, ...) writes nothing.
    // nameTargetWithoutCheck: apply a name-only target without the HasPolicy check (detection).
    // Returns true if ApplyPolicy was called and succeeded. No file I/O besides the registry layer.
    bool ApplyTargetRegistryPolicy(const std::wstring& name, const std::wstring& path,
                                   bool nameTargetWithoutCheck);

    // After a config load: tracked processes (with a known path) that became configured targets
    // get the registry policies they lack, as a newly detected process would.
    void ApplyPoliciesToTrackedTargets();

    // Remove tracked processes whose lineage (and own image) matches no target any more
    void CleanupRemovedTargets();

    // A copy of the target match sets (under targetCs_), to tell whether a config reload changed them
    engine_logic::TargetMatchSets CopyTargetMatchSets() const;

    // Initial scan for existing target processes
    void InitialScan();

    // Initial scan for existing target processes (startup only)
    // Also used as fallback in DEGRADED_ETW mode
    void InitialScanForDegradedMode();

    // === Members ===

    std::wstring baseDir_;
    std::atomic<bool> running_;
    std::atomic<bool> stopRequested_;

    // Event-driven thread management
    ProcessMonitor processMonitor_;       // ETW-based process monitor
    std::thread engineControlThread_;     // Single control thread
    HANDLE stopEvent_;                    // Service stop signal (manual reset)

    // Event-driven synchronization handles
    HANDLE timerQueue_;                   // Timer Queue for deferred verification and persistent timers
    HANDLE configChangeHandle_;           // FindFirstChangeNotification handle
    HANDLE configPlaceholderEvent_;       // Never-signaled event; fills WAIT_CONFIG_CHANGE when no watch handle exists
    HANDLE safetyNetTimer_;             // Waitable Timer for safety net (10s)
    HANDLE enforcementRequestEvent_;      // Auto-reset event to signal queue has items
    HANDLE hWakeupEvent_;                 // Auto-reset event for process exit wakeup

    // Pending process removal queue (populated by OnProcessExit callback, drained by EngineControlLoop)
    std::queue<DWORD> pendingRemovalPids_;
    mutable CriticalSection pendingRemovalCs_;

    // Enforcement request queue (thread-safe) — 2-queue CRITICAL/NON-CRITICAL split (§9.14-A)
    // CRITICAL: ETW_PROCESS_START, DEFERRED_VERIFICATION, PERSISTENT_ENFORCE, SAFETY_NET
    // NON-CRITICAL: ETW_THREAD_START (high-frequency, droppable at SOFT_LIMIT)
    std::deque<EnforcementRequest> criticalQueue_;
    std::deque<EnforcementRequest> nonCriticalQueue_;
    mutable CriticalSection queueCs_;   // ZERO-I/O, no blocking — deque ops only
    // ETW_PROCESS_START requests queued and not yet done, per pid (guarded by queueCs_). Added when
    // queued, removed at the end of their dispatch (after ApplyOptimization tracked the process) or
    // when evicted. The callback queues a child of a pending parent (DecideProcessStart). Never held
    // together with trackedCs_.
    engine_logic::PendingStarts pendingStarts_;
    // Tracked parents removed while a start request naming them was queued, with the last queue number
    // at the removal: those requests are still dispatched as children (engine_logic::RemovedParents).
    // Control thread only (ProcessPendingRemovals and the dispatch), no lock.
    engine_logic::RemovedParents removedParents_;
    // Moved on (under trackedCs_) by a config reload that changed the target match sets, after it
    // untracked the processes no longer targets: a start request's parentTracked counts only in the
    // generation it was read in (engine_logic::IsChildOfTrackedParent). Read by the callback together
    // with the tracked parent (IsTrackedParent), by the dispatch on the control thread.
    std::atomic<uint32_t> targetGeneration_{0};
    std::atomic<uint32_t> enforcementDropCount_{0};
    std::atomic<uint32_t> criticalDropCount_{0};    // §9.14-A: HARD_LIMIT 超過によるドロップ数
    std::atomic<uint32_t> criticalEvictCount_{0};   // §9.14-A: TOTAL_LIMIT eviction（rotation）数（drop とは区別）

    // Tracked processes (PID -> TrackedProcess)
    std::map<DWORD, std::shared_ptr<TrackedProcess>> trackedProcesses_;
    mutable CriticalSection trackedCs_;
    // Tracked processes removed on their exit (ProcessPendingRemovals), each holding a handle to the
    // exited process (its pid is not reused while held), for EXITED_PARENT_GRACE_MS: a child whose start
    // event comes after its parent's removal is still a child (IsTrackedParent with includeExited, by
    // the callback and the dispatch only). Added in the same trackedCs_ hold that takes the process out
    // of trackedProcesses_. Guarded by trackedCs_; released handles are closed outside it.
    engine_logic::ExitedParents<ScopedHandle> exitedParents_{EXITED_PARENT_GRACE_MS, MAX_EXITED_PARENTS};

    // Wait callback context tracking for safe cleanup
    std::map<DWORD, WaitCallbackContext*> waitContexts_;

    // Target process sets (all protected by targetCs_)
    std::set<std::wstring> targetNameSet_;       // lowercase exe names (name-only targets)
    // Path targets (engine_logic::BuildPathMatchSets). RefreshTargetSet puts in the registered paths
    // and names only (it opens no file: it runs before the Service reports RUNNING);
    // ApplyProactivePolicies adds the real paths it resolves (before every InitialScan).
    std::set<std::wstring> targetPathSet_;       // GetFinalPathNameByHandleW-normalized full paths:
                                                 // registered paths and their real paths
    std::set<std::wstring> pathTargetFileNames_; // the registered paths' exe names (pre-filter and the
                                                 // file name fallback)
    std::set<std::wstring> pathTargetAliasNames_; // real paths' exe names that differ from the
                                                  // registered ones (the scans' pre-filter only)
    size_t                 pathTargetCount_ = 0; // path targets configured (for the logs)
    std::atomic<bool>      hasPathTargets_;      // lock-free: true when targetPathSet_ non-empty
    // Paths of the path targets that may get registry policies (each registered path and its real
    // path through junctions and symbolic links, when the real file has the same name), each with
    // the exe name of its registered path.
    // Built by ApplyProactivePolicies, the same paths it passes to ReconcileWithConfig; only
    // re-resolved at config load and at Service start.
    std::map<std::wstring, std::wstring> policyPaths_;
    mutable CriticalSection targetCs_;

    // Enforcement statistics
    std::atomic<uint32_t> totalViolations_;
    ULONGLONG lastStatsLogTime_;
    ULONGLONG lastDiagLogTime_;   // tracks DIAG_LOG_INTERVAL_MS cadence (independent of stats)
    uint32_t  lastDiagLostCount_; // lostEventCount_ snapshot at previous DIAG tick (for delta)
    LARGE_INTEGER qpcFreq_;       // QueryPerformanceFrequency cache (initialized in Start())

    // EngineControlLoop thread ID (set at loop entry, cleared at loop exit).
    // Debug-only: used for thread ownership assertions in loop-exclusive functions.
    // atomic<DWORD>: visibility guarantee for reads from other threads (misuse detection).
    std::atomic<DWORD> engineControlThreadId_{0};

    // Self-healing statistics
    std::atomic<uint32_t> totalRetries_;
    std::atomic<uint32_t> totalHandleReopen_;

    // Last safety net check time (for logging only, not timing)
    ULONGLONG lastSafetyNetTime_;

    // §9.14-E: SafetyNet 2-pass round-robin scan state
    ULONGLONG lastSafetyScanTime_{0};      // last ScanRunningProcessesForMissedTargets invocation
    DWORD     lastScannedPid_{0};          // round-robin cursor (monotonically increasing via std::max)
    uint32_t  lastCheckedDropCount_{0};    // differential drop detection baseline
    std::atomic<uint32_t> safetyRecoveredCount_{0};  // missed-target recovery counter
    std::atomic<uint32_t> deferredRecoveredCount_{0};  // deferred timer requests queued again (Safety Net)

    // Last process liveness check time (zombie cleanup)
    ULONGLONG lastProcessLivenessCheck_;

    // Last errorLogSuppression_ cleanup time
    ULONGLONG lastSuppressionCleanup_;

    // Last [MEM] memory diagnostics log time
    ULONGLONG lastMemLogTime_;

    // Config change debounce (FindFirstChangeNotification fires for all directory writes)
    ULONGLONG lastConfigCheckTime_;
    bool configChangePending_;
    bool configReloadWarned_;             // a failed reload was reported; cleared on the next success

    // Operation mode and health tracking
    // Written by the control thread, read by the IPC thread (GetHealthInfo): atomic.
    std::atomic<OperationMode> operationMode_;
    ULONGLONG lastEtwHealthCheck_;

    // §9.18: periodic InitialScan + ETW stall detection state
    ULONGLONG lastFullScanTime_       = 0;
    ULONGLONG lastEtwStallCheckTime_  = 0;
    ULONGLONG lastEtwRestartTime_     = 0;
    uint32_t  lastEtwEventCount_      = 0;

    // §9.18: ETW 3-state health machine
    // HEALTHY: 通常監視。VERIFYING_RECOVERY: 再起動後の復帰確認中。DEGRADED: ETW 恒久障害。
    enum class EtwState { HEALTHY, VERIFYING_RECOVERY, DEGRADED };
    EtwState  etwState_                       = EtwState::HEALTHY;
    uint32_t  etwRecoveryRetryCount_          = 0;    // 復帰失敗回数（2回でDEGRADED）
    ULONGLONG etwRestartVerificationDeadline_ = 0;    // 0=検証待ちなし, >0=確認デッドライン
    uint32_t  etwVerificationBaseCount_       = 0;    // Start() 直後の Kernel-Process イベント数の固定ベース
    engine_logic::EtwLostTrend etwLostTrend_{};       // losses of a low-latency session (cleared by RestartETW)

    // Last degraded mode scan time
    ULONGLONG lastDegradedScanTime_;

    // Service start time for uptime calculation
    ULONGLONG startTime_;

    // NT API function pointers
    HMODULE ntdllHandle_;
    PFN_NtSetInformationProcess pfnNtSetInformationProcess_;
    PFN_NtQueryInformationProcess pfnNtQueryInformationProcess_;
    bool ntApiAvailable_;

    // Windows version for compatibility checks
    WindowsVersionInfo winVersion_;

    // Registry policy LRU cache (canonPath-based)
    std::list<std::wstring> policyCacheLru_;
    std::unordered_map<std::wstring, std::list<std::wstring>::iterator> policyCacheMap_;
    mutable CriticalSection policySetCs_;

    // VerifyAndRepair last execution time + CAS guard
    ULONGLONG lastPolicyVerifyTime_ = 0;
    std::atomic<int> verifyRunning_{0};

    // Statistics
    std::atomic<uint32_t> ntApiSuccessCount_;
    std::atomic<uint32_t> ntApiFailCount_;
    std::atomic<uint32_t> policyApplyCount_;

    // Shutdown warning counter
    std::atomic<uint32_t> shutdownWarnings_{0};

    // Event-type wakeup counters
    std::atomic<uint32_t> wakeupConfigChange_{0};
    std::atomic<uint32_t> wakeupSafetyNet_{0};
    std::atomic<uint32_t> wakeupEnforcementRequest_{0};
    std::atomic<uint32_t> wakeupProcessExit_{0};

    // Threadpool wait diagnostics (leak detection)
    // uint64_t: 長時間稼働サービスで uint32_t のオーバーフローを防ぐ。
    // waitDelta = reg - unreg は累計差分。実際のアクティブ待機数は watchMap + deferCtxCnt で読む。
    // ウェイトリーク確定: delta 単調増加 AND watchMap 横ばい AND deferCtx 横ばい AND handles 比例増加 — 全条件同時。
    std::atomic<uint64_t> waitRegisterCount_{0};      // cumulative RegisterWaitForSingleObject successes
    std::atomic<uint64_t> waitUnregisterCount_{0};    // cumulative UnregisterWaitEx calls that returned TRUE
    std::atomic<uint64_t> waitUnregisterFailures_{0}; // cumulative UnregisterWaitEx calls that returned FALSE
    std::atomic<uint32_t> callbackConcurrent_{0};     // OnProcessExit 同時実行数 (RAII管理)

    // PERSISTENT enforce counters
    std::atomic<uint32_t> persistentEnforceApplied_{0};
    std::atomic<uint32_t> persistentEnforceSkipped_{0};

    // Queue deduplication counters
    std::atomic<uint32_t> etwThreadDeduped_{0};
    std::atomic<uint32_t> prioDeduped_{0};   // priority change requests merged (same PID and TID)

    // Priority change checks (Stats line "prio")
    std::atomic<uint64_t> prioEvents_{0};    // priority change requests checked (tracked processes)
    std::atomic<uint64_t> prioOn_{0};        // ... that found process-level EcoQoS ON
    std::atomic<uint64_t> prioThreadCleared_{0};  // threads whose EcoQoS was cleared (events, re-checks)
    std::atomic<uint64_t> prioQueryFailed_{0};    // thread states that could not be read (nothing written)
    std::atomic<uint64_t> prioSetFailed_{0};      // threads whose EcoQoS could not be cleared
    std::atomic<uint64_t> prioRechecks_{0};       // re-check entries checked
    std::atomic<uint64_t> prioRecheckFound_{0};   // EcoQoS found ON by a re-check (process or thread)
    std::atomic<uint64_t> prioRecheckDropped_{0}; // entries dropped for the list's size limit
    std::atomic<uint64_t> prioRescued_{0};        // threads whose EcoQoS the rescue cleared
    std::atomic<uint64_t> prioEnforceFailed_{0};  // enforcements that did not clear the process's EcoQoS
    std::atomic<uint64_t> prioEnforceHeld_{0};    // enforcements held back after a failed one

    // Whether a thread's power throttling can be read here (CanQueryThreadThrottling at Start()).
    // When not, thread-level EcoQoS is cleared only by the enforcement, as before.
    bool threadQosQueryable_ = false;

    // Re-checks after a lowered priority (engine_logic::PriorityRecheck). Control thread only.
    std::vector<engine_logic::PriorityRecheck> priorityRechecks_;
    ULONGLONG nextRecheckTickMs_ = 0;      // when the next round is due
    bool      recheckRoundUnfinished_ = false;  // a round stopped at the enforcement limit
    size_t    recheckCursor_ = 0;          // the next entry of the unfinished round
    ULONGLONG recheckRoundMs_ = 0;         // when the current round started
    // Processes checked in the current round: pid, and whether it was enforced (its threads too)
    std::vector<std::pair<DWORD, bool>> recheckCheckedPids_;

    // Thread-level rescue: the last pid of the previous batch
    DWORD rescueLastPid_ = 0;
    static constexpr size_t kRescueProcessesPerSafetyNet = 8;

    // Enforcement telemetry counters
    std::atomic<uint32_t> enforceCount_{0};
    std::atomic<uint32_t> enforceSuccessCount_{0};
    std::atomic<uint32_t> enforceFailCount_{0};
    std::atomic<uint64_t> enforceLatencySumUs_{0};
    std::atomic<uint32_t> enforceLatencyMaxUs_{0};
    // Thread walks that had to use the PC-wide snapshot (see DisableThreadThrottlingForProcess)
    std::atomic<uint32_t> threadWalkFallbackCount_{0};

    // Error counters (independent of log suppression)
    std::atomic<uint32_t> error5Count_{0};   // ERROR_ACCESS_DENIED
    std::atomic<uint32_t> error87Count_{0};  // ERROR_INVALID_PARAMETER

    // Sequence number given to each deferred verification timer (DeferredVerifyContext::seq)
    std::atomic<uint32_t> deferredTimerSeq_{0};
    // The number given to the last request queued (EnforcementRequest::queueSeq)
    std::atomic<uint64_t> enqueueSeq_{0};

    // Error log suppression map (pid, error) -> lastLogTime
    std::map<std::pair<DWORD, DWORD>, ULONGLONG> errorLogSuppression_;

    // Last enforcement timestamp (Unix Epoch ms, system_clock)
    std::atomic<uint64_t> lastEnforceTimeMs_{0};

    // Config monitoring counters
    std::atomic<uint32_t> configChangeDetected_{0};
    std::atomic<uint32_t> configReloadCount_{0};

    // Engine policy (aggregates timing constants for engine_logic pure functions)
    engine_logic::EnginePolicy policy_{
        VIOLATION_THRESHOLD,
        static_cast<uint64_t>(ECOQOS_CACHE_DURATION),
        static_cast<uint32_t>(DEFERRED_VERIFY_1),
        static_cast<uint32_t>(DEFERRED_VERIFY_2),
        static_cast<uint32_t>(DEFERRED_VERIFY_FINAL),
        FIRST_TRACKING_VERIFY_AT_MS
    };

    // === Event-Driven Timing Constants ===

    // AGGRESSIVE Phase: Deferred verification timings (One-shot + verify, not polling)
    static constexpr ULONGLONG AGGRESSIVE_DURATION = 3000;       // Total AGGRESSIVE phase duration (after a violation)
    static constexpr ULONGLONG DEFERRED_VERIFY_1 = 200;          // First verification at 200ms
    static constexpr ULONGLONG DEFERRED_VERIFY_2 = 1000;         // Second verification at 1s
    static constexpr ULONGLONG DEFERRED_VERIFY_FINAL = 3000;     // Final verification at 3s
    // After the first enforcement of a newly tracked process, in ms after it: at 200 ms, then about
    // every second up to about 5 s. With the low-latency ETW settings the first enforcement runs almost
    // at the process start, so these checks cover the time that the later first enforcement of the
    // legacy delivery used to cover. Each is 50 ms before the full second, to absorb the enforcement
    // itself and the timers' slack. A violation restarts the sequence with the three above (as before):
    // during AGGRESSIVE thread starts are not checked, so it is kept as short as before there. After a
    // violation during these checks, the three are followed by the times of these still ahead. With the
    // legacy ETW settings (after a fallback) a newly tracked process gets the three, as before.
    static constexpr std::array<uint32_t, engine_logic::kFirstTrackingVerifySteps> FIRST_TRACKING_VERIFY_AT_MS{
        200, 950, 1950, 2950, 3950, 4950 };

    // PERSISTENT Phase: Long-interval enforcement (not polling)
    static constexpr ULONGLONG PERSISTENT_ENFORCE_INTERVAL = 5000;  // 5s enforcement interval
    static constexpr ULONGLONG PERSISTENT_CLEAN_THRESHOLD = 60000;  // 60s clean to exit PERSISTENT
    // Rate limits of the checks on thread start events. An event within the limit is re-checked
    // once when the limit ends (one-shot timer, kThreadEventRecheckStep).
    static constexpr ULONGLONG ETW_BOOST_RATE_LIMIT = 1000;         // 1s rate limit for ETW boost in PERSISTENT
    static constexpr ULONGLONG ETW_STABLE_RATE_LIMIT = 200;          // 200ms rate limit for ETW in STABLE
    static constexpr ULONGLONG ECOQOS_CACHE_DURATION = 100;          // 100ms EcoQoS state cache TTL

    // SAFETY NET: Insurance consistency check (NOT monitoring)
    // This is NOT polling - it's a last-resort check for event misses and OS quirks
    static constexpr ULONGLONG SAFETY_NET_INTERVAL = 10000;      // 10s safety net check

    // Phase transition
    static constexpr uint32_t VIOLATION_THRESHOLD = 3;           // 3 violations -> PERSISTENT

    // Periodic maintenance (piggybacks on other wakeups)
    static constexpr ULONGLONG STATS_LOG_INTERVAL = 60000;       // Stats logging
#ifdef _DEBUG
    static constexpr ULONGLONG DIAG_LOG_INTERVAL_MS = 30000;     // 30s in Debug builds
#else
    static constexpr ULONGLONG DIAG_LOG_INTERVAL_MS = 120000;    // 120s in Release builds
#endif
    static constexpr uint64_t CALLBACK_LATENCY_WARN_US = 1000;   // 1ms: OnProcessExit 遅延警告閾値
    static constexpr ULONGLONG ETW_HEALTH_CHECK_INTERVAL = 30000; // ETW health check

    // DEGRADED_ETW mode: Fallback scan interval
    static constexpr ULONGLONG DEGRADED_SCAN_INTERVAL = 20000;   // 20s fallback scan

    // Process liveness check interval (zombie TrackedProcess cleanup)
    static constexpr ULONGLONG LIVENESS_CHECK_INTERVAL = 60000;  // 60s

    // Config change debounce (directory-level notification includes log writes)
    static constexpr ULONGLONG CONFIG_DEBOUNCE_MS = 2000;        // 2s debounce

    // Error log suppression window (same PID × error code)
    static constexpr ULONGLONG ERROR_LOG_SUPPRESS_MS = 60000;    // 60s suppression

    // errorLogSuppression_ periodic cleanup
    static constexpr ULONGLONG SUPPRESSION_CLEANUP_INTERVAL = 60000;  // 60s cleanup cadence
    static constexpr ULONGLONG SUPPRESSION_TTL = 300000;               // 5min TTL (> suppress window to prevent re-register churn)
    static constexpr size_t    SUPPRESSION_MAX_SIZE = 2000;            // emergency cap (oldest-first eviction)

    // policyCacheMap_ size cap
    static constexpr size_t    POLICY_CACHE_MAX_SIZE = 1024;

    // [MEM] memory diagnostics log intervals
    static constexpr ULONGLONG MEM_LOG_INTERVAL_SHORT = 10000;    // 起動後 30 分: 10 秒
    static constexpr ULONGLONG MEM_LOG_INTERVAL_LONG  = 60000;    // 30 分経過後: 60 秒
    static constexpr ULONGLONG MEM_LOG_WARMUP_MS      = 1800000ULL; // 30 分

    // trackedProcesses_ hard cap (§9.00 Eviction)
    static constexpr size_t MAX_TRACKED_PROCESSES = 2000;

    // exitedParents_: how long a tracked process removed on its exit still counts as a child's parent
    // (the ETW start event of a child comes 18-28 ms late at p50), and how many are kept at most
    static constexpr ULONGLONG EXITED_PARENT_GRACE_MS = 3000;
    static constexpr size_t    MAX_EXITED_PARENTS     = 256;

    // pendingRemovalPids_ saturation guard (§9.01)
    static constexpr size_t MAX_PENDING_REMOVALS = 4096;

    // §9.14-A: Enforcement queue limits (2-queue CRITICAL/NON-CRITICAL)
    // SOFT_LIMIT: NON-CRITICAL individual cap
    // HARD_LIMIT: CRITICAL individual cap
    // TOTAL_LIMIT: absolute combined cap — nonCritical eviction first, then oldest-CRITICAL eviction
    // 設定上の関係: TOTAL_LIMIT <= HARD_LIMIT が推奨。
    // TOTAL_LIMIT < HARD_LIMIT の場合、nonCritical 空でも TOTAL_LIMIT が先に踏まれ
    // CRITICAL eviction が発生する（HARD_LIMIT は事実上機能しない設定となる）。
    static constexpr size_t ENFORCEMENT_QUEUE_SOFT_LIMIT  = 4096;
    static constexpr size_t ENFORCEMENT_QUEUE_HARD_LIMIT  = 8192;
    static constexpr size_t ENFORCEMENT_QUEUE_TOTAL_LIMIT = 8192;
    // 設計制約: TOTAL_LIMIT >= HARD_LIMIT を compile-time で強制。
    // TOTAL_LIMIT < HARD_LIMIT 設定は HARD_LIMIT を事実上無効化し、nonCritical 空時に
    // CRITICAL eviction が予期せず発生する（R6 バグシナリオ）。ビルドレベルで根絶する。
    static_assert(ENFORCEMENT_QUEUE_TOTAL_LIMIT >= ENFORCEMENT_QUEUE_HARD_LIMIT,
        "TOTAL_LIMIT must be >= HARD_LIMIT; otherwise HARD_LIMIT is bypassed by TOTAL_LIMIT eviction");
    // MAX_CRITICAL_PER_TICK: 1 tick あたりの CRITICAL 処理上限（CPU バースト防止）
    // HARD_LIMIT=8192 の全量を 1 tick で処理すると kernel 呼び出し連続で CPU スパイクが起きうる
    static constexpr int    ENFORCEMENT_CRITICAL_PER_TICK = 512;

    // §9.14-E: SafetyNet missed-target scan constants
    static constexpr int    MAX_SAFETY_SCAN_PER_TICK   = 64;
    // 30 秒 periodic バックストップ: ETW silent drop（kernel レベルのイベントロス）で
    // hasCriticalDrop が不発の場合でも最大 30 秒以内に ScanRunningProcessesForMissedTargets を発火。
    static constexpr ULONGLONG SAFETY_SCAN_BACKSTOP_MS = 30ULL * 1000;
    // A one-shot deferred timer due this long ago whose request never came (dropped by a full queue):
    // the Safety Net queues the request again (engine_logic::DecideDeferredRecovery)
    static constexpr ULONGLONG DEFERRED_VERIFY_OVERDUE_MS = 10ULL * 1000;

    // §9.18: 周期 InitialScan + ETW stall 検知パラメータ
    // PERIODIC_FULL_SCAN_INTERVAL: NORMAL モードで 20 秒毎に InitialScan を発火し ETW silent drop を補正。EcoQoS 検知遅延上限を 20s に抑制する。
    // ETW_STALL_CHECK_INTERVAL: 30 秒間隔で ETW total event count delta を監視。
    // ETW_RESTART_COOLDOWN_MS: stall 検知 → restart の最短間隔（無限ループ防止）。
    // ETW_MIN_EVENTS_FOR_CHECK: hot stall パス専用の誤検知防止閾値（cold dead パスには不要）。
    // ETW_COLD_DEAD_THRESHOLD_MS: 起動/再起動後 eventCount=0 が続く cold dead 判定猶予。
    //   IsHealthy() は lastEvent=0 でも ControlTrace(QUERY) 成功なら healthy を返すため
    //   cold dead を見逃す。本閾値を超えても 0 イベント + 対象プロセス存在 → 強制再起動。
    //   ETW_RESTART_COOLDOWN_MS より長く設定し cooldown ガードと競合させないこと。
    // ETW_RECOVERY_VERIFY_MS: 再起動後に eventCount 増加を確認する猶予。
    //   Start() 成功 ≠ イベント配送開始。本ウィンドウ内に増加なければ DEGRADED_ETW へ。
    static constexpr ULONGLONG PERIODIC_FULL_SCAN_INTERVAL = 20000;   // 20 秒
    static constexpr ULONGLONG ETW_STALL_CHECK_INTERVAL    = 30000;   // 30 秒
    static constexpr ULONGLONG ETW_RESTART_COOLDOWN_MS     = 180000;  // 3 分
    // COOLDOWN applies only to detection (Phase B); retries in VERIFYING_RECOVERY bypass it and are bounded by ETW_RECOVERY_VERIFY_MS × retry count.
    static constexpr ULONGLONG ETW_COLD_DEAD_THRESHOLD_MS  = 240000;  // 4 分（COOLDOWN+60s余裕）
    static constexpr ULONGLONG ETW_RECOVERY_VERIFY_MS      =  30000;  // 30s
    static constexpr uint32_t  ETW_MIN_EVENTS_FOR_CHECK    = 100;
    // ETW_DEGRADED_RETRY_INTERVAL_MS: DEGRADED_ETW 中に ETW の再起動を試みる間隔 (前回の試行、
    //   または起動から)。アクセス拒否 (権限不足) のときは試みない。
    static constexpr ULONGLONG ETW_DEGRADED_RETRY_INTERVAL_MS = 600000;  // 10 分
    // Checks of a low-latency ETW session (Phase B, §15.3): no ThreadStart within
    // ETW_RECEPTION_THREAD_WINDOW_MS or no ProcessStart within ETW_RECEPTION_PROCESS_WINDOW_MS of
    // the session start (the second can also be a quiet PC), or the session's lost real-time
    // buffers growing in ETW_LOST_GROWING_CHECKS checks in a row -> the legacy session settings for
    // good, and a restart (ETW_RESTART_COOLDOWN_MS does not apply: this happens once). Lost events
    // alone are only logged (their start and end).
    static constexpr ULONGLONG ETW_RECEPTION_THREAD_WINDOW_MS  = 120000;  // 2 分
    static constexpr ULONGLONG ETW_RECEPTION_PROCESS_WINDOW_MS = 600000;  // 10 分
    static constexpr uint32_t  ETW_LOST_GROWING_CHECKS         = 2;
    static_assert(ETW_COLD_DEAD_THRESHOLD_MS > ETW_RESTART_COOLDOWN_MS,
        "ETW_COLD_DEAD_THRESHOLD_MS must exceed COOLDOWN to avoid race at cold-dead detection");

    // Select eviction candidate from trackedProcesses_ (call while holding trackedCs_)
    // Priority: 1) invalid handle (zombie), 2) oldest phaseStartTime
    // Returns PID of victim, or 0 if map is empty.
    DWORD SelectEvictionCandidate() const;

};

} // namespace unleaf