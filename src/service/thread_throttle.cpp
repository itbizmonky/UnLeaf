// UnLeaf - Thread-level power throttling (EcoQoS) off and priority boost for the threads of one process

#include "thread_throttle.h"
#include "../common/types.h"
#include <tlhelp32.h>

namespace unleaf {

namespace {

// ntdll!NtGetNextThread (exported since Windows Vista; not in the SDK headers)
using NtGetNextThreadFn = LONG (NTAPI*)(HANDLE processHandle, HANDLE threadHandle, ACCESS_MASK desiredAccess,
                                       ULONG handleAttributes, ULONG flags, PHANDLE newThreadHandle);

constexpr LONG  kStatusNoMoreEntries = static_cast<LONG>(0x8000001AL);   // STATUS_NO_MORE_ENTRIES: the end of the list
constexpr DWORD kThreadAccess        = THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION;

// A wrong class makes SetThreadInformation fail silently (the result is not checked), so pin it to the SDK.
static_assert(UNLEAF_THREAD_POWER_THROTTLING == static_cast<int>(ThreadPowerThrottling),
              "UNLEAF_THREAD_POWER_THROTTLING must be the SDK's ThreadPowerThrottling");

NtGetNextThreadFn NtGetNextThreadOrNull() {
    static const NtGetNextThreadFn fn = [] {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<NtGetNextThreadFn>(GetProcAddress(ntdll, "NtGetNextThread")) : nullptr;
    }();
    return fn;
}

// The work for one thread (unchanged from the former EngineCore::DisableThreadThrottling).
void ApplyToThread(HANDLE hThread, bool aggressive) {
    UnleafThreadThrottleState threadState;
    threadState.Version = UNLEAF_THREAD_THROTTLE_VERSION;
    threadState.ControlMask = UNLEAF_THREAD_THROTTLE_EXECUTION_SPEED;
    threadState.StateMask = 0;  // Disable throttling
    SetThreadInformation(hThread, static_cast<THREAD_INFORMATION_CLASS>(UNLEAF_THREAD_POWER_THROTTLING),
                         &threadState, sizeof(threadState));

    const int currentPriority = GetThreadPriority(hThread);
    if (currentPriority == THREAD_PRIORITY_ERROR_RETURN) return;
    if (aggressive) {
        // Boost any thread below ABOVE_NORMAL
        if (currentPriority < THREAD_PRIORITY_ABOVE_NORMAL) {
            SetThreadPriority(hThread, THREAD_PRIORITY_ABOVE_NORMAL);
        }
    } else {
        // Conservative: only boost very low priority threads
        if (currentPriority == THREAD_PRIORITY_IDLE ||
            currentPriority == THREAD_PRIORITY_LOWEST ||
            currentPriority == THREAD_PRIORITY_BELOW_NORMAL) {
            SetThreadPriority(hThread, THREAD_PRIORITY_ABOVE_NORMAL);
        }
    }
}

// Walks the process's own thread list. Returns true only if the walk reached the end of the list.
bool WalkPerProcess(DWORD pid, bool aggressive, int& handled) {
    const NtGetNextThreadFn next = NtGetNextThreadOrNull();
    if (!next) return false;
    HANDLE hProcess = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!hProcess) return false;

    bool reachedEnd = false;
    HANDLE current = nullptr;
    for (;;) {
        HANDLE hThread = nullptr;
        const LONG status = next(hProcess, current, kThreadAccess, 0, 0, &hThread);
        if (current) CloseHandle(current);
        current = nullptr;
        if (status == kStatusNoMoreEntries) { reachedEnd = true; break; }
        if (status < 0 || !hThread) break;   // an error before the end: the caller falls back
        ApplyToThread(hThread, aggressive);
        ++handled;
        current = hThread;                    // the next call continues after this thread
    }
    CloseHandle(hProcess);
    return reachedEnd;
}

// The PC-wide snapshot (the former method).
int WalkToolhelp(DWORD pid, bool aggressive) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    int handled = 0;
    THREADENTRY32 te32{};
    te32.dwSize = sizeof(THREADENTRY32);
    if (Thread32First(snapshot, &te32)) {
        do {
            if (te32.th32OwnerProcessID != pid) continue;
            HANDLE hThread = OpenThread(kThreadAccess, FALSE, te32.th32ThreadID);
            if (!hThread) continue;
            // The id may have been reused by another process's thread since the snapshot
            if (GetProcessIdOfThread(hThread) == pid) {
                ApplyToThread(hThread, aggressive);
                ++handled;
            }
            CloseHandle(hThread);
        } while (Thread32Next(snapshot, &te32));
    }
    CloseHandle(snapshot);
    return handled;
}

} // namespace

ThreadWalkResult DisableThreadThrottlingForProcess(DWORD pid, bool aggressive, ThreadWalkMode mode) {
    ThreadWalkResult result;
    if (pid == 0) return result;

    if (mode == ThreadWalkMode::Auto) {
        int handled = 0;
        if (WalkPerProcess(pid, aggressive, handled)) {
            result.threads = handled;
            result.method = ThreadWalkMethod::PerProcess;
            return result;
        }
    }
    result.threads = WalkToolhelp(pid, aggressive);
    result.method = ThreadWalkMethod::Toolhelp;
    return result;
}

} // namespace unleaf
