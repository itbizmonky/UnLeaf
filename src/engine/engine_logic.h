#pragma once
// engine_logic.h — Pure C++ decision logic for UnLeaf Engine
// NO Windows headers. NO Win32 APIs. NO OS-specific types.

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <memory_resource>
#include <string>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>
#include <cstdint>
#include "engine_policy.h"

namespace engine_logic {

// Process monitoring phase (mirrors unleaf::ProcessPhase via type alias)
enum class ProcessPhase {
    AGGRESSIVE,   // Startup: One-shot SET + deferred verification (3s)
    STABLE,       // Steady-state: Event-driven only
    PERSISTENT    // Stubborn EcoQoS: SET @ 5s interval
};

// Target process lookup.
// processNameLower must be pre-lowercased by the caller.
bool IsTargetProcess(const std::wstring& processNameLower,
                     const std::set<std::wstring>& targetNames);

// Full-path-based target lookup.
// fullPathLower: normalized lowercase absolute path (from GetFinalPathNameByHandleW)
// targetPaths: set of normalized lowercase full paths
// targetNames: set of lowercase exe names (name-only fallback)
// Priority: 1) exact path match in targetPaths, 2) filename match in targetNames
bool IsTargetByPath(const std::wstring& fullPathLower,
                    const std::set<std::wstring>& targetPaths,
                    const std::set<std::wstring>& targetNames);

// EcoQoS cache validity check.
// Returns true if the cached value is still valid (cache hit).
bool IsCacheValid(bool cached, uint64_t now,
                  uint64_t cacheTime, uint64_t cacheDuration);

// Persistent phase clean-time exit decision.
// Returns true if the process has been clean long enough to exit PERSISTENT.
bool ShouldExitPersistent(uint64_t timeSinceLastViolation,
                           uint64_t cleanThreshold);

// Determine the next phase after a violation.
// Call after incrementing violationCount.
ProcessPhase NextPhaseOnViolation(uint32_t violationCount,
                                  const EnginePolicy& policy) noexcept;

// Deferred verification one-shot timer delay (ms) for the given step.
// Used after a violation (the sequence restarts with step 1).
//   step 1 -> verifyDelay1Ms
//   step 2 -> verifyDelay2Ms - verifyDelay1Ms
//   step 3 -> verifyDelayFinalMs - verifyDelay2Ms
//   other  -> 0  (caller should treat 0 as invalid and return early)
uint32_t DeferredVerifyDelayMs(uint8_t step,
                               const EnginePolicy& policy) noexcept;

// The same, after the first enforcement of a newly tracked process (firstTrackingVerifyAtMs):
//   step 1 .. kFirstTrackingVerifySteps -> the gap to the step before (step 1: firstTrackingVerifyAtMs[0])
//   other, or a time that does not increase -> 0
uint32_t FirstTrackingVerifyDelayMs(uint8_t step, const EnginePolicy& policy) noexcept;

// The delay (ms) before the next deferred check, after a clean check of doneStep; 0 = the sequence
// is over (the process goes to STABLE):
//   firstTracking (the sequence after the first enforcement of a newly tracked process):
//     its schedule, FirstTrackingVerifyDelayMs(doneStep + 1), up to kFirstTrackingVerifySteps
//   after a violation: DeferredVerifyDelayMs(doneStep + 1) up to kViolationVerifySteps; then, while a
//     time of firstTrackingVerifyAtMs later than sinceFirstMs is left, the gap to the next one, so a
//     violation during the first sequence does not end the checks before its last time
//     (sinceFirstMs: the time since the first sequence was scheduled; large when long ago)
uint32_t NextDeferredVerifyDelayMs(bool firstTracking, uint8_t doneStep, uint64_t sinceFirstMs,
                                   const EnginePolicy& policy) noexcept;

// A thread start event (STABLE, PERSISTENT) that came sinceLastCheckMs after the last check of a
// thread start: within the rate limit, the wait (ms, 1 or more) until the limit ends, when it is
// re-checked once; else 0 (check it now). A rate limit of 0 never waits.
uint32_t ThreadEventRecheckDelayMs(uint64_t sinceLastCheckMs, uint64_t rateLimitMs) noexcept;

// A thread start request (requestSeq: the order it was queued in, 1 from the first) is covered by the
// last check of a thread start if it was queued before that check read the state (checkSeq: the
// number of the last request queued just before the read; 0 = never checked). The re-check timer's
// request is processed before the thread start requests queued ahead of it.
bool IsThreadEventCoveredByCheck(uint64_t requestSeq, uint64_t checkSeq) noexcept;

// A DEFERRED_VERIFICATION request is the current one only if the process still has a
// deferred timer context and the request carries that context's sequence number. Any other
// request (from a timer that was cancelled or replaced while the request was queued) is stale
// and must not touch the timers or the phase.
bool IsCurrentDeferredRequest(bool hasContext, uint32_t contextSeq, uint32_t requestSeq) noexcept;

// What the Safety Net does for one tracked process about its one-shot deferred timer.
enum class DeferredRecoveryKind {
    None,
    Requeue,              // queue the timer's request again (pid, step, seq)
    RescheduleFromStep1,  // AGGRESSIVE with no timer: schedule the verification from step 1
};
struct DeferredRecovery {
    DeferredRecoveryKind kind = DeferredRecoveryKind::None;
    uint32_t pid = 0;
    uint8_t  step = 0;
    uint32_t seq = 0;
};

// A one-shot timer queues its request once, when it fires: a full queue drops it, the timer does not
// fire again, and nothing else moves the process on (AGGRESSIVE: neither the Safety Net check nor a
// thread start event; STABLE / PERSISTENT: the re-check of a thread start event never comes).
//   With a timer context due more than graceMs ago: queue its request again, the same step and
//   sequence number (if the first one is still queued, whichever is handled second is stale:
//   IsCurrentDeferredRequest). Whatever the phase.
//   With no context, AGGRESSIVE for more than graceMs (its timer could not be created): schedule from
//   step 1.
// dueTime 0 (not known), or a clock before the due time or the phase start: nothing.
DeferredRecovery DecideDeferredRecovery(uint32_t pid, ProcessPhase phase, bool hasContext,
                                        uint8_t contextStep, uint32_t contextSeq, uint64_t dueTime,
                                        uint64_t phaseStartTime, uint64_t now,
                                        uint64_t graceMs) noexcept;

// One step of the deferred verification in AGGRESSIVE (a current DEFERRED_VERIFICATION request of
// step 1 or later). The caller checks the request (IsCurrentDeferredRequest) and handles step 0.
enum class AggressiveStepKind {
    ScheduleNext,       // clean: the next step (nextStep) after delayMs
    ToStable,           // clean, and the sequence is over
    RestartAggressive,  // a violation: AGGRESSIVE again, from step 1 with the schedule after a violation
    ToPersistent,       // a violation, and enough of them: PERSISTENT
};
struct AggressiveStep {
    AggressiveStepKind kind = AggressiveStepKind::ToStable;
    uint8_t  nextStep = 0;
    uint32_t delayMs = 0;
};

// ecoQosOn false: NextDeferredVerifyDelayMs(firstTracking, step, sinceFirstMs): 0 ends the sequence.
// ecoQosOn true: a violation; violationCount includes it (NextPhaseOnViolation). The restart is step 1
// after DeferredVerifyDelayMs(1): the schedule after a violation (the caller clears firstTracking).
AggressiveStep StepAggressiveVerification(bool ecoQosOn, uint8_t step, bool firstTracking,
                                          uint64_t sinceFirstMs, uint32_t violationCount,
                                          const EnginePolicy& policy) noexcept;

// Builds "PERSISTENT: name(pid), name(pid), ..." for the periodic stats log.
// The result is never longer than maxChars. Room for "..." is kept while more entries follow,
// so a list that is cut always ends with "..." (unless maxChars is below 15, the prefix plus
// "...", in which case the text is simply cut at maxChars).
std::wstring FormatPersistentList(const std::vector<std::pair<std::wstring, uint32_t>>& items,
                                  size_t maxChars);

// Response body of CMD_GET_STATUS: {"running": true, "version": "<version>"}.
// `version` is UTF-8; double quotes, backslashes and control characters are escaped so the
// result is valid JSON.
std::string FormatStatusJson(const std::string& version);

// A DEGRADED_ETW engine tries ETW again once `intervalMs` has passed since `baseMs` (the
// last attempt, or the engine start). A permanent failure (no privilege to start an ETW
// session) is never retried. A `nowMs` older than `baseMs` (taken before a restart in the
// same maintenance pass) means "not yet".
bool ShouldRetryEtwFromDegraded(uint64_t nowMs, uint64_t baseMs, uint64_t intervalMs,
                                bool permanentFailure) noexcept;

// What the ETW recovery check (after a restart, state VERIFYING_RECOVERY) does next.
enum class EtwRecoveryStep {
    Wait,                // not confirmed yet, deadline not reached
    Confirmed,           // events increased: the session delivers
    RestartAgain,        // deadline passed with targets running: restart once more
    FallBackToDegraded,  // give up: ETW state DEGRADED, mode DEGRADED_ETW
    AssumeHealthy,       // deadline passed with no target running (nothing to tell by)
    RetryWithLegacySession  // instead of RestartAgain / FallBackToDegraded for a low-latency
                            // session: switch to the legacy session settings and restart
};

struct EtwRecoveryInput {
    bool     eventsIncreased = false;     // the event count grew since the restart
    bool     deadlinePassed = false;      // the verification window ended
    bool     targetRunning = false;       // a target process is running
    bool     fromDegraded = false;        // the restart was a retry from DEGRADED_ETW
    uint32_t retryCount = 0;              // restarts already done in this recovery, before this decision
    bool     lowLatencySettings = false;  // the session uses the low-latency settings
};

// Rules: events increased -> Confirmed. Otherwise before the deadline -> Wait. After it:
// a retry from DEGRADED_ETW -> FallBackToDegraded (no second restart, whether a target runs
// or not; the mode stays DEGRADED_ETW until events are confirmed); a NORMAL-mode recovery
// with no target running -> AssumeHealthy; with a target running -> FallBackToDegraded on
// the second failure (retryCount + 1 >= 2), RestartAgain on the first.
// A low-latency session gets RetryWithLegacySession where these rules give RestartAgain or
// FallBackToDegraded: the legacy settings are tried before giving up (they are for good, so
// this happens once).
EtwRecoveryStep DecideEtwRecoveryStep(const EtwRecoveryInput& in) noexcept;

// ProcessMonitor::Start() with the low-latency session settings failed at:
enum class EtwStartStage {
    StartTrace,     // StartTraceW
    EnableProvider  // EnableTraceEx2 (the session was started, and is stopped again)
};

// Whether Start() starts again with the legacy session settings. Only after the low-latency
// settings failed. An access denied StartTraceW is about privilege, which the settings do not
// change: no retry (the failure stays the permanent one it is today).
bool ShouldRetryEtwStartWithLegacy(bool lowLatencySettings, EtwStartStage stage,
                                   bool accessDenied) noexcept;

// The engine's check that a low-latency session receives (Phase B, every 30 s in NORMAL mode).
enum class EtwReception {
    Ok,
    NoThreadStart,   // threads start all the time on a PC: none means the session does not receive
    NoProcessStart   // none for long: may also be a quiet PC
};

struct EtwReceptionInput {
    bool     lowLatencySettings = false;
    uint64_t sessionAgeMs = 0;    // since the session was started
    uint32_t processStarts = 0;   // ProcessStart events received in the session
    uint32_t threadStarts = 0;    // ThreadStart events received in the session
};

// NoThreadStart once the session is threadWindowMs old without a ThreadStart, NoProcessStart
// once it is processWindowMs old without a ProcessStart (NoThreadStart wins when both hold),
// Ok otherwise. Always Ok for the legacy settings.
EtwReception CheckEtwReception(const EtwReceptionInput& in, uint64_t threadWindowMs,
                               uint64_t processWindowMs) noexcept;

// Losses of a low-latency session, from its own statistics, checked every 30 s (Phase B).
struct EtwSessionLoss {
    uint32_t eventsLost = 0;           // EVENT_TRACE_PROPERTIES::EventsLost
    uint32_t realTimeBuffersLost = 0;  // EVENT_TRACE_PROPERTIES::RealTimeBuffersLost
};
struct EtwLostTrend {
    EtwSessionLoss last{};             // the counts at the previous check (0 after a restart)
    uint32_t bufferGrowingChecks = 0;  // checks in a row in which RealTimeBuffersLost grew
    bool eventsLosing = false;         // EventsLost grew at the previous check
    uint32_t eventsLostAtBegin = 0;    // EventsLost before the current (or last) run of losses
};

enum class EtwLossStep {
    None,       // nothing to report
    LossBegan,  // EventsLost grew, and did not at the previous check
    LossEnded,  // EventsLost did not grow, and did at the previous check
    FallBack,   // RealTimeBuffersLost grew in `checksToFallBack` checks in a row
};

// Takes the session's loss counts at this check. Only lost real-time buffers (the consumer did not
// keep up, which the legacy settings' larger buffers can absorb) lead to FallBack; a check without
// their growth starts that count again. Lost events alone are only reported (LossBegan /
// LossEnded): in the measured spells of lost events the legacy settings lost about as many.
// FallBack wins over the other steps. On LossEnded, last.eventsLost - eventsLostAtBegin is the
// number lost while it lasted. For the legacy settings the trend is cleared and the result is None.
EtwLossStep UpdateEtwLostTrend(EtwLostTrend& trend, bool lowLatencySettings,
                               const EtwSessionLoss& now, uint32_t checksToFallBack) noexcept;

// A path target as configured: its canonical registered path and the exe name of that path
// (lower-cased the way the engine compares names).
struct RegisteredPath {
    std::wstring path;
    std::wstring exeName;
};

// The paths of the path targets whose registry policies UnLeaf may write, each with the exe name
// of the registered path it belongs to: the registered paths, and, when `resolveRealPath` returns
// one, the real path of that file once junctions and symbolic links are resolved, only if the
// real file has the registered file name (registered names are lower-cased like canonical paths).
// A real file with another name (a link to a differently named file) is left out, so that only
// configured names are ever recorded (IFEO is per name, PC-wide). `resolveRealPath` returns an
// empty string when the real path is not known. Empty entries are skipped. A registered path
// wins over a real path of another entry, and the first entry wins among equals. The keys are
// the paths ReconcileWithConfig keeps (desiredPaths).
std::map<std::wstring, std::wstring> BuildPolicyPaths(
    const std::vector<RegisteredPath>& registered,
    const std::function<std::wstring(const std::wstring&)>& resolveRealPath);

// The sets that decide which processes are path targets (tracking and enforcement only; what is
// written to the registry is BuildPolicyPaths).
struct PathMatchSets {
    std::set<std::wstring> paths;           // exact match: the registered paths and their real paths
    std::set<std::wstring> fileNames;       // the registered paths' file names (file name fallback and
                                            // the scans' pre-filter)
    std::set<std::wstring> aliasFileNames;  // the real paths' file names that are not in fileNames (a
                                            // link to a differently named file): the scans' pre-filter
                                            // only, never the file name fallback
};

// Built from the same inputs as BuildPolicyPaths: every real path is matched (also one of a link to a
// differently named file, which BuildPolicyPaths leaves out), so that the real file started on its own
// is tracked. `resolveRealPath` returns an empty string when the real path is not known (the file does
// not exist, or it could not be opened). Empty entries are skipped.
PathMatchSets BuildPathMatchSets(const std::vector<RegisteredPath>& registered,
                                 const std::function<std::wstring(const std::wstring&)>& resolveRealPath);

// What a detected or tracked process may write to the registry (IFEO and PowerThrottling).
enum class RegistryPolicyAction {
    None,            // not a configured target (a child that is not a target, or a process that
                     // only shares the file name of a path target): write nothing
    Apply,           // its name is a name-only target: apply for this path
    ApplyIfMissing   // its path is a configured path of a path target: apply if not applied yet
};

struct RegistryPolicyDecision {
    RegistryPolicyAction action = RegistryPolicyAction::None;
    std::wstring exeName;   // the name to apply with (IFEO, and the name of the PT record); empty for None
};

// Only configured targets get registry policies; tracking and enforcement are decided elsewhere
// and also cover the children of a target.
// lowerName: the process's exe name (lower-cased). path: its canonical path (empty -> None).
// nameTargets: the name-only targets. policyPaths: BuildPolicyPaths().
// A name-only target applies with its own name; a configured path applies with the exe name of
// its registered path.
RegistryPolicyDecision DecideRegistryPolicy(const std::wstring& lowerName, const std::wstring& path,
                                            const std::set<std::wstring>& nameTargets,
                                            const std::map<std::wstring, std::wstring>& policyPaths);

// One process of a snapshot, for the descendant walk of the full scan (InitialScan).
struct ProcessNode {
    uint32_t pid;
    uint32_t parentPid;
};

// Parent pid -> its children, each list in ascending pid order.
using ChildIndex = std::unordered_map<uint32_t, std::vector<uint32_t>>;

// Built once per scan from the processes that may be collected (the caller leaves out the critical
// processes: they are neither collected nor walked through). Any input order.
ChildIndex BuildChildIndex(const std::vector<ProcessNode>& processes);

// The descendants of `rootPid`, depth first, children in ascending pid order: the result and the
// order of the former walk over the whole snapshot per level. A visited set per root (the root
// included) stops at cycles (parent links can be circular when a pid is reused), so every
// reachable descendant comes once and the root never does. Iterative: no recursion depth limit.
std::vector<uint32_t> CollectDescendantPids(const ChildIndex& index, uint32_t rootPid);

// The tracked processes the full scan also walks from, besides the roots of the config (InitialScan):
// those of `processes` that are tracked and not covered (a root of the config or one of its
// descendants), with no tracked or covered process among their ancestors in the list (those are walked
// from that ancestor). When the target that started a process has exited, its tracked children are
// reached this way, and so are their children whose start events were lost. Ascending pid order.
// A cycle of parent links (pid reuse) stops the walk up; of the tracked processes on such a cycle (each
// with another as its ancestor), the smallest pid becomes a root unless another root reaches the cycle;
// tracked processes on a branch below the cycle are reached from it. `index`: BuildChildIndex(processes).
std::vector<uint32_t> SelectTrackedScanRoots(const std::vector<ProcessNode>& processes,
                                             const ChildIndex& index,
                                             const std::unordered_set<uint32_t>& tracked,
                                             const std::unordered_set<uint32_t>& covered);

// --- The process list of the scans (process_list.h) ---

// One process of the list: its id, its parent's id and its image file name (empty for pid 0).
struct ListedProcess {
    uint32_t pid;
    uint32_t parentPid;
    std::wstring name;
    // The creation order within one list: a larger value was created later (the basic list's sequence
    // number, or the creation time for a Toolhelp list). 0: not known.
    uint64_t birthOrder = 0;
};

// The parent id of a list is the one the child was created with. When that parent has exited and
// another process got its id, the child looks like the new process's child. Such a link (the process
// holding the parent id was created after the child) is dropped: the child's parentPid becomes 0.
// A link is kept when either order is unknown, when both are equal, or when the parent id is not in
// the list.
void DropReusedParentLinks(std::vector<ListedProcess>& list);

// What a status of NtQuerySystemInformation(SystemBasicProcessInformation) means for the caller.
enum class BasicListStatus {
    Success,       // the list is in the buffer
    Grow,          // the buffer is too small: try again with a larger one
    Unavailable,   // this Windows does not know the class: never try it again in this run
    Transient      // another failure: the PC-wide Toolhelp list this time, the basic list next time
};
BasicListStatus ClassifyBasicListStatus(int32_t status);

// The layout of one SYSTEM_BASICPROCESS_INFORMATION entry on x64 (SDK 10.0.26100 winternl.h):
// NextEntryOffset (ULONG) @0, UniqueProcessId (HANDLE) @8, InheritedFromUniqueProcessId (HANDLE) @16,
// SequenceNumber (ULONG64) @24, ImageName (UNICODE_STRING: Length @32, MaximumLength @34, Buffer @40).
constexpr size_t kBasicEntrySize          = 48;
constexpr size_t kBasicEntryPidOffset     = 8;
constexpr size_t kBasicEntryParentOffset  = 16;
constexpr size_t kBasicEntrySequenceOffset = 24;
constexpr size_t kBasicEntryNameLenOffset = 32;
constexpr size_t kBasicEntryNameMaxOffset = 34;
constexpr size_t kBasicEntryNameBufOffset = 40;

// Reads the list the query wrote: `len` bytes from `buf` (the query's return length). The name of an
// entry points into the same buffer; `buf` must be its real address. False, with `out` empty, when the
// content does not fit the layout: an entry or a name outside the bytes, an offset to the next entry
// smaller than an entry or not a multiple of 8, an odd name length or one above its maximum, an id
// above 32 bits. The order of the entries is kept.
bool ParseBasicProcessList(const uint8_t* buf, size_t len, std::vector<ListedProcess>& out);

// --- Kernel-Process CpuBasePriorityChange (event id 7): a thread's base priority changed ---
// Its payload (Windows 11 Build 26300 manifest): ProcessID (UInt32), ThreadID (UInt32),
// OldPriority (UInt8), NewPriority (UInt8). The layout is taken from the event's own description
// (TDH) once per event version, so another layout on another Windows build is read correctly or
// not used at all.

// One top-level field of the event: its name and its size when it is a plain integer of 1, 2 or
// 4 bytes (0 otherwise: a string, a structure, an array, a pointer, ...).
struct PriorityChangeField {
    std::wstring name;
    uint32_t size;
};

// Where the four values are in the payload.
struct PriorityChangeLayout {
    bool valid = false;
    uint32_t offset[4] = {};   // ProcessID, ThreadID, OldPriority, NewPriority
    uint32_t size[4] = {};
};

// Valid only when the first four fields are ProcessID, ThreadID, OldPriority and NewPriority (in
// this order, names compared without case) and each is a plain integer (size 1, 2 or 4). The
// offsets follow from the sizes (the fields are packed).
PriorityChangeLayout ParsePriorityChangeLayout(const std::vector<PriorityChangeField>& fields);

struct PriorityChange {
    uint32_t pid = 0;
    uint32_t tid = 0;
    uint32_t oldPriority = 0;
    uint32_t newPriority = 0;
};

// Reads the four values (little endian). False when the layout is not valid or the payload is too
// short for it.
bool ReadPriorityChange(const PriorityChangeLayout& layout, const uint8_t* data, size_t length,
                        PriorityChange& out) noexcept;

// Only a lowered priority can come with EcoQoS (Chromium and Electron lower the priority class to
// IDLE when they put EcoQoS on; a thread lowers its own priority with it). UnLeaf's own enforcement
// only raises priorities, so it never triggers itself.
bool IsPriorityLowered(uint32_t oldPriority, uint32_t newPriority) noexcept;

// --- Re-checks after a lowered priority ---
// An application may put EcoQoS on a little after it lowers a priority, or put it on one level
// (process, thread) right after UnLeaf cleared the other. For kPriorityRecheckWindowMs after the
// last lowered priority of a thread, both levels are checked again every kPriorityRecheckTickMs
// (all entries in one wakeup of the control loop: no wakeup per entry).
struct PriorityRecheck {
    uint32_t pid;
    uint32_t tid;
    uint64_t endMs;   // after its first tick at or after this time it is removed (0: remove now)
};

constexpr uint32_t kPriorityRecheckTickMs            = 200;
constexpr uint32_t kPriorityRecheckWindowMs          = 1200;
constexpr size_t   kPriorityRecheckMaxEntries        = 1024;
constexpr uint32_t kPriorityRecheckMaxEnforcePerTick = 8;   // the rest waits for the next round
constexpr uint32_t kWaitForever                      = 0xFFFFFFFFu;   // INFINITE
// After an enforcement of a priority change failed to clear the process's EcoQoS, the next ones of
// that process (events, re-checks) wait this long: each would walk every thread again for the same
// EcoQoS. The thread-level checks and the other checks of the phase go on meanwhile.
constexpr uint32_t kPriorityEnforceRetryHoldMs       = 1000;
constexpr size_t   kNoEntryDropped                   = static_cast<size_t>(-1);

// Adds (pid, tid) ending at nowMs + windowMs, or, when it is there already, only moves its end
// later. When the list is full (maxEntries), the entry with the nearest end is dropped first; its
// index (before the drop) is returned, else kNoEntryDropped.
// Whether an enforcement of a priority change waits (failTimeMs: when the last one of the process
// failed, 0 = it did not)
bool IsPriorityEnforceHeld(uint64_t failTimeMs, uint64_t nowMs, uint64_t holdMs) noexcept;

size_t MergePriorityRecheck(std::vector<PriorityRecheck>& list, uint32_t pid, uint32_t tid,
                            uint64_t nowMs, uint64_t windowMs, size_t maxEntries);

// The control loop's wait for the re-checks (ms): kWaitForever when the list is empty and no round
// is unfinished; 0 when a round is unfinished (enforcements left for the next round) or the tick is
// due; else the time to the tick.
uint32_t PriorityRecheckWaitMs(bool listEmpty, bool roundUnfinished, uint64_t nowMs,
                               uint64_t nextTickMs) noexcept;

// After a round that started at tickMs (every entry was checked in it): removes the entries whose
// end is at or before tickMs, so the round after the end of an entry was its last check. Returns
// how many were removed.
size_t PruneExpiredPriorityRechecks(std::vector<PriorityRecheck>& list, uint64_t tickMs);

// The thread-level rescue of the safety net: the next `count` pids after `lastPid` in ascending
// order, wrapping to the smallest, each at most once (all of them when there are fewer). Over
// ceil(N / count) calls every pid of a stable list of N comes once.
std::vector<uint32_t> NextRescueBatch(const std::vector<uint32_t>& sortedPids, uint32_t lastPid,
                                      size_t count);

// The kinds of NON-CRITICAL requests (droppable, high frequency), for DedupNonCritical.
enum class NonCriticalKind : uint8_t {
    ThreadStart,     // a thread start in a tracked process: one check per process is enough
    PriorityChange   // a thread's priority was lowered: the thread-level check is per thread
};

struct NonCriticalItem {
    NonCriticalKind kind;
    uint32_t pid;
    uint32_t tid;    // PriorityChange: the thread; ThreadStart: not used
    uint64_t seq;    // the order it was queued in (1 from the first)
};

// A request kept by DedupNonCritical: its index in the input, and the latest seq of the requests
// merged into it.
struct KeptRequest {
    size_t index;
    uint64_t seq;
};

struct DedupCounts {
    uint32_t threadStartMerged = 0;     // thread start requests merged into an earlier one
    uint32_t priorityChangeMerged = 0;  // priority change requests merged into an earlier one
};

// Merges the NON-CRITICAL requests of one batch: ThreadStart one per pid, PriorityChange one per
// (pid, tid); the two kinds are never merged with each other. The kept request is the first one of
// its key (the order of the first appearances is kept), with the latest seq of its key: a check that
// covers an earlier request may not cover a later one (IsThreadEventCoveredByCheck). `out` is
// cleared first. `scratch` holds the temporary lookup (the caller's arena).
void DedupNonCritical(const NonCriticalItem* items, size_t count,
                      std::pmr::vector<KeptRequest>& out, DedupCounts& counts,
                      std::pmr::memory_resource* scratch = std::pmr::get_default_resource());

// --- The lineage of a tracked process (why it is tracked) ---

// The image of a process as it is matched against the targets.
struct ImageIdentity {
    std::wstring name;   // folded
    std::wstring path;   // canonical; empty when not resolved
    bool operator<(const ImageIdentity& o) const { return std::tie(name, path) < std::tie(o.name, o.path); }
    bool operator==(const ImageIdentity& o) const { return name == o.name && path == o.path; }
};

// The image of a tracked process and those of the ancestors it was tracked under: set once when it is
// tracked, never changed, shared by a parent and its children. A config reload keeps a tracked process
// while one of them (or its own image as it is now) matches a target (LineageMatchesTargets), whether
// its parent is still there or not. Null = none.
using Lineage = std::shared_ptr<const std::set<ImageIdentity>>;

// `base` with `self` added. `base` itself when it has it (the same executable started over and over
// does not grow it).
Lineage ExtendLineage(const Lineage& base, const ImageIdentity& self);

// The union of the two. `a` or `b` itself when it already has all of the other.
Lineage MergeLineage(const Lineage& a, const Lineage& b);

// The ancestors of a child's start request, from the grounds that make it a child
// (IsChildOfTrackedParent): the parent's lineage copied at the callback only within the same target
// generation, a removed parent's only when its record covers the request. With neither, the parent
// tracked now.
inline Lineage ChildAncestorLineage(const Lineage& atCallback, bool sameTargetGeneration,
                                    const Lineage& removedParent, bool coveredByRemovedParent,
                                    const Lineage& trackedNow) {
    const Lineage seen = MergeLineage(sameTargetGeneration ? atCallback : Lineage{},
                                      coveredByRemovedParent ? removedParent : Lineage{});
    return seen ? seen : trackedNow;
}

// The ancestors each descendant of the full scan's roots is tracked with (InitialScan). Along the walk
// from a root, every process on the way from the root to a descendant's direct parent, a root or not,
// hands on its own set (`own(pid)`: of a tracked process its lineage and image, of another its image).
// Joined over the roots that reach it, so neither the order of the roots nor which of them could be
// tracked matters. A visited set per root (the root included) stops at cycles.
template <class Own>
std::unordered_map<uint32_t, Lineage> ScanAncestorLineages(const ChildIndex& index,
                                                           const std::vector<uint32_t>& roots, Own&& own) {
    std::unordered_map<uint32_t, Lineage> out;
    for (const uint32_t root : roots) {
        std::unordered_set<uint32_t> visited{ root };
        std::vector<std::pair<uint32_t, Lineage>> stack{ { root, Lineage{} } };
        while (!stack.empty()) {
            const auto [pid, ancestors] = std::move(stack.back());
            stack.pop_back();
            const auto it = index.find(pid);
            if (it == index.end()) continue;
            const Lineage handedOn = MergeLineage(ancestors, own(pid));
            for (const uint32_t child : it->second) {
                if (!visited.insert(child).second) continue;
                Lineage& joined = out[child];
                joined = MergeLineage(joined, handedOn);
                stack.emplace_back(child, handedOn);
            }
        }
    }
    return out;
}

// The descendants the full scan registers, per root (InitialScan). `roots` in the order the scan
// handles them (the roots of the config, then SelectTrackedScanRoots).
struct ScanDescendantGroup {
    uint32_t rootPid = 0;
    // Untracked descendants, depth first (CollectDescendantPids), each with the ancestors the walk
    // found (ScanAncestorLineages over all the roots). The caller adds the root as it is tracked when
    // it registers them (its path may be resolved only by its own registration in the same scan).
    std::vector<std::pair<uint32_t, Lineage>> descendants;
};
struct ScanDescendantPlan {
    std::vector<ScanDescendantGroup> groups;   // one per root, in the order of `roots`
    bool anyUntracked = false;                 // some descendant is untracked
    // ScanAncestorLineages over all the roots (a root that is also another root's descendant is
    // registered with its entry). Empty when nothing is untracked.
    std::unordered_map<uint32_t, Lineage> ancestors;
};

// A descendant reached from more than one root is in the group of the first one (the one the scan
// handles first). Tracked ones are left out (`isTracked(pid)`). The lineages are only worked out when
// something is untracked: a descendant, or a root (`rootsUntracked`, known to the caller). `own` as in
// ScanAncestorLineages.
template <class IsTracked, class Own>
ScanDescendantPlan PlanScanDescendants(const ChildIndex& index, const std::vector<uint32_t>& roots,
                                       bool rootsUntracked, IsTracked&& isTracked, Own&& own) {
    ScanDescendantPlan plan;
    plan.groups.reserve(roots.size());
    std::unordered_set<uint32_t> planned;
    for (const uint32_t root : roots) {
        ScanDescendantGroup group;
        group.rootPid = root;
        for (const uint32_t pid : CollectDescendantPids(index, root)) {
            if (isTracked(pid) || !planned.insert(pid).second) continue;
            group.descendants.emplace_back(pid, Lineage{});
        }
        if (!group.descendants.empty()) plan.anyUntracked = true;
        plan.groups.push_back(std::move(group));
    }
    if (plan.anyUntracked || rootsUntracked) {
        plan.ancestors = ScanAncestorLineages(index, roots, own);
        for (ScanDescendantGroup& group : plan.groups) {
            for (auto& [pid, lineage] : group.descendants) {
                const auto it = plan.ancestors.find(pid);
                if (it != plan.ancestors.end()) lineage = it->second;
            }
        }
    }
    return plan;
}

// The process start requests queued and not yet dispatched, counted per pid (two requests of one pid,
// such as a reused pid, keep it until both are done), and per parent pid (0 = none, not counted).
// Not thread-safe: the caller holds its lock.
class PendingStarts {
public:
    void Add(uint32_t pid, uint32_t parentPid = 0) {
        ++counts_[pid];
        if (parentPid != 0) ++parentCounts_[parentPid];
    }
    // One request of `pid` (with the parent it was added with) done (dispatched or dropped). A pid with
    // none is left as it is, and then its parent's count is not touched either.
    void Remove(uint32_t pid, uint32_t parentPid = 0) {
        if (!Decrement(counts_, pid)) return;
        if (parentPid != 0) Decrement(parentCounts_, parentPid);
    }
    bool Contains(uint32_t pid) const { return counts_.find(pid) != counts_.end(); }
    // A start request of a child of `parentPid` is queued and not yet done
    bool ContainsChildOf(uint32_t parentPid) const {
        return parentPid != 0 && parentCounts_.find(parentPid) != parentCounts_.end();
    }
    size_t Size() const { return counts_.size(); }
private:
    static bool Decrement(std::unordered_map<uint32_t, uint32_t>& m, uint32_t key) {
        auto it = m.find(key);
        if (it == m.end()) return false;
        if (--it->second == 0) m.erase(it);
        return true;
    }
    std::unordered_map<uint32_t, uint32_t> counts_;
    std::unordered_map<uint32_t, uint32_t> parentCounts_;
};

// Tracked parents removed (exit or eviction) while a start request naming them as the parent was queued,
// with the last queue number given out at the removal. A start request queued up to that number is
// dispatched as if the parent were still tracked: the same result as when it was dispatched before the
// removal. One queued later is not (a new child of a reused pid, or of an evicted process). The entry
// keeps the removed parent's lineage for those children. It goes when no request naming that parent is
// queued. Not thread-safe: the control thread only.
class RemovedParents {
public:
    // A tracked process removed. `childQueued` (PendingStarts::ContainsChildOf) and `lastSeq` (the last
    // queue number given out) are read together under the queue lock before the removal. Without a
    // queued child nothing changes (an entry of an earlier process with this pid stays for its children).
    void OnRemoved(uint32_t pid, bool childQueued, uint64_t lastSeq, const Lineage& lineage = {}) {
        if (!childQueued) return;
        auto& entry = entries_[pid];
        if (lastSeq > entry.seq) entry.seq = lastSeq;
        entry.lineage = lineage;
    }
    // A request with queue number `queueSeq` naming `parentPid` was queued while it was tracked
    bool Covers(uint32_t parentPid, uint64_t queueSeq) const {
        auto it = entries_.find(parentPid);
        return it != entries_.end() && queueSeq != 0 && queueSeq <= it->second.seq;
    }
    // The lineage of the removed parent (null without a record)
    Lineage LineageOf(uint32_t parentPid) const {
        auto it = entries_.find(parentPid);
        return it != entries_.end() ? it->second.lineage : Lineage{};
    }
    // A start request naming `parentPid` done; `childQueued`: ContainsChildOf after it
    void OnChildDone(uint32_t parentPid, bool childQueued) {
        if (!childQueued) entries_.erase(parentPid);
    }
    void Clear() { entries_.clear(); }
    size_t Size() const { return entries_.size(); }
private:
    struct Entry {
        uint64_t seq = 0;
        Lineage lineage;
    };
    std::unordered_map<uint32_t, Entry> entries_;
};

// The sets a process is matched against as a target (EngineCore's, copied under targetCs_): name
// targets, registered paths with their real paths, the registered paths' file names, and the real
// paths' file names that differ. A config reload that leaves them equal changes no target: it keeps the
// target generation and the removed parents.
struct TargetMatchSets {
    std::set<std::wstring> names;
    std::set<std::wstring> paths;
    std::set<std::wstring> pathFileNames;
    std::set<std::wstring> pathAliasNames;
    bool operator==(const TargetMatchSets& o) const {
        return names == o.names && paths == o.paths && pathFileNames == o.pathFileNames &&
               pathAliasNames == o.pathAliasNames;
    }
    bool operator!=(const TargetMatchSets& o) const { return !(*this == o); }
};

// Whether an image is one a detection tracks as a target: its name is a name target, its path is a
// registered path (or its real path), or its name is a registered path's file name (the file name
// fallback of the ETW path, once the path is resolved, and the 30 s backup scan, whatever the path).
// A real file name that differs from the registered one (pathAliasNames) is matched by its path only.
bool ImageMatchesTargets(const ImageIdentity& image, const TargetMatchSets& targets);
// Any image of the lineage. False for a null one.
bool LineageMatchesTargets(const Lineage& lineage, const TargetMatchSets& targets);

// Tracked processes removed because they exited, kept for a short grace with their lineage: a child's
// start event that comes after its parent's exit was handled (ETW delivers it tens of ms late) still
// finds the parent (EngineCore::IsTrackedParent). `Holder` keeps a handle to the exited process open,
// so its pid is not given to another process while the record is there. A record is found until its
// expiry (the time it was added + the grace); the expired ones and those over the count limit (oldest
// first) are taken out by Add and Prune. Taken out holders go to `released`, to be closed by the caller
// outside its lock. `nowMs` is a monotonic clock (GetTickCount64). Not thread-safe: the caller holds its
// lock (EngineCore: trackedCs_).
template <class Holder>
class ExitedParents {
public:
    ExitedParents(uint64_t graceMs, size_t maxCount) : graceMs_(graceMs), maxCount_(maxCount) {}

