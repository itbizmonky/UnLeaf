// UnLeaf - Tests for the thread-level throttling of one process (thread_throttle.cpp)
// Runs on the test process's own threads: no privilege needed.

#include <gtest/gtest.h>
#include <windows.h>
#include <vector>
#include "service/thread_throttle.h"

using unleaf::CanQueryThreadThrottling;
using unleaf::ClearThreadThrottlingForProcessIfOn;
using unleaf::ClearThreadThrottlingIfOn;
using unleaf::DisableThreadThrottlingForProcess;
using unleaf::ThreadQosCheck;
using unleaf::ThreadWalkMethod;
using unleaf::ThreadWalkMode;

namespace {

// Threads of this process that wait until the fixture ends.
class Waiters {
public:
    explicit Waiters(int n) {
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        for (int i = 0; i < n; ++i) {
            HANDLE h = CreateThread(nullptr, 0, &Waiters::Wait, stop_, 0, nullptr);
            if (h) threads_.push_back(h);
        }
    }
    ~Waiters() {
        SetEvent(stop_);
        for (HANDLE h : threads_) { WaitForSingleObject(h, 5000); CloseHandle(h); }
        CloseHandle(stop_);
    }
    const std::vector<HANDLE>& Threads() const { return threads_; }

private:
    static DWORD WINAPI Wait(LPVOID stop) { WaitForSingleObject(static_cast<HANDLE>(stop), INFINITE); return 0; }
    HANDLE stop_ = nullptr;
    std::vector<HANDLE> threads_;
};

// Setting and reading thread power throttling are not on every supported Windows. Where either is
// missing only the EcoQoS part of these tests is left out; the walk, the counts and the priorities
// are still checked.
bool ThreadEcoQoSSupported() {
    static const bool supported = [] {
        THREAD_POWER_THROTTLING_STATE s{};
        s.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;   // ControlMask 0: left to the system
        if (!SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &s, sizeof(s))) return false;
        THREAD_POWER_THROTTLING_STATE g{};
        g.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
        return GetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &g, sizeof(g)) != FALSE;
    }();
    return supported;
}

void SetThreadEcoQoS(HANDLE h, bool on) {
    if (!ThreadEcoQoSSupported()) return;
    THREAD_POWER_THROTTLING_STATE s{};
    s.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    s.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    s.StateMask = on ? THREAD_POWER_THROTTLING_EXECUTION_SPEED : 0;
    ASSERT_TRUE(SetThreadInformation(h, ThreadPowerThrottling, &s, sizeof(s)));
}

// true: explicitly off (ControlMask set, StateMask clear), as the walk leaves it
bool ThreadEcoQoSExplicitlyOff(HANDLE h) {
    if (!ThreadEcoQoSSupported()) return true;   // nothing to check
    THREAD_POWER_THROTTLING_STATE s{};
    s.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    if (!GetThreadInformation(h, ThreadPowerThrottling, &s, sizeof(s))) return false;
    return (s.ControlMask & THREAD_POWER_THROTTLING_EXECUTION_SPEED) &&
           !(s.StateMask & THREAD_POWER_THROTTLING_EXECUTION_SPEED);
}

// The walk with aggressive=true raises every thread of the process, the test runner's too.
class ThreadThrottleTest : public ::testing::Test {
protected:
    void SetUp() override { mainPriority_ = GetThreadPriority(GetCurrentThread()); }
    void TearDown() override { SetThreadPriority(GetCurrentThread(), mainPriority_); }
    int mainPriority_ = THREAD_PRIORITY_NORMAL;
};

void ExpectEveryWaiterHandled(const Waiters& w) {
    for (HANDLE h : w.Threads()) {
        EXPECT_EQ(GetThreadPriority(h), THREAD_PRIORITY_ABOVE_NORMAL);
        EXPECT_TRUE(ThreadEcoQoSExplicitlyOff(h));
    }
}

} // namespace

