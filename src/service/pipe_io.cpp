// UnLeaf - Named pipe I/O with time limits (the IPC server's waits)

#include "pipe_io.h"

namespace unleaf {
namespace pipe_io {

namespace {

// An OVERLAPPED with its own manual-reset event, closed when it goes out of scope. It is only
// destroyed after the operation that used it has completed (FinishIo waits for that).
struct OverlappedOp {
    OVERLAPPED ov = {};
    OverlappedOp() { ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~OverlappedOp() { if (ov.hEvent) CloseHandle(ov.hEvent); }
    OverlappedOp(const OverlappedOp&) = delete;
    OverlappedOp& operator=(const OverlappedOp&) = delete;
    bool Ready() const { return ov.hEvent != nullptr; }
};

// Waits for the pending operation on `ov`. When it does not complete in time, or the stop event
// is set, or the wait fails, the operation is cancelled and its completion waited for: nothing
// is left pending when this returns. An operation that completes while it is being cancelled
// counts as done.
IoResult FinishIo(HANDLE pipe, OVERLAPPED& ov, DWORD timeoutMs, HANDLE stopEvent, DWORD& transferred) {
    HANDLE waits[2] = { ov.hEvent, stopEvent };
    const DWORD count = stopEvent ? 2 : 1;
    const DWORD w = WaitForMultipleObjects(count, waits, FALSE, timeoutMs);
    if (w == WAIT_OBJECT_0) {
        return GetOverlappedResult(pipe, &ov, &transferred, FALSE) ? IoResult::Done : IoResult::Failed;
    }
    CancelIoEx(pipe, &ov);
    if (GetOverlappedResult(pipe, &ov, &transferred, TRUE)) {
        return IoResult::Done;   // completed before the cancellation took effect
    }
    if (w == WAIT_TIMEOUT) return IoResult::Timeout;
    if (w == WAIT_OBJECT_0 + 1) return IoResult::Stopped;
    return IoResult::Failed;
}

// The result of an operation that was started with `ok` (its return value): completed at once,
// pending (waited for), or failed.
IoResult Complete(HANDLE pipe, OVERLAPPED& ov, BOOL ok, DWORD timeoutMs, HANDLE stopEvent,
                  DWORD& transferred) {
    if (ok) {
        return GetOverlappedResult(pipe, &ov, &transferred, FALSE) ? IoResult::Done : IoResult::Failed;
    }
    if (GetLastError() != ERROR_IO_PENDING) return IoResult::Failed;
    return FinishIo(pipe, ov, timeoutMs, stopEvent, transferred);
}

} // namespace

HANDLE CreatePipeInstance(const wchar_t* name, bool first, SECURITY_ATTRIBUTES* sa, DWORD bufferSize) {
    DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if (first) openMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    return CreateNamedPipeW(name, openMode,
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                            PIPE_UNLIMITED_INSTANCES,
                            bufferSize,   // output buffer
                            bufferSize,   // input buffer
                            0,            // default timeout (WaitNamedPipe)
                            sa);
}

IoResult ConnectPipe(HANDLE pipe, DWORD timeoutMs, HANDLE stopEvent) {
    OverlappedOp op;
    if (!op.Ready()) return IoResult::Failed;
    if (ConnectNamedPipe(pipe, &op.ov)) return IoResult::Done;
    const DWORD err = GetLastError();
    if (err == ERROR_PIPE_CONNECTED) return IoResult::Done;   // connected before the call
    if (err != ERROR_IO_PENDING) return IoResult::Failed;
    DWORD transferred = 0;
    return FinishIo(pipe, op.ov, timeoutMs, stopEvent, transferred);
}

IoResult ReadPipe(HANDLE pipe, void* buffer, DWORD size, DWORD timeoutMs, HANDLE stopEvent) {
    OverlappedOp op;
    if (!op.Ready()) return IoResult::Failed;
    DWORD transferred = 0;
    const BOOL ok = ReadFile(pipe, buffer, size, nullptr, &op.ov);
    const IoResult r = Complete(pipe, op.ov, ok, timeoutMs, stopEvent, transferred);
    if (r == IoResult::Done && transferred != size) return IoResult::Failed;
    return r;
}

IoResult WritePipe(HANDLE pipe, const void* buffer, DWORD size, DWORD timeoutMs, HANDLE stopEvent) {
    OverlappedOp op;
    if (!op.Ready()) return IoResult::Failed;
    DWORD transferred = 0;
    const BOOL ok = WriteFile(pipe, buffer, size, nullptr, &op.ov);
    const IoResult r = Complete(pipe, op.ov, ok, timeoutMs, stopEvent, transferred);
    if (r == IoResult::Done && transferred != size) return IoResult::Failed;
    return r;
}

} // namespace pipe_io
} // namespace unleaf
