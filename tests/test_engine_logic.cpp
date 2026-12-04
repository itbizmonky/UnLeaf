// tests/test_engine_logic.cpp
// Unit tests for engine_logic pure C++ decision functions.
// NO Windows headers. NO Win32 APIs.

#include <gtest/gtest.h>
#include "engine/engine_logic.h"
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <set>

using engine_logic::EnginePolicy;
using engine_logic::NextPhaseOnViolation;
using engine_logic::DeferredVerifyDelayMs;
using engine_logic::NextDeferredVerifyDelayMs;
using engine_logic::FirstTrackingVerifyDelayMs;
using engine_logic::ProcessPhase;
using engine_logic::IsTargetProcess;
using engine_logic::IsCacheValid;
using engine_logic::ShouldExitPersistent;

// ============================================================
// IsTargetProcess
// ============================================================

TEST(IsTargetProcessTest, FoundInSingleElementSet) {
    std::set<std::wstring> targets = {L"notepad.exe"};
    EXPECT_TRUE(IsTargetProcess(L"notepad.exe", targets));
}

TEST(IsTargetProcessTest, NotFoundInSingleElementSet) {
    std::set<std::wstring> targets = {L"notepad.exe"};
    EXPECT_FALSE(IsTargetProcess(L"calc.exe", targets));
}

TEST(IsTargetProcessTest, EmptySet) {
    std::set<std::wstring> targets;
    EXPECT_FALSE(IsTargetProcess(L"notepad.exe", targets));
}

TEST(IsTargetProcessTest, FoundInMultiElementSet) {
    std::set<std::wstring> targets = {L"chrome.exe", L"notepad.exe", L"mspaint.exe"};
    EXPECT_TRUE(IsTargetProcess(L"notepad.exe", targets));
}

TEST(IsTargetProcessTest, NotFoundInMultiElementSet) {
    std::set<std::wstring> targets = {L"chrome.exe", L"notepad.exe", L"mspaint.exe"};
    EXPECT_FALSE(IsTargetProcess(L"calc.exe", targets));
}

TEST(IsTargetProcessTest, EmptyStringKey) {
    std::set<std::wstring> targets = {L"notepad.exe", L""};
    EXPECT_TRUE(IsTargetProcess(L"", targets));
}

// ============================================================
// IsCacheValid
// ============================================================

TEST(IsCacheValidTest, CachedFalseAlwaysInvalid) {
    // cached=false → always miss regardless of timestamps
    EXPECT_FALSE(IsCacheValid(false, 1000, 900, 200));
}

TEST(IsCacheValidTest, WithinTtl) {
    // now=1000, cacheTime=900, duration=200 → elapsed=100 < 200 → valid
    EXPECT_TRUE(IsCacheValid(true, 1000, 900, 200));
}

TEST(IsCacheValidTest, ExactlyAtTtlBoundary) {
    // elapsed = duration-1 → still valid
    EXPECT_TRUE(IsCacheValid(true, 1099, 900, 200));
}

TEST(IsCacheValidTest, ExactlyAtTtlExpiry) {
    // elapsed == duration → NOT valid (condition is < not <=)
    EXPECT_FALSE(IsCacheValid(true, 1100, 900, 200));
}

TEST(IsCacheValidTest, PastTtl) {
    // elapsed > duration → invalid
    EXPECT_FALSE(IsCacheValid(true, 1500, 900, 200));
}

TEST(IsCacheValidTest, NowEqualsCacheTime) {
    // elapsed = 0 < any positive duration → valid
    EXPECT_TRUE(IsCacheValid(true, 1000, 1000, 100));
}

TEST(IsCacheValidTest, ZeroDuration) {
    // duration=0 → 0 < 0 is false → always invalid even if cached=true
    EXPECT_FALSE(IsCacheValid(true, 1000, 1000, 0));
}

// ============================================================
// ShouldExitPersistent
// ============================================================

TEST(ShouldExitPersistentTest, BelowThreshold) {
    EXPECT_FALSE(ShouldExitPersistent(59999, 60000));
}

TEST(ShouldExitPersistentTest, ExactlyAtThreshold) {
    // >= so true
    EXPECT_TRUE(ShouldExitPersistent(60000, 60000));
}

TEST(ShouldExitPersistentTest, AboveThreshold) {
    EXPECT_TRUE(ShouldExitPersistent(60001, 60000));
}

TEST(ShouldExitPersistentTest, ZeroTime) {
    EXPECT_FALSE(ShouldExitPersistent(0, 60000));
}

TEST(ShouldExitPersistentTest, BothZero) {
    // 0 >= 0 → true
    EXPECT_TRUE(ShouldExitPersistent(0, 0));
}

// ============================================================
// NextPhaseOnViolation
// ============================================================
// EnginePolicy 定数 (violationThreshold のみ意味を持つ)
static const EnginePolicy kPolicyThresh3{};   // threshold=3 (default)
static const EnginePolicy kPolicyThresh0{0};  // threshold=0

TEST(NextPhaseOnViolationTest, ZeroViolations) {
    EXPECT_EQ(NextPhaseOnViolation(0, kPolicyThresh3), ProcessPhase::AGGRESSIVE);
}

TEST(NextPhaseOnViolationTest, BelowThreshold) {
    EXPECT_EQ(NextPhaseOnViolation(1, kPolicyThresh3), ProcessPhase::AGGRESSIVE);
    EXPECT_EQ(NextPhaseOnViolation(2, kPolicyThresh3), ProcessPhase::AGGRESSIVE);
}

TEST(NextPhaseOnViolationTest, ExactlyAtThreshold) {
    EXPECT_EQ(NextPhaseOnViolation(3, kPolicyThresh3), ProcessPhase::PERSISTENT);
}

TEST(NextPhaseOnViolationTest, AboveThreshold) {
    EXPECT_EQ(NextPhaseOnViolation(4,   kPolicyThresh3), ProcessPhase::PERSISTENT);
    EXPECT_EQ(NextPhaseOnViolation(100, kPolicyThresh3), ProcessPhase::PERSISTENT);
}

TEST(NextPhaseOnViolationTest, ThresholdZero) {
    // count=0 >= threshold=0 → PERSISTENT
    EXPECT_EQ(NextPhaseOnViolation(0, kPolicyThresh0), ProcessPhase::PERSISTENT);
}

// ============================================================
// DeferredVerifyDelayMs
// ============================================================
// Actual game values: v1=200, v2=1000, vFinal=3000 (matches EnginePolicy defaults)

TEST(DeferredVerifyDelayMsTest, Step1) {
    EXPECT_EQ(DeferredVerifyDelayMs(1, EnginePolicy{}), 200u);
}

TEST(DeferredVerifyDelayMsTest, Step2) {
    EXPECT_EQ(DeferredVerifyDelayMs(2, EnginePolicy{}), 800u);  // 1000 - 200
}

TEST(DeferredVerifyDelayMsTest, Step3) {
    EXPECT_EQ(DeferredVerifyDelayMs(3, EnginePolicy{}), 2000u); // 3000 - 1000
}

TEST(DeferredVerifyDelayMsTest, Step0Invalid) {
    EXPECT_EQ(DeferredVerifyDelayMs(0, EnginePolicy{}), 0u);
}

TEST(DeferredVerifyDelayMsTest, Step4Invalid) {
    EXPECT_EQ(DeferredVerifyDelayMs(4, EnginePolicy{}), 0u);
}

TEST(DeferredVerifyDelayMsTest, V1EqualsV2Step2YieldsZero) {
    EXPECT_EQ(DeferredVerifyDelayMs(2, EnginePolicy{3, 200, 500,  500, 3000}), 0u);  // v1==v2
}

TEST(DeferredVerifyDelayMsTest, V2EqualsVFinalStep3YieldsZero) {
    EXPECT_EQ(DeferredVerifyDelayMs(3, EnginePolicy{3, 200, 200, 1000, 1000}), 0u);  // v2==vFinal
}

TEST(DeferredVerifyDelayMsTest, V1ZeroStep1) {
    EXPECT_EQ(DeferredVerifyDelayMs(1, EnginePolicy{3, 200,   0, 1000, 3000}), 0u);  // v1=0
}

// ============================================================
// FirstTrackingVerifyDelayMs / NextDeferredVerifyDelayMs
// ============================================================
// After the first enforcement of a newly tracked process: checks at 200, 950, 1950, 2950, 3950, 4950 ms

TEST(FirstTrackingVerifyDelayMsTest, DefaultStepDelaysAreTheGaps) {
    const uint32_t gaps[] = { 200, 750, 1000, 1000, 1000, 1000 };
    static_assert(std::size(gaps) == engine_logic::kFirstTrackingVerifySteps);
    for (uint8_t step = 1; step <= engine_logic::kFirstTrackingVerifySteps; ++step) {
        EXPECT_EQ(FirstTrackingVerifyDelayMs(step, EnginePolicy{}), gaps[step - 1]) << static_cast<int>(step);
    }
}

// With the first enforcement right after the process start, an EcoQoS put on later is checked
// within about a second for the first 5 s (50 ms before each full second from 1 s on).
TEST(FirstTrackingVerifyDelayMsTest, DefaultScheduleChecksEverySecondUpToFiveSeconds) {
    const EnginePolicy policy{};
    uint32_t at = 0;
    for (uint8_t step = 1; step <= engine_logic::kFirstTrackingVerifySteps; ++step) {
        const uint32_t gap = FirstTrackingVerifyDelayMs(step, policy);
        EXPECT_GT(gap, 0u);
        EXPECT_LE(gap, 1000u);
        at += gap;
        if (step >= 2) EXPECT_EQ(at % 1000, 950u);
    }
    EXPECT_EQ(at, 4950u);
}

TEST(FirstTrackingVerifyDelayMsTest, StepsOutsideTheScheduleYieldZero) {
    EXPECT_EQ(FirstTrackingVerifyDelayMs(0, EnginePolicy{}), 0u);
    EXPECT_EQ(FirstTrackingVerifyDelayMs(engine_logic::kFirstTrackingVerifySteps + 1, EnginePolicy{}), 0u);
}

TEST(FirstTrackingVerifyDelayMsTest, TimeThatDoesNotIncreaseYieldsZero) {
    EnginePolicy policy{};
    policy.firstTrackingVerifyAtMs = { 200, 200, 100, 1000, 2000, 3000 };
    EXPECT_EQ(FirstTrackingVerifyDelayMs(2, policy), 0u);  // equal
    EXPECT_EQ(FirstTrackingVerifyDelayMs(3, policy), 0u);  // decreasing
    EXPECT_EQ(FirstTrackingVerifyDelayMs(4, policy), 900u);
    policy.firstTrackingVerifyAtMs[0] = 0;
    EXPECT_EQ(FirstTrackingVerifyDelayMs(1, policy), 0u);
}

// The check times (ms since the first sequence was scheduled) of the sequence that a violation found
// at restartAt starts: step 1 by DeferredVerifyDelayMs (as the restart schedules it), then by
// NextDeferredVerifyDelayMs until it returns 0
static std::vector<uint64_t> ChecksAfterViolation(uint64_t restartAt, const EnginePolicy& policy) {
    std::vector<uint64_t> at{ restartAt + DeferredVerifyDelayMs(1, policy) };
    for (uint8_t done = 1; done < 20; ++done) {
        const uint32_t gap = NextDeferredVerifyDelayMs(false, done, at.back(), policy);
        if (gap == 0) break;
        at.push_back(at.back() + gap);
    }
    return at;
}

// The first sequence follows its schedule, whatever the time, and ends after its last check
TEST(NextDeferredVerifyDelayMsTest, FirstSequenceFollowsItsSchedule) {
    const EnginePolicy policy{};
    for (const uint64_t since : { uint64_t{0}, uint64_t{600000} }) {
        for (uint8_t done = 1; done < engine_logic::kFirstTrackingVerifySteps; ++done) {
            EXPECT_EQ(NextDeferredVerifyDelayMs(true, done, since, policy),
                      FirstTrackingVerifyDelayMs(static_cast<uint8_t>(done + 1), policy)) << static_cast<int>(done);
        }
        EXPECT_EQ(NextDeferredVerifyDelayMs(true, engine_logic::kFirstTrackingVerifySteps, since, policy), 0u);
    }
}

// A violation long after the first sequence: the schedule from before (200 ms, 1 s, 3 s)
TEST(NextDeferredVerifyDelayMsTest, AfterALaterViolationTheScheduleIsUnchanged) {
    const std::vector<uint64_t> expected{ 600200, 601000, 603000 };
    EXPECT_EQ(ChecksAfterViolation(600000, EnginePolicy{}), expected);
}

// A violation found by the 950 ms check: the three checks end at 3,950 ms, and one more at 4,950 ms
// catches an EcoQoS put on again at 4.4 s without a thread start
TEST(NextDeferredVerifyDelayMsTest, ViolationDuringTheFirstSequenceGoesOnToItsLastTime) {
    const EnginePolicy policy{};
    const std::vector<uint64_t> at950{ 1150, 1950, 3950, 4950 };
    EXPECT_EQ(ChecksAfterViolation(950, policy), at950);
    const std::vector<uint64_t> at200{ 400, 1200, 3200, 3950, 4950 };
    EXPECT_EQ(ChecksAfterViolation(200, policy), at200);
}

// For a violation found by any check of the first sequence, the checks end at the later of 3 s after
// it and the first sequence's last time, never more than 2 s apart (the widest gap from before)
TEST(NextDeferredVerifyDelayMsTest, ChecksEndAtTheLaterOfThreeSecondsAndTheFirstSequence) {
    const EnginePolicy policy{};
    const uint64_t lastFirst = policy.firstTrackingVerifyAtMs.back();
    for (const uint32_t restartAt : policy.firstTrackingVerifyAtMs) {
        const std::vector<uint64_t> at = ChecksAfterViolation(restartAt, policy);
        const uint64_t threeSec = restartAt + policy.verifyDelayFinalMs;
        EXPECT_EQ(at.back(), threeSec > lastFirst ? threeSec : lastFirst) << restartAt;
        uint64_t before = restartAt;
        for (const uint64_t t : at) {
            EXPECT_GT(t, before) << restartAt;
            EXPECT_LE(t - before, 2000u) << restartAt;
            before = t;
        }
    }
}

// The next time is the one strictly after (late checks are measured, not assumed); none left -> 0
TEST(NextDeferredVerifyDelayMsTest, RemainingTimesAreStrictlyLater) {
    const EnginePolicy policy{};
    EXPECT_EQ(NextDeferredVerifyDelayMs(false, 3, 3230, policy), 720u);   // a late check at 3,230 ms
    EXPECT_EQ(NextDeferredVerifyDelayMs(false, 3, 3949, policy), 1u);
    EXPECT_EQ(NextDeferredVerifyDelayMs(false, 3, 3950, policy), 1000u);
    EXPECT_EQ(NextDeferredVerifyDelayMs(false, 4, 4949, policy), 1u);
    EXPECT_EQ(NextDeferredVerifyDelayMs(false, 4, 4950, policy), 0u);
    EXPECT_EQ(NextDeferredVerifyDelayMs(false, 3, UINT64_MAX, policy), 0u);
}

// ============================================================
// ThreadEventRecheckDelayMs
// ============================================================
// A thread start event within the rate limit of the last check is re-checked when the limit ends

TEST(ThreadEventRecheckDelayMsTest, OutsideTheLimitChecksNow) {
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(1000, 1000), 0u);
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(200, 200), 0u);
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(5000, 1000), 0u);
    // Never checked (lastEtwEnforceTime 0): the time since is the tick count, large
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(UINT64_MAX, 1000), 0u);
}

TEST(ThreadEventRecheckDelayMsTest, WithinTheLimitWaitsForTheRest) {
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(0, 1000), 1000u);
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(985, 1000), 15u);
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(999, 1000), 1u);
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(0, 200), 200u);
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(199, 200), 1u);
}

TEST(ThreadEventRecheckDelayMsTest, NoLimitNeverWaits) {
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(0, 0), 0u);
    EXPECT_EQ(engine_logic::ThreadEventRecheckDelayMs(123, 0), 0u);
}

// A thread start request processed after the re-check (the re-check is CRITICAL and goes first) but
// queued before it read the state (also after the queue was taken, before the read) is covered and
// schedules no further re-check
TEST(IsThreadEventCoveredByCheckTest, QueuedBeforeTheReadIsCovered) {
    EXPECT_TRUE(engine_logic::IsThreadEventCoveredByCheck(5, 7));
    EXPECT_TRUE(engine_logic::IsThreadEventCoveredByCheck(7, 7));    // the last one queued before the read
}

// Queued after the read: the event may come after the state that was read, so it is checked
TEST(IsThreadEventCoveredByCheckTest, QueuedAfterTheReadOrNeverCheckedIsNot) {
    EXPECT_FALSE(engine_logic::IsThreadEventCoveredByCheck(8, 7));
    EXPECT_FALSE(engine_logic::IsThreadEventCoveredByCheck(1, 0));   // never checked
    EXPECT_FALSE(engine_logic::IsThreadEventCoveredByCheck(0, 7));   // not queued (no number)
}

// The re-check's step is not a deferred verification step: both schedules give it no delay
TEST(ThreadEventRecheckDelayMsTest, RecheckStepIsNotADeferredVerificationStep) {
    static_assert(engine_logic::kThreadEventRecheckStep == 0);
    const EnginePolicy policy{};
    EXPECT_EQ(DeferredVerifyDelayMs(engine_logic::kThreadEventRecheckStep, policy), 0u);
    EXPECT_EQ(FirstTrackingVerifyDelayMs(engine_logic::kThreadEventRecheckStep, policy), 0u);
    for (uint8_t step = 1; step <= engine_logic::kFirstTrackingVerifySteps; ++step) {
        EXPECT_GT(FirstTrackingVerifyDelayMs(step, policy), 0u) << static_cast<int>(step);
    }
    for (uint8_t step = 1; step <= engine_logic::kViolationVerifySteps; ++step) {
        EXPECT_GT(DeferredVerifyDelayMs(step, policy), 0u) << static_cast<int>(step);
    }
}

// ============================================================
// IsCurrentDeferredRequest
// ============================================================

TEST(IsCurrentDeferredRequestTest, NoContextMeansStale) {
    // The timers were cancelled (phase change) while the request waited in the queue
    EXPECT_FALSE(engine_logic::IsCurrentDeferredRequest(false, 0u, 0u));
    EXPECT_FALSE(engine_logic::IsCurrentDeferredRequest(false, 7u, 7u));
}

TEST(IsCurrentDeferredRequestTest, OtherTimersRequestIsStale) {
    // An old step-3 request (seq 41) reaches a process whose new step-1 timer has seq 42:
    // it must not cancel the new timer or move the phase.
    EXPECT_FALSE(engine_logic::IsCurrentDeferredRequest(true, 42u, 41u));
    EXPECT_FALSE(engine_logic::IsCurrentDeferredRequest(true, 1u, 2u));
}

TEST(IsCurrentDeferredRequestTest, SameSequenceIsCurrent) {
    EXPECT_TRUE(engine_logic::IsCurrentDeferredRequest(true, 42u, 42u));
    EXPECT_TRUE(engine_logic::IsCurrentDeferredRequest(true, 0xFFFFFFFFu, 0xFFFFFFFFu));
}

