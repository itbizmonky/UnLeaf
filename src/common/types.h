#pragma once
// UnLeaf - Common Type Definitions
// Windows Native C++ Implementation

// Prevent Windows macro conflicts
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>

// Undefine problematic macros after including windows.h
#ifdef ERROR
#undef ERROR
#endif
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include <string>
#include <vector>
#include <map>
#include <set>
#include <memory>
#include <functional>
#include <atomic>
#include <mutex>
#include <cstdint>

namespace unleaf {

// Version Information
constexpr const wchar_t* VERSION = L"1.1.9";

constexpr DWORD WINDOWS_11_BUILD_THRESHOLD = 22000;  // Windows 11 starts at build 22000

enum class LogLevel : uint8_t {
    LOG_ERROR = 0,   // Always output (critical errors)
    LOG_ALERT = 1,   // ALERT and above (warnings)
    LOG_INFO  = 2,   // INFO and above (normal operation) - default
    LOG_DEBUG = 3    // DEBUG only (development details)
};
constexpr const wchar_t* SERVICE_NAME = L"UnLeafService";
constexpr const wchar_t* SERVICE_DISPLAY_NAME = L"UnLeaf Service";
constexpr const wchar_t* SERVICE_DESCRIPTION = L"Optimization Engine (Native C++ Edition)";
constexpr const wchar_t* PIPE_NAME = L"\\\\.\\pipe\\UnLeafServicePipe";

// File Names
constexpr const wchar_t* CONFIG_FILENAME = L"UnLeaf.ini";
constexpr const wchar_t* CONFIG_FILENAME_OLD = L"UnLeaf.json";  // For migration
constexpr const wchar_t* LOG_FILENAME = L"UnLeaf.log";
constexpr const wchar_t* LOG_BACKUP_FILENAME = L"UnLeaf.log.1";

// Default Values
constexpr size_t MAX_LOG_SIZE = 102400;    // 100KB

constexpr DWORD UNLEAF_MIN_INTERVAL_MS = 10;
constexpr DWORD UNLEAF_MAX_INTERVAL_MS = 60000;
constexpr size_t UNLEAF_MAX_PROCESS_NAME_LEN = 260;

constexpr size_t UNLEAF_MAX_IPC_DATA_SIZE = 65536;    // Maximum IPC message data size
constexpr size_t UNLEAF_MAX_LOG_READ_SIZE = 8192;     // Maximum log read per request

// Process Power Throttling (EcoQoS) - Windows 11 specific
// Use unique names to avoid conflicts with Windows SDK
constexpr ULONG UNLEAF_THROTTLE_VERSION = 1;
constexpr ULONG UNLEAF_THROTTLE_EXECUTION_SPEED = 0x1;
constexpr ULONG UNLEAF_THROTTLE_IGNORE_TIMER = 0x4;

// ProcessInformationClass value for SetProcessInformation
constexpr int UNLEAF_PROCESS_POWER_THROTTLING = 4;

// Priority Class (HIGH_PRIORITY_CLASS to avoid OS auto-EcoQoS)
constexpr DWORD UNLEAF_TARGET_PRIORITY = HIGH_PRIORITY_CLASS;

// Minimum acceptable priority (anything below this triggers re-optimization)
constexpr DWORD UNLEAF_MIN_PRIORITY = NORMAL_PRIORITY_CLASS;

constexpr size_t MAX_TRACKED_PROCESSES = 256;
constexpr size_t MAX_JOB_PIDS = 1024;

// Consecutive enforcement failures after which a [GIVE_UP] DEBUG line is logged
// (enforcement itself continues on the regular schedule)
constexpr uint8_t MAX_RETRY_COUNT = 5;

// NT API type definitions for NtSetInformationProcess
// ProcessInformationClass for power throttling
constexpr ULONG NT_PROCESS_POWER_THROTTLING_STATE = 77;

// NTSTATUS codes
using NTSTATUS = LONG;
constexpr NTSTATUS STATUS_SUCCESS = 0;
constexpr NTSTATUS STATUS_INFO_LENGTH_MISMATCH = 0xC0000004L;
constexpr NTSTATUS STATUS_ACCESS_DENIED = 0xC0000022L;

// Background mode constants (for SetPriorityClass)
#ifndef PROCESS_MODE_BACKGROUND_BEGIN
#define PROCESS_MODE_BACKGROUND_BEGIN 0x00100000
#endif
#ifndef PROCESS_MODE_BACKGROUND_END
#define PROCESS_MODE_BACKGROUND_END   0x00200000
#endif

// Thread Power Throttling constants
constexpr ULONG UNLEAF_THREAD_THROTTLE_VERSION = 1;
constexpr ULONG UNLEAF_THREAD_THROTTLE_EXECUTION_SPEED = 0x1;

// Structure matching Windows THREAD_POWER_THROTTLING_STATE
struct UnleafThreadThrottleState {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
};

// ThreadInformationClass value for SetThreadInformation (SDK: ThreadPowerThrottling = 3;
// 4 is ThreadInformationClassMax, which the call rejects)
constexpr int UNLEAF_THREAD_POWER_THROTTLING = 3;

// Structure matching Windows PROCESS_POWER_THROTTLING_STATE
struct UnleafThrottleState {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
};

// Pre-allocated check entry (cache-line aligned for performance)
#pragma warning(push)
#pragma warning(disable: 4324)  // structure padded due to alignment specifier
struct alignas(64) CheckInfoEntry {
    HANDLE handle;
    DWORD pid;
    DWORD rootPid;
    uint8_t phase;
    uint8_t retryCount;
    uint16_t flags;           // 0x01=isChild, 0x02=inJob
    ULONGLONG lastEnforceTime;
};
#pragma warning(pop)

// Job Object tracking (uses raw HANDLE, managed by EngineCore)
struct JobObjectInfo {
    HANDLE jobHandle;
    DWORD rootPid;
    bool isOwnJob;            // true if we created it

