// UnLeaf - Registry Policy Manager Implementation (v6)
// Ownership records: UnLeaf records what it is about to change (and what was there) in the
// manifest before it touches the registry, restores only values it still owns, and drops a
// record only after the registry change has been flushed.
// Lock order: policyCs_ → manifestCs_ (code under policyCs_ never takes manifestCs_; the only
// nested use is SaveManifest taking policyCs_ briefly for its snapshot while holding manifestCs_).
// policyCs_ holds ZERO I/O.
//
// DESIGN CONTRACT:
// EngineCore guarantees canonicalized paths via CanonicalizePath().
// RegistryPolicyManager assumes canonical input.
// NormalizePath is defensive only and must not be relied upon for primary normalization.
//
// DO NOT:
// - Rely on NormalizePath as primary normalization
// - Pass raw/unresolved paths into RegistryPolicyManager

#include "registry_manager.h"
#include <algorithm>
#include <cassert>
#include <cwchar>

namespace unleaf {

// ====================================================================
// Legacy manifest line splitting
// ====================================================================

namespace {

// The comparison rule of the legacy manifest readers: only ASCII letters change case. Kept as
// it was so that a legacy line is split exactly as before (FoldCase would change which '='
// of a line with several is chosen).
std::wstring LegacyLower(const std::wstring& s) {
    std::wstring r = s;
    for (auto& ch : r) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + 32);
    }
    return r;
}

bool EndsWithExeAscii(const std::wstring& s) {
    if (s.size() < 4) return false;
    return LegacyLower(s.substr(s.size() - 4)) == L".exe";
}

} // namespace

bool SplitPowerThrottleManifestLine(const std::wstring& line,
                                    std::wstring& regPath, std::wstring& exeName) {
    // 1. Usually the recorded name is the path's own file name: "<dir>\<file>=<file>". The
    //    text after the last separator then reads "<file>=<file>", which has exactly one
    //    split into two equal halves, so this is exact even when the folder or the file name
    //    contains '='. (The name comes from the caller and can differ, e.g. for a symlink.)
    const size_t sep = line.find_last_of(L"\\/");
    if (sep != std::wstring::npos) {
        const std::wstring tail = line.substr(sep + 1);
        if (tail.size() >= 3 && tail.size() % 2 == 1) {
            const size_t half = tail.size() / 2;
            if (tail[half] == L'=' &&
                LegacyLower(tail.substr(0, half)) == LegacyLower(tail.substr(half + 1))) {
                regPath = line.substr(0, sep + 1 + half);
                exeName = tail.substr(half + 1);
                return true;
            }
        }
    }

    // 2. Anything else (the name is not the path's file name): split at the last '=', which
    //    is right whenever the name itself has no '='.
    const size_t eq = line.rfind(L'=');
    if (eq == std::wstring::npos || eq == 0 || eq + 1 >= line.size()) {
        return false;
    }
    regPath = line.substr(0, eq);
    exeName = line.substr(eq + 1);
    return true;
}

// ====================================================================
// Manifest format (pure functions)
// ====================================================================

namespace manifest {

namespace {

constexpr size_t kMaxLegacyLines = 1u << 20;

std::vector<std::wstring> SplitLines(const std::wstring& text) {
    std::vector<std::wstring> lines;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        lines.push_back(text.substr(start, end - start));
        if (end >= text.size()) break;
        start = end + 1;
    }
    return lines;
}

std::vector<std::wstring> SplitTabs(const std::wstring& line) {
    std::vector<std::wstring> fields;
    size_t start = 0;
    while (true) {
        const size_t tab = line.find(L'\t', start);
        if (tab == std::wstring::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    return fields;
}

bool ParseOriginal(const std::wstring& s, std::optional<DWORD>& out) {
    if (s == L"-") { out.reset(); return true; }
    if (s.empty() || s.size() > 10) return false;
    unsigned long long v = 0;
    for (wchar_t c : s) {
        if (c < L'0' || c > L'9') return false;
        v = v * 10 + static_cast<unsigned>(c - L'0');
    }
    if (v > 0xFFFFFFFFull) return false;
    out = static_cast<DWORD>(v);
    return true;
}

// "X:\..." or "\\server\..." (what CanonicalizePath produces)
bool LooksLikeAbsolutePath(const std::wstring& p) {
    if (p.size() >= 3 && p[1] == L':' && p[2] == L'\\' &&
        ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z'))) {
        return true;
    }
    return p.size() >= 5 && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'\\';
}

ParseResult Reject(const std::wstring& reason, size_t line) {
    ParseResult r;
    r.ok = false;
    r.reason = reason;
    r.line = line;
    return r;
}

ParseResult ParseCurrent(const std::string& bytes) {
    const std::string body = bytes.substr(3);   // after the BOM
    std::wstring text;
    if (!body.empty()) {
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          body.data(), static_cast<int>(body.size()), nullptr, 0);
        if (n <= 0) return Reject(L"not valid UTF-8", 0);
        text.resize(static_cast<size_t>(n));
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body.data(),
                                static_cast<int>(body.size()), text.data(), n) != n) {
            return Reject(L"not valid UTF-8", 0);
        }
    }

    // Every line the writer produces ends with a newline: a file that does not was cut off
    if (text.empty() || text.back() != L'\n') return Reject(L"the last line is not terminated", 0);

    ParseResult result;
    result.format = Format::Current;
    bool sawFormat = false;
    bool sawVersion = false;
    const std::vector<std::wstring> lines = SplitLines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::wstring line = lines[i];
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        const size_t lineNo = i + 1;
        if (line.empty() || line[0] == L';') continue;

        if (line == L"[Format]") { sawFormat = true; continue; }
        if (line.compare(0, 8, L"Version=") == 0) {
            if (!sawFormat) return Reject(L"Version before [Format]", lineNo);
            if (line != L"Version=2") return Reject(L"unsupported manifest version: " + line, lineNo);
            sawVersion = true;
            continue;
        }
        if (line.size() < 2 || (line[0] != L'I' && line[0] != L'T') || line[1] != L'\t') {
            return Reject(L"unknown line", lineNo);
        }
        if (!sawVersion) return Reject(L"entry before Version", lineNo);

        const std::vector<std::wstring> f = SplitTabs(line);
        if (f.size() != 4) return Reject(L"wrong number of fields", lineNo);

        if (!IsSerializableField(f[1]) || !IsSerializableField(f[3])) {
            return Reject(L"control character or invalid UTF-16 in a field", lineNo);
        }
        Entry e;
        e.exeName = FoldCase(f[1]);
        if (!ParseOriginal(f[2], e.original)) return Reject(L"bad original value", lineNo);
        if (line[0] == L'I') {
            e.kind = PolicyKind::IFEO;
            if (!IsValidIfeoKeyName(f[1])) return Reject(L"bad IFEO name", lineNo);
            if (f[3].size() != 1 || f[3][0] < L'0' || f[3][0] > L'3') {
                return Reject(L"bad created-key bits", lineNo);
            }
            e.createdKeys = static_cast<uint8_t>(f[3][0] - L'0');
        } else {
            e.kind = PolicyKind::POWER_THROTTLING;
            if (f[1].empty() || !LooksLikeAbsolutePath(f[3])) return Reject(L"bad name or path", lineNo);
            e.valueName = f[3];
        }
        result.entries.push_back(std::move(e));
    }
    if (!sawVersion) return Reject(L"missing [Format] Version=2", 0);
    result.ok = true;
    return result;
}