// ============================================================
// IsTargetByPath
// ============================================================

using engine_logic::IsTargetByPath;

TEST(IsTargetByPathTest, ExactPathMatch) {
    std::set<std::wstring> paths = {L"c:\\program files\\google\\chrome\\application\\chrome.exe"};
    std::set<std::wstring> names;
    EXPECT_TRUE(IsTargetByPath(
        L"c:\\program files\\google\\chrome\\application\\chrome.exe", paths, names));
}

TEST(IsTargetByPathTest, ExactPathNoMatch) {
    std::set<std::wstring> paths = {L"c:\\program files\\google\\chrome\\application\\chrome.exe"};
    std::set<std::wstring> names;
    EXPECT_FALSE(IsTargetByPath(
        L"c:\\users\\kenbo\\appdata\\local\\google\\chrome sxs\\application\\chrome.exe", paths, names));
}

TEST(IsTargetByPathTest, NameFallbackMatch) {
    std::set<std::wstring> paths;
    std::set<std::wstring> names = {L"chrome.exe"};
    EXPECT_TRUE(IsTargetByPath(
        L"c:\\program files\\google\\chrome\\application\\chrome.exe", paths, names));
}

TEST(IsTargetByPathTest, NameFallbackNoMatch) {
    std::set<std::wstring> paths;
    std::set<std::wstring> names = {L"firefox.exe"};
    EXPECT_FALSE(IsTargetByPath(
        L"c:\\program files\\google\\chrome\\application\\chrome.exe", paths, names));
}

TEST(IsTargetByPathTest, BothEmptySets) {
    std::set<std::wstring> paths;
    std::set<std::wstring> names;
    EXPECT_FALSE(IsTargetByPath(L"c:\\foo\\bar.exe", paths, names));
}

TEST(IsTargetByPathTest, PathMatchTakesPriorityOverName) {
    // Path matches → true, even if names set is also non-empty
    std::set<std::wstring> paths = {L"c:\\foo\\bar.exe"};
    std::set<std::wstring> names = {L"other.exe"};
    EXPECT_TRUE(IsTargetByPath(L"c:\\foo\\bar.exe", paths, names));
}

TEST(IsTargetByPathTest, FilenameOnlyInput) {
    // Input with no separator — treated as filename
    std::set<std::wstring> paths;
    std::set<std::wstring> names = {L"bar.exe"};
    EXPECT_TRUE(IsTargetByPath(L"bar.exe", paths, names));
}

// ============================================================
// FormatPersistentList — periodic stats line, always length-bounded
// ============================================================

using engine_logic::FormatPersistentList;
using PersistentItems = std::vector<std::pair<std::wstring, uint32_t>>;

TEST(FormatPersistentListTest, Empty) {
    EXPECT_EQ(FormatPersistentList({}, 511), L"PERSISTENT: ");
}

TEST(FormatPersistentListTest, AllFit) {
    const PersistentItems items = { { L"chrome.exe", 1234 }, { L"msedge.exe", 42 } };
    EXPECT_EQ(FormatPersistentList(items, 511), L"PERSISTENT: chrome.exe(1234), msedge.exe(42)");
}

TEST(FormatPersistentListTest, ExactFitHasNoEllipsis) {
    const PersistentItems items = { { L"a.exe", 1 }, { L"b.exe", 2 } };
    const std::wstring full = L"PERSISTENT: a.exe(1), b.exe(2)";
    EXPECT_EQ(FormatPersistentList(items, full.size()), full);
}

TEST(FormatPersistentListTest, StopsWithEllipsisWhenNextEntryDoesNotFit) {
    const PersistentItems items = { { L"a.exe", 1 }, { L"b.exe", 2 } };
    const std::wstring full = L"PERSISTENT: a.exe(1), b.exe(2)";
    // One character short of the second entry; room left for the "..."
    const std::wstring out = FormatPersistentList(items, full.size() - 1);
    EXPECT_EQ(out, L"PERSISTENT: a.exe(1)...");
    EXPECT_LE(out.size(), full.size() - 1);
}

TEST(FormatPersistentListTest, KeepsRoomForEllipsisWhileMoreEntriesFollow) {
    const PersistentItems items = { { L"a.exe", 1 }, { L"b.exe", 2 } };
    const std::wstring firstOnly = L"PERSISTENT: a.exe(1)";
    // The first entry would fit, but not together with the "..." that must follow it
    const std::wstring out = FormatPersistentList(items, firstOnly.size() + 1);
    EXPECT_EQ(out, L"PERSISTENT: ...");
    // With room for both, the first entry is kept and the cut is still marked
    EXPECT_EQ(FormatPersistentList(items, firstOnly.size() + 3), firstOnly + L"...");
}

TEST(FormatPersistentListTest, CutAtMaxOnlyBelowPrefixPlusEllipsis) {
    const PersistentItems items = { { L"a.exe", 1 } };
    EXPECT_EQ(FormatPersistentList(items, 5), L"PERSI");
    EXPECT_EQ(FormatPersistentList(items, 0), L"");
}

TEST(FormatPersistentListTest, ManyAndLongNamesStayBounded) {
    PersistentItems items;
    const std::wstring longName = std::wstring(251, L'x') + L".exe";   // 255-character name
    items.emplace_back(longName, 7);
    for (uint32_t pid = 1000; pid < 1100; ++pid) {
        items.emplace_back(L"chrome.exe", pid);                         // ~100 entries (> 511 chars)
    }
    const std::wstring out = FormatPersistentList(items, 511);
    EXPECT_NE(out.find(longName + L"(7)"), std::wstring::npos);         // the long name is formatted
    EXPECT_LE(out.size(), 511u);
    EXPECT_EQ(out.substr(out.size() - 3), L"...");
}

// ============================================================
// FormatStatusJson (CMD_GET_STATUS response)
// ============================================================

TEST(FormatStatusJsonTest, KeepsTheExistingShape) {
    EXPECT_EQ(engine_logic::FormatStatusJson("1.1.9"),
              "{\"running\": true, \"version\": \"1.1.9\"}");
}

TEST(FormatStatusJsonTest, EscapesQuotesBackslashesAndControlCharacters) {
    EXPECT_EQ(engine_logic::FormatStatusJson("a\"b"),
              "{\"running\": true, \"version\": \"a\\\"b\"}");
    EXPECT_EQ(engine_logic::FormatStatusJson("a\\b"),
              "{\"running\": true, \"version\": \"a\\\\b\"}");
    EXPECT_EQ(engine_logic::FormatStatusJson(std::string("a\nb\x01", 4)),
              "{\"running\": true, \"version\": \"a\\u000ab\\u0001\"}");
}

// ============================================================
// ShouldRetryEtwFromDegraded
// ============================================================

namespace {
constexpr uint64_t kRetryInterval = 600000;  // ETW_DEGRADED_RETRY_INTERVAL_MS
}

TEST(ShouldRetryEtwFromDegradedTest, NotBeforeTheInterval) {
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(1000 + kRetryInterval - 1, 1000, kRetryInterval, false));
}

TEST(ShouldRetryEtwFromDegradedTest, ExactlyAtTheInterval) {
    EXPECT_TRUE(engine_logic::ShouldRetryEtwFromDegraded(1000 + kRetryInterval, 1000, kRetryInterval, false));
    EXPECT_TRUE(engine_logic::ShouldRetryEtwFromDegraded(1000 + kRetryInterval + 1, 1000, kRetryInterval, false));
}

TEST(ShouldRetryEtwFromDegradedTest, PermanentFailureIsNeverRetried) {
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(1000 + kRetryInterval, 1000, kRetryInterval, true));
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(UINT64_MAX, 0, kRetryInterval, true));
}

TEST(ShouldRetryEtwFromDegradedTest, NowOlderThanBaseIsNotYet) {
    // `now` was taken before a restart in the same maintenance pass recorded a newer base:
    // an unsigned subtraction would wrap to a huge value and look overdue.
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(5000, 5050, kRetryInterval, false));
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(0, 1, kRetryInterval, false));
}

TEST(ShouldRetryEtwFromDegradedTest, FromTheEngineStart) {
    // ETW never started: the base is the engine start
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(kRetryInterval - 1, 0, kRetryInterval, false));
    EXPECT_TRUE(engine_logic::ShouldRetryEtwFromDegraded(kRetryInterval, 0, kRetryInterval, false));
    EXPECT_TRUE(engine_logic::ShouldRetryEtwFromDegraded(UINT64_MAX, UINT64_MAX - kRetryInterval, kRetryInterval, false));
}

// ============================================================
// DecideEtwRecoveryStep
// ============================================================

using engine_logic::DecideEtwRecoveryStep;
using engine_logic::EtwRecoveryInput;
using engine_logic::EtwRecoveryStep;

namespace {
EtwRecoveryInput Recovery(bool eventsIncreased, bool deadlinePassed, bool targetRunning,
                          bool fromDegraded, uint32_t retryCount) {
    EtwRecoveryInput in{};
    in.eventsIncreased = eventsIncreased;
    in.deadlinePassed  = deadlinePassed;
    in.targetRunning   = targetRunning;
    in.fromDegraded    = fromDegraded;
    in.retryCount      = retryCount;
    return in;
}
}  // namespace

TEST(DecideEtwRecoveryStepTest, EventsIncreasedIsAlwaysConfirmed) {
    for (bool deadline : {false, true})
        for (bool target : {false, true})
            for (bool degraded : {false, true})
                for (uint32_t retries : {0u, 1u, 5u})
                    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(true, deadline, target, degraded, retries)),
                              EtwRecoveryStep::Confirmed);
}

TEST(DecideEtwRecoveryStepTest, BeforeTheDeadlineWaits) {
    for (bool target : {false, true})
        for (bool degraded : {false, true})
            EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, false, target, degraded, 0)),
                      EtwRecoveryStep::Wait);
}

TEST(DecideEtwRecoveryStepTest, NormalModeRecoveryKeepsTheExistingRules) {
    // No target running: nothing to tell by, assumed healthy (no false downgrade)
    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, true, false, false, 0)), EtwRecoveryStep::AssumeHealthy);
    // Target running: first failure restarts once more, the second falls back
    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, true, true, false, 0)), EtwRecoveryStep::RestartAgain);
    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, true, true, false, 1)), EtwRecoveryStep::FallBackToDegraded);
    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, true, true, false, 3)), EtwRecoveryStep::FallBackToDegraded);
}

TEST(DecideEtwRecoveryStepTest, RetryFromDegradedThatReceivesNothingKeepsTheFallback) {
    // No second restart, whether a target runs or not, whatever the count
    for (bool target : {false, true})
        for (uint32_t retries : {0u, 1u, 5u})
            EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, true, target, true, retries)),
                      EtwRecoveryStep::FallBackToDegraded);
}

// The whole retry from DEGRADED_ETW, with the clock passed in: degraded -> interval reached
// -> waiting for events -> confirmed (back to NORMAL), and the variant that receives nothing
// (stays degraded, next try one interval after the attempt).
TEST(DecideEtwRecoveryStepTest, DegradedRetrySequence) {
    const uint64_t degradedAt = 100000;  // last attempt (base)
    // Degraded, interval not reached
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(degradedAt + 300000, degradedAt, kRetryInterval, false));
    // Interval reached: the engine restarts ETW (attempt at t1); the mode stays DEGRADED_ETW
    const uint64_t t1 = degradedAt + kRetryInterval;
    ASSERT_TRUE(engine_logic::ShouldRetryEtwFromDegraded(t1, degradedAt, kRetryInterval, false));
    // Within the verification window, nothing yet
    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, false, true, true, 0)), EtwRecoveryStep::Wait);
    // Events arrive: confirmed -> the engine switches to NORMAL
    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(true, false, true, true, 0)), EtwRecoveryStep::Confirmed);

    // Variant: the window ends without events -> back to DEGRADED
    EXPECT_EQ(DecideEtwRecoveryStep(Recovery(false, true, true, true, 0)), EtwRecoveryStep::FallBackToDegraded);
    // The next attempt is one interval after t1 (the attempt), not earlier
    EXPECT_FALSE(engine_logic::ShouldRetryEtwFromDegraded(t1 + kRetryInterval - 1, t1, kRetryInterval, false));
    EXPECT_TRUE(engine_logic::ShouldRetryEtwFromDegraded(t1 + kRetryInterval, t1, kRetryInterval, false));
}

// ============================================================
// Falling back from the low-latency ETW session settings to the legacy ones
// ============================================================

namespace {
EtwRecoveryInput LowLatencyRecovery(bool eventsIncreased, bool deadlinePassed, bool targetRunning,
                                    bool fromDegraded, uint32_t retryCount) {
    EtwRecoveryInput in = Recovery(eventsIncreased, deadlinePassed, targetRunning, fromDegraded, retryCount);
    in.lowLatencySettings = true;
    return in;
}
}  // namespace

// Control 3: where the rules would restart again or give up, the legacy settings come first
TEST(DecideEtwRecoveryStepTest, LowLatencySessionRetriesWithTheLegacySettingsBeforeGivingUp) {
    // NORMAL mode, target running: instead of RestartAgain (first failure) and FallBackToDegraded
    EXPECT_EQ(DecideEtwRecoveryStep(LowLatencyRecovery(false, true, true, false, 0)),
              EtwRecoveryStep::RetryWithLegacySession);
    EXPECT_EQ(DecideEtwRecoveryStep(LowLatencyRecovery(false, true, true, false, 1)),
              EtwRecoveryStep::RetryWithLegacySession);
    // Retry from DEGRADED_ETW, with or without a target: instead of FallBackToDegraded
    for (bool target : {false, true})
        for (uint32_t retries : {0u, 1u})
            EXPECT_EQ(DecideEtwRecoveryStep(LowLatencyRecovery(false, true, target, true, retries)),
                      EtwRecoveryStep::RetryWithLegacySession);
}

TEST(DecideEtwRecoveryStepTest, LowLatencySessionKeepsTheOtherOutcomes) {
    for (bool degraded : {false, true}) {
        EXPECT_EQ(DecideEtwRecoveryStep(LowLatencyRecovery(true, true, true, degraded, 0)), EtwRecoveryStep::Confirmed);
        EXPECT_EQ(DecideEtwRecoveryStep(LowLatencyRecovery(false, false, true, degraded, 0)), EtwRecoveryStep::Wait);
    }
    // NORMAL mode with no target running: nothing to tell by, as before
    EXPECT_EQ(DecideEtwRecoveryStep(LowLatencyRecovery(false, true, false, false, 0)), EtwRecoveryStep::AssumeHealthy);
}

// The legacy settings never get RetryWithLegacySession (the switch is for good, so it happens once)
TEST(DecideEtwRecoveryStepTest, LegacySessionNeverRetriesWithTheLegacySettings) {
    for (bool events : {false, true})
        for (bool deadline : {false, true})
            for (bool target : {false, true})
                for (bool degraded : {false, true})
                    for (uint32_t retries : {0u, 1u, 5u})
                        EXPECT_NE(DecideEtwRecoveryStep(Recovery(events, deadline, target, degraded, retries)),
                                  EtwRecoveryStep::RetryWithLegacySession);
}

using engine_logic::EtwStartStage;
using engine_logic::ShouldRetryEtwStartWithLegacy;

// Controls 0 and 1
TEST(ShouldRetryEtwStartWithLegacyTest, OnlyAfterTheLowLatencySettingsFailed) {
    // StartTraceW: any error but access denied (privilege, which the settings do not change)
    EXPECT_TRUE(ShouldRetryEtwStartWithLegacy(true, EtwStartStage::StartTrace, false));
    EXPECT_FALSE(ShouldRetryEtwStartWithLegacy(true, EtwStartStage::StartTrace, true));
    // EnableTraceEx2: always
    EXPECT_TRUE(ShouldRetryEtwStartWithLegacy(true, EtwStartStage::EnableProvider, false));
    EXPECT_TRUE(ShouldRetryEtwStartWithLegacy(true, EtwStartStage::EnableProvider, true));
    // The legacy settings are never retried
    for (EtwStartStage stage : {EtwStartStage::StartTrace, EtwStartStage::EnableProvider})
        for (bool denied : {false, true})
            EXPECT_FALSE(ShouldRetryEtwStartWithLegacy(false, stage, denied));
}

using engine_logic::CheckEtwReception;
using engine_logic::EtwReception;
using engine_logic::EtwReceptionInput;

namespace {
constexpr uint64_t kThreadWindow  = 120000;
constexpr uint64_t kProcessWindow = 600000;

EtwReception Reception(bool lowLatency, uint64_t ageMs, uint32_t processStarts, uint32_t threadStarts) {
    EtwReceptionInput in{};
    in.lowLatencySettings = lowLatency;
    in.sessionAgeMs = ageMs;
    in.processStarts = processStarts;
    in.threadStarts = threadStarts;
    return CheckEtwReception(in, kThreadWindow, kProcessWindow);
}
}  // namespace

// Control 2, ThreadStart: none in 120 s
TEST(CheckEtwReceptionTest, NoThreadStartWithinTheThreadWindow) {
    EXPECT_EQ(Reception(true, kThreadWindow - 1, 0, 0), EtwReception::Ok);
    EXPECT_EQ(Reception(true, kThreadWindow, 0, 0), EtwReception::NoThreadStart);
    EXPECT_EQ(Reception(true, kThreadWindow, 5, 0), EtwReception::NoThreadStart);   // processes but no threads
    EXPECT_EQ(Reception(true, kThreadWindow, 0, 1), EtwReception::Ok);              // threads: wait for the process window
}

// Control 2, ProcessStart: none in 600 s (also a quiet PC: logged as INFO by the engine)
TEST(CheckEtwReceptionTest, NoProcessStartWithinTheProcessWindow) {
    EXPECT_EQ(Reception(true, kProcessWindow - 1, 0, 100), EtwReception::Ok);
    EXPECT_EQ(Reception(true, kProcessWindow, 0, 100), EtwReception::NoProcessStart);
    EXPECT_EQ(Reception(true, kProcessWindow, 1, 100), EtwReception::Ok);
    // Neither: the thread result (the heavier one) wins
    EXPECT_EQ(Reception(true, kProcessWindow, 0, 0), EtwReception::NoThreadStart);
}

TEST(CheckEtwReceptionTest, LegacySettingsAreNeverChecked) {
    for (uint64_t age : {uint64_t{0}, kThreadWindow, kProcessWindow, kProcessWindow * 10})
        EXPECT_EQ(Reception(false, age, 0, 0), EtwReception::Ok);
}

using engine_logic::EtwLossStep;
using engine_logic::EtwLostTrend;
using engine_logic::UpdateEtwLostTrend;

namespace {
engine_logic::EtwSessionLoss Loss(uint32_t events, uint32_t buffers = 0) { return { events, buffers }; }
}

// Control 4: lost real-time buffers growing in 2 checks in a row
TEST(UpdateEtwLostTrendTest, LostRealTimeBuffersFallBackAfterTwoGrowingChecksInARow) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 0), 2), EtwLossStep::None);   // nothing lost
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 1), 2), EtwLossStep::None);   // grew once
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 2), 2), EtwLossStep::FallBack);
}