    JobObjectInfo() : jobHandle(nullptr), rootPid(0), isOwnJob(false) {}
    ~JobObjectInfo() {
        if (jobHandle && jobHandle != INVALID_HANDLE_VALUE) {
            CloseHandle(jobHandle);
        }
    }
    // Non-copyable
    JobObjectInfo(const JobObjectInfo&) = delete;
    JobObjectInfo& operator=(const JobObjectInfo&) = delete;
    // Movable
    JobObjectInfo(JobObjectInfo&& other) noexcept
        : jobHandle(other.jobHandle), rootPid(other.rootPid), isOwnJob(other.isOwnJob) {
        other.jobHandle = nullptr;
    }
    JobObjectInfo& operator=(JobObjectInfo&& other) noexcept {
        if (this != &other) {
            if (jobHandle && jobHandle != INVALID_HANDLE_VALUE) {
                CloseHandle(jobHandle);
            }
            jobHandle = other.jobHandle;
            rootPid = other.rootPid;
            isOwnJob = other.isOwnJob;
            other.jobHandle = nullptr;
        }
        return *this;
    }
};

// Target Process Configuration
struct TargetProcess {
    std::wstring name;
    bool enabled;

    TargetProcess() : enabled(true) {}
    TargetProcess(const std::wstring& n, bool e = true) : name(n), enabled(e) {}
};

// IPC Commands
enum class IPCCommand : uint32_t {
    CMD_ADD_TARGET = 1,
    CMD_REMOVE_TARGET = 2,
    CMD_GET_STATUS = 3,
    CMD_STOP_SERVICE = 4,
    CMD_GET_CONFIG = 5,
    CMD_SET_INTERVAL = 6,
    CMD_GET_LOGS = 7,
    CMD_GET_STATS = 8,           // Performance statistics and active count
    CMD_HEALTH_CHECK = 9,
    CMD_SET_LOG_ENABLED = 10
};

// IPC Response Types
enum class IPCResponse : uint32_t {
    RESP_SUCCESS = 0,
    RESP_ERROR_GENERAL = 1,
    RESP_ERROR_NOT_FOUND = 2,
    RESP_ERROR_ACCESS_DENIED = 3,
    RESP_ERROR_INVALID_INPUT = 4,
    RESP_STATUS_UPDATE = 10,
    RESP_LOG_STREAM = 11
};

// Log request structure (sent with CMD_GET_LOGS)
// Packed to ensure binary compatibility between Service and Manager
#pragma pack(push, 1)
struct LogRequest {
    uint64_t offset;  // Client's current read position (0 = from beginning)
};

// Log response header (returned before log data)
struct LogResponseHeader {
    uint64_t newOffset;   // New offset after this data
    uint32_t dataLength;  // Length of log data following this header
};
#pragma pack(pop)

// System Critical Processes (Protection List)
inline const std::set<std::wstring>& GetCriticalProcesses() {
static const std::set<std::wstring> critical = {
        L"ntoskrnl.exe", L"smss.exe", L"csrss.exe", L"wininit.exe",
        L"services.exe", L"lsass.exe", L"winlogon.exe", L"svchost.exe",
        L"explorer.exe", L"dwm.exe", L"ctfmon.exe", L"unleaf_service.exe",
        L"unleaf_manager.exe",
        L"fontdrvhost.exe", L"audiodg.exe", L"conhost.exe",
        L"securityhealthservice.exe", L"msmpeng.exe"
    };
    return critical;
}

namespace detail {

using RtlUpcaseUnicodeCharFn = WCHAR (NTAPI*)(WCHAR);

inline RtlUpcaseUnicodeCharFn GetRtlUpcaseUnicodeChar() {
    static const RtlUpcaseUnicodeCharFn fn = []() -> RtlUpcaseUnicodeCharFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return nullptr;
        return reinterpret_cast<RtlUpcaseUnicodeCharFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlUpcaseUnicodeChar")));
    }();
    return fn;
}

// Upper-case of one UTF-16 code unit by the table the registry uses to compare key and value
// names. Surrogates are left alone (the registry compares code unit by code unit).
inline wchar_t UpcaseUnit(wchar_t c) {
    if (c >= 0xD800 && c <= 0xDFFF) return c;
    if (const auto fn = GetRtlUpcaseUnicodeChar()) return static_cast<wchar_t>(fn(c));
    wchar_t out = c;
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, &c, 1, &out, 1,
                      nullptr, nullptr, 0) != 1) {
        return c;
    }
    return out;
}

} // namespace detail