ParseResult ParseLegacy(const std::string& bytes) {
    // One byte = one character, as the legacy writer's readers did
    std::wstring text;
    text.reserve(bytes.size());
    for (unsigned char c : bytes) text.push_back(static_cast<wchar_t>(c));

    // The writer ended every line with a newline: a file that does not was cut off
    if (text.empty() || text.back() != L'\n') return Reject(L"the last line is not terminated", 0);

    ParseResult result;
    result.format = Format::Legacy;
    enum class Section { NONE, IFEO, PT, APPLIED } section = Section::NONE;
    bool sawIfeoHeader = false;
    bool sawPtHeader = false;
    bool sawAppliedHeader = false;

    const std::vector<std::wstring> lines = SplitLines(text);
    if (lines.size() > kMaxLegacyLines) return Reject(L"too many lines", 0);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::wstring line = lines[i];
        while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n' || line.back() == L' '))
            line.pop_back();
        const size_t lineNo = i + 1;
        if (line.empty()) continue;

        if (line == L"[IFEOPolicies]")          { section = Section::IFEO;    sawIfeoHeader = true;    continue; }
        if (line == L"[PowerThrottlePolicies]") { section = Section::PT;      sawPtHeader = true;      continue; }
        if (line == L"[AppliedPolicies]")       { section = Section::APPLIED; sawAppliedHeader = true; continue; }

        // A current-format marker without the BOM: a current file that lost its BOM
        if (line == L"[Format]" || line.compare(0, 8, L"Version=") == 0) {
            return Reject(L"current-format marker without the UTF-8 BOM", lineNo);
        }

        if (section == Section::IFEO) {
            // The legacy writer wrote exe names as they were, so a name can start with '[' or ';'
            // (e.g. "[helper].exe"). Those are names, not headers or comments, when they
            // look like one.
            if (line[0] == L'[' || line[0] == L';') {
                if (EndsWithExeAscii(line) && IsValidIfeoKeyName(line)) {
                    // a name
                } else if (line[0] == L';') {
                    continue;   // comment
                } else {
                    return Reject(L"unknown section header: " + line, lineNo);
                }
            }
            if (!IsValidIfeoKeyName(line)) return Reject(L"bad IFEO name", lineNo);
            Entry e;
            e.kind = PolicyKind::IFEO;
            e.exeName = FoldCase(line);
            result.entries.push_back(std::move(e));
            continue;
        }

        if (line[0] == L';') continue;   // comment
        if (line[0] == L'[') return Reject(L"unknown section header: " + line, lineNo);
        if (section == Section::NONE) return Reject(L"line outside any section", lineNo);

        if (section == Section::PT) {
            std::wstring regPath;
            std::wstring exeName;
            if (!SplitPowerThrottleManifestLine(line, regPath, exeName)) {
                return Reject(L"cannot split PowerThrottle line", lineNo);
            }
            if (!IsSerializableField(regPath) || !IsSerializableField(exeName)) {
                return Reject(L"control character in a PowerThrottle line", lineNo);
            }
            Entry e;
            e.kind = PolicyKind::POWER_THROTTLING;
            e.exeName = FoldCase(exeName);
            e.valueName = regPath;
            result.entries.push_back(std::move(e));
        } else {   // APPLIED: exeName=fullPath
            const size_t eq = line.find(L'=');
            if (eq == std::wstring::npos || eq == 0 || eq + 1 >= line.size()) {
                return Reject(L"bad [AppliedPolicies] line", lineNo);
            }
            const std::wstring exeName = line.substr(0, eq);
            const std::wstring fullPath = line.substr(eq + 1);
            if (!IsValidIfeoKeyName(exeName)) return Reject(L"bad IFEO name", lineNo);
            if (!IsSerializableField(fullPath)) return Reject(L"control character in a path", lineNo);
            Entry ifeo;
            ifeo.kind = PolicyKind::IFEO;
            ifeo.exeName = FoldCase(exeName);
            result.entries.push_back(std::move(ifeo));
            Entry pt;
            pt.kind = PolicyKind::POWER_THROTTLING;
            pt.exeName = FoldCase(exeName);
            pt.valueName = fullPath;
            result.entries.push_back(std::move(pt));
        }
    }
    // An empty file, or one cut off before its sections, is not a manifest this writer made
    if (!sawAppliedHeader && !(sawIfeoHeader && sawPtHeader)) {
        return Reject(L"the section headers are missing", 0);
    }
    result.ok = true;
    return result;
}

} // namespace

bool IsValidIfeoKeyName(const std::wstring& name) {
    if (name.empty() || name.size() > IFEO_MAX_KEY_NAME_CHARS) return false;
    for (wchar_t c : name) {
        if (c < 0x20 || c == L'\\') return false;
    }
    return true;
}

bool IsSerializableField(const std::wstring& field) {
    for (size_t i = 0; i < field.size(); ++i) {
        const wchar_t c = field[i];
        if (c < 0x20) return false;
        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 >= field.size() || field[i + 1] < 0xDC00 || field[i + 1] > 0xDFFF) return false;
            ++i;
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            return false;
        }
    }
    return true;
}

ParseResult Parse(const std::string& bytes) {
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF) {
        return ParseCurrent(bytes);
    }
    return ParseLegacy(bytes);
}

bool Serialize(const std::vector<Entry>& entries, std::string& out) {
    std::wstring text = L"; UnLeaf Registry Policy Manifest - Auto-managed. Do not edit.\n"
                        L"[Format]\nVersion=2\n";
    for (const Entry& e : entries) {
        if (!IsSerializableField(e.exeName) || !IsSerializableField(e.valueName)) return false;
        const std::wstring original = e.original ? std::to_wstring(*e.original) : std::wstring(L"-");
        if (e.kind == PolicyKind::IFEO) {
            if (!IsValidIfeoKeyName(e.exeName) || e.createdKeys > 3) return false;
            text += L"I\t" + e.exeName + L"\t" + original + L"\t" + std::to_wstring(e.createdKeys) + L"\n";
        } else {
            if (e.exeName.empty() || !LooksLikeAbsolutePath(e.valueName)) return false;
            text += L"T\t" + e.exeName + L"\t" + original + L"\t" + e.valueName + L"\n";
        }
    }

    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                      static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return false;
    std::string utf8(static_cast<size_t>(n), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                            utf8.data(), n, nullptr, nullptr) != n) {
        return false;
    }
    out = "\xEF\xBB\xBF" + utf8;
    return true;
}

std::wstring BuildProtectedSddl(const std::vector<std::wstring>& sids) {
    std::wstring sddl = L"D:P";
    for (const auto& sid : sids) {
        sddl += L"(A;;FA;;;" + sid + L")";
    }
    return sddl;
}

bool IsTrusted(const FileSecurityInfo& sec, const std::vector<std::wstring>& sids) {
    if (!sec.aclsSupported || !sec.valid || !sec.daclPresent || !sec.daclProtected) return false;
    if (std::find(sids.begin(), sids.end(), sec.ownerSid) == sids.end()) return false;
    if (sec.aces.size() != sids.size()) return false;

    std::set<std::wstring> seen;
    for (const FileAceInfo& ace : sec.aces) {
        if (ace.type != ACCESS_ALLOWED_ACE_TYPE || ace.flags != 0) return false;
        if ((ace.mask & FILE_ALL_ACCESS) != FILE_ALL_ACCESS) return false;
        if (std::find(sids.begin(), sids.end(), ace.sid) == sids.end()) return false;
        if (!seen.insert(ace.sid).second) return false;
    }
    return true;
}

bool IsTrustedOwner(const FileSecurityInfo& sec, const std::vector<std::wstring>& sids) {
    return sec.aclsSupported && sec.valid &&
           std::find(sids.begin(), sids.end(), sec.ownerSid) != sids.end();
}

std::wstring RefusalReason(const ParseResult& parsed, const FileSecurityInfo& security,
                           const FileSecurityInfo* program, bool aclOk,
                           const std::vector<std::wstring>& trustedSids) {
    if (!parsed.ok) {
        return parsed.reason + (parsed.line ? L" at line " + std::to_wstring(parsed.line) : std::wstring());
    }
    if (parsed.format == Format::Current) {
        if (!aclOk) {
            return L"current-format records are not used on a volume without ACLs";
        }
        if (!IsTrusted(security, trustedSids)) {
            return L"the owner or permissions are not those UnLeaf sets "
                   L"(owner and full control only for SYSTEM and Administrators)";
        }
        return L"";
    }
    // A legacy file carries no permissions of UnLeaf's own to check. What is checked: it is
    // not a file that an ordinary user created in its place, and nobody can write it who
    // could not also write the Service program in the same folder (it is no weaker a link
    // than the program that reads it). Volumes without ACLs have neither owner nor DACL.
    if (aclOk) {
        if (!IsTrustedOwner(security, trustedSids)) {
            return L"the owner is not SYSTEM or Administrators";
        }
        const std::set<std::wstring> trusted(trustedSids.begin(), trustedSids.end());
        std::wstring why;
        if (!NoWeakerThanProgram(security, program, trusted, &why)) {
            return why;
        }
    }
    return L"";
}

} // namespace manifest