    void Add(uint32_t pid, Holder holder, Lineage lineage, uint64_t nowMs, std::vector<Holder>& released) {
        Prune(nowMs, released);
        auto it = entries_.find(pid);
        if (it != entries_.end()) {
            released.push_back(std::move(it->second.holder));
            entries_.erase(it);
        }
        const uint64_t id = ++nextId_;
        entries_.emplace(pid, Entry{std::move(holder), std::move(lineage), nowMs + graceMs_, id});
        order_.emplace_back(pid, id);
        while (entries_.size() > maxCount_ && !order_.empty()) {
            TakeFront(released);
        }
    }
    // A record of `pid` not yet expired (its lineage to `lineage`, if given)
    bool Find(uint32_t pid, uint64_t nowMs, Lineage* lineage = nullptr) const {
        auto it = entries_.find(pid);
        if (it == entries_.end() || nowMs >= it->second.expiry) return false;
        if (lineage) *lineage = it->second.lineage;
        return true;
    }
    // A record of `pid`, expired or not: its handle is still held, so `pid` is still that exited process
    bool Holds(uint32_t pid) const { return entries_.find(pid) != entries_.end(); }
    // Takes out the expired records (the order of addition is the order of expiry)
    void Prune(uint64_t nowMs, std::vector<Holder>& released) {
        while (!order_.empty()) {
            auto it = entries_.find(order_.front().first);
            if (it == entries_.end() || it->second.id != order_.front().second) {
                order_.pop_front();              // replaced or taken out earlier
                continue;
            }
            if (nowMs < it->second.expiry) break;
            TakeFront(released);
        }
    }
    // Keeps only the records whose lineage matches the targets (a config reload that changed them)
    void RetainMatching(const TargetMatchSets& targets, std::vector<Holder>& released) {
        for (auto it = entries_.begin(); it != entries_.end(); ) {
            if (LineageMatchesTargets(it->second.lineage, targets)) { ++it; continue; }
            released.push_back(std::move(it->second.holder));
            it = entries_.erase(it);
        }
        if (entries_.empty()) order_.clear();
    }
    void Clear(std::vector<Holder>& released) {
        for (auto& [pid, e] : entries_) released.push_back(std::move(e.holder));
        entries_.clear();
        order_.clear();
    }
    size_t Size() const { return entries_.size(); }

private:
    struct Entry {
        Holder holder;
        Lineage lineage;
        uint64_t expiry;
        uint64_t id;
    };
    // The front of the order out, with its record if it is still that one
    void TakeFront(std::vector<Holder>& released) {
        const auto [pid, id] = order_.front();
        order_.pop_front();
        auto it = entries_.find(pid);
        if (it == entries_.end() || it->second.id != id) return;
        released.push_back(std::move(it->second.holder));
        entries_.erase(it);
    }
    uint64_t graceMs_;
    size_t maxCount_;
    uint64_t nextId_ = 0;
    std::unordered_map<uint32_t, Entry> entries_;
    std::deque<std::pair<uint32_t, uint64_t>> order_;   // (pid, id) in the order added
};

// Whether a process start request is dispatched as a child of a tracked parent: the parent is tracked
// now, or was at the callback (`parentTrackedAtCallback`: the parent may exit between the callback's
// check and the dispatch) and no config reload has changed the target sets since
// (`sameTargetGeneration`: a parent taken off the targets is judged by the new config), or was removed
// after this request was queued (RemovedParents, cleared by a config reload that changes the targets).
inline bool IsChildOfTrackedParent(bool parentTrackedNow, bool parentTrackedAtCallback,
                                   bool sameTargetGeneration, bool coveredByRemovedParent) noexcept {
    return parentTrackedNow || (parentTrackedAtCallback && sameTargetGeneration) ||
           coveredByRemovedParent;
}

// What the ETW process start callback does with a new process.
struct ProcessStartDecision {
    bool enqueue;       // queue a process start request (the dispatch decides what it is)
    bool earlyParent;   // queued only because its parent's start request was still pending (not yet
                        // tracked): before the pending parents were checked, this child was missed
};

// Inputs, read in this order by the callback: the name is a target; the parent's start request is
// queued and not yet done (PendingStarts); the parent is tracked; there are path targets (every
// process is queued then). The pending parent is read before the tracked one: the dispatch tracks a
// process before it removes it from the pending ones, so a parent seen as no longer pending is seen
// as tracked by the later read.
ProcessStartDecision DecideProcessStart(bool targetName, bool parentPending, bool parentTracked,
                                        bool pathTargets) noexcept;

// What the ETW process start callback reads, in this order: the name is a target (`name()`), the
// parent's start request is pending (`pending()`), then the parent is tracked together with the target
// generation (`trackedWithGeneration(generation)`: one read under the tracked table's lock; a config
// reload that changes the targets moves the generation on under it, after it untracked). A reload
// between the reads cannot pair a parent seen tracked with an older generation.
struct ProcessStartReads {
    bool targetName = false;
    bool parentPending = false;
    bool parentTracked = false;
    uint32_t targetGeneration = 0;
};
template <class Name, class Pending, class TrackedWithGeneration>
ProcessStartReads ReadProcessStart(Name&& name, Pending&& pending,
                                   TrackedWithGeneration&& trackedWithGeneration) {
    ProcessStartReads r;
    r.targetName = name();
    r.parentPending = pending();
    r.parentTracked = trackedWithGeneration(r.targetGeneration);
    return r;
}

// The dispatch of one process start request: `apply` (tracks the process if it is one), then `done`
// (removes it from the pending starts). In this order: a callback for a child that comes while the
// parent is taken out of the queue but not yet tracked still sees the parent pending
// (DecideProcessStart). Removing it earlier (when taken out of the queue) would bring the miss back.
template <class Apply, class Done>
void DispatchProcessStart(Apply&& apply, Done&& done) {
    apply();
    done();
}

// Up to `maxCount` requests taken from the front of a queue, in order, and whether any are left.
template <class T>
struct CriticalBatch {
    std::deque<T> batch;
    bool remaining = false;
};

template <class T>
CriticalBatch<T> TakeCriticalBatch(std::deque<T>& queue, size_t maxCount) {
    CriticalBatch<T> out;
    const size_t n = (queue.size() < maxCount) ? queue.size() : maxCount;
    for (size_t i = 0; i < n; ++i) {
        out.batch.push_back(std::move(queue.front()));
        queue.pop_front();
    }
    out.remaining = !queue.empty();
    return out;
}

// One pass over the enforcement queue: `take` (takes a batch out under the queue lock; true when
// requests are left), then `signal` if requests are left, then `dispatch` (handles the batch).
// The queue's event is auto-reset and is otherwise signalled only when the queue goes from empty to
// non-empty: without `signal` the requests left would wait for some other wakeup. The queue never
// signals itself once it is empty, so an idle engine wakes no more often than before. Signalled
// before the dispatch, so a stop or another wait between the two passes is not held back.
template <class Take, class Signal, class Dispatch>
void RunCriticalTick(Take&& take, Signal&& signal, Dispatch&& dispatch) {
    if (take()) {
        signal();
    }
    dispatch();
}

} // namespace engine_logic
