// Tests of ProcessMonitor's start/stop lifecycle against a real ETW session.
//
// Starting an ETW session needs administrator rights: without them every test is skipped
// (GitHub Actions runners are elevated, so CI runs them). When elevated, a failure to start
// is a test failure, not a skip.
//
// Every test gives its monitor a session name prefix of its own ("UnLeafTest_<PID>_<name>_<tick>_"),
// so it never touches the service's session ("UnLeafProcessMonitor_<PID>"), and ctest running
// tests in parallel processes never makes one test stop another's session.

#include <gtest/gtest.h>
#include "service/process_monitor.h"

#include <windows.h>
#include <evntrace.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace unleaf;

namespace {

bool IsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) != FALSE;
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

std::wstring UniquePrefix(const wchar_t* testName) {
    return L"UnLeafTest_" + std::to_wstring(GetCurrentProcessId()) + L"_" + testName + L"_" +
           std::to_wstring(GetTickCount64()) + L"_";
}

// Runs "cmd.exe /c exit" to completion and returns its PID (0 on failure).
DWORD RunShortProcess() {
    wchar_t cmd[] = L"cmd.exe /c exit";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        return 0;
    }
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pi.dwProcessId;
}

// Polls `pred` until it holds or `timeoutMs` passes; `tick` runs between polls.
template <typename Pred, typename Tick>
bool WaitUntil(Pred pred, int timeoutMs, Tick tick) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return pred();
}

template <typename Pred>
bool WaitUntil(Pred pred, int timeoutMs) {
    return WaitUntil(pred, timeoutMs, [] {});
}

// ControlTraceW on the session `name` (by name, as an outside tool would).
ULONG ControlSessionByName(const std::wstring& name, ULONG control) {
    const size_t size = sizeof(EVENT_TRACE_PROPERTIES) + 2 * 1024 * sizeof(wchar_t);
    std::vector<BYTE> buf(size, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
    props->Wnode.BufferSize = static_cast<ULONG>(size);
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    props->LogFileNameOffset = sizeof(EVENT_TRACE_PROPERTIES) + 1024 * sizeof(wchar_t);
    return ControlTraceW(0, name.c_str(), props, control);
}

// Records the PIDs the process callback reports.
class SeenPids {
public:
    ProcessStartCallback Callback() {
        return [this](DWORD pid, DWORD, const std::wstring&, const std::wstring&) {
            std::lock_guard<std::mutex> lk(mtx_);
            pids_.insert(pid);
        };
    }
    bool Has(DWORD pid) {
        std::lock_guard<std::mutex> lk(mtx_);
        return pids_.count(pid) != 0;
    }

private:
    std::mutex mtx_;
    std::set<DWORD> pids_;
};

// Waits until the monitor has received events (short processes are started meanwhile).
bool WaitForReceipt(const ProcessMonitor& monitor) {
    return WaitUntil([&] { return monitor.GetEventCount() > 0; }, 10000,
                     [] { RunShortProcess(); });
}

// Starts a short process and waits for the callback to report it (retries the process
// a few times: one start can fall into a buffer that is flushed late).
bool WaitForCallbackOfNewProcess(SeenPids& seen) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        const DWORD pid = RunShortProcess();
        if (pid == 0) continue;
        if (WaitUntil([&] { return seen.Has(pid); }, 5000)) return true;
    }
    return false;
}

// Counts the ThreadStart callbacks for threads of this process.
class OwnThreadStarts {
public:
    ThreadStartCallback Callback() {
        return [this](DWORD, DWORD ownerPid) {
            if (ownerPid == GetCurrentProcessId()) count_.fetch_add(1);
        };
    }
    uint32_t Count() const { return count_.load(); }

private:
    std::atomic<uint32_t> count_{0};
};

// Creates a thread that ends at once and waits for it.
void RunShortThread() {
    HANDLE h = CreateThread(nullptr, 0, [](LPVOID) -> DWORD { return 0; }, nullptr, 0, nullptr);
    if (h) {
        WaitForSingleObject(h, 5000);
        CloseHandle(h);
    }
}