// Identity of names and paths: two strings are the same name exactly when the registry treats
// them as the same key / value name (it compares code unit by code unit with an OS upper-case
// table). The result is a canonical spelling of that name, not text for display: ASCII letters
// become lower case (as before), other letters their upper case.
inline std::wstring FoldCase(const std::wstring& str) {
    std::wstring result = str;
    for (auto& ch : result) {
        if (ch < 0x80) {
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + 32);
            continue;
        }
        wchar_t up = detail::UpcaseUnit(ch);
        if (up >= L'A' && up <= L'Z') up = static_cast<wchar_t>(up + 32);   // e.g. U+017F -> 's'
        ch = up;
    }
    return result;
}

// True if `key` survives a round trip as a [Targets] key of UnLeaf.ini. The parser trims
// leading/trailing blanks, treats lines starting with ';' or '#' as comments and lines
// starting with '[' as section headers, and splits key and value at the first '='.
inline bool IsIniSafeTargetKey(const std::wstring& key) {
    if (key.empty()) return false;
    const wchar_t first = key.front();
    const wchar_t last  = key.back();
    if (first == L' ' || first == L'\t' || last == L' ' || last == L'\t') return false;
    if (first == L';' || first == L'#' || first == L'[') return false;
    for (size_t i = 0; i < key.size(); ++i) {
        const wchar_t c = key[i];
        if (c < 0x20) return false;   // control characters (U+007F is a legal file name character)
        if (c == L'=') return false;
        // An unpaired UTF-16 surrogate would turn into U+FFFD when written as UTF-8
        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 >= key.size() || key[i + 1] < 0xDC00 || key[i + 1] > 0xDFFF) return false;
            ++i;   // valid pair
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            return false;
        }
    }
    return true;
}