TEST_F(ThreadThrottleTest, PerProcessWalkHandlesEveryThreadOfTheProcess) {
    Waiters w(8);
    ASSERT_EQ(w.Threads().size(), 8u);
    for (HANDLE h : w.Threads()) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); SetThreadEcoQoS(h, true); }

    const auto r = DisableThreadThrottlingForProcess(GetCurrentProcessId(), /*aggressive=*/true);

    EXPECT_EQ(r.method, ThreadWalkMethod::PerProcess);
    EXPECT_GE(r.threads, 9);   // the 8 waiters and at least this thread
    ExpectEveryWaiterHandled(w);
}

TEST_F(ThreadThrottleTest, SnapshotFallbackHandlesEveryThreadOfTheProcess) {
    Waiters w(8);
    ASSERT_EQ(w.Threads().size(), 8u);
    for (HANDLE h : w.Threads()) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); SetThreadEcoQoS(h, true); }

    const auto r = DisableThreadThrottlingForProcess(GetCurrentProcessId(), /*aggressive=*/true, ThreadWalkMode::ToolhelpOnly);

    EXPECT_EQ(r.method, ThreadWalkMethod::Toolhelp);
    EXPECT_GE(r.threads, 9);
    ExpectEveryWaiterHandled(w);
}

TEST_F(ThreadThrottleTest, ConservativeModeRaisesOnlyLowPriorityThreads) {
    Waiters normal(3), low(3);
    for (HANDLE h : low.Threads()) SetThreadPriority(h, THREAD_PRIORITY_LOWEST);
    for (HANDLE h : normal.Threads()) SetThreadEcoQoS(h, true);

    DisableThreadThrottlingForProcess(GetCurrentProcessId(), /*aggressive=*/false);

    // The priority is raised only for low threads; EcoQoS is cleared on every thread.
    for (HANDLE h : normal.Threads()) {
        EXPECT_EQ(GetThreadPriority(h), THREAD_PRIORITY_NORMAL);
        EXPECT_TRUE(ThreadEcoQoSExplicitlyOff(h));
    }
    for (HANDLE h : low.Threads()) EXPECT_EQ(GetThreadPriority(h), THREAD_PRIORITY_ABOVE_NORMAL);
}

TEST_F(ThreadThrottleTest, NoProcessIsNoError) {
    const auto none = DisableThreadThrottlingForProcess(0, true);
    EXPECT_EQ(none.threads, 0);
    EXPECT_EQ(none.method, ThreadWalkMethod::None);

    // Process ids are multiples of 4: this one never exists. The walk falls back and finds nothing.
    const auto missing = DisableThreadThrottlingForProcess(0xFFFFFFF1u, true);
    EXPECT_EQ(missing.threads, 0);
    EXPECT_EQ(missing.method, ThreadWalkMethod::Toolhelp);
}

// ============================================================
// Clearing thread-level EcoQoS only where it is on (priority change checks, rescue)
// ============================================================

namespace {

THREAD_POWER_THROTTLING_STATE ReadThreadQos(HANDLE h) {
    THREAD_POWER_THROTTLING_STATE s{};
    s.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    GetThreadInformation(h, ThreadPowerThrottling, &s, sizeof(s));
    return s;
}

void LeaveThreadQosToSystem(HANDLE h) {   // ControlMask 0
    THREAD_POWER_THROTTLING_STATE s{};
    s.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    ASSERT_TRUE(SetThreadInformation(h, ThreadPowerThrottling, &s, sizeof(s)));
}

}  // namespace

TEST(ThreadQosClearTest, QueryIsAvailableWhereThreadPowerThrottlingIs) {
    if (!ThreadEcoQoSSupported()) GTEST_SKIP() << "no thread power throttling on this Windows";
    EXPECT_TRUE(CanQueryThreadThrottling());
}

TEST(ThreadQosClearTest, ClearsAThreadWithEcoQoSAndKeepsItsPriority) {
    if (!ThreadEcoQoSSupported()) GTEST_SKIP() << "no thread power throttling on this Windows";
    Waiters w(1);
    ASSERT_EQ(w.Threads().size(), 1u);
    HANDLE h = w.Threads()[0];
    ASSERT_TRUE(SetThreadPriority(h, THREAD_PRIORITY_LOWEST));
    SetThreadEcoQoS(h, true);

    EXPECT_EQ(ClearThreadThrottlingIfOn(GetCurrentProcessId(), GetThreadId(h)), ThreadQosCheck::Cleared);
    EXPECT_TRUE(ThreadEcoQoSExplicitlyOff(h));
    EXPECT_EQ(GetThreadPriority(h), THREAD_PRIORITY_LOWEST);

    // Already off: nothing to do
    EXPECT_EQ(ClearThreadThrottlingIfOn(GetCurrentProcessId(), GetThreadId(h)), ThreadQosCheck::NotOn);
}

