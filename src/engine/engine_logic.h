#pragma once
// engine_logic.h — Pure C++ decision logic for UnLeaf Engine
// NO Windows headers. NO Win32 APIs. NO OS-specific types.

#include <string>
#include <set>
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
//   step 1 -> verifyDelay1Ms
//   step 2 -> verifyDelay2Ms - verifyDelay1Ms
//   step 3 -> verifyDelayFinalMs - verifyDelay2Ms
//   other  -> 0  (caller should treat 0 as invalid and return early)
uint32_t DeferredVerifyDelayMs(uint8_t step,
                               const EnginePolicy& policy) noexcept;

// A DEFERRED_VERIFICATION request is the current one only if the process still has a
// deferred timer context and the request carries that context's sequence number. Any other
// request (from a timer that was cancelled or replaced while the request was queued) is stale
// and must not touch the timers or the phase.
bool IsCurrentDeferredRequest(bool hasContext, uint32_t contextSeq, uint32_t requestSeq) noexcept;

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

} // namespace engine_logic