// The session as ETW reports it (by name)
struct SessionInfo {
    ULONG bufferSizeKb = 0;
    ULONG logFileMode = 0;
};
bool QuerySessionByName(const std::wstring& name, SessionInfo& info) {
    const size_t size = sizeof(EVENT_TRACE_PROPERTIES) + 2 * 1024 * sizeof(wchar_t);
    std::vector<BYTE> buf(size, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
    props->Wnode.BufferSize = static_cast<ULONG>(size);
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    props->LogFileNameOffset = sizeof(EVENT_TRACE_PROPERTIES) + 1024 * sizeof(wchar_t);
    if (ControlTraceW(0, name.c_str(), props, EVENT_TRACE_CONTROL_QUERY) != ERROR_SUCCESS) return false;
    info.bufferSizeKb = props->BufferSize;
    info.logFileMode = props->LogFileMode;
    return true;
}

// Stops the session from outside: ProcessTrace returns and the consumer ends by itself.
void EndConsumerFromOutside(ProcessMonitor& monitor) {
    ControlSessionByName(monitor.SessionName(), EVENT_TRACE_CONTROL_STOP);
}

class ProcessMonitorTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!IsElevated()) {
            GTEST_SKIP() << "starting an ETW session needs administrator rights";
        }
    }
};

}  // namespace

TEST_F(ProcessMonitorTest, StartStopRepeatedlyAndStopIsIdempotent) {
    SeenPids seen;  // declared first: it must outlive the monitor (and its consumer)
    ProcessMonitor monitor(UniquePrefix(L"Repeat"));

    ASSERT_TRUE(monitor.Start(seen.Callback()));
    EXPECT_TRUE(monitor.IsRunning());
    monitor.Stop();
    monitor.Stop();
    EXPECT_FALSE(monitor.IsRunning());

    ASSERT_TRUE(monitor.Start(seen.Callback()));
    EXPECT_TRUE(monitor.IsRunning());
    monitor.Stop();
    monitor.Stop();
    EXPECT_FALSE(monitor.IsRunning());

    EXPECT_EQ(ControlSessionByName(monitor.SessionName(), EVENT_TRACE_CONTROL_QUERY),
              static_cast<ULONG>(ERROR_WMI_INSTANCE_NOT_FOUND));
}

// The consumer ends by itself (the session is stopped from outside). Stop() must reclaim the
// joinable consumer thread although running_ is already false, and a new Start() must then
// work: before the fix, Stop() returned early and Start() assigned a new std::thread to the
// joinable one, which calls std::terminate.
TEST_F(ProcessMonitorTest, RestartsAfterTheConsumerEndedByItself) {
    SeenPids seen;  // declared first: it must outlive the monitor (and its consumer)
    ProcessMonitor monitor(UniquePrefix(L"ConsumerEnded"));

    ASSERT_TRUE(monitor.Start(seen.Callback()));
    ASSERT_TRUE(WaitForReceipt(monitor)) << "the session delivered no event";

    EndConsumerFromOutside(monitor);
    ASSERT_TRUE(WaitUntil([&] { return !monitor.IsRunning(); }, 5000))
        << "the consumer did not end after its session was stopped";

    monitor.Stop();
    ASSERT_TRUE(monitor.Start(seen.Callback()));
    EXPECT_TRUE(WaitForCallbackOfNewProcess(seen)) << "the new session reported no new process";

    monitor.Stop();
    EXPECT_FALSE(monitor.IsRunning());
    EXPECT_EQ(ControlSessionByName(monitor.SessionName(), EVENT_TRACE_CONTROL_QUERY),
              static_cast<ULONG>(ERROR_WMI_INSTANCE_NOT_FOUND));
}

// Same as above without Stop() in between: Start() itself reclaims what the ended consumer left.
TEST_F(ProcessMonitorTest, StartReclaimsAConsumerThatEndedByItself) {
    SeenPids seen;  // declared first: it must outlive the monitor (and its consumer)
    ProcessMonitor monitor(UniquePrefix(L"StartReclaims"));

    ASSERT_TRUE(monitor.Start(seen.Callback()));
    ASSERT_TRUE(WaitForReceipt(monitor)) << "the session delivered no event";

    EndConsumerFromOutside(monitor);
    ASSERT_TRUE(WaitUntil([&] { return !monitor.IsRunning(); }, 5000))
        << "the consumer did not end after its session was stopped";

    ASSERT_TRUE(monitor.Start(seen.Callback()));
    EXPECT_TRUE(WaitForCallbackOfNewProcess(seen)) << "the new session reported no new process";

    monitor.Stop();
    EXPECT_EQ(ControlSessionByName(monitor.SessionName(), EVENT_TRACE_CONTROL_QUERY),
              static_cast<ULONG>(ERROR_WMI_INSTANCE_NOT_FOUND));
}