TEST(UpdateEtwLostTrendTest, ACheckWithoutBufferGrowthStartsTheCountAgain) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 1), 2), EtwLossStep::None);   // grew
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 1), 2), EtwLossStep::None);   // did not
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 3), 2), EtwLossStep::None);   // grew (count 1 again)
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 4), 2), EtwLossStep::FallBack);
}

// The measured spells of lost events: the legacy settings lost about as many, so no fallback
TEST(UpdateEtwLostTrendTest, LostEventsAloneNeverFallBack) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(100), 2), EtwLossStep::LossBegan);
    for (uint32_t i = 2; i <= 20; i++)
        EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(100 * i), 2), EtwLossStep::None);
    EXPECT_TRUE(t.eventsLosing);
}

TEST(UpdateEtwLostTrendTest, ASpellOfLostEventsBeginsAndEnds) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0), 2), EtwLossStep::None);
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(7), 2), EtwLossStep::LossBegan);
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(30), 2), EtwLossStep::None);
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(30), 2), EtwLossStep::LossEnded);
    EXPECT_EQ(t.last.eventsLost - t.eventsLostAtBegin, 30u);   // lost while it lasted
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(30), 2), EtwLossStep::None);
    // A second spell counts from where the first one ended
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(35), 2), EtwLossStep::LossBegan);
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(35), 2), EtwLossStep::LossEnded);
    EXPECT_EQ(t.last.eventsLost - t.eventsLostAtBegin, 5u);
}

TEST(UpdateEtwLostTrendTest, LostEventsDoNotCountTowardTheBufferRun) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(5, 0), 2), EtwLossStep::LossBegan);   // events grew
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(5, 1), 2), EtwLossStep::LossEnded);   // then buffers
    EXPECT_EQ(t.bufferGrowingChecks, 1u);
}

TEST(UpdateEtwLostTrendTest, FallBackWinsWhenBothGrow) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 1), 2), EtwLossStep::None);
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(9, 2), 2), EtwLossStep::FallBack);    // events began too
}

TEST(UpdateEtwLostTrendTest, LegacySettingsClearTheTrendAndNeverFallBack) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(3, 1), 2), EtwLossStep::LossBegan);
    EXPECT_EQ(UpdateEtwLostTrend(t, false, Loss(10, 5), 2), EtwLossStep::None);
    EXPECT_EQ(UpdateEtwLostTrend(t, false, Loss(20, 9), 2), EtwLossStep::None);
    EXPECT_EQ(t.bufferGrowingChecks, 0u);
    EXPECT_FALSE(t.eventsLosing);
    EXPECT_EQ(t.last.eventsLost, 0u);
    EXPECT_EQ(t.last.realTimeBuffersLost, 0u);
}

// After a restart the engine clears the trend (the new session's counts start at 0 again)
TEST(UpdateEtwLostTrendTest, AClearedTrendCountsFromZero) {
    EtwLostTrend t{};
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(50, 7), 2), EtwLossStep::LossBegan);
    t = EtwLostTrend{};                                // RestartETW()
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 0), 2), EtwLossStep::None);
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 1), 2), EtwLossStep::None);
    EXPECT_EQ(UpdateEtwLostTrend(t, true, Loss(0, 2), 2), EtwLossStep::FallBack);
}

// ============================================================
// Registry policies: only configured targets (not their children)
// ============================================================

using engine_logic::BuildPolicyPaths;
using engine_logic::DecideRegistryPolicy;
using engine_logic::RegisteredPath;
using engine_logic::RegistryPolicyAction;
using engine_logic::RegistryPolicyDecision;

namespace {
using PolicyPaths = std::map<std::wstring, std::wstring>;

// A resolver that knows the real path of some registered paths (as ResolveFinalPath would)
std::function<std::wstring(const std::wstring&)> RealPaths(
    std::vector<std::pair<std::wstring, std::wstring>> known) {
    return [known](const std::wstring& registered) {
        for (const auto& [path, real] : known) {
            if (path == registered) return real;
        }
        return std::wstring();
    };
}

::testing::AssertionResult Is(const RegistryPolicyDecision& d, RegistryPolicyAction action,
                              const std::wstring& exeName) {
    if (d.action == action && d.exeName == exeName) return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure()
        << "action " << static_cast<int>(d.action) << " (expected " << static_cast<int>(action)
        << "), name match " << (d.exeName == exeName);
}
}  // namespace

TEST(DecideRegistryPolicyTest, OnlyConfiguredTargetsWrite) {
    const std::set<std::wstring> names = {L"chrome.exe"};
    const PolicyPaths paths = {{L"c:\\apps\\tool.exe", L"tool.exe"}};
    // Name-only target: its own name, any path
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"chrome.exe", L"c:\\x\\chrome.exe", names, paths),
                   RegistryPolicyAction::Apply, L"chrome.exe"));
    // Configured path: the registered name
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"tool.exe", L"c:\\apps\\tool.exe", names, paths),
                   RegistryPolicyAction::ApplyIfMissing, L"tool.exe"));
    // Neither
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"cmd.exe", L"c:\\windows\\system32\\cmd.exe", names, paths),
                   RegistryPolicyAction::None, L""));
    // No path: nothing (the SafetyNet retries once the path is known)
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"chrome.exe", L"", names, paths), RegistryPolicyAction::None, L""));
}

TEST(BuildPolicyPathsTest, RegisteredPathsAreAlwaysIncluded) {
    const auto paths = BuildPolicyPaths({{L"c:\\apps\\tool\\app.exe", L"app.exe"},
                                         {L"d:\\portable\\run.exe", L"run.exe"}},
                                        RealPaths({}));
    EXPECT_EQ(paths, (PolicyPaths{{L"c:\\apps\\tool\\app.exe", L"app.exe"},
                                  {L"d:\\portable\\run.exe", L"run.exe"}}));
}

TEST(BuildPolicyPathsTest, OnlyRealPathsWithTheRegisteredFileNameAreIncluded) {
    const auto paths = BuildPolicyPaths(
        {{L"c:\\link\\app.exe", L"app.exe"},                // junction on the way
         {L"c:\\apps\\current\\run.exe", L"run.exe"},       // link to a file of the same name
         {L"c:\\apps\\current\\tool.exe", L"tool.exe"}},    // link to a file with another name
        RealPaths({{L"c:\\link\\app.exe", L"d:\\real\\app.exe"},
                   {L"c:\\apps\\current\\run.exe", L"c:\\apps\\v3\\run.exe"},
                   {L"c:\\apps\\current\\tool.exe", L"c:\\apps\\v2\\updater.exe"}}));
    EXPECT_EQ(paths, (PolicyPaths{{L"c:\\link\\app.exe", L"app.exe"},
                                  {L"d:\\real\\app.exe", L"app.exe"},
                                  {L"c:\\apps\\current\\run.exe", L"run.exe"},
                                  {L"c:\\apps\\v3\\run.exe", L"run.exe"},
                                  {L"c:\\apps\\current\\tool.exe", L"tool.exe"}}));   // no updater.exe
}

// Two links to one file with another name: neither name gets the real path, so removing one of
// them from the config leaves no record under its name
TEST(BuildPolicyPathsTest, LinksToADifferentlyNamedFileNeverShareItsRealPath) {
    const auto paths = BuildPolicyPaths(
        {{L"c:\\l\\a.exe", L"a.exe"}, {L"c:\\l\\b.exe", L"b.exe"}},
        RealPaths({{L"c:\\l\\a.exe", L"c:\\real\\tool.exe"}, {L"c:\\l\\b.exe", L"c:\\real\\tool.exe"}}));
    EXPECT_EQ(paths, (PolicyPaths{{L"c:\\l\\a.exe", L"a.exe"}, {L"c:\\l\\b.exe", L"b.exe"}}));
}

TEST(BuildPolicyPathsTest, UnresolvedOrEmptyEntriesAddNothingElse) {
    // Real path unknown (file missing, share not answering): the registered path only.
    // A real path equal to the registered one is one entry. Empty entries are skipped.
    const auto paths = BuildPolicyPaths(
        {{L"c:\\apps\\app.exe", L"app.exe"}, {L"", L"x.exe"}, {L"f:\\x.exe", L""},
         {L"e:\\usb\\run.exe", L"run.exe"}},
        RealPaths({{L"c:\\apps\\app.exe", L"c:\\apps\\app.exe"}}));
    EXPECT_EQ(paths, (PolicyPaths{{L"c:\\apps\\app.exe", L"app.exe"}, {L"e:\\usb\\run.exe", L"run.exe"}}));
    EXPECT_EQ(BuildPolicyPaths({{L"c:\\apps\\app.exe", L"app.exe"}}, nullptr),
              (PolicyPaths{{L"c:\\apps\\app.exe", L"app.exe"}}));
}

TEST(BuildPolicyPathsTest, ARegisteredPathKeepsItsOwnNameOverAnotherEntrysRealPath) {
    // b.exe is registered, and a.exe is a link to it: b.exe keeps its own name
    const auto paths = BuildPolicyPaths(
        {{L"c:\\link\\a.exe", L"a.exe"}, {L"c:\\real\\b.exe", L"b.exe"}},
        RealPaths({{L"c:\\link\\a.exe", L"c:\\real\\b.exe"}}));
    EXPECT_EQ(paths, (PolicyPaths{{L"c:\\link\\a.exe", L"a.exe"}, {L"c:\\real\\b.exe", L"b.exe"}}));
}

TEST(RegistryPolicyScenarioTest, ChildrenAndSameNameElsewhereWriteNothing) {
    const std::set<std::wstring> nameTargets = {L"claude.exe"};
    const PolicyPaths policyPaths = BuildPolicyPaths(
        {{L"c:\\apps\\current\\tool.exe", L"tool.exe"}},
        RealPaths({{L"c:\\apps\\current\\tool.exe", L"c:\\apps\\v2\\updater.exe"}}));

    // A child that is not a target (cmd.exe, node.exe, updater.exe ...)
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"cmd.exe", L"c:\\windows\\system32\\cmd.exe", nameTargets, policyPaths),
                   RegistryPolicyAction::None, L""));
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"updater.exe", L"c:\\program files\\x\\updater.exe", nameTargets, policyPaths),
                   RegistryPolicyAction::None, L""));
    // Same file name as the path target, somewhere else (child or root: tracked, not written)
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"tool.exe", L"d:\\other\\tool.exe", nameTargets, policyPaths),
                   RegistryPolicyAction::None, L""));
    // The path target itself, from the registered path
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"tool.exe", L"c:\\apps\\current\\tool.exe", nameTargets, policyPaths),
                   RegistryPolicyAction::ApplyIfMissing, L"tool.exe"));
    // Its real file has another name: nothing (no IFEO for "updater.exe", which would apply to
    // every updater.exe on the PC); tracked as a child, it is still enforced
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"updater.exe", L"c:\\apps\\v2\\updater.exe", nameTargets, policyPaths),
                   RegistryPolicyAction::None, L""));
    // A junction on the way (same file name): the real path is the target's
    const PolicyPaths viaJunction = BuildPolicyPaths(
        {{L"c:\\link\\app.exe", L"app.exe"}}, RealPaths({{L"c:\\link\\app.exe", L"d:\\real\\app.exe"}}));
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"app.exe", L"d:\\real\\app.exe", nameTargets, viaJunction),
                   RegistryPolicyAction::ApplyIfMissing, L"app.exe"));
    // A name-only target started as a child: every path of that name, as before
    EXPECT_TRUE(Is(DecideRegistryPolicy(L"claude.exe", L"c:\\users\\me\\claude.exe", nameTargets, policyPaths),
                   RegistryPolicyAction::Apply, L"claude.exe"));
}

// ============================================================
// Descendant walk of the full scan (BuildChildIndex / CollectDescendantPids)
// ============================================================

using engine_logic::BuildChildIndex;
using engine_logic::ChildIndex;
using engine_logic::CollectDescendantPids;
using engine_logic::ProcessNode;

namespace {

struct Proc {
    uint32_t parentPid;
    bool critical;
};
using Snapshot = std::map<uint32_t, Proc>;   // pid -> process, as InitialScan's processMap

// The former walk of InitialScan (copied as it was): every level reads the whole snapshot in pid
// order; critical processes are neither collected nor walked through; a visited set per root.
std::vector<uint32_t> ReferenceDescendants(const Snapshot& snap, uint32_t rootPid) {
    std::vector<uint32_t> out;
    std::set<uint32_t> visited{ rootPid };
    std::function<void(uint32_t)> walk;
    walk = [&](uint32_t parentPid) {
        for (const auto& [pid, info] : snap) {
            if (info.parentPid == parentPid && !info.critical && visited.insert(pid).second) {
                out.push_back(pid);
                walk(pid);
            }
        }
    };
    walk(rootPid);
    return out;
}

// What InitialScan now does: the index without the critical processes
std::vector<uint32_t> IndexedDescendants(const Snapshot& snap, uint32_t rootPid) {
    std::vector<ProcessNode> nodes;
    for (const auto& [pid, info] : snap) {
        if (!info.critical) nodes.push_back({ pid, info.parentPid });
    }
    return CollectDescendantPids(BuildChildIndex(nodes), rootPid);
}

void ExpectSameAsReferenceForEveryRoot(const Snapshot& snap) {
    for (const auto& [root, info] : snap) {
        EXPECT_EQ(IndexedDescendants(snap, root), ReferenceDescendants(snap, root)) << "root " << root;
    }
    // A root that is not in the snapshot (its children may be)
    EXPECT_EQ(IndexedDescendants(snap, 999999u), ReferenceDescendants(snap, 999999u));
}

}  // namespace

TEST(CollectDescendantPidsTest, EmptySnapshotAndLeaf) {
    EXPECT_TRUE(CollectDescendantPids(BuildChildIndex({}), 4).empty());
    EXPECT_TRUE(CollectDescendantPids(BuildChildIndex({ { 8, 4 } }), 8).empty());
}

TEST(CollectDescendantPidsTest, DepthFirstWithChildrenInPidOrder) {
    // 100 -> {300, 200}; 200 -> {50}; 300 -> {40}; 50 -> {10}
    const Snapshot snap = {
        { 100, { 4, false } }, { 300, { 100, false } }, { 200, { 100, false } },
        { 50, { 200, false } }, { 40, { 300, false } }, { 10, { 50, false } },
    };
    const std::vector<uint32_t> expected = { 200, 50, 10, 300, 40 };
    EXPECT_EQ(IndexedDescendants(snap, 100), expected);
    EXPECT_EQ(ReferenceDescendants(snap, 100), expected);
}

TEST(CollectDescendantPidsTest, CriticalProcessesAreNeitherCollectedNorWalkedThrough) {
    // 100 -> 200 (critical) -> 300; 100 -> 400
    const Snapshot snap = {
        { 100, { 4, false } }, { 200, { 100, true } }, { 300, { 200, false } }, { 400, { 100, false } },
    };
    EXPECT_EQ(IndexedDescendants(snap, 100), (std::vector<uint32_t>{ 400 }));
    ExpectSameAsReferenceForEveryRoot(snap);
}

TEST(CollectDescendantPidsTest, CyclesEndAndTheRootIsNeverADescendant) {
    // A reused pid: 100's parent link points to its own child 200 (100 <-> 200), and a self link
    const Snapshot snap = {
        { 100, { 200, false } }, { 200, { 100, false } }, { 300, { 200, false } }, { 400, { 400, false } },
    };
    EXPECT_EQ(IndexedDescendants(snap, 100), (std::vector<uint32_t>{ 200, 300 }));
    EXPECT_EQ(IndexedDescendants(snap, 200), (std::vector<uint32_t>{ 100, 300 }));
    EXPECT_TRUE(IndexedDescendants(snap, 400).empty());
    ExpectSameAsReferenceForEveryRoot(snap);
}

// Random snapshots: forests, links to pids that do not exist, cycles and critical processes.
TEST(CollectDescendantPidsTest, SameResultAndOrderAsTheFormerWalkOnRandomSnapshots) {
    std::mt19937 rng(20261202u);
    for (int round = 0; round < 200; ++round) {
        const int n = std::uniform_int_distribution<int>(1, 60)(rng);
        std::vector<uint32_t> pids;
        for (int i = 0; i < n; ++i) pids.push_back(static_cast<uint32_t>(4 * (i + 1) + 4 * (rng() % 3)));
        Snapshot snap;
        for (uint32_t pid : pids) {
            Proc p{};
            const int kind = std::uniform_int_distribution<int>(0, 9)(rng);
            if (kind == 0) p.parentPid = 0;                                       // no parent
            else if (kind == 1) p.parentPid = 100000 + static_cast<uint32_t>(rng() % 5);   // exited parent
            else p.parentPid = pids[rng() % pids.size()];                        // any, so cycles happen
            p.critical = (rng() % 8) == 0;
            snap[pid] = p;
        }
        ExpectSameAsReferenceForEveryRoot(snap);
        if (HasFailure()) break;
    }
}

// The former recursion overflowed the stack on long chains; the walk is iterative now.
TEST(CollectDescendantPidsTest, LongChainNeedsNoRecursion) {
    std::vector<ProcessNode> nodes;
    const uint32_t depth = 200000;
    for (uint32_t i = 1; i <= depth; ++i) nodes.push_back({ i * 4 + 4, i * 4 });   // pid -> child pid + 4
    const std::vector<uint32_t> out = CollectDescendantPids(BuildChildIndex(nodes), 4);
    ASSERT_EQ(out.size(), depth);
    EXPECT_EQ(out.front(), 8u);
    EXPECT_EQ(out.back(), depth * 4 + 4);
}

// ============================================================
// The basic process list (SystemBasicProcessInformation)
// ============================================================

namespace {
using engine_logic::BasicListStatus;
using engine_logic::ClassifyBasicListStatus;
using engine_logic::ListedProcess;
using engine_logic::ParseBasicProcessList;

// Builds the bytes the query writes: the entries one after another (each 48 bytes, the next offset
// rounded up to 8), the names after all entries, the name pointers into the buffer itself.
struct BasicListBuilder {
    struct Item { uint64_t pid, parent; std::wstring name; uint64_t sequence = 0; };
    BasicListBuilder() = default;
    BasicListBuilder(const BasicListBuilder&) = delete;   // the name pointers point into this object
    BasicListBuilder& operator=(const BasicListBuilder&) = delete;
    std::vector<Item> items;
    alignas(8) uint8_t bytes[4096] = {};
    size_t len = 0;

    template <typename T> void Put(size_t off, T v) { std::memcpy(bytes + off, &v, sizeof(T)); }
    template <typename T> T Get(size_t off) const { T v; std::memcpy(&v, bytes + off, sizeof(T)); return v; }

