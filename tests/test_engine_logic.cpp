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
