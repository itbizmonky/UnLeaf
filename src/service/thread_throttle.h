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

} // namespace unleaf