// ASCII symbols that are legal in Windows file names, accepted in process names.
// (\ / : * ? " < > | are illegal in file names; '=' cannot be stored as an INI key.)
inline bool IsAllowedAsciiNameSymbol(wchar_t c) {
    switch (c) {
        case L' ': case L'!': case L'#': case L'$': case L'%': case L'&': case L'\'':
        case L'(': case L')': case L'+': case L',': case L';': case L'@': case L'[':
        case L']': case L'^': case L'`': case L'{': case L'}': case L'~':
            return true;
        default:
            return false;
    }
}

// Process name validation (bare file name, no directory)
// Allowed: letters and digits (iswalnum, Unicode-aware in MSVC), '_', '.', '-', and the symbols
//          of IsAllowedAsciiNameSymbol (e.g. "notepad++.exe", "League of Legends.exe",
//          "テスト (x64).exe"). Must end with .exe and pass IsIniSafeTargetKey.
// Blocked: path traversal, absolute paths, directory separators
inline bool IsValidProcessName(const std::wstring& name) {
    if (name.empty() || name.length() > UNLEAF_MAX_PROCESS_NAME_LEN) {
        return false;
    }

    if (name.find(L"..") != std::wstring::npos) {
        return false;
    }

    if (!IsIniSafeTargetKey(name)) {
        return false;
    }

    // Check for valid characters only (also rejects \ / : and the other file name symbols)
    for (wchar_t c : name) {
        if (iswalnum(c) || c == L'_' || c == L'.' || c == L'-') continue;
        if (IsAllowedAsciiNameSymbol(c)) continue;
        return false;
    }

    // Must end with .exe
    if (name.length() < 4) return false;
    std::wstring ext = name.substr(name.length() - 4);
    for (auto& ch : ext) ch = towlower(ch);
    return ext == L".exe";
}

// Utility: Check if process is critical
inline bool IsCriticalProcess(const std::wstring& name) {
    return GetCriticalProcesses().count(FoldCase(name)) > 0;
}

// Utility: Lightweight path normalization (for display/hints only — NOT for matching comparisons)
// Removes \\?\ and \\?\UNC\ prefixes, converts / to \, strips trailing \, lowercases.
inline std::wstring NormalizePath(const std::wstring& path) {
    std::wstring result = path;

    // \\?\UNC\ -> \\ (UNC path)
    if (result.size() >= 8 &&
        result[0] == L'\\' && result[1] == L'\\' &&
        result[2] == L'?'  && result[3] == L'\\' &&
        (result[4] == L'U' || result[4] == L'u') &&
        (result[5] == L'N' || result[5] == L'n') &&
        (result[6] == L'C' || result[6] == L'c') &&
        result[7] == L'\\') {
        result = L"\\\\" + result.substr(8);
    }
    // \\?\ prefix removal
    else if (result.size() >= 4 &&
             result[0] == L'\\' && result[1] == L'\\' &&
             result[2] == L'?' && result[3] == L'\\') {
        result = result.substr(4);
    }
    // \??\ NT device prefix removal
    else if (result.size() >= 4 &&
             result[0] == L'\\' && result[1] == L'?' &&
             result[2] == L'?' && result[3] == L'\\') {
        result = result.substr(4);
    }

    // / -> backslash
    for (auto& ch : result) {
        if (ch == L'/') ch = L'\\';
    }

    // Remove trailing backslash
    if (!result.empty() && result.back() == L'\\') {
        result.pop_back();
    }

    // Fold case the way the registry compares names (see FoldCase)
    return FoldCase(result);
}

