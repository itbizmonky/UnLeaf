#pragma once
// UnLeaf - Named pipe I/O with time limits (the IPC server's waits)
//
// Every wait here ends with no I/O left on the pipe: an operation that does not complete in time
// (or when the stop event is set) is cancelled, and its completion is waited for before the
// function returns. The OVERLAPPED and the buffer can then be reused or freed, and the handle
// closed.

#include <windows.h>

namespace unleaf {
namespace pipe_io {

enum class IoResult {
    Done,      // completed in full
    Timeout,   // the time limit passed (the operation was cancelled)
    Stopped,   // the stop event was set (the operation was cancelled)
    Failed     // the operation failed (or completed short)
};

// One instance of a duplex, message-mode, overlapped pipe (unlimited instances, `bufferSize`
// for both directions). `first`: made with FILE_FLAG_FIRST_PIPE_INSTANCE, which fails
// (ERROR_ACCESS_DENIED) while the name already exists. Returns INVALID_HANDLE_VALUE on failure
// (GetLastError tells why).
HANDLE CreatePipeInstance(const wchar_t* name, bool first, SECURITY_ATTRIBUTES* sa, DWORD bufferSize);

// Waits for a client on `pipe` (a client that connected before the call counts as done).
IoResult ConnectPipe(HANDLE pipe, DWORD timeoutMs, HANDLE stopEvent);

// Reads exactly `size` bytes in one read (one message, or the start of one). Done only when all
// `size` bytes arrived; a larger message is Failed.
IoResult ReadPipe(HANDLE pipe, void* buffer, DWORD size, DWORD timeoutMs, HANDLE stopEvent);

// Writes `size` bytes in one write (one message). Done only when all of them were written.
IoResult WritePipe(HANDLE pipe, const void* buffer, DWORD size, DWORD timeoutMs, HANDLE stopEvent);

} // namespace pipe_io
} // namespace unleaf