    size_t Build() {
        const size_t namesAt = items.size() * engine_logic::kBasicEntrySize;
        size_t nameOff = namesAt;
        for (size_t i = 0; i < items.size(); ++i) {
            const size_t e = i * engine_logic::kBasicEntrySize;
            const bool last = (i + 1 == items.size());
            Put<uint32_t>(e, last ? 0u : static_cast<uint32_t>(engine_logic::kBasicEntrySize));
            Put<uint64_t>(e + engine_logic::kBasicEntryPidOffset, items[i].pid);
            Put<uint64_t>(e + engine_logic::kBasicEntryParentOffset, items[i].parent);
            Put<uint64_t>(e + engine_logic::kBasicEntrySequenceOffset, items[i].sequence);
            const uint16_t nameBytes = static_cast<uint16_t>(items[i].name.size() * 2);
            Put<uint16_t>(e + engine_logic::kBasicEntryNameLenOffset, nameBytes);
            Put<uint16_t>(e + engine_logic::kBasicEntryNameMaxOffset, static_cast<uint16_t>(nameBytes + 2));
            Put<uint64_t>(e + engine_logic::kBasicEntryNameBufOffset,
                          nameBytes ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(bytes + nameOff)) : 0);
            std::memcpy(bytes + nameOff, items[i].name.data(), nameBytes);
            nameOff += nameBytes + 2;
        }
        len = nameOff;
        return len;
    }
    bool Parse(std::vector<ListedProcess>& out) const { return ParseBasicProcessList(bytes, len, out); }
};

// Built in place: the name pointers are addresses inside `b` itself, so a builder is never copied
void MakeThreeProcesses(BasicListBuilder& b) {
    b.items = { { 0, 0, L"" }, { 4, 0, L"System" }, { 9120, 4, L"chrome.exe" } };
    b.Build();
}
} // namespace

TEST(ClassifyBasicListStatusTest, EachStatus) {
    EXPECT_EQ(ClassifyBasicListStatus(0), BasicListStatus::Success);
    EXPECT_EQ(ClassifyBasicListStatus(static_cast<int32_t>(0xC0000004u)), BasicListStatus::Grow);
    EXPECT_EQ(ClassifyBasicListStatus(static_cast<int32_t>(0xC0000023u)), BasicListStatus::Grow);
    EXPECT_EQ(ClassifyBasicListStatus(static_cast<int32_t>(0xC0000003u)), BasicListStatus::Unavailable);
    EXPECT_EQ(ClassifyBasicListStatus(static_cast<int32_t>(0xC0000002u)), BasicListStatus::Unavailable);
    EXPECT_EQ(ClassifyBasicListStatus(static_cast<int32_t>(0xC00000BBu)), BasicListStatus::Unavailable);
    EXPECT_EQ(ClassifyBasicListStatus(static_cast<int32_t>(0xC0000017u)), BasicListStatus::Transient);   // no memory
    EXPECT_EQ(ClassifyBasicListStatus(static_cast<int32_t>(0xC0000022u)), BasicListStatus::Transient);   // access denied
}

TEST(ParseBasicProcessListTest, ReadsEveryEntryInOrder) {
    BasicListBuilder b;
    MakeThreeProcesses(b);
    std::vector<ListedProcess> out;
    ASSERT_TRUE(b.Parse(out));
    ASSERT_EQ(out.size(), 3u);
    EXPECT_EQ(out[0].pid, 0u);    EXPECT_EQ(out[0].parentPid, 0u); EXPECT_EQ(out[0].name, L"");
    EXPECT_EQ(out[1].pid, 4u);    EXPECT_EQ(out[1].parentPid, 0u); EXPECT_EQ(out[1].name, L"System");
    EXPECT_EQ(out[2].pid, 9120u); EXPECT_EQ(out[2].parentPid, 4u); EXPECT_EQ(out[2].name, L"chrome.exe");
}

TEST(ParseBasicProcessListTest, OneEntry) {
    BasicListBuilder b;
    b.items = { { 77, 66, L"a.exe" } };
    b.Build();
    std::vector<ListedProcess> out;
    ASSERT_TRUE(b.Parse(out));
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].name, L"a.exe");
}

TEST(ParseBasicProcessListTest, RejectsTooFewBytes) {
    BasicListBuilder b;
    MakeThreeProcesses(b);
    std::vector<ListedProcess> out{ { 1, 1, L"x" } };
    EXPECT_FALSE(ParseBasicProcessList(b.bytes, 0, out));
    EXPECT_TRUE(out.empty());
    EXPECT_FALSE(ParseBasicProcessList(b.bytes, engine_logic::kBasicEntrySize - 1, out));
    EXPECT_FALSE(ParseBasicProcessList(nullptr, 100, out));
    // The second entry does not fit: the bytes end inside it
    EXPECT_FALSE(ParseBasicProcessList(b.bytes, engine_logic::kBasicEntrySize + 20, out));
    EXPECT_TRUE(out.empty());
}

TEST(ParseBasicProcessListTest, RejectsABadOffsetToTheNextEntry) {
    for (const uint32_t next : { 8u, 47u, 52u, 4000u, 0xFFFFFFF8u }) {
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint32_t>(0, next);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out)) << next;
        EXPECT_TRUE(out.empty()) << next;
    }
}

TEST(ParseBasicProcessListTest, RejectsANameOutsideTheBytes) {
    const size_t e = engine_logic::kBasicEntrySize * 2;   // chrome.exe
    {   // before the buffer
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint64_t>(e + engine_logic::kBasicEntryNameBufOffset, reinterpret_cast<uintptr_t>(b.bytes) - 2);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out));
    }
    {   // runs past the end
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint64_t>(e + engine_logic::kBasicEntryNameBufOffset, reinterpret_cast<uintptr_t>(b.bytes) + b.len - 4);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out));
    }
    {   // null with a length
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint64_t>(e + engine_logic::kBasicEntryNameBufOffset, 0);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out));
    }
}

TEST(ParseBasicProcessListTest, RejectsABadNameLength) {
    const size_t e = engine_logic::kBasicEntrySize * 2;
    {   // odd
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint16_t>(e + engine_logic::kBasicEntryNameLenOffset, 19);
        b.Put<uint16_t>(e + engine_logic::kBasicEntryNameMaxOffset, 22);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out));
    }
    {   // above its maximum
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint16_t>(e + engine_logic::kBasicEntryNameMaxOffset, 10);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out));
    }
}

TEST(ParseBasicProcessListTest, RejectsAnIdAbove32Bits) {
    {
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint64_t>(engine_logic::kBasicEntrySize + engine_logic::kBasicEntryPidOffset, 0x100000004ull);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out));
    }
    {
        BasicListBuilder b;
        MakeThreeProcesses(b);
        b.Put<uint64_t>(engine_logic::kBasicEntrySize + engine_logic::kBasicEntryParentOffset, 0x100000000ull);
        std::vector<ListedProcess> out;
        EXPECT_FALSE(b.Parse(out));
    }
}

TEST(ParseBasicProcessListTest, NextOffsetLargerThanAnEntryIsFollowed) {
    // An entry followed by 8 bytes of padding
    BasicListBuilder b;
    b.items = { { 4, 0, L"" }, { 8, 4, L"" } };
    b.Build();
    std::memmove(b.bytes + 56, b.bytes + 48, 48);
    b.Put<uint32_t>(0, 56);
    b.len = 104;
    std::vector<ListedProcess> out;
    ASSERT_TRUE(b.Parse(out));
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[1].pid, 8u);
    EXPECT_EQ(out[1].parentPid, 4u);
}

TEST(ParseBasicProcessListTest, ReadsTheSequenceNumber) {
    BasicListBuilder b;
    b.items = { { 4, 0, L"System", 4 }, { 9120, 4, L"chrome.exe", 0x100000002ull } };
    b.Build();
    std::vector<ListedProcess> out;
    ASSERT_TRUE(b.Parse(out));
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0].birthOrder, 4u);
    EXPECT_EQ(out[1].birthOrder, 0x100000002ull);
}

// ============================================================
// DropReusedParentLinks
// ============================================================

namespace {
std::vector<uint32_t> ParentsAfterDrop(std::vector<ListedProcess> list) {
    engine_logic::DropReusedParentLinks(list);
    std::vector<uint32_t> parents;
    for (const auto& p : list) parents.push_back(p.parentPid);
    return parents;
}
}  // namespace

TEST(DropReusedParentLinksTest, ParentCreatedAfterTheChildIsDropped) {
    // 100 holds the id of the exited parent of 200 and 300, and was created between them
    EXPECT_EQ(ParentsAfterDrop({ { 200, 100, L"orphan.exe", 5 }, { 100, 0, L"target.exe", 7 }, { 300, 100, L"child.exe", 9 } }),
              (std::vector<uint32_t>{ 0, 0, 100 }));
}

TEST(DropReusedParentLinksTest, KeptWhenEqualUnknownOrNotListed) {
    EXPECT_EQ(ParentsAfterDrop({ { 100, 0, L"p.exe", 7 }, { 200, 100, L"same.exe", 7 } }),
              (std::vector<uint32_t>{ 0, 100 }));
    EXPECT_EQ(ParentsAfterDrop({ { 100, 0, L"p.exe", 0 }, { 200, 100, L"c.exe", 5 } }),
              (std::vector<uint32_t>{ 0, 100 }));
    EXPECT_EQ(ParentsAfterDrop({ { 100, 0, L"p.exe", 7 }, { 200, 100, L"c.exe", 0 } }),
              (std::vector<uint32_t>{ 0, 100 }));
    EXPECT_EQ(ParentsAfterDrop({ { 200, 999, L"c.exe", 5 } }), (std::vector<uint32_t>{ 999 }));
}

TEST(DropReusedParentLinksTest, BreaksTheCycleOfAReusedId) {
    // The target's exited parent's id (100) was reused by the target's own child
    std::vector<ListedProcess> list{ { 50, 100, L"target.exe", 3 }, { 100, 50, L"child.exe", 8 } };
    engine_logic::DropReusedParentLinks(list);
    EXPECT_EQ(list[0].parentPid, 0u);
    EXPECT_EQ(list[1].parentPid, 50u);
}

// ============================================================
// DedupNonCritical
// ============================================================

namespace {
using engine_logic::DedupCounts;
using engine_logic::DedupNonCritical;
using engine_logic::KeptRequest;
using engine_logic::NonCriticalItem;
using engine_logic::NonCriticalKind;

constexpr NonCriticalKind kThr = NonCriticalKind::ThreadStart;
constexpr NonCriticalKind kPrio = NonCriticalKind::PriorityChange;

std::vector<KeptRequest> Dedup(const std::vector<NonCriticalItem>& in, DedupCounts& counts) {
    std::pmr::vector<KeptRequest> out;
    DedupNonCritical(in.data(), in.size(), out, counts);
    return std::vector<KeptRequest>(out.begin(), out.end());
}
}  // namespace

// The kept request carries the latest number of its PID: a check that covers the first request may
// not cover a later one. Keeping the first number (the former bug risk) fails this test.
TEST(DedupNonCriticalTest, ThreadStartsOnePerPidWithTheLatestNumber) {
    DedupCounts c;
    const auto out = Dedup({ {kThr, 8, 0, 1}, {kThr, 12, 0, 2}, {kThr, 8, 0, 5}, {kThr, 8, 0, 3} }, c);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0].index, 0u);
    EXPECT_EQ(out[0].seq, 5u);
    EXPECT_EQ(out[1].index, 1u);
    EXPECT_EQ(out[1].seq, 2u);
    EXPECT_EQ(c.threadStartMerged, 2u);
    EXPECT_EQ(c.priorityChangeMerged, 0u);
}

TEST(DedupNonCriticalTest, PriorityChangesOnePerPidAndTid) {
    DedupCounts c;
    const auto out = Dedup({ {kPrio, 8, 100, 1}, {kPrio, 8, 104, 2}, {kPrio, 8, 100, 3}, {kPrio, 12, 100, 4} }, c);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_EQ(out[0].index, 0u);
    EXPECT_EQ(out[0].seq, 3u);
    EXPECT_EQ(out[1].index, 1u);
    EXPECT_EQ(out[2].index, 3u);
    EXPECT_EQ(c.priorityChangeMerged, 1u);
    EXPECT_EQ(c.threadStartMerged, 0u);
}

TEST(DedupNonCriticalTest, TheTwoKindsAreNeverMergedAndTheOrderIsKept) {
    DedupCounts c;
    const auto out = Dedup({ {kPrio, 8, 100, 1}, {kThr, 8, 0, 2}, {kThr, 8, 0, 3}, {kPrio, 8, 100, 4} }, c);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0].index, 0u);   // the priority change came first
    EXPECT_EQ(out[0].seq, 4u);
    EXPECT_EQ(out[1].index, 1u);
    EXPECT_EQ(out[1].seq, 3u);
    EXPECT_EQ(c.threadStartMerged, 1u);
    EXPECT_EQ(c.priorityChangeMerged, 1u);
}

TEST(DedupNonCriticalTest, EmptyInputClearsTheOutput) {
    DedupCounts c;
    std::pmr::vector<KeptRequest> out{ {7, 7} };
    DedupNonCritical(nullptr, 0, out, c);
    EXPECT_TRUE(out.empty());
}

// ============================================================
// CpuBasePriorityChange: layout, reading, lowered
// ============================================================

namespace {
using engine_logic::IsPriorityLowered;
using engine_logic::ParsePriorityChangeLayout;
using engine_logic::PriorityChange;
using engine_logic::PriorityChangeField;
using engine_logic::PriorityChangeLayout;
using engine_logic::ReadPriorityChange;

std::vector<PriorityChangeField> Fields(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return { {L"ProcessID", a}, {L"ThreadID", b}, {L"OldPriority", c}, {L"NewPriority", d} };
}
}  // namespace

// The layout of Windows 11 Build 26300: UInt32, UInt32, UInt8, UInt8
TEST(PriorityChangeLayoutTest, TheMeasuredLayout) {
    const PriorityChangeLayout l = ParsePriorityChangeLayout(Fields(4, 4, 1, 1));
    ASSERT_TRUE(l.valid);
    EXPECT_EQ(l.offset[0], 0u);
    EXPECT_EQ(l.offset[1], 4u);
    EXPECT_EQ(l.offset[2], 8u);
    EXPECT_EQ(l.offset[3], 9u);
    EXPECT_EQ(l.size[3], 1u);
}

TEST(PriorityChangeLayoutTest, OtherIntegerSizesArePacked) {
    const PriorityChangeLayout l = ParsePriorityChangeLayout(Fields(4, 2, 2, 4));
    ASSERT_TRUE(l.valid);
    EXPECT_EQ(l.offset[1], 4u);
    EXPECT_EQ(l.offset[2], 6u);
    EXPECT_EQ(l.offset[3], 8u);
}

TEST(PriorityChangeLayoutTest, NamesAreComparedWithoutCaseAndMoreFieldsAreAllowed) {
    std::vector<PriorityChangeField> f = { {L"processid", 4}, {L"THREADID", 4}, {L"oldpriority", 1},
                                           {L"NewPriority", 1}, {L"Extra", 0} };
    EXPECT_TRUE(ParsePriorityChangeLayout(f).valid);
}

TEST(PriorityChangeLayoutTest, NotUsedWhenAFieldIsNotAPlainIntegerOrMissingOrRenamed) {
    EXPECT_FALSE(ParsePriorityChangeLayout(Fields(8, 4, 1, 1)).valid);   // 8 bytes
    EXPECT_FALSE(ParsePriorityChangeLayout(Fields(4, 4, 0, 1)).valid);   // not an integer
    EXPECT_FALSE(ParsePriorityChangeLayout(Fields(4, 4, 3, 1)).valid);
    std::vector<PriorityChangeField> three = { {L"ProcessID", 4}, {L"ThreadID", 4}, {L"OldPriority", 1} };
    EXPECT_FALSE(ParsePriorityChangeLayout(three).valid);
    std::vector<PriorityChangeField> swapped = { {L"ThreadID", 4}, {L"ProcessID", 4},
                                                 {L"OldPriority", 1}, {L"NewPriority", 1} };
    EXPECT_FALSE(ParsePriorityChangeLayout(swapped).valid);
    EXPECT_FALSE(ParsePriorityChangeLayout({}).valid);
}

TEST(ReadPriorityChangeTest, ReadsLittleEndianValues) {
    const PriorityChangeLayout l = ParsePriorityChangeLayout(Fields(4, 4, 1, 1));
    const uint8_t data[10] = { 0x34, 0x12, 0x00, 0x00,  0x78, 0x56, 0x01, 0x00,  8, 4 };
    PriorityChange c;
    ASSERT_TRUE(ReadPriorityChange(l, data, sizeof(data), c));
    EXPECT_EQ(c.pid, 0x1234u);
    EXPECT_EQ(c.tid, 0x15678u);
    EXPECT_EQ(c.oldPriority, 8u);
    EXPECT_EQ(c.newPriority, 4u);
}

TEST(ReadPriorityChangeTest, ShortPayloadOrInvalidLayoutIsNotRead) {
    const PriorityChangeLayout l = ParsePriorityChangeLayout(Fields(4, 4, 1, 1));
    const uint8_t data[10] = {};
    PriorityChange c;
    EXPECT_FALSE(ReadPriorityChange(l, data, 9, c));
    EXPECT_FALSE(ReadPriorityChange(l, nullptr, 10, c));
    EXPECT_FALSE(ReadPriorityChange(PriorityChangeLayout{}, data, sizeof(data), c));
}

TEST(IsPriorityLoweredTest, OnlyALowerNewPriority) {
    EXPECT_TRUE(IsPriorityLowered(8, 4));
    EXPECT_FALSE(IsPriorityLowered(8, 8));
    EXPECT_FALSE(IsPriorityLowered(4, 13));
}

// ============================================================
// Re-checks after a lowered priority
// ============================================================

namespace {
using engine_logic::kNoEntryDropped;
using engine_logic::kWaitForever;
using engine_logic::IsPriorityEnforceHeld;
using engine_logic::MergePriorityRecheck;
using engine_logic::NextRescueBatch;
using engine_logic::PriorityRecheck;
using engine_logic::PriorityRecheckWaitMs;
using engine_logic::PruneExpiredPriorityRechecks;
}  // namespace

TEST(PriorityRecheckTest, AddsANewEntryAndOnlyExtendsAnExistingOne) {
    std::vector<PriorityRecheck> list;
    EXPECT_EQ(MergePriorityRecheck(list, 8, 100, 1000, 1200, 1024), kNoEntryDropped);
    EXPECT_EQ(MergePriorityRecheck(list, 8, 104, 1050, 1200, 1024), kNoEntryDropped);
    ASSERT_EQ(list.size(), 2u);
    EXPECT_EQ(list[0].endMs, 2200u);

    EXPECT_EQ(MergePriorityRecheck(list, 8, 100, 1500, 1200, 1024), kNoEntryDropped);
    ASSERT_EQ(list.size(), 2u);
    EXPECT_EQ(list[0].endMs, 2700u);   // extended, not added

    // An older time never shortens it
    MergePriorityRecheck(list, 8, 100, 1100, 1200, 1024);
    EXPECT_EQ(list[0].endMs, 2700u);
}

TEST(PriorityRecheckTest, AFullListDropsTheEntryWithTheNearestEnd) {
    std::vector<PriorityRecheck> list;
    MergePriorityRecheck(list, 8, 1, 3000, 1200, 3);
    MergePriorityRecheck(list, 8, 2, 1000, 1200, 3);   // the nearest end
    MergePriorityRecheck(list, 8, 3, 2000, 1200, 3);
    EXPECT_EQ(MergePriorityRecheck(list, 8, 4, 4000, 1200, 3), 1u);
    ASSERT_EQ(list.size(), 3u);
    EXPECT_EQ(list[0].tid, 1u);
    EXPECT_EQ(list[1].tid, 3u);
    EXPECT_EQ(list[2].tid, 4u);
}