// POLICY KEY RULE:
// policyMap_ keys MUST be CanonicalizePath() results.
// NormalizePath() MUST NOT be used for key generation or lookup.
// Reason: NormalizePath does not resolve ".." or relative paths,
// leading to key mismatches and orphaned entries.
inline std::wstring CanonicalizePath(const std::wstring& rawPath) {
    if (rawPath.empty()) return L"";

    // GetFullPathNameW resolves relative paths and .. components (no file handle needed)
    // Two-phase call: first get required length, then allocate dynamically (long path safe)
    DWORD len = GetFullPathNameW(rawPath.c_str(), 0, nullptr, nullptr);
    if (len == 0) {
        return NormalizePath(rawPath);
    }

    std::wstring buffer(len, L'\0');
    DWORD resultLen = GetFullPathNameW(rawPath.c_str(), len, buffer.data(), nullptr);
    if (resultLen == 0 || resultLen >= len) {
        return NormalizePath(rawPath);
    }

    std::wstring result(buffer.data(), resultLen);

    // Strip \\?\UNC\ -> \\ (UNC path)
    if (result.size() >= 8 &&
        result[0] == L'\\' && result[1] == L'\\' &&
        result[2] == L'?'  && result[3] == L'\\' &&
        (result[4] == L'U' || result[4] == L'u') &&
        (result[5] == L'N' || result[5] == L'n') &&
        (result[6] == L'C' || result[6] == L'c') &&
        result[7] == L'\\') {
        result = L"\\\\" + result.substr(8);
    }
    // Strip \\?\ prefix
    else if (result.size() >= 4 &&
             result[0] == L'\\' && result[1] == L'\\' &&
             result[2] == L'?'  && result[3] == L'\\') {
        result = result.substr(4);
    }
    // Strip \??\ NT device prefix
    else if (result.size() >= 4 &&
             result[0] == L'\\' && result[1] == L'?' &&
             result[2] == L'?' && result[3] == L'\\') {
        result = result.substr(4);
    }

    // Forward slash -> backslash
    for (auto& ch : result) {
        if (ch == L'/') ch = L'\\';
    }

    // Remove trailing backslash
    if (!result.empty() && result.back() == L'\\') {
        result.pop_back();
    }

    // Fold case the way the registry compares names (see FoldCase)
    return FoldCase(result);
}

// The path an existing file really has once every symbolic link and junction on the way is
// resolved, in the CanonicalizePath() form: the path a running process of that file reports.
// Empty if the file cannot be opened or the path is too long for the buffer.
inline std::wstring ResolveFinalPath(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    wchar_t buf[MAX_PATH + 4] = {};
    const DWORD len = GetFinalPathNameByHandleW(h, buf, MAX_PATH + 4,
                                                FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (len == 0 || len > MAX_PATH) return L"";
    return CanonicalizePath(std::wstring(buf, len));   // also drops the \\?\ prefix
}

/// CanonicalizePath() / ResolveProcessPath() が返す canonical 形式かを厳密チェック。
/// canonical = lowercase, no \\?\ prefix, no .., uses backslash, absolute drive or UNC.
inline bool IsCanonicalPathImpl(const std::wstring& path) {
    if (path.empty()) return false;

    // NG: \\?\ or \??\ prefix
    if (path.size() >= 4 && path[0] == L'\\' &&
        ((path[1] == L'\\' && path[2] == L'?') ||
         (path[1] == L'?'  && path[2] == L'?')) &&
        path[3] == L'\\')
        return false;

    // NG: forward slash
    if (path.find(L'/') != std::wstring::npos) return false;

    // NG: ".." traversal
    if (path.find(L"..") != std::wstring::npos) return false;

    // NG: uppercase
    for (wchar_t ch : path) {
        if (ch >= L'A' && ch <= L'Z') return false;
    }

    // drive letter: c:\...
    if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\')
        return true;

    // UNC: \\server\share (minimum \\s\s)
    if (path.size() >= 5 && path[0] == L'\\' && path[1] == L'\\' && path[2] != L'\\') {
        size_t serverEnd = path.find(L'\\', 2);
        if (serverEnd == std::wstring::npos || serverEnd == 2) return false;
        if (serverEnd + 1 >= path.size()) return false;
        if (path[serverEnd + 1] == L'\\') return false;
        return true;
    }

    return false;
}

#ifdef NDEBUG
#define UNLEAF_ASSERT_CANONICAL(path) ((void)0)
#else
#include <cassert>
#define UNLEAF_ASSERT_CANONICAL(path) \
    do { if (!unleaf::IsCanonicalPathImpl(path)) { \
        assert(false && "Non-canonical path passed to registry policy"); \
    } } while(0)
#endif

// Utility: Determine if entry looks like a path (contains \ or /)
// Classification only — validity is checked by IsValidTargetEntry.
inline bool IsPathEntry(const std::wstring& entry) {
    return entry.find(L'\\') != std::wstring::npos ||
           entry.find(L'/')  != std::wstring::npos;
}

// Utility: Extract filename portion from a path
// Returns substring after last \ or /; returns input unchanged if no separator found.
inline std::wstring ExtractFileName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return path;
    return path.substr(pos + 1);
}

