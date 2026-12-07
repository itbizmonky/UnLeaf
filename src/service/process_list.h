#pragma once
// UnLeaf - The list of running processes for the scans (id, parent id, image file name)

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <vector>
#include "../engine/engine_logic.h"

namespace unleaf {

using engine_logic::ListedProcess;

enum class ProcessListMode {
    Auto,          // the basic list when this Windows has it, the Toolhelp list otherwise
    ToolhelpOnly   // always the Toolhelp list (tests)
};

enum class ProcessListMethod {
    None,       // no list (both failed): `out` is empty
    Basic,      // NtQuerySystemInformation(SystemBasicProcessInformation): id, parent id, name only
    Toolhelp    // CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS): every process with its threads
};

// What happened to the basic list in one call (for the log).
struct ProcessListDetail {
    bool basicTried = false;
    int32_t basicStatus = 0;          // the last status of the query (0 when it was not called)
    bool malformed = false;           // the query succeeded but the content did not fit the layout
    bool becameUnavailable = false;   // this call found the basic list unusable for the rest of the run
};

// The query of SystemBasicProcessInformation: (buffer, size, &returnLength) -> NTSTATUS.
using BasicProcessQueryFn = int32_t (*)(void* buffer, ULONG size, ULONG* returnLength);

// Lists the processes, from the basic list when it can be used, else from the Toolhelp snapshot
// (the same content as before). The basic list is about 10 to 50 times cheaper: it does not collect
// the threads of every process (the query also returns a sequence number; only the id, the parent
// id and the name are taken). A failed memory allocation while building a list is a failure of that
// list: the Toolhelp list is tried next, and `None` is returned when it fails too.
// Whether the basic list can be used is learned in this run only (kept in memory, tried again at the
// next start of the Service): a Windows that does not know the class (Windows 10, Windows 11 before
// 26100.4770), or content that does not fit the layout, stops it for the rest of the run; any other
// failure falls back for that call only. Safe to call from several threads.
class ProcessLister {
public:
    explicit ProcessLister(BasicProcessQueryFn query);   // nullptr: no basic list here

    ProcessListMethod List(std::vector<ListedProcess>& out, ProcessListMode mode = ProcessListMode::Auto,
                           ProcessListDetail* detail = nullptr);

    bool BasicUnavailable() const { return unavailable_.load(std::memory_order_relaxed) != 0; }
    // Why it became unavailable (valid once BasicUnavailable() is true): the query's status, or the
    // content did not fit the layout. Read from the same state as BasicUnavailable(): the first call
    // that found it unusable sets the flag and its reason together, and no later call changes them.
    int32_t UnavailableStatus() const {
        return static_cast<int32_t>(static_cast<uint32_t>(unavailable_.load(std::memory_order_relaxed)));
    }
    bool UnavailableMalformed() const { return (unavailable_.load(std::memory_order_relaxed) & kMalformedBit) != 0; }

    static constexpr ULONG kInitialBufferBytes = 64 * 1024;
    static constexpr ULONG kMaxBufferBytes     = 16 * 1024 * 1024;
    static constexpr int   kMaxAttempts        = 4;

private:
    bool TryBasic(std::vector<ListedProcess>& out, ProcessListDetail& d);
    void MarkUnavailable(ProcessListDetail& d, int32_t status, bool malformed);

    static constexpr uint64_t kUnavailableBit = 1ull << 63;
    static constexpr uint64_t kMalformedBit   = 1ull << 32;

    BasicProcessQueryFn query_;
    // 0: usable. Otherwise kUnavailableBit, kMalformedBit when the content did not fit, and the
    // query's status in the low 32 bits
    std::atomic<uint64_t> unavailable_{0};
    std::atomic<ULONG> sizeHint_{kInitialBufferBytes};   // the buffer size of the last success
};

// The query of the basic list through ntdll's NtQuerySystemInformation; nullptr when ntdll does not
// export it. For a ProcessLister of this PC (the Service's ListProcesses, the Manager's running counts).
BasicProcessQueryFn SystemBasicProcessQuery();

// The Toolhelp list alone (the method before the basic list). False, with `out` empty, on failure.
bool ListProcessesWithToolhelp(std::vector<ListedProcess>& out);

// The creation time of a running process (FILETIME ticks); 0 when it cannot be opened or read.
uint64_t ReadProcessCreationTime(uint32_t pid);

// (pid) -> its creation time, 0 when unknown (ReadProcessCreationTime; the tests pass their own).
using CreationTimeFn = uint64_t (*)(uint32_t pid);

// The list the scans use: `lister`'s list with each entry's creation order (the basic list carries it;
// for a Toolhelp list every process is opened for its creation time) and without the parent links to a
// process created after the child, whose id was reused (engine_logic::DropReusedParentLinks).
ProcessListMethod ListForScan(ProcessLister& lister, std::vector<ListedProcess>& out,
                              ProcessListMode mode = ProcessListMode::Auto, ProcessListDetail* detail = nullptr,
                              CreationTimeFn creationTime = &ReadProcessCreationTime);

// The Service's list (ListForScan): one ProcessLister over ntdll's NtQuerySystemInformation. Logs once which list
// the scans use, at the first call that got a list by the settled method: INFO "[SCAN] Process list:
// basic", or "toolhelp (...)" once the basic list is unavailable for the run. A fallback to Toolhelp
// for one call only is a DEBUG line. A call that got no list (both failed) writes neither. Content
// that did not fit the layout is an ALERT, once, whether or not the Toolhelp list was then taken.
// A failed allocation in the logging is ignored: the list and the method are returned as taken.
ProcessListMethod ListProcesses(std::vector<ListedProcess>& out);

} // namespace unleaf