TEST(PriorityRecheckTest, WaitOfTheControlLoop) {
    EXPECT_EQ(PriorityRecheckWaitMs(true, false, 1000, 0), kWaitForever);   // nothing to re-check
    EXPECT_EQ(PriorityRecheckWaitMs(false, false, 1000, 1100), 100u);      // before the tick
    EXPECT_EQ(PriorityRecheckWaitMs(false, false, 1100, 1100), 0u);        // at the tick
    EXPECT_EQ(PriorityRecheckWaitMs(false, false, 1250, 1100), 0u);        // past it
    EXPECT_EQ(PriorityRecheckWaitMs(false, true, 1000, 5000), 0u);         // an unfinished round
    EXPECT_EQ(PriorityRecheckWaitMs(true, true, 1000, 5000), 0u);
}

// The round after the end of an entry is its last check, also when the end falls between two ticks
TEST(PriorityRecheckTest, AnEntryIsRemovedAfterTheRoundThatPassesItsEnd) {
    std::vector<PriorityRecheck> list{ {8, 1, 1230}, {8, 2, 1300}, {8, 3, 0}, {8, 4, 5000} };
    EXPECT_EQ(PruneExpiredPriorityRechecks(list, 1200), 1u);   // only the one marked 0
    ASSERT_EQ(list.size(), 3u);
    EXPECT_EQ(PruneExpiredPriorityRechecks(list, 1300), 2u);   // 1230 (checked at 1300) and 1300
    ASSERT_EQ(list.size(), 1u);
    EXPECT_EQ(list[0].tid, 4u);
}

// ============================================================
// NextRescueBatch
// ============================================================

TEST(PriorityEnforceHoldTest, HoldsOnlyAfterAFailureForTheHoldTime) {
    EXPECT_FALSE(IsPriorityEnforceHeld(0, 5000, 1000));      // no failure
    EXPECT_TRUE(IsPriorityEnforceHeld(5000, 5000, 1000));    // right after it
    EXPECT_TRUE(IsPriorityEnforceHeld(5000, 5999, 1000));
    EXPECT_FALSE(IsPriorityEnforceHeld(5000, 6000, 1000));   // the hold is over: try again
    EXPECT_FALSE(IsPriorityEnforceHeld(5000, 4000, 1000));   // a time before it: not held
}

TEST(NextRescueBatchTest, TakesTheNextPidsInOrderAndWraps) {
    const std::vector<uint32_t> pids{ 4, 8, 12, 16, 20 };
    EXPECT_EQ(NextRescueBatch(pids, 0, 2), (std::vector<uint32_t>{ 4, 8 }));
    EXPECT_EQ(NextRescueBatch(pids, 8, 2), (std::vector<uint32_t>{ 12, 16 }));
    EXPECT_EQ(NextRescueBatch(pids, 16, 2), (std::vector<uint32_t>{ 20, 4 }));
    EXPECT_EQ(NextRescueBatch(pids, 20, 8), (std::vector<uint32_t>{ 4, 8, 12, 16, 20 }));   // each once
    EXPECT_TRUE(NextRescueBatch({}, 0, 8).empty());
}

// Over ceil(N / count) calls every pid of a stable list comes once
TEST(NextRescueBatchTest, ACycleCoversEveryPidInCeilNOverCountCalls) {
    std::vector<uint32_t> pids;
    for (uint32_t i = 1; i <= 19; ++i) pids.push_back(i * 4);
    std::multiset<uint32_t> seen;
    uint32_t last = 0;
    for (int call = 0; call < 3; ++call) {   // ceil(19 / 8) = 3
        for (uint32_t p : NextRescueBatch(pids, last, 8)) { seen.insert(p); last = p; }
    }
    for (uint32_t p : pids) EXPECT_GE(seen.count(p), 1u) << p;
}

// A pid that went away, or a new one, does not stop the walk
TEST(NextRescueBatchTest, GoesOnWhenTheListChanges) {
    EXPECT_EQ(NextRescueBatch({ 4, 12, 16 }, 8, 2), (std::vector<uint32_t>{ 12, 16 }));   // 8 is gone
    EXPECT_EQ(NextRescueBatch({ 4, 8, 10, 12 }, 8, 2), (std::vector<uint32_t>{ 10, 12 }));
}

// ============================================================
// PendingStarts / DecideProcessStart
// ============================================================

using engine_logic::DecideProcessStart;
using engine_logic::PendingStarts;

TEST(PendingStartsTest, AddRemoveContains) {
    PendingStarts p;
    EXPECT_FALSE(p.Contains(100));
    p.Add(100);
    EXPECT_TRUE(p.Contains(100));
    EXPECT_FALSE(p.Contains(104));
    p.Remove(100);
    EXPECT_FALSE(p.Contains(100));
    EXPECT_EQ(p.Size(), 0u);
}

// Two requests of one pid (a reused pid): the first one done does not drop the second
TEST(PendingStartsTest, CountsTwoRequestsOfOnePid) {
    PendingStarts p;
    p.Add(100);
    p.Add(100);
    p.Remove(100);
    EXPECT_TRUE(p.Contains(100));
    p.Remove(100);
    EXPECT_FALSE(p.Contains(100));
}

// Removing a pid that has no request changes nothing (no negative count)
TEST(PendingStartsTest, RemovingAnAbsentPidDoesNothing) {
    PendingStarts p;
    p.Remove(100);
    EXPECT_FALSE(p.Contains(100));
    p.Add(100);
    p.Remove(200);
    EXPECT_TRUE(p.Contains(100));
    p.Remove(100);
    p.Remove(100);
    p.Add(100);
    EXPECT_TRUE(p.Contains(100));   // the extra Remove did not leave a debt
}

// The parent pid of each queued start request is counted too (0 = none, not counted)
TEST(PendingStartsTest, CountsTheParentOfEachRequest) {
    PendingStarts p;
    EXPECT_FALSE(p.ContainsChildOf(100));
    p.Add(200, 100);
    p.Add(201, 100);
    p.Add(300, 0);
    EXPECT_TRUE(p.ContainsChildOf(100));
    EXPECT_FALSE(p.ContainsChildOf(0));
    EXPECT_FALSE(p.ContainsChildOf(200));
    p.Remove(200, 100);
    EXPECT_TRUE(p.ContainsChildOf(100));    // 201 is still queued
    p.Remove(201, 100);
    EXPECT_FALSE(p.ContainsChildOf(100));
    p.Remove(201, 100);                      // an extra Remove leaves no debt
    p.Add(202, 100);
    EXPECT_TRUE(p.ContainsChildOf(100));
}

// R2-3 (Gate2): a Remove of a pid with no request does not touch the parent's count of another child
TEST(PendingStartsTest, RemovingAnAbsentChildKeepsTheParentsOtherChild) {
    PendingStarts p;
    p.Add(200, 100);
    p.Remove(201, 100);
    EXPECT_TRUE(p.ContainsChildOf(100));    // 200 is still queued
    p.Remove(200, 100);
    EXPECT_FALSE(p.ContainsChildOf(100));
}

using engine_logic::IsChildOfTrackedParent;
using engine_logic::RemovedParents;
using engine_logic::TargetMatchSets;
using engine_logic::ImageIdentity;
using engine_logic::Lineage;
using engine_logic::ExtendLineage;
using engine_logic::MergeLineage;

// R4-1: a reload changes the targets only when one of the sets differs
TEST(TargetMatchSetsTest, EqualOnlyWhenEverySetIsEqual) {
    const TargetMatchSets base{{L"a.exe"}, {L"c:\\x\\b.exe", L"d:\\real\\b.exe"}, {L"b.exe"}, {}};
    TargetMatchSets same = base;
    EXPECT_TRUE(same == base);
    EXPECT_FALSE(same != base);

    TargetMatchSets names = base;
    names.names.insert(L"z.exe");
    EXPECT_TRUE(names != base);

    TargetMatchSets realPath = base;              // a link now leads to another real file
    realPath.paths.erase(L"d:\\real\\b.exe");
    realPath.paths.insert(L"d:\\other\\b.exe");
    EXPECT_TRUE(realPath != base);

    TargetMatchSets fileNames = base;
    fileNames.pathFileNames.insert(L"c.exe");
    EXPECT_TRUE(fileNames != base);

    TargetMatchSets aliases = base;
    aliases.pathAliasNames.insert(L"b2.exe");
    EXPECT_TRUE(aliases != base);

    EXPECT_TRUE(TargetMatchSets{} == TargetMatchSets{});
}

TEST(IsChildOfTrackedParentTest, AllInputs) {
    for (int bits = 0; bits < 16; ++bits) {
        const bool now = bits & 1, atCallback = bits & 2, sameGen = bits & 4, covered = bits & 8;
        EXPECT_EQ(IsChildOfTrackedParent(now, atCallback, sameGen, covered),
                  now || (atCallback && sameGen) || covered) << bits;
    }
}

// The model of the control thread and the callback used by the RemovedParents tests: the tracked table,
// the queue numbers and the pending starts, with the same calls as the product (OnProcessStart,
// ProcessPendingRemovals, the dispatch of a start request).
namespace {
struct ChildModel {
    std::set<uint32_t> tracked;
    PendingStarts starts;
    RemovedParents removed;
    uint64_t seq = 0;
    uint32_t generation = 0;
    // the parents removed on their exit (EngineCore::exitedParents_), read with the tracked table by the
    // callback and the dispatch; `now` is the clock they are read at
    engine_logic::ExitedParents<std::unique_ptr<uint32_t>> exited{3000, 256};
    std::vector<std::unique_ptr<uint32_t>> released;
    uint64_t now = 1000;
    bool TrackedOrExited(uint32_t pid) const { return tracked.count(pid) == 1 || exited.Find(pid, now); }
    struct Req { uint32_t pid, parent; bool parentTracked; uint64_t seq; uint32_t generation; Lineage parentLineage; };
    // the lineage of each pid as it was last tracked (kept after a removal, as the callback's copy is)
    std::map<uint32_t, Lineage> lineages;
    static ImageIdentity Image(uint32_t pid) { return {L"p" + std::to_wstring(pid) + L".exe", L""}; }
    Lineage Of(uint32_t pid) const {
        const auto it = lineages.find(pid);
        return it != lineages.end() ? it->second : Lineage{};
    }
    // a root target tracked
    void TrackRoot(uint32_t pid) {
        tracked.insert(pid);
        lineages[pid] = ExtendLineage({}, Image(pid));
    }
    // the callback: reads the tracked parent, then queues (the parent may be removed in between: `check`)
    Req Queue(uint32_t pid, uint32_t parent, bool parentTrackedAtCheck) {
        starts.Add(pid, parent);
        return {pid, parent, parentTrackedAtCheck, ++seq, generation,
                parentTrackedAtCheck ? Of(parent) : Lineage{}};
    }
    // the callback's reads (engine_logic::ReadProcessStart, as OnProcessStart): `beforeTrackedRead` runs
    // after the callback started, right before the tracked parent is read (a config reload, ...)
    struct Seen { bool tracked; uint32_t generation; };
    Seen ReadParent(uint32_t parent, const std::function<void()>& beforeTrackedRead = {}) {
        const auto r = engine_logic::ReadProcessStart(
            [] { return false; },
            [&] {
                const bool pending = starts.Contains(parent);
                if (beforeTrackedRead) beforeTrackedRead();
                return pending;
            },
            [&](uint32_t& g) { g = generation; return TrackedOrExited(parent); });
        return {r.parentTracked, r.targetGeneration};
    }
    // the callback queues what it read earlier (other steps may run in between)
    Req QueueSeen(uint32_t pid, uint32_t parent, const Seen& seen) {
        starts.Add(pid, parent);
        return {pid, parent, seen.tracked, ++seq, seen.generation, seen.tracked ? Of(parent) : Lineage{}};
    }
    // ProcessPendingRemovals: `hasExited` (an exit, not an eviction of a running process) keeps it as
    // an exited parent in the same step that untracks it
    void RemoveTracked(uint32_t pid, bool hasExited = false) {
        const bool childQueued = starts.ContainsChildOf(pid);
        const uint64_t lastSeq = seq;
        const bool isTracked = tracked.count(pid) == 1;
        const bool wasTracked = childQueued && isTracked;
        tracked.erase(pid);
        if (isTracked && hasExited) exited.Add(pid, std::make_unique<uint32_t>(pid), Of(pid), now, released);
        if (wasTracked) removed.OnRemoved(pid, true, lastSeq, Of(pid));
    }
    // the dispatch: true if tracked as a child
    bool Dispatch(const Req& r) {
        Lineage exitedLineage;
        const bool parentNow = tracked.count(r.parent) == 1 || exited.Find(r.parent, now, &exitedLineage);
        const bool sameGen = r.generation == generation;
        const bool covered = removed.Covers(r.parent, r.seq);
        const bool child = IsChildOfTrackedParent(parentNow, r.parentTracked, sameGen, covered);
        if (child) {
            const Lineage ancestors = engine_logic::ChildAncestorLineage(
                r.parentLineage, sameGen, removed.LineageOf(r.parent), covered,
                tracked.count(r.parent) == 1 ? Of(r.parent) : exitedLineage);
            tracked.insert(r.pid);
            lineages[r.pid] = ExtendLineage(ancestors, Image(r.pid));
        }
        starts.Remove(r.pid, r.parent);
        removed.OnChildDone(r.parent, starts.ContainsChildOf(r.parent));
        return child;
    }
    // HandleConfigChange: CleanupRemovedTargets untracks the processes no longer targets, then, only if
    // the target sets changed, the generation moves on and the removed parents are cleared
    void ConfigReload(const std::set<uint32_t>& untracked, bool targetsChanged = true) {
        for (uint32_t pid : untracked) tracked.erase(pid);
        if (!targetsChanged) return;
        ++generation;
        removed.Clear();
    }
    // the same reload judged by the lineages (CleanupRemovedTargets)
    void ReloadTargets(const TargetMatchSets& targets, bool targetsChanged = true) {
        std::set<uint32_t> untracked;
        for (uint32_t pid : tracked) {
            if (!engine_logic::LineageMatchesTargets(Of(pid), targets)) untracked.insert(pid);
        }
        ConfigReload(untracked, targetsChanged);
        if (targetsChanged) exited.RetainMatching(targets, released);
    }
};
}  // namespace

// R1-1 (Gate2): a child queued while its parent was tracked; the parent's exit is handled in the same
// pass, before the child's request is dispatched in the next batch: still a child
TEST(RemovedParentsTest, ChildQueuedBeforeTheParentsRemovalIsStillAChild) {
    ChildModel m;
    m.tracked = {100};
    const auto child = m.Queue(200, 100, true);
    m.RemoveTracked(100);
    EXPECT_TRUE(m.Dispatch(child));
    EXPECT_EQ(m.tracked, (std::set<uint32_t>{200}));
    EXPECT_EQ(m.removed.Size(), 0u);           // gone with the last queued child
}

// R1-1 (Gate2 r2): the callback saw the parent tracked, the parent was removed, then the request was
// queued (after the removal's queue number): still a child (the parent was tracked at the callback)
TEST(RemovedParentsTest, ChildCheckedBeforeAndQueuedAfterTheRemovalIsStillAChild) {
    ChildModel m;
    m.tracked = {100};
    m.RemoveTracked(100);                       // no child queued yet: nothing recorded
    EXPECT_EQ(m.removed.Size(), 0u);
    const auto child = m.Queue(200, 100, true);
    EXPECT_TRUE(m.Dispatch(child));
}

// A child queued while its parent's start request was pending (earlyParent): the parent is tracked by
// its dispatch, then removed before the child's dispatch: still a child
TEST(RemovedParentsTest, EarlyChildOfAParentRemovedBeforeItsDispatchIsStillAChild) {
    ChildModel m;
    const auto parent = m.Queue(100, 0, false);
    const auto child = m.Queue(200, 100, false);
    m.tracked.insert(parent.pid);               // the parent's dispatch tracks it (a target)
    m.starts.Remove(parent.pid, parent.parent);
    m.RemoveTracked(100);
    EXPECT_TRUE(m.Dispatch(child));
}

// R2-2 (Gate2): a request queued after the parent's removal (an evicted parent that keeps starting
// children, or a reused pid) is not a child; the record is not extended by it
TEST(RemovedParentsTest, ChildQueuedAfterTheRemovalIsNotAChild) {
    ChildModel m;
    m.tracked = {100};
    const auto first = m.Queue(200, 100, true);
    m.RemoveTracked(100);
    const auto later = m.Queue(201, 100, false);
    EXPECT_TRUE(m.Dispatch(first));
    EXPECT_FALSE(m.Dispatch(later));
    EXPECT_EQ(m.tracked, (std::set<uint32_t>{200}));
    EXPECT_EQ(m.removed.Size(), 0u);
}

// A second removal of the same pid that is no longer tracked (exit after eviction) does not move the
// recorded number forward
TEST(RemovedParentsTest, RemovalOfAnUntrackedPidRecordsNothing) {
    ChildModel m;
    m.tracked = {100};
    const auto first = m.Queue(200, 100, true);
    m.RemoveTracked(100);
    const auto later = m.Queue(201, 100, false);
    m.RemoveTracked(100);                       // not tracked any more
    EXPECT_FALSE(m.removed.Covers(100, later.seq));
    EXPECT_TRUE(m.removed.Covers(100, first.seq));
}

// R3-1 (Gate2): the parent is taken off the targets by a config reload while its child's request (the
// callback saw the parent tracked, after the new target set but before the cleanup) is queued: the
// child, not a target itself, is not tracked
TEST(RemovedParentsTest, ParentTakenOffTheTargetsByAReloadDoesNotMakeAChild) {
    ChildModel m;
    m.tracked = {100};
    const auto child = m.Queue(200, 100, true);
    m.ConfigReload({100});
    EXPECT_FALSE(m.Dispatch(child));
    EXPECT_TRUE(m.tracked.empty());
}

// A reload that keeps the parent: the child is still a child (tracked now)
TEST(RemovedParentsTest, ReloadThatKeepsTheParentStillMakesAChild) {
    ChildModel m;
    m.tracked = {100};
    const auto child = m.Queue(200, 100, true);
    m.ConfigReload({});
    EXPECT_TRUE(m.Dispatch(child));
}

// A parent removed by its exit, then a reload: the record is cleared, the child is judged by the
// parents tracked under the new config (none)
TEST(RemovedParentsTest, ReloadClearsTheRecordOfAnExitedParent) {
    ChildModel m;
    const auto parent = m.Queue(100, 0, false);
    const auto child = m.Queue(200, 100, false);
    m.tracked.insert(parent.pid);
    m.starts.Remove(parent.pid, parent.parent);
    m.RemoveTracked(100);
    m.ConfigReload({});
    EXPECT_FALSE(m.Dispatch(child));
}

