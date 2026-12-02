#pragma once
// engine_policy.h — Engine behaviour parameters for UnLeaf Engine
// NO Windows headers. NO Win32 APIs.

#include <array>
#include <cstdint>

namespace engine_logic {

// Deferred verification (AGGRESSIVE phase): number of checks after a violation, and after the first
// enforcement of a newly tracked process.
constexpr uint8_t kViolationVerifySteps     = 3;
constexpr uint8_t kFirstTrackingVerifySteps = 6;
// The step of the one-shot timer that re-checks a thread start event that came within the rate limit
// (STABLE, PERSISTENT) once the limit ends. The deferred verification steps start at 1.
constexpr uint8_t kThreadEventRecheckStep   = 0;

struct EnginePolicy {
    uint32_t violationThreshold  = 3;     // violations -> PERSISTENT
    uint64_t cacheDurationMs     = 200;   // EcoQoS cache TTL
    uint32_t verifyDelay1Ms      = 200;   // Deferred verify step 1
    uint32_t verifyDelay2Ms      = 1000;  // Deferred verify step 2
    uint32_t verifyDelayFinalMs  = 3000;  // Deferred verify step 3 (final)
    // After the first enforcement of a newly tracked process: when each check runs, in ms after the
    // enforcement (increasing; the last one is final). The three above are used after a violation.
    std::array<uint32_t, kFirstTrackingVerifySteps> firstTrackingVerifyAtMs{ 200, 950, 1950, 2950, 3950, 4950 };
};

} // namespace engine_logic
