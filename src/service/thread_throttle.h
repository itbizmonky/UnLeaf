#pragma once
// UnLeaf - Thread-level power throttling (EcoQoS) off and priority boost for the threads of one process

#include <windows.h>

namespace unleaf {

enum class ThreadWalkMode {
    Auto,          // the process's own thread list, the PC-wide snapshot if that is not possible
    ToolhelpOnly   // always the PC-wide snapshot (tests)
};

enum class ThreadWalkMethod {
    None,          // nothing done (pid 0)
    PerProcess,    // NtGetNextThread on the process: only its own threads, no PC-wide snapshot
    Toolhelp       // CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD) over every thread of the PC
};

struct ThreadWalkResult {
    int threads = 0;                                  // threads handled
    ThreadWalkMethod method = ThreadWalkMethod::None;
};

// For every thread of process `pid`: thread-level power throttling OFF (SetThreadInformation,
// StateMask 0), then the priority boost: aggressive -> any thread below ABOVE_NORMAL is raised to
// ABOVE_NORMAL; otherwise only IDLE / LOWEST / BELOW_NORMAL threads are.
//
// The threads are found from the process itself: a temporary PROCESS_QUERY_INFORMATION handle
// (OpenProcess by pid) and NtGetNextThread, which hands out handles to its threads directly (no
// PC-wide snapshot, no thread id to reopen). PRECONDITION: the caller holds a handle to the process,
// so its pid cannot be reused by another process while this runs (Windows keeps a process id until
// the last handle to the process is closed); opening it by pid therefore reaches the same process.
//
// When that is not possible - NtGetNextThread is not available, the process cannot be opened with
// PROCESS_QUERY_INFORMATION (a protected process, a non-elevated run), or the walk stops on an error
// before its end - the PC-wide snapshot is used, as before. Threads already handled may be handled
// again, which does no harm. In the snapshot path an opened thread is used only if it still belongs
// to `pid` (GetProcessIdOfThread): its id may have been reused by another process in the meantime.
ThreadWalkResult DisableThreadThrottlingForProcess(DWORD pid, bool aggressive,
                                                   ThreadWalkMode mode = ThreadWalkMode::Auto);

// --- Thread-level EcoQoS off only where it is on (no priority change) ---
// These read a thread's power throttling first and write only when EcoQoS is on (EXECUTION_SPEED in
// StateMask): ControlMask EXECUTION_SPEED, StateMask 0, as the enforcement does. A thread left to the
// system (ControlMask 0) is never changed, and nothing is written when the state cannot be read.
// Thread priorities are not changed (an application's lowered priority stays).

enum class ThreadQosCheck {
    NotOn,        // read: EcoQoS is not on; nothing written
    Cleared,      // read: it was on; written off
    QueryFailed,  // the state could not be read; nothing written
    SetFailed,    // it was on, but writing failed
    NoThread      // the thread could not be opened, or belongs to another process now
};

// One thread: `tid`, only if it still belongs to `pid` (thread ids are reused). The thread is opened
// with THREAD_QUERY_INFORMATION | THREAD_SET_INFORMATION (reading needs the full query right; the
// limited one fails on Windows 11 Build 26300).
ThreadQosCheck ClearThreadThrottlingIfOn(DWORD pid, DWORD tid);

struct ThreadRescueResult {
    bool walked = false;   // the process's thread list could be walked
    int threads = 0;       // threads looked at
    int cleared = 0;
    int queryFailed = 0;
    int setFailed = 0;
};

// Every thread of process `pid`, from the process's own thread list (NtGetNextThread). No PC-wide
// snapshot: when the list cannot be walked nothing is done. PRECONDITION: as for
// DisableThreadThrottlingForProcess, the caller holds a handle to the process.
ThreadRescueResult ClearThreadThrottlingForProcessIfOn(DWORD pid);

// Whether a thread's power throttling can be read here: tried once on the calling thread, opened the
// same way as above. False on a Windows without thread power throttling, or one that refuses the read.
bool CanQueryThreadThrottling();

} // namespace unleaf