// R4-1: a reload that leaves the target sets equal (only the log settings or the Manager's window
// changed) keeps the record of a removed parent: a child queued while its parent was pending, the parent
// tracked by its dispatch and then removed (only the record makes the child), then such a reload
TEST(RemovedParentsTest, ReloadWithTheSameTargetsKeepsTheRecordOfARemovedParent) {
    ChildModel m;
    const auto parent = m.Queue(100, 0, false);
    const auto child = m.Queue(200, 100, false);
    m.tracked.insert(parent.pid);
    m.starts.Remove(parent.pid, parent.parent);
    m.RemoveTracked(100);
    m.ConfigReload({}, false);
    EXPECT_TRUE(m.Dispatch(child));
}

// R4-1: such a reload keeps the generation: the callback saw the parent tracked, the parent was removed
// before the child was queued (nothing recorded: only the parent seen tracked makes the child)
TEST(RemovedParentsTest, ReloadWithTheSameTargetsKeepsTheGeneration) {
    ChildModel m;
    m.tracked = {100};
    const auto seen = m.ReadParent(100);
    m.RemoveTracked(100);
    EXPECT_EQ(m.removed.Size(), 0u);
    const auto child = m.QueueSeen(200, 100, seen);
    m.ConfigReload({}, false);
    EXPECT_TRUE(m.Dispatch(child));
}

// R4-2: the callback reads the tracked parent and the generation together. A reload that changes the
// targets (and keeps the parent) comes after the callback started, right before the tracked parent is
// read; the parent is removed before the child is queued (nothing recorded): still a child, seen
// tracked in the current generation. A callback that read the generation first would miss it.
TEST(RemovedParentsTest, ParentReadTogetherWithTheGenerationAfterAReload) {
    ChildModel m;
    m.tracked = {100};
    const auto seen = m.ReadParent(100, [&] { m.ConfigReload({}, true); });
    EXPECT_TRUE(seen.tracked);
    EXPECT_EQ(seen.generation, m.generation);
    m.RemoveTracked(100);
    const auto child = m.QueueSeen(200, 100, seen);
    EXPECT_TRUE(m.Dispatch(child));
}

// A record made after a reload that changes the targets (and keeps the parent) covers a child queued
// before it: the parent's exit is handled after the reload
TEST(RemovedParentsTest, RecordMadeAfterAReloadCoversAChildQueuedBeforeIt) {
    ChildModel m;
    m.tracked = {100};
    const auto child = m.Queue(200, 100, true);
    m.ConfigReload({}, true);
    m.RemoveTracked(100);
    EXPECT_TRUE(m.Dispatch(child));
}

// A removal without a queued child records nothing and keeps an earlier record of the pid
TEST(RemovedParentsTest, OnRemovedWithoutAQueuedChildChangesNothing) {
    RemovedParents r;
    r.OnRemoved(100, false, 5);
    EXPECT_FALSE(r.Covers(100, 1));
    r.OnRemoved(100, true, 5);
    r.OnRemoved(100, false, 9);
    EXPECT_TRUE(r.Covers(100, 5));
    EXPECT_FALSE(r.Covers(100, 6));
    EXPECT_FALSE(r.Covers(100, 0));             // a request without a queue number
    r.OnChildDone(100, true);
    EXPECT_EQ(r.Size(), 1u);
    r.OnChildDone(100, false);
    EXPECT_EQ(r.Size(), 0u);
}

// The removed parent's lineage comes with the record and goes with it
TEST(RemovedParentsTest, KeepsTheLineageOfTheRemovedParent) {
    RemovedParents r;
    const Lineage parent = ExtendLineage({}, {L"a.exe", L""});
    r.OnRemoved(100, false, 5, parent);
    EXPECT_FALSE(r.LineageOf(100));
    r.OnRemoved(100, true, 5, parent);
    EXPECT_EQ(r.LineageOf(100), parent);
    r.OnChildDone(100, false);
    EXPECT_FALSE(r.LineageOf(100));
}

// A grandchild queued while its parent (a child) was pending, handled after the child was tracked and
// exited: it inherits the child's lineage, stays on a reload with the same targets and goes with the
// last target
TEST(RemovedParentsTest, GrandchildInheritsTheLineageThroughARemovedChild) {
    ChildModel m;
    m.TrackRoot(100);
    const TargetMatchSets targets{{L"p100.exe"}, {}, {}, {}};
    const auto child = m.Queue(200, 100, true);
    const auto grandchild = m.Queue(300, 200, false);
    m.RemoveTracked(100);
    EXPECT_TRUE(m.Dispatch(child));
    m.RemoveTracked(200);
    EXPECT_TRUE(m.Dispatch(grandchild));
    m.ReloadTargets(targets, false);
    EXPECT_EQ(m.tracked, (std::set<uint32_t>{300}));
    m.ReloadTargets({});
    EXPECT_TRUE(m.tracked.empty());
}

// Orphans (the parents exited) stay on any reload while their lineage matches a target, and go on the
// same reload as it is removed
TEST(LineageReloadTest, OrphansFollowTheirLineage) {
    ChildModel m;
    m.TrackRoot(100);
    EXPECT_TRUE(m.Dispatch(m.Queue(200, 100, true)));
    EXPECT_TRUE(m.Dispatch(m.Queue(300, 200, true)));
    m.RemoveTracked(100);
    m.RemoveTracked(200);
    m.ReloadTargets({{L"p100.exe", L"other.exe"}, {}, {}, {}});
    EXPECT_EQ(m.tracked, (std::set<uint32_t>{300}));
    m.ReloadTargets({{L"other.exe"}, {}, {}, {}});
    EXPECT_TRUE(m.tracked.empty());
}

// [ENG-11] A parent that starts a child and exits at once: its exit is handled before the child's start
// event comes (ETW delivers it tens of ms late). Within the grace the callback sees the exited parent
// as tracked, and the child is tracked with the parent's lineage.
TEST(ExitedParentsTest, ChildStartedAfterTheParentsExitIsAChildWithinTheGrace) {
    ChildModel m;
    m.TrackRoot(100);
    m.RemoveTracked(100, /*hasExited=*/true);
    EXPECT_TRUE(m.tracked.empty());
    m.now += 30;
    const auto seen = m.ReadParent(100);
    EXPECT_TRUE(seen.tracked);
    EXPECT_TRUE(m.Dispatch(m.QueueSeen(200, 100, seen)));
    EXPECT_EQ(m.tracked, (std::set<uint32_t>{200}));
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(m.Of(200), {{L"p100.exe"}, {}, {}, {}}));
}

// With path targets every start is queued: the callback read the parent before it was tracked (not
// seen), the parent was tracked and its exit handled before the child's dispatch. Not covered by the
// removed parents (no child was queued at the removal): only the exited parent found by the dispatch
// makes it a child, with the parent's lineage.
TEST(ExitedParentsTest, DispatchFindsTheExitedParentTheCallbackDidNotSee) {
    ChildModel m;
    const auto seen = m.ReadParent(100);
    EXPECT_FALSE(seen.tracked);
    m.TrackRoot(100);
    m.RemoveTracked(100, true);
    const auto child = m.QueueSeen(200, 100, seen);
    EXPECT_FALSE(m.removed.Covers(100, child.seq));
    EXPECT_TRUE(m.Dispatch(child));
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(m.Of(200), {{L"p100.exe"}, {}, {}, {}}));
}

TEST(ExitedParentsTest, ChildAfterTheGraceIsNotAChild) {
    ChildModel m;
    m.TrackRoot(100);
    m.RemoveTracked(100, true);
    m.now += 3000;
    const auto seen = m.ReadParent(100);
    EXPECT_FALSE(seen.tracked);
    EXPECT_FALSE(m.Dispatch(m.QueueSeen(200, 100, seen)));
    EXPECT_TRUE(m.tracked.empty());
}

// A parent evicted while it runs is not kept: its later children are not picked up (as before)
TEST(ExitedParentsTest, ParentEvictedWhileRunningIsNotKept) {
    ChildModel m;
    m.TrackRoot(100);
    m.RemoveTracked(100, /*hasExited=*/false);
    EXPECT_EQ(m.exited.Size(), 0u);
    const auto seen = m.ReadParent(100);
    EXPECT_FALSE(seen.tracked);
    EXPECT_FALSE(m.Dispatch(m.QueueSeen(200, 100, seen)));
}

// A config reload that changes the targets keeps only the exited parents whose lineage is still a target
TEST(ExitedParentsTest, ReloadThatChangesTheTargetsKeepsOnlyTheMatchingOnes) {
    ChildModel m;
    m.TrackRoot(100);
    m.TrackRoot(101);
    m.RemoveTracked(100, true);
    m.RemoveTracked(101, true);
    m.ReloadTargets({{L"p101.exe"}, {}, {}, {}});
    EXPECT_FALSE(m.ReadParent(100).tracked);
    const auto seen = m.ReadParent(101);
    EXPECT_TRUE(seen.tracked);
    EXPECT_FALSE(m.Dispatch(m.Queue(200, 100, false)));
    EXPECT_TRUE(m.Dispatch(m.QueueSeen(201, 101, seen)));
    EXPECT_EQ(m.released.size(), 1u);           // the handle of 100 is released
}

TEST(ExitedParentsTest, FoundUntilTheExpiry) {
    engine_logic::ExitedParents<std::unique_ptr<int>> e{3000, 4};
    std::vector<std::unique_ptr<int>> released;
    const Lineage l = ExtendLineage({}, {L"a.exe", L""});
    e.Add(10, std::make_unique<int>(10), l, 1000, released);
    Lineage got;
    EXPECT_TRUE(e.Find(10, 1000, &got));
    EXPECT_EQ(got, l);
    EXPECT_TRUE(e.Find(10, 3999));
    EXPECT_FALSE(e.Find(10, 4000));
    EXPECT_FALSE(e.Find(11, 1000));
    e.Prune(3999, released);
    EXPECT_EQ(e.Size(), 1u);
    e.Prune(4000, released);
    EXPECT_EQ(e.Size(), 0u);
    ASSERT_EQ(released.size(), 1u);
    EXPECT_EQ(*released[0], 10);
}

// Held until taken out, expired or not (the pid is still that exited process): not tracked again
TEST(ExitedParentsTest, HoldsUntilTakenOutEvenAfterTheExpiry) {
    engine_logic::ExitedParents<std::unique_ptr<int>> e{3000, 4};
    std::vector<std::unique_ptr<int>> released;
    e.Add(10, std::make_unique<int>(10), {}, 1000, released);
    EXPECT_TRUE(e.Holds(10));
    EXPECT_FALSE(e.Find(10, 4000));
    EXPECT_TRUE(e.Holds(10));
    EXPECT_FALSE(e.Holds(11));
    e.Prune(4000, released);
    EXPECT_FALSE(e.Holds(10));
}

TEST(ExitedParentsTest, SamePidReplacesAndReleasesTheOld) {
    engine_logic::ExitedParents<std::unique_ptr<int>> e{3000, 4};
    std::vector<std::unique_ptr<int>> released;
    e.Add(10, std::make_unique<int>(1), {}, 1000, released);
    e.Add(10, std::make_unique<int>(2), ExtendLineage({}, {L"b.exe", L""}), 2000, released);
    EXPECT_EQ(e.Size(), 1u);
    ASSERT_EQ(released.size(), 1u);
    EXPECT_EQ(*released[0], 1);
    EXPECT_TRUE(e.Find(10, 4500));              // the new record's expiry
    e.Prune(4500, released);                    // the old order entry is skipped, not the new record
    EXPECT_EQ(e.Size(), 1u);
    e.Prune(5000, released);
    EXPECT_EQ(e.Size(), 0u);
    ASSERT_EQ(released.size(), 2u);
    EXPECT_EQ(*released[1], 2);
}

TEST(ExitedParentsTest, OverTheLimitTheOldestGoFirst) {
    engine_logic::ExitedParents<std::unique_ptr<int>> e{3000, 2};
    std::vector<std::unique_ptr<int>> released;
    e.Add(1, std::make_unique<int>(1), {}, 1000, released);
    e.Add(2, std::make_unique<int>(2), {}, 1001, released);
    e.Add(3, std::make_unique<int>(3), {}, 1002, released);
    EXPECT_EQ(e.Size(), 2u);
    EXPECT_FALSE(e.Find(1, 1002));
    EXPECT_TRUE(e.Find(2, 1002));
    EXPECT_TRUE(e.Find(3, 1002));
    ASSERT_EQ(released.size(), 1u);
    EXPECT_EQ(*released[0], 1);
}

// Every holder added is released once: replaced, over the limit, expired, not matching, cleared
TEST(ExitedParentsTest, EveryHolderIsReleasedOnce) {
    engine_logic::ExitedParents<std::unique_ptr<int>> e{3000, 3};
    std::vector<std::unique_ptr<int>> released;
    const TargetMatchSets t{{L"keep.exe"}, {L"c:\\p\\keep2.exe"}, {L"keep3.exe"}, {}};
    int added = 0;
    auto add = [&](uint32_t pid, const std::wstring& name, const std::wstring& path, uint64_t now) {
        e.Add(pid, std::make_unique<int>(++added), ExtendLineage({}, {name, path}), now, released);
    };
    add(1, L"drop.exe", L"", 1000);
    add(1, L"keep.exe", L"", 1001);             // replaces
    add(2, L"x.exe", L"c:\\p\\keep2.exe", 1002);
    add(3, L"keep3.exe", L"", 1003);
    add(4, L"drop.exe", L"", 1004);             // over the limit: 1 goes
    e.RetainMatching(t, released);              // 4 goes; 2 and 3 stay (by path, by file name)
    EXPECT_EQ(e.Size(), 2u);
    EXPECT_TRUE(e.Find(2, 1004));
    EXPECT_TRUE(e.Find(3, 1004));
    add(5, L"keep.exe", L"", 5000);             // 2 and 3 expired: taken out first
    EXPECT_EQ(e.Size(), 1u);
    e.Clear(released);
    EXPECT_EQ(e.Size(), 0u);
    ASSERT_EQ(released.size(), static_cast<size_t>(added));
    std::set<int> ids;
    for (const auto& h : released) { ASSERT_TRUE(h); ids.insert(*h); }
    EXPECT_EQ(ids.size(), static_cast<size_t>(added));
}

TEST(LineageTest, ExtendKeepsTheSamePointerForAKnownImage) {
    const Lineage a = ExtendLineage({}, {L"a.exe", L""});
    ASSERT_TRUE(a);
    EXPECT_EQ(a->size(), 1u);
    const Lineage ab = ExtendLineage(a, {L"b.exe", L"c:\\b.exe"});
    EXPECT_EQ(ab->size(), 2u);
    EXPECT_EQ(a->size(), 1u);                                   // the parent's is not changed
    EXPECT_EQ(ExtendLineage(ab, {L"a.exe", L""}), ab);
    EXPECT_NE(ExtendLineage(ab, {L"a.exe", L"c:\\a.exe"}), ab);   // the same name, another path
}

TEST(LineageTest, MergeKeepsASupersetAndJoinsTheRest) {
    const Lineage a = ExtendLineage({}, {L"a.exe", L""});
    const Lineage b = ExtendLineage({}, {L"b.exe", L""});
    const Lineage ab = ExtendLineage(a, {L"b.exe", L""});
    EXPECT_EQ(MergeLineage(a, {}), a);
    EXPECT_EQ(MergeLineage({}, b), b);
    EXPECT_EQ(MergeLineage(ab, a), ab);
    EXPECT_EQ(MergeLineage(a, ab), ab);
    EXPECT_EQ(*MergeLineage(a, b), *ab);
    EXPECT_FALSE(MergeLineage({}, {}));
}

TEST(LineageTest, MatchesByNamePathOrPathTargetFileName) {
    const TargetMatchSets t{{L"n.exe"}, {L"c:\\x\\p.exe", L"d:\\real\\r.exe"}, {L"p.exe"}, {L"r.exe"}};
    using engine_logic::ImageMatchesTargets;
    EXPECT_TRUE(ImageMatchesTargets({L"n.exe", L""}, t));
    EXPECT_TRUE(ImageMatchesTargets({L"other.exe", L"c:\\x\\p.exe"}, t));
    EXPECT_TRUE(ImageMatchesTargets({L"r.exe", L"d:\\real\\r.exe"}, t));
    EXPECT_TRUE(ImageMatchesTargets({L"p.exe", L"e:\\copy\\p.exe"}, t));   // file name fallback
    EXPECT_TRUE(ImageMatchesTargets({L"p.exe", L""}, t));                 // the 30 s backup scan
    EXPECT_FALSE(ImageMatchesTargets({L"r.exe", L"e:\\r.exe"}, t));        // a real name: by path only
    EXPECT_FALSE(ImageMatchesTargets({L"x.exe", L""}, t));
    EXPECT_FALSE(engine_logic::LineageMatchesTargets({}, t));
    const Lineage chain = ExtendLineage(ExtendLineage({}, {L"x.exe", L""}), {L"n.exe", L""});
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(chain, t));
}

// A (a name target) -> B (a path target) -> C: B and C stay when A is removed. The file name fallback
// root stays too, and a name root with path targets configured.
TEST(LineageTest, KeptByAnyOfTheLineage) {
    const Lineage a = ExtendLineage({}, {L"a.exe", L"c:\\a.exe"});
    const Lineage ab = ExtendLineage(a, {L"b.exe", L"c:\\b.exe"});
    const Lineage abc = ExtendLineage(ab, {L"c.exe", L""});
    const TargetMatchSets bOnly{{}, {L"c:\\b.exe"}, {L"b.exe"}, {}};
    EXPECT_FALSE(engine_logic::LineageMatchesTargets(a, bOnly));
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(ab, bOnly));
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(abc, bOnly));
    const Lineage fallback = ExtendLineage({}, {L"b.exe", L"d:\\copy\\b.exe"});
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(fallback, bOnly));
    const TargetMatchSets both{{L"a.exe"}, {L"c:\\b.exe"}, {L"b.exe"}, {}};
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(a, both));
}

// Gate2 R1-1 / R1-2: a parent's real path known later (its registration in the scan, or Safety Net)
// reaches the children tracked after it: taking the name target off and keeping only a link to the same
// real file with another name (matched by the real path only) keeps them
TEST(LineageTest, AParentsPathResolvedLaterReachesTheChildrenTrackedAfter) {
    const TargetMatchSets linkOnly{{}, {L"c:\\link\\alias.exe", L"d:\\real\\real.exe"}, {L"alias.exe"}, {L"real.exe"}};
    const Lineage beforeResolve = ExtendLineage({}, {L"real.exe", L""});
    const Lineage childBefore = ExtendLineage(beforeResolve, {L"c.exe", L""});
    EXPECT_FALSE(engine_logic::LineageMatchesTargets(childBefore, linkOnly));   // the remaining limit
    const Lineage resolved = ExtendLineage(beforeResolve, {L"real.exe", L"d:\\real\\real.exe"});
    const Lineage childAfter = ExtendLineage(resolved, {L"c.exe", L""});
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(childAfter, linkOnly));
    // the scan: the walk's set of an untracked name root, joined with the root as tracked now
    const Lineage scanChild = ExtendLineage(MergeLineage(beforeResolve, resolved), {L"c.exe", L""});
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(scanChild, linkOnly));
}