// ====================================================================
// Registry value helpers (file-local)
// ====================================================================

namespace {

// The Win32 error of the last registry helper that failed on this thread (for the logs)
thread_local LONG t_lastRegError = ERROR_SUCCESS;

enum class ValueStatus { Absent, Dword, OtherType, Error };

struct ValueRead {
    ValueStatus status = ValueStatus::Error;
    DWORD value = 0;
};

ValueRead ReadValue(HKEY root, const std::wstring& keyPath, const std::wstring& valueName) {
    HKEY h = nullptr;
    LONG r = RegOpenKeyExW(root, keyPath.c_str(), 0, KEY_QUERY_VALUE, &h);
    if (r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND) return {ValueStatus::Absent, 0};
    if (r != ERROR_SUCCESS) { t_lastRegError = r; return {ValueStatus::Error, 0}; }

    DWORD type = 0;
    DWORD size = sizeof(DWORD);
    DWORD value = 0;
    r = RegQueryValueExW(h, valueName.c_str(), nullptr, &type,
                         reinterpret_cast<BYTE*>(&value), &size);
    RegCloseKey(h);
    if (r == ERROR_FILE_NOT_FOUND) return {ValueStatus::Absent, 0};
    if (r == ERROR_MORE_DATA) return {ValueStatus::OtherType, 0};
    if (r != ERROR_SUCCESS) { t_lastRegError = r; return {ValueStatus::Error, 0}; }
    if (type != REG_DWORD || size != sizeof(DWORD)) return {ValueStatus::OtherType, 0};
    return {ValueStatus::Dword, value};
}

bool WriteValue(HKEY root, const std::wstring& keyPath, const std::wstring& valueName, DWORD value) {
    HKEY h = nullptr;
    DWORD disposition = 0;
    LONG r = RegCreateKeyExW(root, keyPath.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                             KEY_SET_VALUE, nullptr, &h, &disposition);
    if (r != ERROR_SUCCESS) { t_lastRegError = r; return false; }
    r = RegSetValueExW(h, valueName.c_str(), 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&value), sizeof(DWORD));
    RegCloseKey(h);
    if (r != ERROR_SUCCESS) t_lastRegError = r;
    return r == ERROR_SUCCESS;
}

// True if the value is gone afterwards (it may not have existed)
bool DeleteValueIfPresent(HKEY root, const std::wstring& keyPath, const std::wstring& valueName) {
    HKEY h = nullptr;
    LONG r = RegOpenKeyExW(root, keyPath.c_str(), 0, KEY_SET_VALUE, &h);
    if (r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND) return true;
    if (r != ERROR_SUCCESS) { t_lastRegError = r; return false; }
    r = RegDeleteValueW(h, valueName.c_str());
    RegCloseKey(h);
    if (r != ERROR_SUCCESS && r != ERROR_FILE_NOT_FOUND) t_lastRegError = r;
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

bool KeyExists(HKEY root, const std::wstring& keyPath) {
    HKEY h = nullptr;
    const LONG r = RegOpenKeyExW(root, keyPath.c_str(), 0, KEY_READ, &h);
    if (r == ERROR_SUCCESS) {
        RegCloseKey(h);
        return true;
    }
    return !(r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND);   // access denied etc.: exists
}

enum class KeyContent { Absent, Empty, NotEmpty, Error };

KeyContent QueryKeyContent(HKEY root, const std::wstring& keyPath) {
    HKEY h = nullptr;
    LONG r = RegOpenKeyExW(root, keyPath.c_str(), 0, KEY_QUERY_VALUE, &h);
    if (r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND) return KeyContent::Absent;
    if (r != ERROR_SUCCESS) { t_lastRegError = r; return KeyContent::Error; }
    DWORD subKeys = 0;
    DWORD values = 0;
    r = RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, &subKeys, nullptr, nullptr,
                         &values, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(h);
    if (r != ERROR_SUCCESS) { t_lastRegError = r; return KeyContent::Error; }
    return (subKeys == 0 && values == 0) ? KeyContent::Empty : KeyContent::NotEmpty;
}

// Deletes the key only if it holds no values and no subkeys. True if it is gone afterwards.
bool DeleteKeyIfEmpty(HKEY root, const std::wstring& keyPath) {
    switch (QueryKeyContent(root, keyPath)) {
    case KeyContent::Absent:   return true;
    case KeyContent::NotEmpty: return true;    // somebody else's content: leave the key
    case KeyContent::Error:    return false;
    case KeyContent::Empty:    break;
    }
    const LONG r = RegDeleteKeyW(root, keyPath.c_str());
    if (r != ERROR_SUCCESS && r != ERROR_FILE_NOT_FOUND && r != ERROR_PATH_NOT_FOUND) t_lastRegError = r;
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND;
}

} // namespace

// ====================================================================
// Construction / Initialize
// ====================================================================

RegistryPolicyManager& RegistryPolicyManager::Instance() {
    static RegistryPolicyManager instance;
    return instance;
}

RegistryPolicyManager::RegistryPolicyManager()
    : initialized_(false) {
    trustedSids_ = { L"S-1-5-18", L"S-1-5-32-544" };   // SYSTEM, Administrators
}

RegistryPolicyManager::~RegistryPolicyManager() {
    // Drain any remaining pending removal nodes to avoid leaks
    PendingRemovalNode* node = pendingHead_.exchange(nullptr, std::memory_order_acquire);
    while (node) {
        PendingRemovalNode* next = node->next;
        delete node;
        node = next;
    }
}

bool RegistryPolicyManager::Initialize(const std::wstring& baseDir) {
    // Startup single-threaded — no lock needed
    baseDir_ = baseDir;
    manifestPath_ = baseDir + L"\\" + POLICY_MANIFEST_FILENAME;
    initialized_ = true;

    // File I/O — outside lock (single-threaded at startup)
    LoadManifest();

    // A legacy file is read once and then replaced by the protected current format, so from
    // here on its owner and permissions can be checked (best effort: it is read again anyway)
    if (loadedLegacy_ && manifestState_ == ManifestState::NORMAL) {
        bool hasEntries = false;
        {
            CSLockGuard lock(policyCs_);
            hasEntries = !ifeoMap_.empty() || !policyMap_.empty();
        }
        if (hasEntries && SaveManifest()) {
            LOG_INFO(L"[REGISTRY] Manifest converted to the current format");
        }
    }

    LOG_INFO(L"[REGISTRY] Policy manager initialized");
    return true;
}

// ====================================================================
// Manifest Persistence
// ====================================================================

void RegistryPolicyManager::LogManifestUnusable(const std::wstring& reason) {
    manifestState_ = ManifestState::UNUSABLE;
    if (unusableLogged_) return;
    unusableLogged_ = true;
    LOG_ERROR(L"[REGISTRY] Manifest cannot be used, registry policies are left unchanged (" + reason +
              L"). Check the owner and permissions or the contents of " + manifestPath_ +
              L"; if the file is not needed, delete it.");
}