// Start() and Stop() from two threads at once (the engine's control thread restarting ETW
// while the service is being stopped). Every operation must end, and after the last Stop()
// no session may be left. Event receipt is not checked here: one thread's Stop() may
// legitimately end the other's session before it receives anything.
TEST_F(ProcessMonitorTest, ConcurrentStartAndStopEndWithNoSessionLeft) {
    SeenPids seen;  // declared first: it must outlive the monitor (and its consumer)
    ProcessMonitor monitor(UniquePrefix(L"Concurrent"));
    std::atomic<int> done{0};
    std::atomic<int> startFailures{0};

    auto worker = [&] {
        for (int i = 0; i < 10; ++i) {
            if (!monitor.Start(seen.Callback())) startFailures.fetch_add(1);
            monitor.Stop();
            monitor.Stop();
        }
        done.fetch_add(1);
    };

    std::thread a(worker);
    std::thread b(worker);

    // A deadlock would keep join() from returning, so the deadline is checked while the
    // workers run. If they do not end in time, the test process ends with a failure: the hung
    // threads can neither be joined nor destroyed safely.
    if (!WaitUntil([&] { return done.load() == 2; }, 120000)) {
        std::fprintf(stderr, "[  FAILED  ] ProcessMonitorTest.ConcurrentStartAndStopEndWithNoSessionLeft: "
                             "start/stop did not end within 120 s (deadlock?)\n");
        std::fflush(stderr);
        // _Exit skips the monitor's destructor, and nothing else would ever stop a session with
        // this test's unique prefix: stop it by name (this needs none of the hung threads).
        ControlSessionByName(monitor.SessionName(), EVENT_TRACE_CONTROL_STOP);
        std::_Exit(3);
    }
    a.join();
    b.join();

    // The race must have run against sessions that really started
    EXPECT_EQ(startFailures.load(), 0) << "Start() failed although the process is elevated";

    monitor.Stop();
    EXPECT_FALSE(monitor.IsRunning());
    EXPECT_EQ(ControlSessionByName(monitor.SessionName(), EVENT_TRACE_CONTROL_QUERY),
              static_cast<ULONG>(ERROR_WMI_INSTANCE_NOT_FOUND));
}

TEST_F(ProcessMonitorTest, LastStartStatusIsZeroAfterASuccessfulStart) {
    SeenPids seen;  // declared first: it must outlive the monitor (and its consumer)
    ProcessMonitor monitor(UniquePrefix(L"StartStatus"));

    EXPECT_EQ(monitor.LastStartStatus(), 0u);
    ASSERT_TRUE(monitor.Start(seen.Callback()));
    EXPECT_EQ(monitor.LastStartStatus(), 0u);
    monitor.Stop();
}

// The recovery check counts Kernel-Process events only: they grow when a process starts,
// and never exceed the count of all events (which also includes headers and the like).
// (Whether events of another provider are left out is not tested here: that needs feeding
// the private callback a synthetic event.)
TEST_F(ProcessMonitorTest, ProviderEventCountGrowsWithKernelProcessEvents) {
    SeenPids seen;  // declared first: it must outlive the monitor (and its consumer)
    ProcessMonitor monitor(UniquePrefix(L"ProviderCount"));

    ASSERT_TRUE(monitor.Start(seen.Callback()));
    ASSERT_TRUE(WaitUntil([&] { return monitor.GetProviderEventCount() > 0; }, 10000,
                          [] { RunShortProcess(); }))
        << "no Kernel-Process event was counted";
    monitor.Stop();

    // Compared once the consumer has been joined: while it runs, the two counters are read
    // at different moments.
    EXPECT_GT(monitor.GetProviderEventCount(), 0u);
    EXPECT_LE(monitor.GetProviderEventCount(), monitor.GetEventCount());
}

