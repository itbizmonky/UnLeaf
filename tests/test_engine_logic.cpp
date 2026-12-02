// tests/test_engine_logic.cpp
// Unit tests for engine_logic pure C++ decision functions.
// NO Windows headers. NO Win32 APIs.

#include <gtest/gtest.h>
#include "engine/engine_logic.h"

using engine_logic::EnginePolicy;
using engine_logic::NextPhaseOnViolation;
using engine_logic::DeferredVerifyDelayMs;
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