void RegistryPolicyManager::LoadManifest() {
    // ★ Call outside policyCs_ (file I/O).
    //    Caller guarantees exclusivity:
    //    - Initialize: startup single-threaded
    //    - RemoveAllPolicies: separate process (Manager), Service not running
    {
        CSLockGuard lock(policyCs_);
        policyMap_.clear();
        ifeoMap_.clear();
    }
    loadedLegacy_ = false;

    const AclSupport acl = aclSupportOverride_ ? *aclSupportOverride_ : VolumeAclSupport(baseDir_);
    const bool aclOk = (acl != AclSupport::No);   // unknown: assume it can (saving then fails safely)
    manifestState_ = aclOk ? ManifestState::NORMAL : ManifestState::NO_ACL;
    if (!aclOk) {
        LOG_ALERT(L"[REGISTRY] The volume of " + baseDir_ +
                  L" keeps no access control lists (FAT32/exFAT): registry policies (IFEO / "
                  L"PowerThrottling) are not applied. Install UnLeaf on an NTFS volume to use them.");
    }

    std::string bytes;
    FileSecurityInfo security;
    DWORD err = ERROR_SUCCESS;
    ReadFileResult r = ReadFileResult::Retry;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt > 0) Sleep(100);
        r = ReadWholeFile(manifestPath_, MANIFEST_MAX_BYTES, bytes, &err, &security);
        if (r != ReadFileResult::Retry) break;
    }
    if (r == ReadFileResult::NotFound) {
        LOG_DEBUG(L"[REGISTRY] Manifest not found (normal)");
        return;
    }
    if (r != ReadFileResult::Ok) {
        LogManifestUnusable(L"cannot be read, error=" + std::to_wstring(err));
        return;
    }

    const manifest::ParseResult parsed = manifest::Parse(bytes);
    // A legacy file is compared with the Service program in the same folder
    FileSecurityInfo program;
    bool haveProgram = false;
    if (parsed.ok && parsed.format == manifest::Format::Legacy && aclOk) {
        haveProgram = ReadFileSecurityOf(baseDir_ + L"\\UnLeaf_Service.exe", program);
    }
    const std::wstring refusal = manifest::RefusalReason(parsed, security,
                                                         haveProgram ? &program : nullptr,
                                                         aclOk, trustedSids_);
    if (!refusal.empty()) {
        LogManifestUnusable(refusal);
        return;
    }
    if (parsed.format == manifest::Format::Legacy) {
        loadedLegacy_ = true;
    }

    size_t ifeoCount = 0;
    size_t ptCount = 0;
    {
        CSLockGuard lock(policyCs_);
        for (const manifest::Entry& e : parsed.entries) {
            PolicyEntry entry;
            entry.kind = e.kind;
            entry.state = PolicyState::UNCONFIRMED;
            entry.exeName = FoldCase(e.exeName);
            entry.valueName = e.valueName;
            entry.original = e.original;
            entry.createdKeys = e.createdKeys;
            if (e.kind == PolicyKind::IFEO) {
                if (ifeoMap_.emplace(entry.exeName, entry).second) ++ifeoCount;
            } else {
                if (policyMap_.emplace(NormalizePath(e.valueName), entry).second) ++ptCount;
            }
        }
    }
    if (ifeoCount > 0 || ptCount > 0) {
        wchar_t buf[128];
        _snwprintf_s(buf, _TRUNCATE, L"[REGISTRY] Manifest loaded: %zu IFEO + %zu PT entries",
                     ifeoCount, ptCount);
        LOG_INFO(buf);
    }
}

bool RegistryPolicyManager::SaveManifest() {
    if (manifestState_ != ManifestState::NORMAL) {
        return false;
    }

    CSLockGuard mlock(manifestCs_);

    // Snapshot under manifestCs_ so the save that is written last is the newest state
    std::vector<manifest::Entry> entries;
    {
        CSLockGuard lock(policyCs_);
        entries.reserve(ifeoMap_.size() + policyMap_.size());
        for (const auto& [name, e] : ifeoMap_) {
            manifest::Entry m;
            m.kind = PolicyKind::IFEO;
            m.exeName = e.exeName;
            m.original = e.original;
            m.createdKeys = e.createdKeys;
            entries.push_back(std::move(m));
        }
        for (const auto& [path, e] : policyMap_) {
            manifest::Entry m;
            m.kind = PolicyKind::POWER_THROTTLING;
            m.exeName = e.exeName;
            m.valueName = e.valueName;
            m.original = e.original;
            entries.push_back(std::move(m));
        }
    }

    if (entries.empty()) {
        return DeleteManifest();
    }

    std::string bytes;
    if (!manifest::Serialize(entries, bytes)) {
        LOG_ERROR(L"[REGISTRY] SaveManifest: an entry cannot be stored in the manifest");
        return false;
    }

    if (bytes.size() > MANIFEST_MAX_BYTES) {
        // What cannot be read back must not replace the file (nor lead to registry changes)
        const std::wstring msg = L"[REGISTRY] SaveManifest: the manifest would exceed the size limit";
        if (ShouldLogFailure()) { LOG_ERROR(msg); } else { LOG_DEBUG(msg); }
        return false;
    }

    DWORD err = ERROR_SUCCESS;
    const std::wstring sddl = manifest::BuildProtectedSddl(trustedSids_);
    if (WriteFileAtomically(manifestPath_, bytes, false, &err, sddl.c_str(), true) != AtomicWriteResult::Ok) {
        const std::wstring msg = L"[REGISTRY] SaveManifest: write failed (error=" + std::to_wstring(err) +
                                 L"): " + manifestPath_;
        if (ShouldLogFailure()) { LOG_ERROR(msg); } else { LOG_DEBUG(msg); }
        return false;
    }
    return true;
}

bool RegistryPolicyManager::DeleteManifest() {
    if (manifestState_ == ManifestState::UNUSABLE) {
        return false;   // never delete a file that was not understood
    }
    BOOL result = DeleteFileW(manifestPath_.c_str());
    if (result || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) {
        return true;
    }
    LOG_DEBUG(L"[REGISTRY] Failed to delete manifest");
    return false;
}

// ====================================================================
// Registry locations
// ====================================================================

std::wstring RegistryPolicyManager::IfeoParentPath(const std::wstring& name) const {
    return loc_.ifeoPath + L"\\" + name;
}

std::wstring RegistryPolicyManager::IfeoPerfPath(const std::wstring& name) const {
    return IfeoParentPath(name) + L"\\PerfOptions";
}

RegistryPolicyManager::ValueLoc RegistryPolicyManager::LocationOf(const PolicyEntry& e) const {
    if (e.kind == PolicyKind::IFEO) {
        return { IfeoPerfPath(e.exeName), L"CpuPriorityClass", IFEO_CPU_PRIORITY_HIGH };
    }
    return { loc_.ptPath, e.valueName, POWER_THROTTLING_OFF_VALUE };
}

bool RegistryPolicyManager::FlushHive(PolicyKind kind) const {
    const unsigned bit = (kind == PolicyKind::IFEO) ? 1u : 2u;
    if ((flushFailMask_ & bit) != 0) return false;   // test hook
    const std::wstring& path = (kind == PolicyKind::IFEO) ? loc_.ifeoFlushPath : loc_.ptFlushPath;
    HKEY h = nullptr;
    LONG r = RegOpenKeyExW(loc_.root, path.c_str(), 0, KEY_READ, &h);
    if (r != ERROR_SUCCESS) {
        LOG_DEBUG(L"[REGISTRY] Flush: cannot open " + path + L" (error=" + std::to_wstring(r) + L")");
        return false;
    }
    r = RegFlushKey(h);
    RegCloseKey(h);
    if (r != ERROR_SUCCESS) {
        LOG_DEBUG(L"[REGISTRY] Flush: RegFlushKey failed for " + path + L" (error=" + std::to_wstring(r) + L")");
    }
    return r == ERROR_SUCCESS;
}

// ====================================================================
// Lock-free Pending Removal Queue (Treiber Stack)
// ====================================================================

void RegistryPolicyManager::EnqueuePendingRemoval(PendingRemovalNode* node) {
    // §9.14-B: CAS-based size control — prevents temporary overshoot (unlike fetch_add+check).
    // pendingQueueSize_ は近似カウンタ。CAS 成功後に stack push が完了するまでの間、
    // size と実ノード数に瞬間的な乖離が発生しうる（Treiber stack の設計的特性）。
    // これは意図的な設計であり、DrainPendingRemovals による収束を前提とする。
    int32_t current = pendingQueueSize_.load(std::memory_order_relaxed);
    while (true) {
        if (current >= MAX_PENDING_QUEUE_SIZE) {
            pendingOverflowFlag_.store(true, std::memory_order_relaxed);
            LOG_ALERT(L"[PENDING] overflow — VerifyAndRepair triggered");
            delete node;
            return;
        }
        if (pendingQueueSize_.compare_exchange_weak(current, current + 1,
            std::memory_order_acquire, std::memory_order_relaxed)) {
            break;
        }
        // CAS 失敗 → current は最新値に更新済み、再試行
    }
    // lock-free Treiber stack push
    // Treiber ABA 非対策: 各ノードは new で生成・delete で破棄（再利用なし）のため ABA 問題は発生しない。
    // 将来 memory pool / freelist を導入する場合は hazard pointer 等の ABA 対策が必要。
    node->next = pendingHead_.load(std::memory_order_relaxed);
    while (!pendingHead_.compare_exchange_weak(node->next, node,
           std::memory_order_release, std::memory_order_relaxed)) {}
}

