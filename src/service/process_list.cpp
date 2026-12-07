// UnLeaf - The list of running processes for the scans

#include "process_list.h"
#include "../common/logger.h"
#include "../common/scoped_handle.h"
#include <tlhelp32.h>
#include <winternl.h>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <new>

namespace unleaf {

namespace {

constexpr ULONG kSystemBasicProcessInformation = 252;

static_assert(sizeof(void*) == 8, "the basic list layout is the x64 one");

// The layout read by engine_logic::ParseBasicProcessList, checked against the SDK's own definition
// where the SDK has it (10.0.26100 and later; an older SDK builds without the check).
#if defined(NTDDI_WIN11_GE) && defined(WDK_NTDDI_VERSION) && (WDK_NTDDI_VERSION >= NTDDI_WIN11_GE)
static_assert(sizeof(SYSTEM_BASICPROCESS_INFORMATION) == engine_logic::kBasicEntrySize, "basic entry size");
static_assert(offsetof(SYSTEM_BASICPROCESS_INFORMATION, UniqueProcessId) == engine_logic::kBasicEntryPidOffset,
              "basic entry pid");
static_assert(offsetof(SYSTEM_BASICPROCESS_INFORMATION, InheritedFromUniqueProcessId) ==
              engine_logic::kBasicEntryParentOffset, "basic entry parent pid");
static_assert(offsetof(SYSTEM_BASICPROCESS_INFORMATION, SequenceNumber) == engine_logic::kBasicEntrySequenceOffset,
              "basic entry sequence number");
static_assert(offsetof(SYSTEM_BASICPROCESS_INFORMATION, ImageName) + offsetof(UNICODE_STRING, Length) ==
              engine_logic::kBasicEntryNameLenOffset, "basic entry name length");
static_assert(offsetof(SYSTEM_BASICPROCESS_INFORMATION, ImageName) + offsetof(UNICODE_STRING, MaximumLength) ==
              engine_logic::kBasicEntryNameMaxOffset, "basic entry name maximum length");
static_assert(offsetof(SYSTEM_BASICPROCESS_INFORMATION, ImageName) + offsetof(UNICODE_STRING, Buffer) ==
              engine_logic::kBasicEntryNameBufOffset, "basic entry name buffer");
static_assert(static_cast<ULONG>(SystemBasicProcessInformation) == kSystemBasicProcessInformation,
              "SystemBasicProcessInformation class");
#endif

using NtQuerySystemInformationFn = LONG (NTAPI*)(ULONG infoClass, PVOID buffer, ULONG size, PULONG returnLength);

NtQuerySystemInformationFn NtQuerySystemInformationOrNull() {
    static const NtQuerySystemInformationFn fn = [] {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<NtQuerySystemInformationFn>(
                           reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQuerySystemInformation")))
                     : nullptr;
    }();
    return fn;
}

int32_t QueryBasicProcessInformation(void* buffer, ULONG size, ULONG* returnLength) {
    return NtQuerySystemInformationOrNull()(kSystemBasicProcessInformation, buffer, size, returnLength);
}

std::wstring StatusText(int32_t status) {
    wchar_t buf[16];
    swprintf_s(buf, L"0x%08X", static_cast<unsigned>(status));
    return buf;
}

} // namespace

ProcessLister::ProcessLister(BasicProcessQueryFn query) : query_(query) {}

void ProcessLister::MarkUnavailable(ProcessListDetail& d, int32_t status, bool malformed) {
    d.malformed = malformed;
    // The flag and its reason in one step: only the first call that finds it unusable is kept
    const uint64_t state = kUnavailableBit | (malformed ? kMalformedBit : 0) | static_cast<uint32_t>(status);
    uint64_t expected = 0;
    d.becameUnavailable = unavailable_.compare_exchange_strong(expected, state, std::memory_order_relaxed);
}

bool ProcessLister::TryBasic(std::vector<ListedProcess>& out, ProcessListDetail& d) {
    d.basicTried = true;
    if (!query_) {
        MarkUnavailable(d, 0, false);
        return false;
    }
    ULONG size = sizeHint_.load(std::memory_order_relaxed);
    if (size < kInitialBufferBytes || size > kMaxBufferBytes) size = kInitialBufferBytes;
    std::vector<uint8_t> buf;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        try {
            buf.resize(size);
        } catch (const std::bad_alloc&) {
            return false;   // this call only
        }
        ULONG returned = 0;
        const int32_t status = query_(buf.data(), size, &returned);
        d.basicStatus = status;
        switch (engine_logic::ClassifyBasicListStatus(status)) {
            case engine_logic::BasicListStatus::Success: {
                bool parsed = false;
                try {
                    parsed = returned != 0 && returned <= size &&
                             engine_logic::ParseBasicProcessList(buf.data(), returned, out);
                } catch (const std::bad_alloc&) {
                    out.clear();
                    return false;   // the list could not be built: this call only
                }
                if (!parsed) {
                    out.clear();
                    MarkUnavailable(d, status, true);
                    return false;
                }
                sizeHint_.store(size, std::memory_order_relaxed);
                return true;
            }
            case engine_logic::BasicListStatus::Grow: {
                // The size it asked for plus a quarter (processes may start meanwhile), else double
                const ULONGLONG want = (returned > size) ? returned + static_cast<ULONGLONG>(returned) / 4
                                                         : static_cast<ULONGLONG>(size) * 2;
                if (size >= kMaxBufferBytes || want > kMaxBufferBytes) return false;   // this call only
                size = static_cast<ULONG>((want + 4095) & ~static_cast<ULONGLONG>(4095));
                break;
            }
            case engine_logic::BasicListStatus::Unavailable:
                MarkUnavailable(d, status, false);
                return false;
            case engine_logic::BasicListStatus::Transient:
                return false;
        }
    }
    return false;   // still too small: this call only
}

ProcessListMethod ProcessLister::List(std::vector<ListedProcess>& out, ProcessListMode mode,
                                      ProcessListDetail* detail) {
    ProcessListDetail local;
    ProcessListDetail& d = detail ? *detail : local;
    d = ProcessListDetail{};
    out.clear();
    if (mode == ProcessListMode::Auto && !BasicUnavailable()) {
        if (TryBasic(out, d)) return ProcessListMethod::Basic;
    }
    return ListProcessesWithToolhelp(out) ? ProcessListMethod::Toolhelp : ProcessListMethod::None;
}

bool ListProcessesWithToolhelp(std::vector<ListedProcess>& out) {
    out.clear();
    ScopedSnapshot snap = MakeScopedSnapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap) return false;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    try {
        if (Process32FirstW(snap.get(), &pe)) {
            do {
                out.push_back({ pe.th32ProcessID, pe.th32ParentProcessID, pe.szExeFile });
            } while (Process32NextW(snap.get(), &pe));
        }
    } catch (const std::bad_alloc&) {
        out.clear();
        return false;
    }
    return !out.empty();
}