// ============================================================
// Session settings (low-latency, and the legacy ones to fall back to)
// ============================================================

// No ETW session is started here: no privilege needed.
TEST(ProcessMonitorSettingsTest, LowLatencyAndLegacySettingsHaveTheMeasuredValues) {
    const EtwSessionSettings& s = ProcessMonitor::kLowLatencySettings;
    EXPECT_EQ(s.matchAnyKeyword, 0xB0ull);   // PROCESS | THREAD | CPU_PRIORITY
    EXPECT_EQ(s.bufferSizeKb, 16u);
    EXPECT_EQ(s.minimumBuffers, 8u);
    EXPECT_EQ(s.maximumBuffers, 64u);
    EXPECT_EQ(s.extraLogFileMode, static_cast<ULONG>(EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING | 0x10));  // | USE_MS_FLUSH_TIMER
    EXPECT_EQ(s.flushTimer, 25u);

    const EtwSessionSettings& l = ProcessMonitor::kLegacySettings;
    EXPECT_EQ(l.matchAnyKeyword, 0ull);
    EXPECT_EQ(l.bufferSizeKb, 128u);
    EXPECT_EQ(l.minimumBuffers, 8u);
    EXPECT_EQ(l.maximumBuffers, 64u);
    EXPECT_EQ(l.extraLogFileMode, 0u);
    EXPECT_EQ(l.flushTimer, 0u);
}

TEST(ProcessMonitorSettingsTest, NoSessionHasNoLossStatistics) {
    ProcessMonitor monitor(UniquePrefix(L"NoLoss"));
    uint32_t events = 0, buffers = 0;
    EXPECT_FALSE(monitor.QuerySessionLoss(events, buffers));
}

TEST(ProcessMonitorSettingsTest, LowLatencyUntilSwitchedToLegacyForGood) {
    ProcessMonitor monitor(UniquePrefix(L"SettingsSwitch"));
    EXPECT_FALSE(monitor.UsesLegacySession());
    monitor.UseLegacySession();
    EXPECT_TRUE(monitor.UsesLegacySession());
    monitor.UseLegacySession();
    EXPECT_TRUE(monitor.UsesLegacySession());
}

// The low-latency session starts with its settings (no fall-back), and ProcessStart and
// ThreadStart arrive and are counted by type.
TEST_F(ProcessMonitorTest, LowLatencySessionDeliversProcessAndThreadStarts) {
    SeenPids seen;          // declared first: they must outlive the monitor (and its consumer)
    OwnThreadStarts threads;
    ProcessMonitor monitor(UniquePrefix(L"LowLatency"));

    ASSERT_TRUE(monitor.Start(seen.Callback(), threads.Callback()));
    EXPECT_FALSE(monitor.UsesLegacySession()) << "the low-latency settings were rejected";
    SessionInfo info;
    ASSERT_TRUE(QuerySessionByName(monitor.SessionName(), info));
    EXPECT_EQ(info.bufferSizeKb, 16u);
    EXPECT_NE(info.logFileMode & EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING, 0u);

    EXPECT_TRUE(WaitForCallbackOfNewProcess(seen)) << "no ProcessStart of a new process";
    EXPECT_TRUE(WaitUntil([&] { return threads.Count() > 0; }, 10000, [] { RunShortThread(); }))
        << "no ThreadStart of a new thread";
    uint32_t eventsLost = 0, buffersLost = 0;
    EXPECT_TRUE(monitor.QuerySessionLoss(eventsLost, buffersLost)) << "no statistics of the running session";
    monitor.Stop();
    EXPECT_FALSE(monitor.QuerySessionLoss(eventsLost, buffersLost));

    // Compared once the consumer has been joined
    EXPECT_GT(monitor.GetProcessStartCount(), 0u);
    EXPECT_GT(monitor.GetThreadStartCount(), 0u);
    EXPECT_LE(static_cast<uint64_t>(monitor.GetProcessStartCount()) + monitor.GetThreadStartCount(),
              static_cast<uint64_t>(monitor.GetProviderEventCount()));
}