PendingRemovalNode* RegistryPolicyManager::StealAllPendingRemovals() {
    return pendingHead_.exchange(nullptr, std::memory_order_acquire);
}

// ====================================================================
// Policy Application
// ====================================================================

std::vector<bool> RegistryPolicyManager::ApplySides(const std::vector<SideRequest>& sides,
                                                    bool* changed) {
    struct Plan {
        bool decided = false;        // result known without (further) work
        bool ok = false;
        bool needSave = false;
        bool needWrite = false;
        bool installed = false;
        std::optional<PolicyEntry> previous;
        PolicyEntry record;
        ValueLoc loc;
    };

    std::vector<Plan> plans(sides.size());
    std::vector<bool> results(sides.size(), false);
    if (changed) *changed = false;
    if (manifestState_ != ManifestState::NORMAL) {
        return results;
    }

    auto mapFor = [this](PolicyKind kind) -> std::map<std::wstring, PolicyEntry>& {
        return kind == PolicyKind::IFEO ? ifeoMap_ : policyMap_;
    };

    // ── Phase A: decide what each side needs (reads only; policyCs_ ZERO I/O) ──
    for (size_t i = 0; i < sides.size(); ++i) {
        const SideRequest& req = sides[i];
        Plan& p = plans[i];

        std::optional<PolicyEntry> existing;
        bool busy = true;
        for (int attempt = 0; attempt < 4; ++attempt) {
            if (attempt > 0) Sleep(static_cast<DWORD>(1) << (attempt - 1));   // 1, 2, 4 ms (REQ-8)
            CSLockGuard lock(policyCs_);
            auto& map = mapFor(req.kind);
            auto it = map.find(req.mapKey);
            if (it == map.end()) { busy = false; break; }
            if (it->second.state == PolicyState::APPLYING) continue;
            existing = it->second;
            busy = false;
            break;
        }
        if (busy) {
            LOG_DEBUG(L"[REGISTRY] Apply: contention timeout: " + req.mapKey);
            p.decided = true;
            continue;
        }
        if (existing && existing->state == PolicyState::COMMITTED) {
            p.decided = true;
            p.ok = true;   // already applied
            continue;
        }

        PolicyEntry base;
        base.kind = req.kind;
        base.exeName = req.exeName;
        base.valueName = req.valueName;
        if (existing) base = *existing;
        p.loc = LocationOf(base);

        const ValueRead cur = ReadValue(loc_.root, p.loc.keyPath, p.loc.valueName);
        if (cur.status == ValueStatus::Error || cur.status == ValueStatus::OtherType) {
            const std::wstring msg = L"[REGISTRY] Apply: the current registry value cannot be read as a "
                                     L"DWORD, left untouched: " + p.loc.valueName;
            if (ShouldLogFailure()) { LOG_ALERT(msg); } else { LOG_DEBUG(msg); }
            p.decided = true;
            continue;
        }
        const bool curIsOwned = (cur.status == ValueStatus::Dword && cur.value == p.loc.owned);
        const std::optional<DWORD> curOriginal =
            (cur.status == ValueStatus::Dword) ? std::optional<DWORD>(cur.value) : std::nullopt;

        uint8_t missing = 0;
        if (req.kind == PolicyKind::IFEO && !(existing && curIsOwned)) {
            if (!KeyExists(loc_.root, IfeoPerfPath(req.exeName))) missing |= IFEO_CREATED_PERF_OPTIONS;
            if (!KeyExists(loc_.root, IfeoParentPath(req.exeName))) missing |= IFEO_CREATED_PARENT;
        }

        p.record = base;
        p.record.removeFailed = false;
        p.record.repairPending = false;
        if (existing) {
            p.previous = existing;
            if (curIsOwned) {
                // Recorded earlier and the value is there: nothing to record or write
                p.record.state = PolicyState::COMMITTED;
            } else {
                // The earlier write did not happen, or somebody changed the value since:
                // what is there now is the value to restore later.
                p.record.original = curOriginal;
                p.record.createdKeys = static_cast<uint8_t>(p.record.createdKeys | missing);
                p.record.state = PolicyState::APPLYING;
                p.needSave = (p.record.original != existing->original) ||
                             (p.record.createdKeys != existing->createdKeys);
                p.needWrite = true;
            }
        } else {
            p.record.original = curOriginal;
            p.record.createdKeys = (req.kind == PolicyKind::IFEO) ? missing : 0;
            p.record.state = PolicyState::APPLYING;
            p.needSave = true;
            p.needWrite = !curIsOwned;
        }
    }

    // ── Phase B: install the records in memory ──
    bool anySave = false;
    for (size_t i = 0; i < sides.size(); ++i) {
        Plan& p = plans[i];
        if (p.decided) continue;
        CSLockGuard lock(policyCs_);
        mapFor(sides[i].kind)[sides[i].mapKey] = p.record;
        stateVersion_.fetch_add(1, std::memory_order_release);
        p.installed = true;
        if (p.record.state == PolicyState::COMMITTED) {
            p.decided = true;
            p.ok = true;
            if (changed) *changed = true;
        }
        anySave = anySave || p.needSave;
    }

    // ── Phase C: record first — one manifest save for all sides ──
    if (anySave && !SaveManifest()) {
        if (ShouldLogFailure()) {
            LOG_ALERT(L"[REGISTRY] The manifest could not be saved: the registry is left untouched");
        }
        for (size_t i = 0; i < sides.size(); ++i) {
            Plan& p = plans[i];
            if (!p.installed || !p.needSave) continue;
            CSLockGuard lock(policyCs_);
            auto& map = mapFor(sides[i].kind);
            if (p.previous) map[sides[i].mapKey] = *p.previous; else map.erase(sides[i].mapKey);
            stateVersion_.fetch_add(1, std::memory_order_release);
            p.decided = true;
            p.ok = false;
        }
    }

    // ── Phase D: write the registry and verify the value (NO lock held — REQ-5) ──
    std::vector<RemovalTarget> toRevert;
    for (size_t i = 0; i < sides.size(); ++i) {
        Plan& p = plans[i];
        if (p.decided) continue;

        bool written = true;
        if (p.needWrite) {
            written = WriteValue(loc_.root, p.loc.keyPath, p.loc.valueName, p.loc.owned);
            if (written) {
                const ValueRead check = ReadValue(loc_.root, p.loc.keyPath, p.loc.valueName);
                written = (check.status == ValueStatus::Dword && check.value == p.loc.owned);
            }
        }
        if (written) {
            CSLockGuard lock(policyCs_);
            auto& map = mapFor(sides[i].kind);
            auto it = map.find(sides[i].mapKey);
            if (it != map.end() && it->second.state == PolicyState::APPLYING) {
                it->second.state = PolicyState::COMMITTED;
                stateVersion_.fetch_add(1, std::memory_order_release);
            }
            p.ok = true;
            if (changed) *changed = true;
        } else {
            LOG_DEBUG(L"[REGISTRY] Apply: write/verify failed: " + p.loc.valueName);
            {
                // No longer being applied: the removal below may take it
                CSLockGuard lock(policyCs_);
                auto& map = mapFor(sides[i].kind);
                auto it = map.find(sides[i].mapKey);
                if (it != map.end() && it->second.state == PolicyState::APPLYING) {
                    it->second.state = PolicyState::UNCONFIRMED;
                    stateVersion_.fetch_add(1, std::memory_order_release);
                }
            }
            toRevert.push_back({ sides[i].kind, sides[i].mapKey });
        }
        p.decided = true;
    }
    if (!toRevert.empty()) {
        // Put back whatever a half-finished write may have left, then drop the record
        RemoveEntries(toRevert);
    }

    for (size_t i = 0; i < sides.size(); ++i) results[i] = plans[i].ok;
    return results;
}