// Validate a target entry that may be either a bare process name or an absolute path.
// Name rules: see IsValidProcessName
// Path rules: must be absolute (drive letter X:\ or UNC \\, including the \\?\, \\?\UNC\ and
//             \\.\ prefixes), no .., ends in .exe, <= MAX_PATH, passes IsIniSafeTargetKey;
//             after the prefix: no * ? " < > |, and ':' only right after a drive letter
//             (X:\, or X:/ after a \\?\ or \\.\ prefix, which CanonicalizePath accepts).
//             Non-ASCII characters are not restricted (unchanged).
inline bool IsValidTargetEntry(const std::wstring& entry) {
    if (!IsPathEntry(entry)) {
        return IsValidProcessName(entry);
    }

    // It contains \ or / — must be an absolute path
    if (entry.empty() || entry.length() > MAX_PATH) return false;

    auto isDriveAt = [&entry](size_t i) {
        return entry.size() >= i + 3 &&
               ((entry[i] >= L'A' && entry[i] <= L'Z') || (entry[i] >= L'a' && entry[i] <= L'z')) &&
               entry[i + 1] == L':' &&
               entry[i + 2] == L'\\';
    };
    bool isDrive = isDriveAt(0);
    bool isUNC   = (entry.size() >= 2 &&
                    entry[0] == L'\\' && entry[1] == L'\\');

    if (!isDrive && !isUNC) {
        // Relative path — explicitly rejected
        return false;
    }

    if (!IsIniSafeTargetKey(entry)) return false;

    // Where the checked part begins, and whether it may start with a drive ("X:\")
    size_t start = 0;
    bool driveAllowed = false;
    if (isDrive) {
        driveAllowed = true;
    } else if (entry.compare(0, 8, L"\\\\?\\UNC\\") == 0) {
        start = 8;
    } else if (entry.compare(0, 4, L"\\\\?\\") == 0 || entry.compare(0, 4, L"\\\\.\\") == 0) {
        start = 4;
        driveAllowed = true;
    } else {
        start = 2;   // \\server\share\...
    }

    // A drive at the start of the checked part: "X:\" or (after a prefix) "X:/"
    auto isDriveColon = [&](size_t i) {
        if (!driveAllowed || i != start + 1 || i + 1 >= entry.size()) return false;
        const wchar_t letter = entry[start];
        const bool isLetter = (letter >= L'A' && letter <= L'Z') || (letter >= L'a' && letter <= L'z');
        return isLetter && (entry[i + 1] == L'\\' || (start > 0 && entry[i + 1] == L'/'));
    };

    for (size_t i = start; i < entry.size(); ++i) {
        const wchar_t c = entry[i];
        if (c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|') {
            return false;
        }
        if (c == L':' && !isDriveColon(i)) {
            return false;
        }
    }

    // Forbid .. traversal
    if (entry.find(L"..") != std::wstring::npos) return false;

    // Must end with .exe (case-insensitive)
    if (entry.length() < 4) return false;
    std::wstring ext = entry.substr(entry.length() - 4);
    for (auto& ch : ext) ch = towlower(ch);
    return ext == L".exe";
}

} // namespace unleaf