// Gate2 R1-3: a target the backup scan finds under a tracked parent keeps the parent's lineage, so
// taking its own target off keeps it while the parent's is configured
TEST(LineageTest, TargetFoundByTheBackupScanKeepsItsTrackedParent) {
    const Lineage parent = ExtendLineage({}, {L"a.exe", L""});
    const Lineage found = ExtendLineage(parent, {L"b.exe", L""});
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(found, TargetMatchSets{{L"a.exe"}, {}, {}, {}}));
    EXPECT_FALSE(engine_logic::LineageMatchesTargets(found, TargetMatchSets{{L"x.exe"}, {}, {}, {}}));
}

TEST(ChildAncestorLineageTest, FollowsTheGroundsThatMakeAChild) {
    using engine_logic::ChildAncestorLineage;
    const Lineage seen = ExtendLineage({}, {L"seen.exe", L""});
    const Lineage gone = ExtendLineage({}, {L"gone.exe", L""});
    const Lineage now = ExtendLineage({}, {L"now.exe", L""});
    EXPECT_EQ(ChildAncestorLineage(seen, true, gone, false, now), seen);
    EXPECT_EQ(ChildAncestorLineage(seen, false, gone, true, now), gone);   // another generation
    EXPECT_EQ(ChildAncestorLineage(seen, false, gone, false, now), now);   // not covered either
    EXPECT_EQ(ChildAncestorLineage({}, true, {}, false, now), now);
    EXPECT_EQ(ChildAncestorLineage(seen, true, gone, true, now)->size(), 2u);
    EXPECT_FALSE(ChildAncestorLineage(seen, false, gone, false, {}));
}

// The full scan: every process on the way from a root hands on its set, whether the root could be
// tracked or not and whatever the order of the roots
TEST(ScanAncestorLineagesTest, HandsOnThroughEveryProcessOfTheWalk) {
    using engine_logic::BuildChildIndex;
    using engine_logic::ScanAncestorLineages;
    // 10 (a) -> 20 (b) -> 30 (c) -> 40 (d)
    const auto index = BuildChildIndex({{10, 1}, {20, 10}, {30, 20}, {40, 30}});
    const std::map<uint32_t, std::wstring> names{{10, L"a.exe"}, {20, L"b.exe"}, {30, L"c.exe"}, {40, L"d.exe"}};
    const auto own = [&](uint32_t pid) { return ExtendLineage({}, {names.at(pid), L""}); };
    const auto namesOf = [](const Lineage& l) {
        std::set<std::wstring> out;
        if (l) for (const auto& image : *l) out.insert(image.name);
        return out;
    };
    for (const std::vector<uint32_t>& roots : {std::vector<uint32_t>{10, 20}, std::vector<uint32_t>{20, 10}}) {
        const auto got = ScanAncestorLineages(index, roots, own);
        EXPECT_EQ(got.count(10), 0u);                                          // a root has none
        EXPECT_EQ(namesOf(got.at(20)), (std::set<std::wstring>{L"a.exe"}));
        EXPECT_EQ(namesOf(got.at(30)), (std::set<std::wstring>{L"a.exe", L"b.exe"}));
        EXPECT_EQ(namesOf(got.at(40)), (std::set<std::wstring>{L"a.exe", L"b.exe", L"c.exe"}));
    }
    // only the top root: the processes in between (no roots themselves) are handed on too
    const auto top = ScanAncestorLineages(index, {10}, own);
    EXPECT_EQ(namesOf(top.at(40)), (std::set<std::wstring>{L"a.exe", L"b.exe", L"c.exe"}));
}

// A tracked process hands on its lineage (its exited ancestors included), which stays as it was
TEST(ScanAncestorLineagesTest, TrackedProcessesHandOnTheirLineage) {
    using engine_logic::BuildChildIndex;
    using engine_logic::ScanAncestorLineages;
    const Lineage tracked = ExtendLineage(ExtendLineage({}, {L"gone.exe", L""}), {L"c.exe", L""});
    const auto copy = *tracked;
    const auto index = BuildChildIndex({{30, 10}, {40, 30}});
    const auto got = ScanAncestorLineages(index, {10}, [&](uint32_t pid) {
        return pid == 30 ? tracked : ExtendLineage({}, {L"b.exe", L""});
    });
    EXPECT_EQ(got.at(30)->size(), 1u);          // from the process that looks like its parent now
    EXPECT_EQ(got.at(40)->size(), 3u);          // b, gone, c
    EXPECT_EQ(*tracked, copy);
}

// Gate2 R1-1 (r2): nested name roots A -> B -> C, B also kept by a link to its real file only. The
// scan resolves B's path before the walk, so C gets it whichever root comes first
TEST(ScanAncestorLineagesTest, NestedRootsHandOnTheInnerRootsPathInAnyOrder) {
    using engine_logic::BuildChildIndex;
    using engine_logic::ScanAncestorLineages;
    const auto index = BuildChildIndex({{10, 1}, {20, 10}, {30, 20}});
    const std::map<uint32_t, ImageIdentity> images{
        {10, {L"a.exe", L""}}, {20, {L"real.exe", L"d:\\real\\real.exe"}}, {30, {L"c.exe", L""}}};
    const auto own = [&](uint32_t pid) { return ExtendLineage({}, images.at(pid)); };
    const TargetMatchSets linkOnly{{}, {L"c:\\link\\alias.exe", L"d:\\real\\real.exe"}, {L"alias.exe"}, {L"real.exe"}};
    for (const std::vector<uint32_t>& roots : {std::vector<uint32_t>{10, 20}, std::vector<uint32_t>{20, 10}}) {
        const auto got = ScanAncestorLineages(index, roots, own);
        EXPECT_TRUE(engine_logic::LineageMatchesTargets(ExtendLineage(got.at(30), images.at(30)), linkOnly));
    }
}

TEST(ScanAncestorLineagesTest, CyclesEnd) {
    using engine_logic::BuildChildIndex;
    using engine_logic::ScanAncestorLineages;
    const auto index = BuildChildIndex({{10, 30}, {20, 10}, {30, 20}});
    const auto got = ScanAncestorLineages(index, {10}, [](uint32_t pid) {
        return ExtendLineage({}, {std::to_wstring(pid), L""});
    });
    EXPECT_EQ(got.count(10), 0u);
    EXPECT_EQ(got.at(20)->size(), 1u);
    EXPECT_EQ(got.at(30)->size(), 2u);
}

// All 16 inputs
TEST(DecideProcessStartTest, AllInputs) {
    for (int bits = 0; bits < 16; ++bits) {
        const bool name = bits & 1, pending = bits & 2, tracked = bits & 4, path = bits & 8;
        const auto d = DecideProcessStart(name, pending, tracked, path);
        EXPECT_EQ(d.enqueue, name || pending || tracked || path) << bits;
        EXPECT_EQ(d.earlyParent, !name && pending && !tracked && !path) << bits;
    }
}

// The case the callback used to miss: the parent's request still queued, not yet tracked
TEST(DecideProcessStartTest, QueuesAChildOfAPendingParent) {
    const auto d = DecideProcessStart(false, true, false, false);
    EXPECT_TRUE(d.enqueue);
    EXPECT_TRUE(d.earlyParent);
    // the same child without the pending parent: not queued (as before)
    EXPECT_FALSE(DecideProcessStart(false, false, false, false).enqueue);
    // the parent being tracked while still pending (inside its dispatch): queued as before, not early
    const auto t = DecideProcessStart(false, true, true, false);
    EXPECT_TRUE(t.enqueue);
    EXPECT_FALSE(t.earlyParent);
}

// The parent's request is taken out of the queue and being dispatched, not yet tracked, when its
// child's callback comes: the child is still queued (the parent stays pending until its dispatch is
// done), and once the parent is done it is tracked, so a later child is queued as before.
TEST(DispatchProcessStartTest, AChildDuringItsParentsDispatchIsQueued) {
    using engine_logic::DispatchProcessStart;
    PendingStarts pending;
    std::set<uint32_t> tracked;
    const uint32_t parent = 100;
    pending.Add(parent);   // the parent's request was queued

    bool childQueued = false, childEarly = false;
    std::vector<std::string> order;
    DispatchProcessStart(
        [&] {
            // inside the parent's dispatch, before it is tracked: the child's callback
            auto d = DecideProcessStart(false, pending.Contains(parent), tracked.count(parent) != 0, false);
            childQueued = d.enqueue;
            childEarly = d.earlyParent;
            tracked.insert(parent);   // ApplyOptimization tracks the parent
            order.push_back("apply");
        },
        [&] {
            pending.Remove(parent);
            order.push_back("done");
        });

    EXPECT_TRUE(childQueued);
    EXPECT_TRUE(childEarly);
    EXPECT_EQ(order, (std::vector<std::string>{ "apply", "done" }));
    EXPECT_FALSE(pending.Contains(parent));
    // a child that comes after the parent's dispatch: queued through the tracked parent, not early
    auto later = DecideProcessStart(false, pending.Contains(parent), tracked.count(parent) != 0, false);
    EXPECT_TRUE(later.enqueue);
    EXPECT_FALSE(later.earlyParent);
}

// ============================================================================
// TakeCriticalBatch / RunCriticalTick ([ENG-5]: the CRITICAL requests left over the per-pass limit)
// ============================================================================

using engine_logic::TakeCriticalBatch;
using engine_logic::RunCriticalTick;

TEST(TakeCriticalBatchTest, EmptyQueue) {
    std::deque<int> q;
    auto b = TakeCriticalBatch(q, 512);
    EXPECT_TRUE(b.batch.empty());
    EXPECT_FALSE(b.remaining);
}

TEST(TakeCriticalBatchTest, FewerThanTheLimit) {
    std::deque<int> q{1, 2, 3};
    auto b = TakeCriticalBatch(q, 512);
    EXPECT_EQ(b.batch, (std::deque<int>{1, 2, 3}));
    EXPECT_FALSE(b.remaining);
    EXPECT_TRUE(q.empty());
}

TEST(TakeCriticalBatchTest, ExactlyTheLimit) {
    std::deque<int> q{1, 2, 3};
    auto b = TakeCriticalBatch(q, 3);
    EXPECT_EQ(b.batch.size(), 3u);
    EXPECT_FALSE(b.remaining);
}

TEST(TakeCriticalBatchTest, MoreThanTheLimitKeepsTheOrder) {
    std::deque<int> q{1, 2, 3, 4, 5};
    auto b = TakeCriticalBatch(q, 2);
    EXPECT_EQ(b.batch, (std::deque<int>{1, 2}));
    EXPECT_TRUE(b.remaining);
    EXPECT_EQ(q, (std::deque<int>{3, 4, 5}));
}

// The production pass (ProcessEnforcementQueue) through the same RunCriticalTick, with the
// auto-reset event replaced by a flag: 513 requests are handled in two wakeups, the event is
// signalled once (for the one left), and nothing wakes the queue once it is empty. Without the
// signal in RunCriticalTick, the second wakeup never comes and one request stays queued.
TEST(RunCriticalTickTest, RequestsLeftOverTheLimitAreHandledOnTheNextWakeup) {
    std::deque<int> queue;
    for (int i = 0; i < 513; ++i) queue.push_back(i);
    bool eventSet = true;   // EnqueueRequest signalled it on empty -> non-empty
    int signals = 0, wakeups = 0;
    std::vector<size_t> handled;
    std::vector<int> order;

    for (int guard = 0; eventSet && guard < 10; ++guard) {
        eventSet = false;   // the wait takes the auto-reset signal
        ++wakeups;
        std::deque<int> batch;
        RunCriticalTick(
            [&] {
                order.push_back(1);
                auto b = TakeCriticalBatch(queue, 512);
                batch = std::move(b.batch);
                return b.remaining;
            },
            [&] { order.push_back(2); ++signals; eventSet = true; },
            [&] { order.push_back(3); handled.push_back(batch.size()); });
    }

    EXPECT_EQ(wakeups, 2);
    EXPECT_EQ(signals, 1);
    EXPECT_EQ(handled, (std::vector<size_t>{512, 1}));
    EXPECT_TRUE(queue.empty());
    EXPECT_FALSE(eventSet);   // an empty queue does not wake the loop again
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3, 1, 3}));   // take, signal (when left), dispatch
}

// ============================================================================
// BuildPathMatchSets ([ENG-1]: a link to a differently named file started on its own)
// ============================================================================

using engine_logic::BuildPathMatchSets;

TEST(BuildPathMatchSetsTest, JunctionWithTheSameFileName) {
    const auto sets = BuildPathMatchSets({{L"c:\\apps\\current\\tool.exe", L"tool.exe"}},
        [](const std::wstring&) { return std::wstring(L"c:\\apps\\v2\\tool.exe"); });
    EXPECT_EQ(sets.paths, (std::set<std::wstring>{L"c:\\apps\\current\\tool.exe", L"c:\\apps\\v2\\tool.exe"}));
    EXPECT_EQ(sets.fileNames, (std::set<std::wstring>{L"tool.exe"}));
    EXPECT_TRUE(sets.aliasFileNames.empty());
}

TEST(BuildPathMatchSetsTest, LinkToADifferentlyNamedFileIsMatchedByItsRealPath) {
    const auto sets = BuildPathMatchSets({{L"c:\\apps\\current\\tool.exe", L"tool.exe"}},
        [](const std::wstring&) { return std::wstring(L"c:\\apps\\v2\\tool-2.0.exe"); });
    EXPECT_EQ(sets.paths, (std::set<std::wstring>{L"c:\\apps\\current\\tool.exe", L"c:\\apps\\v2\\tool-2.0.exe"}));
    // the real name is only a pre-filter of the scans, never the file name fallback
    EXPECT_EQ(sets.fileNames, (std::set<std::wstring>{L"tool.exe"}));
    EXPECT_EQ(sets.aliasFileNames, (std::set<std::wstring>{L"tool-2.0.exe"}));
    // what is written to the registry stays the registered path only (unchanged rule)
    const auto policy = engine_logic::BuildPolicyPaths({{L"c:\\apps\\current\\tool.exe", L"tool.exe"}},
        [](const std::wstring&) { return std::wstring(L"c:\\apps\\v2\\tool-2.0.exe"); });
    EXPECT_EQ(policy.size(), 1u);
    EXPECT_EQ(policy.count(L"c:\\apps\\v2\\tool-2.0.exe"), 0u);
}

TEST(BuildPathMatchSetsTest, UnresolvedRealPathKeepsTheRegisteredPathOnly) {
    const auto sets = BuildPathMatchSets({{L"c:\\apps\\tool.exe", L"tool.exe"}},
        [](const std::wstring&) { return std::wstring(); });
    EXPECT_EQ(sets.paths, (std::set<std::wstring>{L"c:\\apps\\tool.exe"}));
    EXPECT_TRUE(sets.aliasFileNames.empty());
    const auto noResolver = BuildPathMatchSets({{L"c:\\apps\\tool.exe", L"tool.exe"}}, nullptr);
    EXPECT_EQ(noResolver.paths, sets.paths);
}

TEST(BuildPathMatchSetsTest, RealNameOfAnotherRegisteredTargetIsNotAnAlias) {
    const auto sets = BuildPathMatchSets(
        {{L"c:\\a\\one.exe", L"one.exe"}, {L"c:\\b\\two.exe", L"two.exe"}},
        [](const std::wstring& p) {
            return (p == L"c:\\a\\one.exe") ? std::wstring(L"c:\\c\\two.exe") : std::wstring();
        });
    EXPECT_EQ(sets.paths.count(L"c:\\c\\two.exe"), 1u);
    EXPECT_TRUE(sets.aliasFileNames.empty());
}

TEST(BuildPathMatchSetsTest, EmptyEntriesAreSkipped) {
    const auto sets = BuildPathMatchSets({{L"", L"tool.exe"}, {L"c:\\apps\\tool.exe", L""}},
        [](const std::wstring&) { return std::wstring(L"c:\\x\\y.exe"); });
    EXPECT_TRUE(sets.paths.empty());
    EXPECT_TRUE(sets.fileNames.empty());
    EXPECT_TRUE(sets.aliasFileNames.empty());
}

// ============================================================
// The full scan also walks from the tracked processes no root of the config reaches
// (SelectTrackedScanRoots, PlanScanDescendants)
// ============================================================

using engine_logic::PlanScanDescendants;

namespace {
using PidSet = std::unordered_set<uint32_t>;
std::vector<uint32_t> SelectTrackedScanRoots(const std::vector<ProcessNode>& list, const PidSet& tracked,
                                             const PidSet& covered) {
    return engine_logic::SelectTrackedScanRoots(list, BuildChildIndex(list), tracked, covered);
}
std::vector<uint32_t> PlannedPids(const engine_logic::ScanDescendantPlan& plan) {
    std::vector<uint32_t> out;
    for (const auto& group : plan.groups) {
        for (const auto& [pid, lineage] : group.descendants) out.push_back(pid);
    }
    return out;
}
}  // namespace

// (a) The launcher has exited: its tracked child A is the root the scan walks from
TEST(SelectTrackedScanRootsTest, TrackedChildOfAnExitedLauncherIsARoot) {
    const std::vector<ProcessNode> list{{20, 10}, {30, 20}};   // 10 is not in the list
    EXPECT_EQ(SelectTrackedScanRoots(list, PidSet{20}, PidSet{}), (std::vector<uint32_t>{20}));
}

// (b) A tracked ancestor walks it: only the top one is a root
TEST(SelectTrackedScanRootsTest, TrackedParentIsTheRootNotItsTrackedChild) {
    const std::vector<ProcessNode> list{{20, 10}, {30, 20}, {40, 30}};
    EXPECT_EQ(SelectTrackedScanRoots(list, PidSet{20, 30}, PidSet{}), (std::vector<uint32_t>{20}));
    // also through an untracked process in between
    const std::vector<ProcessNode> gap{{20, 10}, {25, 20}, {30, 25}};
    EXPECT_EQ(SelectTrackedScanRoots(gap, PidSet{20, 30}, PidSet{}), (std::vector<uint32_t>{20}));
}

// (c) A tracked process a root of the config reaches is not one
TEST(SelectTrackedScanRootsTest, CoveredProcessesAreNotRoots) {
    const std::vector<ProcessNode> list{{5, 1}, {20, 5}, {30, 20}};
    EXPECT_TRUE(SelectTrackedScanRoots(list, PidSet{20}, PidSet{5, 20, 30}).empty());
    // nor one below a covered process that is not tracked
    EXPECT_TRUE(SelectTrackedScanRoots(list, PidSet{30}, PidSet{5, 20}).empty());
}

// (d) Parent links in a cycle (pid reuse): the walk up ends, and one of the cycle becomes the root
TEST(SelectTrackedScanRootsTest, CyclesEndAndOneOfThemIsARoot) {
    const std::vector<ProcessNode> both{{20, 30}, {30, 20}, {40, 30}};
    EXPECT_EQ(SelectTrackedScanRoots(both, PidSet{20, 30}, PidSet{}), (std::vector<uint32_t>{20}));
    const std::vector<ProcessNode> one{{20, 30}, {30, 20}};   // 30 untracked
    EXPECT_EQ(SelectTrackedScanRoots(one, PidSet{20}, PidSet{}), (std::vector<uint32_t>{20}));
    const std::vector<ProcessNode> self{{20, 20}};
    EXPECT_EQ(SelectTrackedScanRoots(self, PidSet{20}, PidSet{}), (std::vector<uint32_t>{20}));
    // two separate cycles, and a root besides them: each cycle gets one
    const std::vector<ProcessNode> two{{20, 30}, {30, 20}, {50, 60}, {60, 50}, {70, 1}};
    EXPECT_EQ(SelectTrackedScanRoots(two, PidSet{20, 30, 50, 60, 70}, PidSet{}),
              (std::vector<uint32_t>{20, 50, 70}));
    // a tracked branch below the cycle with a smaller pid: the cycle's pid is the root, not the branch
    const std::vector<ProcessNode> branch{{10, 20}, {20, 30}, {30, 20}};
    EXPECT_EQ(SelectTrackedScanRoots(branch, PidSet{10, 20, 30}, PidSet{}), (std::vector<uint32_t>{20}));
    EXPECT_EQ(SelectTrackedScanRoots(branch, PidSet{10, 30}, PidSet{}), (std::vector<uint32_t>{30}));
}