bool RegistryPolicyManager::ApplyPolicy(
    const std::wstring& exeName, const std::wstring& exeFullPath)
{
    const std::wstring lowerName = FoldCase(exeName);
    const std::wstring canonPath = CanonicalizePath(exeFullPath);

    UNLEAF_ASSERT_CANONICAL(canonPath);

    if (manifestState_ != ManifestState::NORMAL) {
        LOG_DEBUG(L"[REGISTRY] ApplyPolicy: skipped, registry policies are off: " + lowerName);
        return false;
    }

    // Everything recorded must be storable in the manifest and read back unchanged
    if (lowerName.empty() || !manifest::IsSerializableField(lowerName) ||
        !manifest::IsSerializableField(exeFullPath) || !manifest::LooksLikeAbsolutePath(exeFullPath)) {
        LOG_DEBUG(L"[REGISTRY] ApplyPolicy: skipped, cannot be recorded in the manifest: " + exeFullPath);
        return false;
    }

    std::vector<SideRequest> sides;
    sides.push_back({ PolicyKind::POWER_THROTTLING, canonPath, lowerName, exeFullPath });
    if (manifest::IsValidIfeoKeyName(lowerName)) {
        sides.push_back({ PolicyKind::IFEO, lowerName, lowerName, std::wstring() });
    } else {
        LOG_INFO(L"[REGISTRY] IFEO is not used for this name (not a usable registry key name): " + lowerName);
    }

    bool changed = false;
    const std::vector<bool> results = ApplySides(sides, &changed);
    const bool success = std::all_of(results.begin(), results.end(), [](bool b) { return b; });

    if (success && changed) {
        DrainPendingRemovals();
        LOG_INFO(L"[REGISTRY] Applied EcoQoS exclusion for " + lowerName);
    }
    return success;
}

// ====================================================================
// Proactive IFEO-only Policy (for name-based targets without known path)
// ====================================================================

bool RegistryPolicyManager::ApplyIFEOOnly(const std::wstring& exeName) {
    const std::wstring lowerName = FoldCase(exeName);

    if (manifestState_ != ManifestState::NORMAL) {
        LOG_DEBUG(L"[REGISTRY] ApplyIFEOOnly: skipped, registry policies are off: " + lowerName);
        return false;
    }
    if (!manifest::IsValidIfeoKeyName(lowerName)) {
        LOG_INFO(L"[REGISTRY] IFEO is not used for this name (not a usable registry key name): " + lowerName);
        return false;
    }
    if (!manifest::IsSerializableField(lowerName)) {
        LOG_DEBUG(L"[REGISTRY] ApplyIFEOOnly: skipped, cannot be recorded in the manifest: " + lowerName);
        return false;
    }

    bool changed = false;
    const std::vector<bool> results =
        ApplySides({ { PolicyKind::IFEO, lowerName, lowerName, std::wstring() } }, &changed);
    if (!results[0]) {
        LOG_DEBUG(L"[REGISTRY] ApplyIFEOOnly: write/verify failed: " + lowerName);
        return false;
    }
    if (changed) {
        LOG_INFO(L"[REGISTRY] IFEO policy applied (proactive): " + lowerName);
    }
    return true;
}

// ====================================================================
// Policy Removal
// ====================================================================

// Puts the registry back as it was before UnLeaf wrote: only a value that is still the one
// UnLeaf wrote is restored (or deleted), and only keys UnLeaf created are deleted, only when
// empty. True if nothing of UnLeaf's is left to undo.
bool RegistryPolicyManager::RevertEntry(const PolicyEntry& e) const {
    const ValueLoc loc = LocationOf(e);

    const ValueRead cur = ReadValue(loc_.root, loc.keyPath, loc.valueName);
    if (cur.status == ValueStatus::Error) {
        LOG_DEBUG(L"[REGISTRY] Revert: cannot read " + loc.valueName + L" (error=" +
                  std::to_wstring(t_lastRegError) + L")");
        return false;
    }
    if (cur.status == ValueStatus::Dword && cur.value == loc.owned) {
        const bool ok = e.original
            ? WriteValue(loc_.root, loc.keyPath, loc.valueName, *e.original)
            : DeleteValueIfPresent(loc_.root, loc.keyPath, loc.valueName);
        if (!ok) {
            LOG_DEBUG(L"[REGISTRY] Revert: cannot restore " + loc.valueName + L" (error=" +
                      std::to_wstring(t_lastRegError) + L")");
            return false;
        }
    }
    // Absent, another type or another value: somebody else's, not touched.

    if (e.kind == PolicyKind::IFEO) {
        // Also after an interrupted removal: clean up keys UnLeaf created that are empty now
        if ((e.createdKeys & IFEO_CREATED_PERF_OPTIONS) != 0 &&
            !DeleteKeyIfEmpty(loc_.root, IfeoPerfPath(e.exeName))) {
            LOG_DEBUG(L"[REGISTRY] Revert: cannot remove the PerfOptions key of " + e.exeName +
                      L" (error=" + std::to_wstring(t_lastRegError) + L")");
            return false;
        }
        if ((e.createdKeys & IFEO_CREATED_PARENT) != 0 &&
            !DeleteKeyIfEmpty(loc_.root, IfeoParentPath(e.exeName))) {
            LOG_DEBUG(L"[REGISTRY] Revert: cannot remove the key of " + e.exeName +
                      L" (error=" + std::to_wstring(t_lastRegError) + L")");
            return false;
        }
    }
    return true;
}

RegistryPolicyManager::RemovalSummary RegistryPolicyManager::RemoveEntries(
    const std::vector<RemovalTarget>& targets)
{
    RemovalSummary sum;
    if (targets.empty()) return sum;
    if (manifestState_ == ManifestState::UNUSABLE) {
        sum.failed = targets.size();
        return sum;
    }

    struct Item {
        RemovalTarget target;
        PolicyEntry snapshot;
        bool reverted = false;
    };
    std::vector<Item> items;

    // Snapshot (policyCs_ — ZERO I/O)
    {
        CSLockGuard lock(policyCs_);
        for (const auto& t : targets) {
            auto& map = (t.kind == PolicyKind::IFEO) ? ifeoMap_ : policyMap_;
            auto it = map.find(t.mapKey);
            if (it == map.end()) continue;
            if (it->second.state == PolicyState::APPLYING) {
                ++sum.failed;   // being applied by another call; leave it
                continue;
            }
            items.push_back({ t, it->second, false });
        }
    }
    if (items.empty()) return sum;

    // Registry changes (NO lock held)
    bool needIfeoFlush = false;
    bool needPtFlush = false;
    for (auto& item : items) {
        item.reverted = RevertEntry(item.snapshot);
        if (item.reverted) {
            (item.snapshot.kind == PolicyKind::IFEO ? needIfeoFlush : needPtFlush) = true;
        }
    }

    // A record may only go once the change it describes is on disk: flush the hives first,
    // also when nothing had to be written (a retry after an earlier failure).
    const bool ifeoFlushOk = !needIfeoFlush || FlushHive(PolicyKind::IFEO);
    const bool ptFlushOk = !needPtFlush || FlushHive(PolicyKind::POWER_THROTTLING);

    {
        CSLockGuard lock(policyCs_);
        for (const auto& item : items) {
            auto& map = (item.target.kind == PolicyKind::IFEO) ? ifeoMap_ : policyMap_;
            auto it = map.find(item.target.mapKey);
            if (it == map.end()) continue;
            const bool flushed = (item.target.kind == PolicyKind::IFEO) ? ifeoFlushOk : ptFlushOk;
            if (item.reverted && flushed) {
                map.erase(it);
                if (item.target.kind == PolicyKind::IFEO) ++sum.removedIfeo; else ++sum.removedPt;
            } else {
                it->second.state = PolicyState::UNCONFIRMED;
                it->second.removeFailed = true;
                ++sum.failed;
            }
        }
        stateVersion_.fetch_add(1, std::memory_order_release);
    }

    // Persist: drop the file when nothing is left, otherwise rewrite it
    bool empty = false;
    {
        CSLockGuard lock(policyCs_);
        empty = ifeoMap_.empty() && policyMap_.empty();
    }
    if (empty) {
        if (!DeleteManifest()) {
            sum.manifestFailed = true;
            LOG_ERROR(L"[REGISTRY] The manifest could not be deleted: " + manifestPath_);
        }
    } else if (manifestState_ == ManifestState::NORMAL) {
        if (!SaveManifest()) {
            sum.manifestFailed = true;
            LOG_ERROR(L"[REGISTRY] The manifest could not be saved after removing entries");
        }
    }
    // NO_ACL with records left: the file stays as it is and is tried again next time

    if (sum.failed > 0) {
        wchar_t buf[160];
        _snwprintf_s(buf, _TRUNCATE,
                     L"[REGISTRY] %zu record(s) could not be removed and are kept to try again",
                     sum.failed);
        LOG_ALERT(buf);
    }
    return sum;
}