// A thread left to the system (ControlMask 0) is not turned into an explicit setting
TEST(ThreadQosClearTest, AThreadLeftToTheSystemIsNotWritten) {
    if (!ThreadEcoQoSSupported()) GTEST_SKIP() << "no thread power throttling on this Windows";
    Waiters w(1);
    HANDLE h = w.Threads()[0];
    LeaveThreadQosToSystem(h);

    EXPECT_EQ(ClearThreadThrottlingIfOn(GetCurrentProcessId(), GetThreadId(h)), ThreadQosCheck::NotOn);
    EXPECT_EQ(ReadThreadQos(h).ControlMask, 0u);
}

// A thread of another process (or no thread) is not touched, and a failure on one thread does not
// keep the next one from being cleared
TEST(ThreadQosClearTest, AnotherProcessOrNoThreadIsNotTouchedAndTheNextIsStillCleared) {
    if (!ThreadEcoQoSSupported()) GTEST_SKIP() << "no thread power throttling on this Windows";
    Waiters w(1);
    HANDLE h = w.Threads()[0];
    SetThreadEcoQoS(h, true);

    // The thread exists, but not in process 4
    EXPECT_EQ(ClearThreadThrottlingIfOn(4, GetThreadId(h)), ThreadQosCheck::NoThread);
    EXPECT_FALSE(ThreadEcoQoSExplicitlyOff(h));
    // Thread ids are multiples of 4: this one never exists
    EXPECT_EQ(ClearThreadThrottlingIfOn(GetCurrentProcessId(), 0xFFFFFFF1u), ThreadQosCheck::NoThread);
    EXPECT_EQ(ClearThreadThrottlingIfOn(GetCurrentProcessId(), 0), ThreadQosCheck::NoThread);

    EXPECT_EQ(ClearThreadThrottlingIfOn(GetCurrentProcessId(), GetThreadId(h)), ThreadQosCheck::Cleared);
    EXPECT_TRUE(ThreadEcoQoSExplicitlyOff(h));
}

// The rescue clears only the threads with EcoQoS on, and changes no priority
TEST(ThreadQosClearTest, ProcessWalkClearsOnlyTheThreadsWithEcoQoS) {
    if (!ThreadEcoQoSSupported()) GTEST_SKIP() << "no thread power throttling on this Windows";
    Waiters on(4), system(3);
    ASSERT_EQ(on.Threads().size(), 4u);
    ASSERT_EQ(system.Threads().size(), 3u);
    for (HANDLE h : on.Threads()) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); SetThreadEcoQoS(h, true); }
    for (HANDLE h : system.Threads()) LeaveThreadQosToSystem(h);

    const auto r = ClearThreadThrottlingForProcessIfOn(GetCurrentProcessId());

    EXPECT_TRUE(r.walked);
    EXPECT_GE(r.threads, 8);    // the 7 waiters and at least this thread
    EXPECT_GE(r.cleared, 4);
    EXPECT_EQ(r.queryFailed, 0);
    for (HANDLE h : on.Threads()) {
        EXPECT_TRUE(ThreadEcoQoSExplicitlyOff(h));
        EXPECT_EQ(GetThreadPriority(h), THREAD_PRIORITY_BELOW_NORMAL);
    }
    for (HANDLE h : system.Threads()) EXPECT_EQ(ReadThreadQos(h).ControlMask, 0u);
}

TEST(ThreadQosClearTest, ProcessWalkOfNoProcessDoesNothing) {
    EXPECT_FALSE(ClearThreadThrottlingForProcessIfOn(0).walked);
    EXPECT_FALSE(ClearThreadThrottlingForProcessIfOn(0xFFFFFFF1u).walked);
}
