// UnLeaf - Tests for the thread-level throttling of one process (thread_throttle.cpp)
// Runs on the test process's own threads: no privilege needed.

#include <gtest/gtest.h>
#include <windows.h>
#include <vector>
#include "service/thread_throttle.h"

using unleaf::DisableThreadThrottlingForProcess;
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
    }
}

} // namespace

TEST_F(ThreadThrottleTest, PerProcessWalkHandlesEveryThreadOfTheProcess) {
    Waiters w(8);
    ASSERT_EQ(w.Threads().size(), 8u);
    for (HANDLE h : w.Threads()) SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);

    const auto r = DisableThreadThrottlingForProcess(GetCurrentProcessId(), /*aggressive=*/true);

    EXPECT_EQ(r.method, ThreadWalkMethod::PerProcess);
    EXPECT_GE(r.threads, 9);   // the 8 waiters and at least this thread
    ExpectEveryWaiterHandled(w);
}

TEST_F(ThreadThrottleTest, SnapshotFallbackHandlesEveryThreadOfTheProcess) {
    Waiters w(8);
    ASSERT_EQ(w.Threads().size(), 8u);
    for (HANDLE h : w.Threads()) SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);

    const auto r = DisableThreadThrottlingForProcess(GetCurrentProcessId(), /*aggressive=*/true, ThreadWalkMode::ToolhelpOnly);

    EXPECT_EQ(r.method, ThreadWalkMethod::Toolhelp);
    EXPECT_GE(r.threads, 9);
    ExpectEveryWaiterHandled(w);
}

TEST_F(ThreadThrottleTest, ConservativeModeRaisesOnlyLowPriorityThreads) {
    Waiters normal(3), low(3);
    for (HANDLE h : low.Threads()) SetThreadPriority(h, THREAD_PRIORITY_LOWEST);

    DisableThreadThrottlingForProcess(GetCurrentProcessId(), /*aggressive=*/false);

    for (HANDLE h : normal.Threads()) EXPECT_EQ(GetThreadPriority(h), THREAD_PRIORITY_NORMAL);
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