std::vector<RegistryPolicyManager::RemovalTarget> RegistryPolicyManager::AllTargets() const {
    std::vector<RemovalTarget> targets;
    CSLockGuard lock(policyCs_);
    for (const auto& [name, e] : ifeoMap_) targets.push_back({ PolicyKind::IFEO, name });
    for (const auto& [path, e] : policyMap_) targets.push_back({ PolicyKind::POWER_THROTTLING, path });
    return targets;
}

// ====================================================================
// Proactive Reconciliation: remove stale entries not in config
// ====================================================================

void RegistryPolicyManager::ReconcileWithConfig(
    const std::set<std::wstring>& desiredNames,
    const std::set<std::wstring>& desiredPaths,
    const std::set<std::wstring>& desiredNameTargets)
{
    constexpr int MAX_RECONCILE_RETRIES = 2;

    for (int attempt = 0; attempt <= MAX_RECONCILE_RETRIES; ++attempt) {
        // Phase 1: Identify stale entries (policyCs_ — ZERO I/O)
        uint64_t snapshotVersion;
        std::vector<RemovalTarget> stale;
        {
            CSLockGuard lock(policyCs_);
            snapshotVersion = stateVersion_.load(std::memory_order_acquire);

            // Stale PT: path not desired, and no name-only target covers the exe name (a name
            // target applies to every path of that name). The file name of another path target
            // does not keep this path's record.
            for (const auto& [path, entry] : policyMap_) {
                if (entry.state == PolicyState::APPLYING) continue;
                if (desiredPaths.count(path) > 0) continue;
                if (desiredNameTargets.count(entry.exeName) > 0) continue;
                stale.push_back({ PolicyKind::POWER_THROTTLING, path });
            }

            // Stale IFEO: name not desired and not used by any desired path entry
            for (const auto& [name, entry] : ifeoMap_) {
                if (entry.state == PolicyState::APPLYING) continue;
                if (desiredNames.count(name) > 0) continue;
                bool referencedByPath = false;
                for (const auto& [path, pt] : policyMap_) {
                    if (pt.exeName == name && desiredPaths.count(path) > 0) {
                        referencedByPath = true;
                        break;
                    }
                }
                if (!referencedByPath) stale.push_back({ PolicyKind::IFEO, name });
            }
        }

        if (stale.empty()) return;

        // Race check: if stateVersion_ changed since Phase 1, ApplyPolicy may have
        // added entries that our stale list would incorrectly remove
        if (stateVersion_.load(std::memory_order_acquire) != snapshotVersion) {
            if (attempt < MAX_RECONCILE_RETRIES) continue;  // retry from Phase 1
            LOG_DEBUG(L"[REGISTRY] ReconcileWithConfig: stateVersion changed, aborting reconciliation");
            return;
        }

        const RemovalSummary sum = RemoveEntries(stale);
        if (sum.removedIfeo + sum.removedPt > 0) {
            wchar_t buf[128];
            _snwprintf_s(buf, _TRUNCATE, L"[REGISTRY] Reconciled: removed %zu IFEO + %zu PT stale entries",
                         sum.removedIfeo, sum.removedPt);
            LOG_INFO(buf);
        }
        return;
    }
}

// ====================================================================
// Policy Removal (single entry / queue)
// ====================================================================

void RegistryPolicyManager::RemoveSinglePolicy(
    const std::wstring& exeName, const std::wstring& fullPath)
{
    RemoveSinglePolicyInternal(exeName, fullPath, 0);
}

void RegistryPolicyManager::RemoveSinglePolicyInternal(
    const std::wstring& exeName, const std::wstring& fullPath,
    uint8_t reenqueueCount)
{
    const std::wstring lowerName = FoldCase(exeName);
    const std::wstring normalizedPath = CanonicalizePath(fullPath);
    std::vector<RemovalTarget> targets;
    bool deferred = false;

    // Phase 1: decide (policyCs_ — ZERO I/O)
    {
        CSLockGuard lock(policyCs_);

        auto it = policyMap_.find(normalizedPath);
        if (it == policyMap_.end()) return;  // Already removed

        if (it->second.state == PolicyState::APPLYING) {
            // Cannot remove while Apply is in progress — defer
            if (reenqueueCount >= 3) {
                LOG_ALERT(L"[REGISTRY] RemoveSinglePolicyInternal: re-enqueue limit, dropped: " + normalizedPath);
                return;  // VerifyAndRepair will catch this
            }
            deferred = true;
        } else {
            targets.push_back({ PolicyKind::POWER_THROTTLING, normalizedPath });
            // The IFEO entry goes with the last PT entry that uses the name
            bool otherUser = false;
            for (const auto& [path, pt] : policyMap_) {
                if (path != normalizedPath && pt.exeName == lowerName) { otherUser = true; break; }
            }
            if (!otherUser && ifeoMap_.count(lowerName) > 0) {
                targets.push_back({ PolicyKind::IFEO, lowerName });
            }
        }
    }
    // policyCs_ released here

    if (deferred) {
        auto* node = new PendingRemovalNode{exeName, fullPath,
                                             static_cast<uint8_t>(reenqueueCount + 1), nullptr};
        EnqueuePendingRemoval(node);
        LOG_DEBUG(L"[REGISTRY] RemoveSinglePolicyInternal: deferred: " + fullPath);
        return;
    }

    RemoveEntries(targets);
}

void RegistryPolicyManager::DrainPendingRemovals() {
    // §9.14-B: RAII NodeGuard + no re-enqueue (stale entries expire via VerifyAndRepair 30min).
    // Re-enqueue loop was the primary linear growth source — abolished here.
    static constexpr int MAX_PER_CALL = 128;

    PendingRemovalNode* batch = StealAllPendingRemovals();
    if (!batch) return;

    // Reverse linked list for FIFO order
    PendingRemovalNode* cur = nullptr;
    while (batch) {
        PendingRemovalNode* next = batch->next;
        batch->next = cur;
        cur = batch;
        batch = next;
    }

    int count = 0;
    while (cur) {
        PendingRemovalNode* next = cur->next;
        {
            // 明示ブロック: NodeGuard の destructor がブロック末尾で確定的に発火。
            // cur はこのブロック内でのみ有効。ブロック末尾で delete される。
            // ブロック外の `cur = next` は delete 完了後に実行されるため use-after-free なし。
            struct NodeGuard {
                std::atomic<int32_t>& queueSize;
                PendingRemovalNode*   node;
                ~NodeGuard() noexcept {
                    int32_t old = queueSize.fetch_sub(1, std::memory_order_relaxed);
                    assert(old > 0 && "[PENDING] size underflow");
                    if (old <= 0) queueSize.store(0, std::memory_order_relaxed);
                    delete node;
                }
            } guard{pendingQueueSize_, cur};

            if (count < MAX_PER_CALL) {
                RemoveSinglePolicyInternal(cur->exeName, cur->fullPath, cur->reenqueueCount);
                count++;
            }
            // count >= MAX_PER_CALL: skip processing but NodeGuard still deletes + decrements
        } // ← ~NodeGuard(): fetch_sub + delete がここで確定実行
        cur = next;
    }
}

void RegistryPolicyManager::CleanupAllPolicies() {
    // ★ Called after Stop() joins engineControlThread_.
    //    No concurrent ApplyPolicy possible.

    if (manifestState_ == ManifestState::UNUSABLE) {
        return;   // nothing was loaded, and the file is not ours to touch
    }

    const std::vector<RemovalTarget> targets = AllTargets();
    if (targets.empty()) {
        DeleteManifest();
        return;
    }

    const RemovalSummary sum = RemoveEntries(targets);
    DrainPendingRemovals();

    wchar_t buf[128];
    _snwprintf_s(buf, _TRUNCATE, L"[REGISTRY] Cleanup complete (%zu IFEO + %zu PT removed)",
                 sum.removedIfeo, sum.removedPt);
    LOG_INFO(buf);
}