// A new thread's ThreadStart arrives well before the legacy settings' flush (about 1 s). The
// median of 5 is compared with 500 ms, leaving room for a loaded CI runner.
TEST_F(ProcessMonitorTest, LowLatencySessionDeliversAThreadStartQuickly) {
    SeenPids seen;
    OwnThreadStarts threads;
    ProcessMonitor monitor(UniquePrefix(L"Latency"));

    ASSERT_TRUE(monitor.Start(seen.Callback(), threads.Callback()));
    ASSERT_FALSE(monitor.UsesLegacySession()) << "the low-latency settings were rejected";
    ASSERT_TRUE(WaitUntil([&] { return threads.Count() > 0; }, 10000, [] { RunShortThread(); }))
        << "the session delivered no ThreadStart";

    std::vector<long long> delaysMs;
    for (int i = 0; i < 5; ++i) {
        const uint32_t before = threads.Count();
        const auto t0 = std::chrono::steady_clock::now();
        RunShortThread();
        if (!WaitUntil([&] { return threads.Count() > before; }, 5000)) {
            delaysMs.push_back(5000);
            continue;
        }
        delaysMs.push_back(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
    }
    monitor.Stop();

    std::sort(delaysMs.begin(), delaysMs.end());
    EXPECT_LE(delaysMs[2], 500) << "median ThreadStart delay " << delaysMs[2] << " ms";
}

// After the switch, a new Start() uses the legacy settings, and they still deliver.
TEST_F(ProcessMonitorTest, LegacySessionAfterTheSwitchStillDelivers) {
    SeenPids seen;
    OwnThreadStarts threads;
    ProcessMonitor monitor(UniquePrefix(L"Legacy"));

    ASSERT_TRUE(monitor.Start(seen.Callback(), threads.Callback()));
    monitor.Stop();
    monitor.UseLegacySession();
    ASSERT_TRUE(monitor.Start(seen.Callback(), threads.Callback()));
    EXPECT_TRUE(monitor.UsesLegacySession());
    SessionInfo info;
    ASSERT_TRUE(QuerySessionByName(monitor.SessionName(), info));
    EXPECT_EQ(info.bufferSizeKb, 128u);
    EXPECT_EQ(info.logFileMode & EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING, 0u);

    EXPECT_TRUE(WaitForCallbackOfNewProcess(seen)) << "no ProcessStart of a new process";
    EXPECT_TRUE(WaitUntil([&] { return threads.Count() > 0; }, 10000, [] { RunShortThread(); }))
        << "no ThreadStart of a new thread";
    monitor.Stop();
    EXPECT_GT(monitor.GetProcessStartCount(), 0u);
    EXPECT_GT(monitor.GetThreadStartCount(), 0u);
}

// A thread whose priority is lowered is reported with this process and that thread; a raised one is
// not reported. While waiting (up to 10 s) the priority is put back and lowered again every second,
// so one change whose event does not arrive does not fail the test (on CI, three runs once received
// no priority event at all in 5 s after a single change; not reproduced since). The raise is checked
// on another thread that was never lowered, so a late event of a repeated lowering cannot mix in.
TEST_F(ProcessMonitorTest, LowLatencySessionReportsALoweredThreadPriority) {
    SeenPids seen;
    OwnThreadStarts threads;
    std::mutex m;
    std::vector<std::pair<DWORD, DWORD>> lowered;   // (pid, tid) of this process
    // For the failure message only: the first 32 (pid, tid) of all processes. Kept apart from
    // `lowered`, so other processes cannot crowd out this process's notifications.
    std::vector<std::pair<DWORD, DWORD>> loweredAll;
    ProcessMonitor monitor(UniquePrefix(L"Priority"));

    ASSERT_TRUE(monitor.Start(seen.Callback(), threads.Callback(), [&](DWORD pid, DWORD tid) {
        std::lock_guard<std::mutex> lk(m);
        if (loweredAll.size() < 32) loweredAll.emplace_back(pid, tid);
        if (pid != GetCurrentProcessId()) return;
        lowered.emplace_back(pid, tid);
    }));
    ASSERT_FALSE(monitor.UsesLegacySession()) << "the low-latency settings were rejected";
    ASSERT_TRUE(WaitUntil([&] { return threads.Count() > 0; }, 10000, [] { RunShortThread(); }))
        << "the session delivered no ThreadStart";

    // The waiting threads end, and every handle is closed, however the test ends (also on an ASSERT)
    struct WaitingThreads {
        HANDLE stop = nullptr;
        HANDLE threads[2] = { nullptr, nullptr };   // fixed slots: storing a handle cannot fail
        ~WaitingThreads() {
            if (stop) SetEvent(stop);
            for (HANDLE h : threads) {
                if (!h) continue;
                WaitForSingleObject(h, 5000);
                CloseHandle(h);
            }
            if (stop) CloseHandle(stop);
        }
    } waiting;
    waiting.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ASSERT_NE(waiting.stop, nullptr);
    auto waitForStop = [](LPVOID p) -> DWORD {
        WaitForSingleObject(static_cast<HANDLE>(p), INFINITE);
        return 0;
    };
    DWORD tid = 0, raisedTid = 0;   // both threads live until the end (no reuse of their ids)
    HANDLE worker = waiting.threads[0] = CreateThread(nullptr, 0, waitForStop, waiting.stop, 0, &tid);
    ASSERT_NE(worker, nullptr);
    HANDLE raised = waiting.threads[1] = CreateThread(nullptr, 0, waitForStop, waiting.stop, 0, &raisedTid);
    ASSERT_NE(raised, nullptr);

    auto has = [&](DWORD t) {
        std::lock_guard<std::mutex> lk(m);
        for (const auto& e : lowered) if (e.second == t) return true;
        return false;
    };
    ASSERT_TRUE(SetThreadPriority(worker, THREAD_PRIORITY_LOWEST));
    int lowerings = 1;            // the ones that succeeded (back to NORMAL, then LOWEST)
    DWORD lastSetError = 0;       // GetLastError of the last failed SetThreadPriority (0: none failed)
    auto lastLowered = std::chrono::steady_clock::now();
    const bool gotLowered = WaitUntil([&] { return has(tid); }, 10000, [&] {
        if (std::chrono::steady_clock::now() - lastLowered < std::chrono::seconds(1)) return;
        lastLowered = std::chrono::steady_clock::now();
        if (!SetThreadPriority(worker, THREAD_PRIORITY_NORMAL) ||
            !SetThreadPriority(worker, THREAD_PRIORITY_LOWEST)) {
            lastSetError = GetLastError();
            return;
        }
        ++lowerings;
    });
    uint32_t eventsLost = 0, buffersLost = 0;
    const bool queried = monitor.QuerySessionLoss(eventsLost, buffersLost);
    auto notified = [&] {   // the lowered notifications received, as pid:tid
        std::lock_guard<std::mutex> lk(m);
        std::string out = "; this process " + std::to_string(GetCurrentProcessId())
            + ", the thread " + std::to_string(tid)
            + "; the lists below are read after the wait ended and may include later notifications";
        auto add = [&out](const char* title, const std::vector<std::pair<DWORD, DWORD>>& list) {
            out += title;
            for (const auto& e : list) out += ' ' + std::to_string(e.first) + ':' + std::to_string(e.second);
            if (list.empty()) out += " none";
        };
        add("; notified for this process (pid:tid):", lowered);
        add("; notified for all processes, first 32:", loweredAll);
        return out;
    };
    EXPECT_TRUE(gotLowered)
        << "no lowered priority of the thread after " << lowerings << " lowerings in 10 s"
        << " (last failed SetThreadPriority error " << lastSetError << ")"
        << " (Kernel-Process events " << monitor.GetProviderEventCount()
        << ", ProcessStart " << monitor.GetProcessStartCount()
        << ", ThreadStart " << monitor.GetThreadStartCount()
        << ", priority events " << monitor.GetPriorityEventCount()
        << ", lowered " << monitor.GetPriorityLoweredCount()
        << ", session statistics " << (queried ? "read" : "not read")
        << ": EventsLost " << eventsLost << ", RealTimeBuffersLost " << buffersLost << ")"
        << notified();
    EXPECT_GT(monitor.GetPriorityEventCount(), 0u);
    EXPECT_GT(monitor.GetPriorityLoweredCount(), 0u);

    ASSERT_TRUE(SetThreadPriority(raised, THREAD_PRIORITY_HIGHEST));
    Sleep(500);
    EXPECT_FALSE(has(raisedTid)) << "a raised priority was reported";

    monitor.Stop();
}