namespace {

// The [SCAN] lines of ListProcesses (see process_list.h)
void LogListMethod(const ProcessLister& lister, const ProcessListDetail& d, ProcessListMethod method,
                   std::atomic<bool>& logged) {
    if (d.becameUnavailable && d.malformed) {
        LOG_ALERT(L"[SCAN] Process list: the basic list did not fit its layout - using Toolhelp");
    }
    // The method the scans use, once, at the first call that got a list by the settled method
    if (method == ProcessListMethod::Basic) {
        if (!logged.exchange(true, std::memory_order_relaxed)) LOG_INFO(L"[SCAN] Process list: basic");
    } else if (method == ProcessListMethod::Toolhelp) {
        if (lister.BasicUnavailable()) {
            if (!logged.exchange(true, std::memory_order_relaxed)) {
                LOG_INFO(lister.UnavailableMalformed()
                             ? std::wstring(L"[SCAN] Process list: toolhelp (basic list did not fit its layout)")
                             : L"[SCAN] Process list: toolhelp (basic list not available, status=" +
                                   StatusText(lister.UnavailableStatus()) + L")");
            }
        } else {
            LOG_DEBUG(L"[SCAN] Process list: toolhelp for this scan (basic list status=" +
                      StatusText(d.basicStatus) + L")");
        }
    }
}

} // namespace

uint64_t ReadProcessCreationTime(uint32_t pid) {
    if (pid == 0) return 0;
    ScopedHandle process = MakeScopedHandle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) return 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user)) return 0;
    return (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

ProcessListMethod ListForScan(ProcessLister& lister, std::vector<ListedProcess>& out, ProcessListMode mode,
                              ProcessListDetail* detail, CreationTimeFn creationTime) {
    const ProcessListMethod method = lister.List(out, mode, detail);
    if (method == ProcessListMethod::Toolhelp) {
        for (ListedProcess& p : out) p.birthOrder = creationTime(p.pid);
    }
    try {
        engine_logic::DropReusedParentLinks(out);
    } catch (const std::bad_alloc&) {
        // No memory for the check: the list is used as it was taken
    }
    return method;
}

BasicProcessQueryFn SystemBasicProcessQuery() {
    return NtQuerySystemInformationOrNull() ? &QueryBasicProcessInformation : nullptr;
}

ProcessListMethod ListProcesses(std::vector<ListedProcess>& out) {
    static ProcessLister lister(SystemBasicProcessQuery());
    static std::atomic<bool> logged{false};

    ProcessListDetail d;
    const ProcessListMethod method = ListForScan(lister, out, ProcessListMode::Auto, &d);
    try {
        LogListMethod(lister, d, method, logged);
    } catch (const std::exception&) {
        // A log line could not be built (no memory): the list is still good
    }
    return method;
}

} // namespace unleaf