bool RegistryPolicyManager::RemoveAllPolicies() {
    // ★ Called from Manager process. Service not running.
    // Fully idempotent by design: starts from what the manifest says, not from memory.

    LoadManifest();
    if (manifestState_ == ManifestState::UNUSABLE) {
        return false;
    }

    const std::vector<RemovalTarget> targets = AllTargets();
    if (targets.empty()) {
        return DeleteManifest();
    }

    const RemovalSummary sum = RemoveEntries(targets);
    if (sum.removedIfeo + sum.removedPt > 0) {
        wchar_t buf[128];
        _snwprintf_s(buf, _TRUNCATE, L"[REGISTRY] All policies removed (%zu IFEO + %zu PT)",
                     sum.removedIfeo, sum.removedPt);
        LOG_INFO(buf);
    }
    // The old records stay in the file if it could not be rewritten or deleted: not done yet
    return sum.failed == 0 && !sum.manifestFailed && AllTargets().empty();
}

// Records again and writes again an entry whose value is gone. True if it is applied again.
bool RegistryPolicyManager::RepairEntry(const std::wstring& mapKey, const PolicyEntry& e) {
    auto& map = (e.kind == PolicyKind::IFEO) ? ifeoMap_ : policyMap_;
    {
        // The old record no longer describes what is there (the original value may be gone, keys
        // may have to be created again): record again first, as for a new apply.
        CSLockGuard lock(policyCs_);
        auto it = map.find(mapKey);
        if (it == map.end()) return false;
        if (it->second.state == PolicyState::COMMITTED) {
            it->second.state = PolicyState::UNCONFIRMED;
            stateVersion_.fetch_add(1, std::memory_order_release);
        } else if (it->second.state != PolicyState::UNCONFIRMED) {
            return false;   // being applied by another call
        }
    }
    const std::vector<bool> r = ApplySides({ { e.kind, mapKey, e.exeName, e.valueName } }, nullptr);
    if (!r.empty() && r[0]) return true;

    // Not done (e.g. the manifest could not be saved this time). The entry stays recorded but is
    // no longer reported as applied, so the engine applies it again when it sees the process;
    // the next round of VerifyAndRepair tries it as well.
    CSLockGuard lock(policyCs_);
    auto it = map.find(mapKey);
    if (it != map.end() && it->second.state == PolicyState::UNCONFIRMED && !it->second.removeFailed) {
        it->second.repairPending = true;
    }
    return false;
}

void RegistryPolicyManager::VerifyAndRepair() {
    // REQ-6: CAS single-execution guard
    bool expected = false;
    if (!verifyRunning_.compare_exchange_strong(expected, true)) return;

    // RAII guard: always reset verifyRunning_
    struct VerifyGuard {
        std::atomic<bool>& flag;
        VerifyGuard(std::atomic<bool>& f) : flag(f) {}
        ~VerifyGuard() { flag.store(false, std::memory_order_release); }
    } guard(verifyRunning_);

    if (manifestState_ != ManifestState::NORMAL) return;

    // Phase 1: Snapshot (policyCs_ — ZERO I/O)
    struct Candidate {
        std::wstring mapKey;
        PolicyEntry entry;
    };
    std::vector<Candidate> committed;
    std::vector<Candidate> repairPending;   // a repair that could not be done in an earlier round
    std::vector<RemovalTarget> retryRemoval;
    std::set<std::wstring> missingIfeo;
    {
        CSLockGuard lock(policyCs_);
        auto collect = [&](const std::wstring& key, const PolicyEntry& e) {
            if (e.state == PolicyState::COMMITTED) committed.push_back({ key, e });
            if (e.state == PolicyState::UNCONFIRMED && e.repairPending && !e.removeFailed) {
                repairPending.push_back({ key, e });
            }
            if (e.removeFailed && e.state != PolicyState::APPLYING) {
                retryRemoval.push_back({ e.kind, key });
            }
        };
        for (const auto& [name, e] : ifeoMap_) collect(name, e);
        for (const auto& [path, e] : policyMap_) {
            collect(path, e);
            // A path that is applied without its IFEO half (a part-way failure)
            if (e.state == PolicyState::COMMITTED && manifest::IsValidIfeoKeyName(e.exeName) &&
                ifeoMap_.count(e.exeName) == 0) {
                missingIfeo.insert(e.exeName);
            }
        }
    }

    // Phase 2: Registry verify + repair (NO lock held)
    size_t repaired = 0;
    size_t ifeoChecked = 0;
    size_t ptChecked = 0;
    for (const auto& c : committed) {
        const PolicyEntry& e = c.entry;
        const ValueLoc loc = LocationOf(e);
        (e.kind == PolicyKind::IFEO ? ifeoChecked : ptChecked)++;
        // Repair only a value that is gone; a different value is somebody else's decision
        if (ReadValue(loc_.root, loc.keyPath, loc.valueName).status != ValueStatus::Absent) continue;

        LOG_ALERT(std::wstring(L"[REGISTRY] VerifyAndRepair: ") +
                  (e.kind == PolicyKind::IFEO ? L"IFEO" : L"PT") +
                  L" missing, re-applying: " + (e.kind == PolicyKind::IFEO ? e.exeName : e.valueName));
        if (RepairEntry(c.mapKey, e)) repaired++;
    }
    for (const auto& c : repairPending) {
        if (RepairEntry(c.mapKey, c.entry)) repaired++;
    }
    for (const auto& name : missingIfeo) {
        if (ApplyIFEOOnly(name)) repaired++;
    }
    if (!retryRemoval.empty()) {
        RemoveEntries(retryRemoval);
    }

    wchar_t buf[128];
    _snwprintf_s(buf, _TRUNCATE, L"[REGISTRY] VerifyAndRepair: checked %zu IFEO + %zu PT, repaired %zu",
                 ifeoChecked, ptChecked, repaired);
    LOG_INFO(buf);

    DrainPendingRemovals();
}

// ====================================================================
// Queries
// ====================================================================

bool RegistryPolicyManager::IsPolicyValid(const std::wstring& canonPath) const {
    const std::wstring normalized = CanonicalizePath(canonPath);
    PolicyEntry pt;
    bool ifeoNeeded = false;
    {
        CSLockGuard lock(policyCs_);
        auto it = policyMap_.find(normalized);
        if (it == policyMap_.end() || it->second.state != PolicyState::COMMITTED) return false;
        pt = it->second;
        if (manifest::IsValidIfeoKeyName(pt.exeName)) {
            auto ifeo = ifeoMap_.find(pt.exeName);
            if (ifeo == ifeoMap_.end() || ifeo->second.state != PolicyState::COMMITTED) return false;
            ifeoNeeded = true;
        }
    }
    const ValueLoc ptLoc = LocationOf(pt);
    const ValueRead ptRead = ReadValue(loc_.root, ptLoc.keyPath, ptLoc.valueName);
    if (ptRead.status != ValueStatus::Dword || ptRead.value != ptLoc.owned) return false;
    if (!ifeoNeeded) return true;

    PolicyEntry ifeo;
    ifeo.kind = PolicyKind::IFEO;
    ifeo.exeName = pt.exeName;
    const ValueLoc loc = LocationOf(ifeo);
    const ValueRead read = ReadValue(loc_.root, loc.keyPath, loc.valueName);
    return read.status == ValueStatus::Dword && read.value == loc.owned;
}

bool RegistryPolicyManager::HasPolicy(const std::wstring& canonPath) const {
    const std::wstring normalized = CanonicalizePath(canonPath);
    CSLockGuard lock(policyCs_);
    auto it = policyMap_.find(normalized);
    if (it == policyMap_.end() || it->second.state != PolicyState::COMMITTED) return false;
    if (!manifest::IsValidIfeoKeyName(it->second.exeName)) return true;   // IFEO does not apply
    auto ifeo = ifeoMap_.find(it->second.exeName);
    return ifeo != ifeoMap_.end() && ifeo->second.state == PolicyState::COMMITTED;
}

bool RegistryPolicyManager::IsPolicyApplied(const std::wstring& exeName) const {
    CSLockGuard lock(policyCs_);
    auto it = ifeoMap_.find(FoldCase(exeName));
    return it != ifeoMap_.end() && it->second.state == PolicyState::COMMITTED;
}

std::vector<std::wstring> RegistryPolicyManager::GetAppliedPolicies() const {
    CSLockGuard lock(policyCs_);
    std::vector<std::wstring> result;
    result.reserve(ifeoMap_.size());
    for (const auto& [name, e] : ifeoMap_) {
        if (e.state == PolicyState::COMMITTED) result.push_back(name);
    }
    return result;
}

} // namespace unleaf