// (e) A tracked pid that is not in the list is not a root
TEST(SelectTrackedScanRootsTest, TrackedPidsNotInTheListAreNotRoots) {
    const std::vector<ProcessNode> list{{20, 10}};
    EXPECT_TRUE(SelectTrackedScanRoots(list, PidSet{99}, PidSet{}).empty());
    EXPECT_TRUE(SelectTrackedScanRoots(list, PidSet{}, PidSet{}).empty());
}

// The launcher has exited, A is tracked, and B (A's child, a name no target has) started with no event:
// the scan registers B as A's child with A's lineage. Once B is tracked, the next scan has nothing to do
TEST(ScanRecoveryTest, LostStartOfAGrandchildIsFoundUnderItsTrackedParent) {
    const std::vector<ProcessNode> list{{20, 10}, {30, 20}};
    const auto index = BuildChildIndex(list);
    const Lineage lineageOfA = ExtendLineage({}, {L"launcher.exe", L""});
    const std::map<uint32_t, std::wstring> names{{20, L"a.exe"}, {30, L"b.exe"}};
    PidSet tracked{20};
    const auto own = [&](uint32_t pid) {
        return ExtendLineage(pid == 20 ? lineageOfA : Lineage{}, {names.at(pid), L""});
    };
    const auto isTracked = [&](uint32_t pid) { return tracked.count(pid) != 0; };

    const auto roots = SelectTrackedScanRoots(list, tracked, PidSet{});   // no root of the config
    ASSERT_EQ(roots, (std::vector<uint32_t>{20}));
    const auto plan = PlanScanDescendants(index, roots, false, isTracked, own);
    EXPECT_TRUE(plan.anyUntracked);
    ASSERT_EQ(plan.groups.size(), 1u);
    EXPECT_EQ(plan.groups[0].rootPid, 20u);   // B is registered as A's child
    ASSERT_EQ(plan.groups[0].descendants.size(), 1u);
    EXPECT_EQ(plan.groups[0].descendants[0].first, 30u);
    // with A's lineage: kept while the launcher is a target
    const TargetMatchSets launcherOnly{{L"launcher.exe"}, {}, {}, {}};
    EXPECT_TRUE(engine_logic::LineageMatchesTargets(
        ExtendLineage(plan.groups[0].descendants[0].second, {L"b.exe", L""}), launcherOnly));

    tracked.insert(30);
    const auto rescanRoots = SelectTrackedScanRoots(list, tracked, PidSet{});
    EXPECT_EQ(rescanRoots, (std::vector<uint32_t>{20}));
    const auto rescan = PlanScanDescendants(index, rescanRoots, false, isTracked, own);
    EXPECT_FALSE(rescan.anyUntracked);
    EXPECT_TRUE(PlannedPids(rescan).empty());
    EXPECT_TRUE(rescan.ancestors.empty());   // nothing to work out in the steady state
}

// Roots of the config and tracked roots, overlapping: no pid is planned twice
TEST(ScanRecoveryTest, OverlappingRootsPlanEachPidOnce) {
    // config root 5 -> 20 (tracked) -> 30; exited parent 2 -> 40 (tracked) -> 50
    const std::vector<ProcessNode> list{{5, 1}, {20, 5}, {30, 20}, {40, 2}, {50, 40}};
    const auto index = BuildChildIndex(list);
    const PidSet tracked{20, 40};
    PidSet covered{5};
    for (const uint32_t pid : CollectDescendantPids(index, 5)) covered.insert(pid);
    const auto trackedRoots = SelectTrackedScanRoots(list, tracked, covered);
    ASSERT_EQ(trackedRoots, (std::vector<uint32_t>{40}));
    const auto isTracked = [&](uint32_t pid) { return tracked.count(pid) != 0; };
    const auto own = [](uint32_t pid) { return ExtendLineage({}, {std::to_wstring(pid), L""}); };

    const auto plan = PlanScanDescendants(index, {5, 40}, true, isTracked, own);
    EXPECT_EQ(PlannedPids(plan), (std::vector<uint32_t>{30, 50}));
    EXPECT_EQ(plan.groups[0].rootPid, 5u);
    EXPECT_EQ(plan.groups[1].rootPid, 40u);
    // the same root twice, or a root inside another: each pid in the group of the first root only
    const auto nested = PlanScanDescendants(index, {5, 20, 5}, false, isTracked, own);
    EXPECT_EQ(PlannedPids(nested), (std::vector<uint32_t>{30}));
    EXPECT_EQ(nested.groups[0].descendants.size(), 1u);
}

// A root that is not tracked yet gets its lineage even when every descendant is tracked
TEST(ScanRecoveryTest, UntrackedRootsGetTheirAncestors) {
    const std::vector<ProcessNode> list{{5, 1}, {20, 5}};
    const auto index = BuildChildIndex(list);
    const auto own = [](uint32_t pid) { return ExtendLineage({}, {std::to_wstring(pid), L""}); };
    const auto none = PlanScanDescendants(index, {5, 20}, false, [](uint32_t) { return true; }, own);
    EXPECT_TRUE(none.ancestors.empty());
    const auto some = PlanScanDescendants(index, {5, 20}, true, [](uint32_t) { return true; }, own);
    ASSERT_EQ(some.ancestors.count(20), 1u);   // 20 is registered with 5's lineage
    EXPECT_EQ(some.ancestors.at(20)->size(), 1u);
}

// ============================================================
// A deferred verification request that never came (DecideDeferredRecovery)
// ============================================================

using engine_logic::DecideDeferredRecovery;
using engine_logic::DeferredRecoveryKind;

namespace {
constexpr uint64_t kGrace = 10000;
}  // namespace

TEST(DecideDeferredRecoveryTest, NothingWithoutAContextOutsideAggressive) {
    for (const ProcessPhase phase : {ProcessPhase::STABLE, ProcessPhase::PERSISTENT}) {
        EXPECT_EQ(DecideDeferredRecovery(7, phase, false, 0, 0, 0, 0, 1000000, kGrace).kind,
                  DeferredRecoveryKind::None);
    }
}

TEST(DecideDeferredRecoveryTest, NothingBeforeTheGraceIsOver) {
    // due time unknown (0), before it, at it, and up to the grace
    EXPECT_EQ(DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, true, 2, 7, 0, 0, 1000000, kGrace).kind,
              DeferredRecoveryKind::None);
    EXPECT_EQ(DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, true, 2, 7, 5000, 0, 4000, kGrace).kind,
              DeferredRecoveryKind::None);
    EXPECT_EQ(DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, true, 2, 7, 5000, 0, 5000, kGrace).kind,
              DeferredRecoveryKind::None);
    EXPECT_EQ(DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, true, 2, 7, 5000, 0, 15000, kGrace).kind,
              DeferredRecoveryKind::None);
}

TEST(DecideDeferredRecoveryTest, OverdueRequestIsQueuedAgainWithTheContextsStepAndSequence) {
    const auto aggressive = DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, true, 2, 42, 5000, 0, 15001, kGrace);
    EXPECT_EQ(aggressive.kind, DeferredRecoveryKind::Requeue);
    EXPECT_EQ(aggressive.pid, 7u);
    EXPECT_EQ(aggressive.step, 2u);
    EXPECT_EQ(aggressive.seq, 42u);
    // step 0 (the thread-event recheck) in STABLE and PERSISTENT
    for (const ProcessPhase phase : {ProcessPhase::STABLE, ProcessPhase::PERSISTENT}) {
        const auto recheck = DecideDeferredRecovery(8, phase, true, 0, 5, 5000, 0, 20000, kGrace);
        EXPECT_EQ(recheck.kind, DeferredRecoveryKind::Requeue);
        EXPECT_EQ(recheck.pid, 8u);
        EXPECT_EQ(recheck.step, 0u);
        EXPECT_EQ(recheck.seq, 5u);
    }
}

TEST(DecideDeferredRecoveryTest, AggressiveWithoutATimerIsScheduledAgainFromStep1) {
    // no timer could be created: AGGRESSIVE with no context
    EXPECT_EQ(DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, false, 0, 0, 0, 1000, 11000, kGrace).kind,
              DeferredRecoveryKind::None);
    const auto r = DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, false, 0, 0, 0, 1000, 11001, kGrace);
    EXPECT_EQ(r.kind, DeferredRecoveryKind::RescheduleFromStep1);
    EXPECT_EQ(r.pid, 7u);
    EXPECT_EQ(r.step, 1u);
    // a phase start after now (clock read before it) is not overdue
    EXPECT_EQ(DecideDeferredRecovery(7, ProcessPhase::AGGRESSIVE, false, 0, 0, 0, 50000, 11001, kGrace).kind,
              DeferredRecoveryKind::None);
}

// A small model of a tracked process's one-shot timer (its context and the numbering of the requests),
// driven by the production functions: the request queued again is taken once, the late original is not
namespace {
struct DeferredModel {
    ProcessPhase phase = ProcessPhase::AGGRESSIVE;
    bool hasContext = false;
    uint8_t step = 0;
    uint32_t seq = 0;
    uint64_t dueTime = 0;
    uint64_t phaseStartTime = 0;
    uint32_t violations = 0;
    bool firstTracking = false;
    uint64_t sinceFirstMs = 0;   // since the first verification sequence started
    uint32_t nextSeq = 0;
    int schedules = 0;   // timers set by the requests taken
    int accepted = 0;

    void Schedule(uint8_t s, uint32_t delayMs, uint64_t now) {
        hasContext = true;
        step = s;
        seq = ++nextSeq;
        dueTime = now + delayMs;
    }
    // DispatchEnforcementRequest's DEFERRED_VERIFICATION, with the same functions
    bool Dispatch(uint8_t reqStep, uint32_t reqSeq, bool ecoQosOn, uint64_t now) {
        if (!engine_logic::IsCurrentDeferredRequest(hasContext, seq, reqSeq)) return false;
        ++accepted;
        hasContext = false;   // DetachDeferredTimer
        dueTime = 0;
        if (reqStep == 0) return true;   // the thread-event recheck (STABLE / PERSISTENT)
        if (ecoQosOn) ++violations;
        const auto next = engine_logic::StepAggressiveVerification(ecoQosOn, reqStep, firstTracking,
                                                                   sinceFirstMs, violations, EnginePolicy{});
        switch (next.kind) {
            case engine_logic::AggressiveStepKind::ScheduleNext:
                Schedule(next.nextStep, next.delayMs, now);
                ++schedules;
                break;
            case engine_logic::AggressiveStepKind::ToStable:
                phase = ProcessPhase::STABLE;
                break;
            case engine_logic::AggressiveStepKind::ToPersistent:
                phase = ProcessPhase::PERSISTENT;
                break;
            case engine_logic::AggressiveStepKind::RestartAggressive:
                phase = ProcessPhase::AGGRESSIVE;
                phaseStartTime = now;
                firstTracking = false;
                Schedule(next.nextStep, next.delayMs, now);
                ++schedules;
                break;
        }
        return true;
    }
};
}  // namespace

TEST(DeferredRecoveryModelTest, AggressiveRequestQueuedAgainIsTakenOnce) {
    for (const bool ecoQosOn : {false, true}) {
        DeferredModel m;
        m.nextSeq = 6;
        m.Schedule(2, 800, 1000);   // step 2, seq 7, due at 1800; its request is dropped
        ASSERT_EQ(m.seq, 7u);
        const uint64_t now = 1800 + kGrace + 1;
        const auto r = DecideDeferredRecovery(1234, m.phase, m.hasContext, m.step, m.seq, m.dueTime,
                                              m.phaseStartTime, now, kGrace);
        ASSERT_EQ(r.kind, DeferredRecoveryKind::Requeue);
        EXPECT_EQ(r.pid, 1234u);
        EXPECT_EQ(r.step, 2u);
        EXPECT_EQ(r.seq, 7u);
        EXPECT_TRUE(m.Dispatch(r.step, r.seq, ecoQosOn, now));
        if (ecoQosOn) {
            EXPECT_EQ(m.violations, 1u);
            EXPECT_EQ(m.step, 1u);          // AGGRESSIVE again, from step 1
        } else {
            EXPECT_EQ(m.step, 3u);          // the next step
        }
        EXPECT_EQ(m.seq, 8u);
        EXPECT_FALSE(m.Dispatch(2, 7, ecoQosOn, now + 5));   // the original, late: refused
        EXPECT_EQ(m.schedules, 1);
        EXPECT_EQ(m.accepted, 1);
        // the next pass: the new timer is not overdue
        EXPECT_EQ(DecideDeferredRecovery(1234, m.phase, m.hasContext, m.step, m.seq, m.dueTime,
                                         m.phaseStartTime, now + 10, kGrace).kind,
                  DeferredRecoveryKind::None);
    }
}

TEST(DeferredRecoveryModelTest, LastStepQueuedAgainEndsInStable) {
    DeferredModel m;
    m.sinceFirstMs = 100000;   // no time of the first sequence left
    m.Schedule(3, 2000, 0);
    const uint64_t now = 2000 + kGrace + 1;
    const auto r = DecideDeferredRecovery(1, m.phase, m.hasContext, m.step, m.seq, m.dueTime,
                                          m.phaseStartTime, now, kGrace);
    ASSERT_EQ(r.kind, DeferredRecoveryKind::Requeue);
    EXPECT_TRUE(m.Dispatch(r.step, r.seq, false, now));
    EXPECT_EQ(m.phase, ProcessPhase::STABLE);
    EXPECT_FALSE(m.hasContext);
    EXPECT_FALSE(m.Dispatch(3, 1, false, now + 1));
    EXPECT_EQ(m.accepted, 1);
    EXPECT_EQ(DecideDeferredRecovery(1, m.phase, m.hasContext, m.step, m.seq, m.dueTime,
                                     m.phaseStartTime, now + kGrace * 2, kGrace).kind,
              DeferredRecoveryKind::None);
}

TEST(DeferredRecoveryModelTest, StableRecheckQueuedAgainIsTakenOnce) {
    DeferredModel m;
    m.phase = ProcessPhase::STABLE;
    m.nextSeq = 4;
    m.Schedule(0, 100, 0);   // the thread-event recheck, seq 5
    const uint64_t now = 100 + kGrace + 1;
    const auto r = DecideDeferredRecovery(9, m.phase, m.hasContext, m.step, m.seq, m.dueTime,
                                          m.phaseStartTime, now, kGrace);
    ASSERT_EQ(r.kind, DeferredRecoveryKind::Requeue);
    EXPECT_EQ(r.step, 0u);
    EXPECT_EQ(r.seq, 5u);
    EXPECT_TRUE(m.Dispatch(r.step, r.seq, false, now));
    EXPECT_FALSE(m.Dispatch(0, 5, false, now + 1));
    EXPECT_EQ(m.accepted, 1);
    EXPECT_EQ(m.phase, ProcessPhase::STABLE);
}

// ============================================================
// StepAggressiveVerification: the same as the code it was moved from
// ============================================================

using engine_logic::AggressiveStepKind;
using engine_logic::StepAggressiveVerification;

TEST(StepAggressiveVerificationTest, EachBranchOnBothSchedules) {
    const EnginePolicy policy{};
    // the first sequence: the next step, then STABLE after its last step
    auto next = StepAggressiveVerification(false, 1, true, 200, 0, policy);
    EXPECT_EQ(next.kind, AggressiveStepKind::ScheduleNext);
    EXPECT_EQ(next.nextStep, 2u);
    EXPECT_EQ(next.delayMs, FirstTrackingVerifyDelayMs(2, policy));
    EXPECT_EQ(StepAggressiveVerification(false, engine_logic::kFirstTrackingVerifySteps, true, 5000, 0, policy).kind,
              AggressiveStepKind::ToStable);
    // after a violation: the next step, then STABLE once no time of the first sequence is left
    next = StepAggressiveVerification(false, 1, false, 100000, 1, policy);
    EXPECT_EQ(next.kind, AggressiveStepKind::ScheduleNext);
    EXPECT_EQ(next.nextStep, 2u);
    EXPECT_EQ(next.delayMs, DeferredVerifyDelayMs(2, policy));
    EXPECT_EQ(StepAggressiveVerification(false, engine_logic::kViolationVerifySteps, false, 100000, 1, policy).kind,
              AggressiveStepKind::ToStable);
    // a violation: AGGRESSIVE again from step 1, or PERSISTENT at the threshold (either schedule)
    for (const bool first : {true, false}) {
        const auto again = StepAggressiveVerification(true, 2, first, 1000, 1, policy);
        EXPECT_EQ(again.kind, AggressiveStepKind::RestartAggressive);
        EXPECT_EQ(again.nextStep, 1u);
        EXPECT_EQ(again.delayMs, DeferredVerifyDelayMs(1, policy));
        EXPECT_EQ(StepAggressiveVerification(true, 2, first, 1000, policy.violationThreshold, policy).kind,
                  AggressiveStepKind::ToPersistent);
    }
}

// Every input against the branches as they were written in DispatchEnforcementRequest
TEST(StepAggressiveVerificationTest, MatchesTheFormerCodeForAllInputs) {
    const EnginePolicy policy{};
    for (const bool first : {true, false}) {
        for (uint8_t step = 1; step <= engine_logic::kFirstTrackingVerifySteps + 1; ++step) {
            for (const uint64_t since : {0ull, 500ull, 2000ull, 4000ull, 4950ull, 100000ull}) {
                for (uint32_t violations = 0; violations <= policy.violationThreshold + 1; ++violations) {
                    for (const bool eco : {false, true}) {
                        const auto got = StepAggressiveVerification(eco, step, first, since, violations, policy);
                        if (!eco) {
                            const uint32_t d = NextDeferredVerifyDelayMs(first, step, since, policy);
                            if (d == 0) {
                                EXPECT_EQ(got.kind, AggressiveStepKind::ToStable);
                            } else {
                                EXPECT_EQ(got.kind, AggressiveStepKind::ScheduleNext);
                                EXPECT_EQ(got.nextStep, step + 1);
                                EXPECT_EQ(got.delayMs, d);
                            }
                        } else if (NextPhaseOnViolation(violations, policy) == ProcessPhase::PERSISTENT) {
                            EXPECT_EQ(got.kind, AggressiveStepKind::ToPersistent);
                        } else {
                            EXPECT_EQ(got.kind, AggressiveStepKind::RestartAggressive);
                            EXPECT_EQ(got.nextStep, 1u);
                        }
                    }
                }
            }
        }
    }
}
