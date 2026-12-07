// UnLeaf - Configuration Manager Implementation
// INI-based configuration with JSON migration support

#include "config.h"
#include "file_utils.h"
#include "logger.h"
#include "win_string_utils.h"
#include <sddl.h>
#include <nlohmann/json.hpp>
#include <sstream>
#include <filesystem>
#include <algorithm>

namespace fs = std::filesystem;

namespace unleaf {

namespace {

constexpr size_t kMaxConfigBytes      = 1048576;  // 1 MB
constexpr DWORD  kSaveLockTimeoutMs   = 2000;
constexpr int    kInitReadRetries     = 20;       // x kReadRetryDelayMs = 2 s
constexpr int    kPersistReadRetries  = 5;
constexpr DWORD  kReadRetryDelayMs    = 100;

void StripUtf8Bom(std::string& content) {
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.erase(0, 3);
    }
}

bool HasUtf8Bom(const std::string& content) {
    return content.size() >= 3 &&
           static_cast<unsigned char>(content[0]) == 0xEF &&
           static_cast<unsigned char>(content[1]) == 0xBB &&
           static_cast<unsigned char>(content[2]) == 0xBF;
}

// UnLeaf.ini is UTF-8 (or plain ASCII). A file saved as UTF-16/UTF-32 (e.g. "Unicode" in an
// editor) parses as an empty configuration, so it is treated as unreadable instead.
bool IsUnsupportedEncoding(const std::string& content) {
    if (content.size() >= 2) {
        const unsigned char b0 = static_cast<unsigned char>(content[0]);
        const unsigned char b1 = static_cast<unsigned char>(content[1]);
        if ((b0 == 0xFF && b1 == 0xFE) || (b0 == 0xFE && b1 == 0xFF)) return true;
    }
    return content.find('\0') != std::string::npos;
}

// Same trimming as the INI parser applies to every line
std::string TrimIniLine(const std::string& line) {
    const size_t start = line.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return std::string();
    const size_t end = line.find_last_not_of(" \t\r\n");
    return line.substr(start, end - start + 1);
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(::tolower(c)); });
    return s;
}

bool IsTruthy(const std::string& value) {
    const std::string v = ToLowerAscii(value);
    return v == "1" || v == "true" || v == "yes" || v == "on";
}

std::wstring ErrorSuffix(DWORD err) {
    return L" (error=" + std::to_wstring(err) + L")";
}

ReadFileResult ReadWithRetry(const std::wstring& path, int retries, std::string& out, DWORD& err,
                             FileSecurityInfo* security = nullptr) {
    ReadFileResult r = ReadWholeFile(path, kMaxConfigBytes, out, &err, security);
    for (int i = 0; r == ReadFileResult::Retry && i < retries; ++i) {
        Sleep(kReadRetryDelayMs);
        r = ReadWholeFile(path, kMaxConfigBytes, out, &err, security);
    }
    return r;
}

// FNV-1a, 64 bit: tells whether the file still holds the bytes this process last read or wrote
// (a change check, not a defence against tampering: the trust check covers who may write it)
uint64_t Fnv1a64(const std::string& bytes) {
    uint64_t h = 14695981039346656037ULL;
    for (const char c : bytes) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

constexpr wchar_t kUntrustedFix[] =
    L" - check its permissions: only accounts that can also change UnLeaf_Service.exe may write it";

// Inter-process lock serializing UnLeaf's own writers of UnLeaf.ini (Manager and Service).
// Only SYSTEM and Administrators may open the mutex; the handle asks for the minimum rights.
class ConfigSaveLock {
public:
    ConfigSaveLock(const std::wstring& name, DWORD timeoutMs) {
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1, &sd, nullptr)) {
            error_ = GetLastError();
            return;
        }
        SECURITY_ATTRIBUTES sa = { sizeof(sa), sd, FALSE };
        handle_ = CreateMutexExW(&sa, name.c_str(), 0, SYNCHRONIZE | MUTEX_MODIFY_STATE);
        if (!handle_) error_ = GetLastError();
        LocalFree(sd);
        if (!handle_) return;

        const DWORD wait = WaitForSingleObject(handle_, timeoutMs);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
            acquired_ = true;   // abandoned: the previous holder died; its write was atomic
        } else {
            error_ = (wait == WAIT_TIMEOUT) ? static_cast<DWORD>(WAIT_TIMEOUT) : GetLastError();
        }
    }

    ~ConfigSaveLock() {
        if (acquired_) ReleaseMutex(handle_);
        if (handle_) CloseHandle(handle_);
    }

    ConfigSaveLock(const ConfigSaveLock&) = delete;
    ConfigSaveLock& operator=(const ConfigSaveLock&) = delete;

    bool  Acquired() const { return acquired_; }
    DWORD Error()    const { return error_; }

private:
    HANDLE handle_   = nullptr;
    bool   acquired_ = false;
    DWORD  error_    = ERROR_SUCCESS;
};

} // anonymous namespace

UnLeafConfig& UnLeafConfig::Instance() {
    static UnLeafConfig instance;
    return instance;
}

UnLeafConfig::UnLeafConfig()
    : logLevel_(LogLevel::LOG_INFO)
    , logEnabled_(true)
    , crashDumpEnabled_(false)
    , lastModTime_(0)
    , saveBlock_(SaveBlock::None)
    , saveBlockLine_(0)
    , saveBlockError_(0)
    , readFailureLogged_(false)
    , reloadPending_(false)
    , saveMutexName_(L"Global\\UnLeafConfigSave")
    , trustCheck_(TrustCheck::GuardWrites)
    , lastContentHash_(0)
    , haveContentHash_(false)
    , untrustedLogged_(false)
    , settingsFromUntrusted_(false) {
}

bool UnLeafConfig::Initialize(const std::wstring& baseDir, TrustCheck trust) {
    CSLockGuard lock(cs_);

    try {
        configPath_ = baseDir + L"\\" + CONFIG_FILENAME;
        programPath_ = baseDir + L"\\UnLeaf_Service.exe";
        trustCheck_ = trust;

        // A second round only happens when another UnLeaf process created the INI between
        // our read and our own create-only write; we then read theirs.
        for (int round = 0; round < 2; ++round) {
            ConfigLoadResult r = LoadFromDisk();
            for (int i = 0; r == ConfigLoadResult::Retry && i < kInitReadRetries; ++i) {
                Sleep(kReadRetryDelayMs);
                r = LoadFromDisk();
            }
            if (r == ConfigLoadResult::Ok) {
                return true;
            }
            if (r != ConfigLoadResult::NotFound) {
                // Exists but unreadable: never create, migrate, or save over it.
                // A Failed read already recorded the specific reason; keep it.
                if (r == ConfigLoadResult::Retry) {
                    BlockSaving(SaveBlock::Busy);
                } else if (saveBlock_ == SaveBlock::None) {
                    BlockSaving(SaveBlock::Unreadable);
                }
                LOG_ERROR(L"Config: Cannot read " + configPath_ + L" (" + DescribeSaveBlockLocked() +
                          L") - saving is disabled until the file can be read");
                return false;
            }

            // No INI yet: migrate the legacy JSON file, or create a default INI.
            const MigrationResult migration = MigrateFromJson(baseDir);
            if (migration == MigrationResult::Migrated) {
                return true;
            }
            if (migration == MigrationResult::Failed) {
                BlockSaving(SaveBlock::MigrationFailed);
                return false;
            }
            if (migration == MigrationResult::IniAppeared) {
                continue;
            }

            bool alreadyExists = false;
            if (CreateDefaultFile(alreadyExists)) {
                return true;
            }
            if (!alreadyExists) {
                return false;
            }
        }

        LOG_ERROR(L"Config: " + configPath_ + L" kept changing during initialization");
        return false;
    }
    catch (const std::exception& e) {
        LOG_ERROR(std::wstring(L"Config: Initialize error - ") + unleaf::Utf8ToWide(e.what()));
        return false;
    }
    catch (...) {
        LOG_ERROR(L"Config: Initialize error - unknown exception");
        return false;
    }
}

bool UnLeafConfig::CreateDefaultFile(bool& alreadyExists) {
    alreadyExists = false;
    ApplySettings(ParsedSettings{});

    DWORD err = ERROR_SUCCESS;
    const std::string bytes = SerializeIni();
    const AtomicWriteResult r = WriteIni(configPath_, bytes, /*createOnly=*/true, err);
    if (r == AtomicWriteResult::Ok) {
        lastModTime_ = GetFileModTime();
        reloadPending_ = false;
        lastContentHash_ = Fnv1a64(bytes);
        haveContentHash_ = true;
        settingsFromUntrusted_ = false;
        AllowSaving();
        return true;
    }
    if (r == AtomicWriteResult::AlreadyExists) {
        alreadyExists = true;
        return false;
    }
    LOG_ERROR(L"Config: Failed to create " + configPath_ + ErrorSuffix(err));
    return false;
}

UnLeafConfig::MigrationResult UnLeafConfig::MigrateFromJson(const std::wstring& baseDir) {
    const std::wstring oldPath = baseDir + L"\\" + CONFIG_FILENAME_OLD;

    std::string content;
    DWORD err = ERROR_SUCCESS;
    FileSecurityInfo security;
    const ReadFileResult rr = ReadWithRetry(oldPath, kInitReadRetries, content, err, &security);
    if (rr == ReadFileResult::NotFound) {
        return MigrationResult::NoLegacyFile;
    }
    if (rr != ReadFileResult::Ok) {
        LOG_ERROR(L"Config: Cannot read legacy " + oldPath + ErrorSuffix(err) +
                  L" - migration aborted, file kept");
        return MigrationResult::Failed;
    }
    // Its content would become the INI's: not from a file weaker than the Service program
    std::wstring why;
    if (!IsTrustedFile(security, /*newFile=*/false, why)) {
        LOG_ERROR(L"Config: Legacy " + oldPath + L" is not migrated: " + why + kUntrustedFix +
                  L" (file kept)");
        return MigrationResult::Failed;
    }

    std::vector<TargetProcess> targets;
    if (!ParseJsonTargets(content, targets)) {
        LOG_ERROR(L"Config: Legacy " + oldPath + L" looks incomplete or malformed - "
                  L"migration aborted, file kept. Fix or remove it to continue.");
        return MigrationResult::Failed;
    }

    ParsedSettings settings;
    settings.targets = std::move(targets);
    ApplySettings(std::move(settings));

    // The legacy file is never deleted: if this write does not survive (power loss) or the
    // checks above missed a defect, the original data is still there.
    const std::string bytes = SerializeIni();
    const AtomicWriteResult r = WriteIni(configPath_, bytes, /*createOnly=*/true, err);
    if (r == AtomicWriteResult::AlreadyExists) {
        return MigrationResult::IniAppeared;
    }
    if (r != AtomicWriteResult::Ok) {
        ApplySettings(ParsedSettings{});
        LOG_ERROR(L"Config: Migration could not write " + configPath_ + ErrorSuffix(err) +
                  L" - legacy file kept");
        return MigrationResult::Failed;
    }

    lastModTime_ = GetFileModTime();
    reloadPending_ = false;
    lastContentHash_ = Fnv1a64(bytes);
    haveContentHash_ = true;
    settingsFromUntrusted_ = false;
    AllowSaving();
    LOG_INFO(L"Config: Migrated from JSON to INI format (" +
             std::to_wstring(targets_.size()) + L" targets, legacy file kept)");
    return MigrationResult::Migrated;
}

ConfigLoadResult UnLeafConfig::Reload() {
    CSLockGuard lock(cs_);

    try {
        return LoadFromDisk();
    }
    catch (const std::exception& e) {
        BlockSaving(SaveBlock::Unreadable);
        LOG_ERROR(std::wstring(L"Config: Load error - ") + unleaf::Utf8ToWide(e.what()));
        return ConfigLoadResult::Failed;
    }
    catch (...) {
        BlockSaving(SaveBlock::Unreadable);
        LOG_ERROR(L"Config: Load error - unknown exception");
        return ConfigLoadResult::Failed;
    }
}

ConfigLoadResult UnLeafConfig::LoadFromDisk() {
    // Timestamp before reading: a write landing after this point shows up as a new change
    // on the next check instead of being marked as already loaded.
    // Only Ok and NotFound record the timestamp. After Retry or Failed, reloadPending_ makes
    // the next check read again even if the timestamp is unchanged (permissions fixed, or a
    // good copy restored with its original timestamp).
    const uint64_t modTime = GetFileModTime();

    std::string content;
    DWORD err = ERROR_SUCCESS;
    FileSecurityInfo security;
    switch (ReadWholeFile(configPath_, kMaxConfigBytes, content, &err, &security)) {
        case ReadFileResult::NotFound:
            lastModTime_ = modTime;
            reloadPending_ = false;
            return ConfigLoadResult::NotFound;

        case ReadFileResult::Retry:
            // Being written by another process: the next check retries.
            reloadPending_ = true;
            return ConfigLoadResult::Retry;

        case ReadFileResult::Failed:
            reloadPending_ = true;
            BlockSaving(SaveBlock::Unreadable, 0, err);
            if (!readFailureLogged_) {
                readFailureLogged_ = true;
                LOG_ERROR(L"Config: Cannot read " + configPath_ + ErrorSuffix(err) +
                          L" - keeping previous settings; saving is disabled");
            }
            return ConfigLoadResult::Failed;

        case ReadFileResult::Ok:
            break;
    }

    // Owner and DACL of the very file read. The Service does not use a file that someone who
    // cannot change the Service program can write; the Manager shows it but does not write it.
    std::wstring untrustedWhy;
    const bool trusted = IsTrustedFile(security, /*newFile=*/false, untrustedWhy);
    if (!trusted) {
        if (!untrustedLogged_) {
            untrustedLogged_ = true;
            LOG_ERROR(L"Config: " + configPath_ + L" is not used: " + untrustedWhy + kUntrustedFix +
                      (trustCheck_ == TrustCheck::Enforce ? L" (keeping previous settings)"
                                                          : L" (saving is disabled)"));
        }
        if (trustCheck_ == TrustCheck::Enforce) {
            // As for an unreadable file: fixed permissions do not change the timestamp
            reloadPending_ = true;
            BlockSaving(SaveBlock::Untrusted);
            return ConfigLoadResult::Failed;
        }
    } else if (untrustedLogged_) {
        untrustedLogged_ = false;
        LOG_INFO(L"Config: " + configPath_ + L" permissions are acceptable again");
    }

    if (IsUnsupportedEncoding(content)) {
        reloadPending_ = true;
        BlockSaving(SaveBlock::NotUtf8Text);
        if (!readFailureLogged_) {
            readFailureLogged_ = true;
            LOG_ERROR(L"Config: " + configPath_ + L" is not UTF-8 text (saved as UTF-16?) - "
                      L"keeping previous settings; saving is disabled");
        }
        return ConfigLoadResult::Failed;
    }

    ParsedSettings parsed;
    if (!ParseIniInto(content, parsed)) {
        reloadPending_ = true;
        BlockSaving(SaveBlock::Unreadable, 0, ERROR_INVALID_DATA);
        return ConfigLoadResult::Failed;
    }

    const int badHeaderLine = FindMalformedSectionHeader(content);
    const int badUtf8Line   = FindInvalidUtf8Line(content);
    ApplySettings(std::move(parsed));
    lastModTime_ = modTime;
    reloadPending_ = false;
    readFailureLogged_ = false;
    lastContentHash_ = Fnv1a64(content);
    haveContentHash_ = true;
    settingsFromUntrusted_ = !trusted;   // the Manager (GuardWrites) shows such a file

    // In both cases the settings are applied as before (existing setups keep working), but a
    // full save would lose content (lines the parser could not place, or the original bytes of
    // a non-UTF-8 line such as a Shift_JIS path), so saving stays off until the file is fixed.
    if (badHeaderLine > 0) {
        BlockSaving(SaveBlock::MalformedHeader, badHeaderLine);
        LOG_ERROR(L"Config: Malformed section header at line " + std::to_wstring(badHeaderLine) +
                  L" (missing ']') - saving is disabled until the file is fixed");
    } else if (badUtf8Line > 0) {
        BlockSaving(SaveBlock::InvalidUtf8Line, badUtf8Line);
        LOG_ERROR(L"Config: Line " + std::to_wstring(badUtf8Line) +
                  L" is not valid UTF-8 - saving is disabled until the file is saved as UTF-8");
    } else if (!trusted) {
        // The Manager (GuardWrites): Save() checks the file again and saves once it is fixed.
        // No reloadPending_: reading the same content again every check would only redraw.
        BlockSaving(SaveBlock::Untrusted);
    } else {
        if (saveBlock_ != SaveBlock::None) {
            LOG_INFO(L"Config: File read successfully - saving re-enabled");
        }
        AllowSaving();
    }

    if (changeCallback_) {
        changeCallback_();
    }
    return ConfigLoadResult::Ok;
}

bool UnLeafConfig::Save() {
    CSLockGuard lock(cs_);

    try {
        // Untrusted is checked again below on the file as it is now
        if (saveBlock_ != SaveBlock::None && saveBlock_ != SaveBlock::Untrusted) {
            LOG_ALERT(L"Config: Save skipped - " + configPath_ + L": " + DescribeSaveBlockLocked() +
                      L" (fix the file to re-enable saving)");
            return false;
        }
        if (configPath_.empty()) {
            return false;
        }

        const std::string iniContent = SerializeIni();

        ConfigSaveLock saveLock(saveMutexName_, kSaveLockTimeoutMs);
        if (!saveLock.Acquired()) {
            LOG_ERROR(L"Config: Save failed - save lock unavailable" + ErrorSuffix(saveLock.Error()));
            return false;
        }

        // The file as it is now, under the save lock: replaced only when it still holds what this
        // process last read or wrote, and is no weaker than the Service program. A file that is
        // gone is written anew (as before).
        DWORD err = ERROR_SUCCESS;
        std::string current;
        FileSecurityInfo security;
        const ReadFileResult rr = ReadWithRetry(configPath_, kPersistReadRetries, current, err, &security);
        if (rr == ReadFileResult::Ok) {
            std::wstring why;
            if (!IsTrustedFile(security, /*newFile=*/false, why)) {
                BlockSaving(SaveBlock::Untrusted);
                LOG_ALERT(L"Config: Save skipped - " + configPath_ + L" is not written: " + why + kUntrustedFix);
                return false;
            }
            if (!haveContentHash_ || Fnv1a64(current) != lastContentHash_) {
                reloadPending_ = true;   // read it at the next check
                LOG_ALERT(L"Config: Save skipped - " + configPath_ +
                          L" changed after it was read; it is read again (make the change again)");
                return false;
            }
            settingsFromUntrusted_ = false;   // the same bytes, in a file that is no weaker now
        } else if (rr == ReadFileResult::NotFound) {
            // Settings shown from a refused file never become a new INI
            if (settingsFromUntrusted_) {
                BlockSaving(SaveBlock::Untrusted);
                LOG_ALERT(L"Config: Save skipped - " + configPath_ + L" is gone, and the settings "
                          L"shown came from a file that was not used" + kUntrustedFix);
                return false;
            }
        } else {
            reloadPending_ = true;
            LOG_ERROR(L"Config: Save failed - cannot read " + configPath_ + L" to check it" + ErrorSuffix(err));
            return false;
        }
        if (saveBlock_ == SaveBlock::Untrusted) {
            LOG_INFO(L"Config: " + configPath_ + L" permissions are acceptable again - saving re-enabled");
            untrustedLogged_ = false;
            AllowSaving();
        }

        const AtomicWriteResult wr = WriteIni(configPath_, iniContent, /*createOnly=*/false, err);
        if (wr != AtomicWriteResult::Ok) {
            LOG_ERROR(L"Config: Save failed - " + configPath_ + ErrorSuffix(err));
            return false;
        }

        lastModTime_ = GetFileModTime();
        reloadPending_ = false;   // the file now holds exactly the in-memory settings
        lastContentHash_ = Fnv1a64(iniContent);
        haveContentHash_ = true;
        return true;
    }
    catch (const std::exception& e) {
        LOG_ERROR(std::wstring(L"Config: Save error - ") + unleaf::Utf8ToWide(e.what()));
        return false;
    }
    catch (...) {
        LOG_ERROR(L"Config: Save error - unknown exception");
        return false;
    }
}

bool UnLeafConfig::IsSaveAllowed() const {
    CSLockGuard lock(cs_);
    return saveBlock_ == SaveBlock::None;
}

std::wstring UnLeafConfig::DescribeSaveBlock() const {
    CSLockGuard lock(cs_);
    return DescribeSaveBlockLocked();
}

void UnLeafConfig::BlockSaving(SaveBlock reason, int line, DWORD error) {
    saveBlock_      = reason;
    saveBlockLine_  = line;
    saveBlockError_ = error;
}

void UnLeafConfig::AllowSaving() {
    BlockSaving(SaveBlock::None);
}

std::wstring UnLeafConfig::DescribeSaveBlockLocked() const {
    switch (saveBlock_) {
        case SaveBlock::None:
            return std::wstring();
        case SaveBlock::Unreadable:
            return saveBlockError_ != 0
                ? L"the file could not be read" + ErrorSuffix(saveBlockError_)
                : std::wstring(L"the file could not be read");
        case SaveBlock::Busy:
            return L"the file was being written by another process";
        case SaveBlock::NotUtf8Text:
            return L"the file is not UTF-8 text (saved as UTF-16?)";
        case SaveBlock::MalformedHeader:
            return L"malformed section header at line " + std::to_wstring(saveBlockLine_) +
                   L" (missing ']')";
        case SaveBlock::InvalidUtf8Line:
            return L"line " + std::to_wstring(saveBlockLine_) + L" is not valid UTF-8";
        case SaveBlock::MigrationFailed:
            return L"the legacy " + std::wstring(CONFIG_FILENAME_OLD) + L" could not be migrated";
        case SaveBlock::Untrusted:
            return L"the file can be written by an account that cannot change the Service program "
                   L"(check its permissions)";
    }
    return std::wstring();
}

bool UnLeafConfig::PersistLogEnabled(bool enabled) {
    std::wstring path;
    std::wstring mutexName;
    {
        CSLockGuard lock(cs_);
        path = configPath_;
        mutexName = saveMutexName_;
    }
    if (path.empty()) {
        return false;
    }

    try {
        ConfigSaveLock saveLock(mutexName, kSaveLockTimeoutMs);
        if (!saveLock.Acquired()) {
            LOG_ERROR(L"Config: LogEnabled not saved - save lock unavailable" +
                      ErrorSuffix(saveLock.Error()));
            return false;
        }

        std::string content;
        DWORD err = ERROR_SUCCESS;
        FileSecurityInfo security;
        if (ReadWithRetry(path, kPersistReadRetries, content, err, &security) != ReadFileResult::Ok) {
            LOG_ERROR(L"Config: LogEnabled not saved - cannot read " + path + ErrorSuffix(err));
            return false;
        }
        // Never rewrite a file weaker than the Service program (the rewrite would carry its
        // content into a file this process owns)
        std::wstring why;
        if (!IsTrustedFile(security, /*newFile=*/false, why)) {
            LOG_ALERT(L"Config: LogEnabled not saved - " + path + L" is not written: " + why + kUntrustedFix);
            return false;
        }
        if (IsUnsupportedEncoding(content)) {
            LOG_ERROR(L"Config: LogEnabled not saved - " + path + L" is not UTF-8 text");
            return false;
        }

        const int badHeaderLine = FindMalformedSectionHeader(content);
        if (badHeaderLine > 0) {
            LOG_ERROR(L"Config: LogEnabled not saved - malformed section header at line " +
                      std::to_wstring(badHeaderLine));
            return false;
        }
        const int badUtf8Line = FindInvalidUtf8Line(content);
        if (badUtf8Line > 0) {
            LOG_ERROR(L"Config: LogEnabled not saved - line " + std::to_wstring(badUtf8Line) +
                      L" is not valid UTF-8");
            return false;
        }

        const std::string patched = PatchLogEnabled(content, enabled);
        if (patched == content) {
            return true;   // already on disk (normally saved by the Manager just before)
        }

        if (WriteIni(path, patched, /*createOnly=*/false, err) != AtomicWriteResult::Ok) {
            LOG_ERROR(L"Config: LogEnabled not saved - " + path + ErrorSuffix(err));
            return false;
        }
        {
            CSLockGuard lock(cs_);
            if (path == configPath_) {
                lastContentHash_ = Fnv1a64(patched);
                haveContentHash_ = true;
            }
        }
        return true;
    }
    catch (const std::exception& e) {
        LOG_ERROR(std::wstring(L"Config: LogEnabled save error - ") + unleaf::Utf8ToWide(e.what()));
        return false;
    }
    catch (...) {
        LOG_ERROR(L"Config: LogEnabled save error - unknown exception");
        return false;
    }
}

int UnLeafConfig::FindMalformedSectionHeader(const std::string& contentIn) {
    std::string content = contentIn;
    StripUtf8Bom(content);

    std::istringstream stream(content);
    std::string line;
    int lineNo = 0;
    while (std::getline(stream, line)) {
        ++lineNo;
        const std::string t = TrimIniLine(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t[0] == '[' && t.back() != ']') return lineNo;
    }
    return 0;
}

int UnLeafConfig::FindInvalidUtf8Line(const std::string& contentIn) {
    std::string content = contentIn;
    StripUtf8Bom(content);

    std::istringstream stream(content);
    std::string line;
    int lineNo = 0;
    while (std::getline(stream, line)) {
        ++lineNo;
        const std::string t = TrimIniLine(line);
        // Comments are skipped: a full save never writes them back in any encoding.
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, t.data(),
                                static_cast<int>(t.size()), nullptr, 0) == 0) {
            return lineNo;
        }
    }
    return 0;
}

std::string UnLeafConfig::PatchLogEnabled(const std::string& content, bool enabled) {
    struct Line {
        std::string text;  // without the line terminator
        std::string eol;   // "\r\n", "\n", or "" (last line)
    };

    const size_t bodyStart = HasUtf8Bom(content) ? 3 : 0;
    std::vector<Line> lines;
    for (size_t pos = bodyStart; pos < content.size();) {
        const size_t nl = content.find('\n', pos);
        if (nl == std::string::npos) {
            lines.push_back({ content.substr(pos), std::string() });
            break;
        }
        size_t textEnd = nl;
        if (textEnd > pos && content[textEnd - 1] == '\r') --textEnd;
        lines.push_back({ content.substr(pos, textEnd - pos), content.substr(textEnd, nl + 1 - textEnd) });
        pos = nl + 1;
    }
    const std::string defaultEol = (content.find("\r\n") != std::string::npos) ? "\r\n" : "\n";
    const char* value = enabled ? "1" : "0";

    // Same rules as ParseIniInto: trimmed lines, ';'/'#' comments, "[...]" headers, and
    // case-insensitive section and key names. Every LogEnabled line in every [Logging]
    // section is updated, so whichever definition the parser ends up using has the value.
    std::string section;
    bool found = false;
    int firstLoggingHeader = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string t = TrimIniLine(lines[i].text);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;

        if (t[0] == '[' && t.back() == ']') {
            section = ToLowerAscii(t.substr(1, t.size() - 2));
            if (section == "logging" && firstLoggingHeader < 0) {
                firstLoggingHeader = static_cast<int>(i);
            }
            continue;
        }
        if (section != "logging") continue;

        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = t.substr(0, eq);
        const size_t keyEnd = key.find_last_not_of(" \t");
        if (keyEnd != std::string::npos) key = key.substr(0, keyEnd + 1);
        if (ToLowerAscii(key) != "logenabled") continue;

        found = true;
        std::string current = t.substr(eq + 1);
        const size_t valStart = current.find_first_not_of(" \t");
        current = (valStart == std::string::npos) ? std::string() : current.substr(valStart);
        if (IsTruthy(current) == enabled) continue;   // already right: leave the bytes alone

        // Keep everything up to '=' and the blanks after it; replace only the value.
        std::string& text = lines[i].text;
        size_t valuePos = text.find('=') + 1;
        while (valuePos < text.size() && (text[valuePos] == ' ' || text[valuePos] == '\t')) {
            ++valuePos;
        }
        text = text.substr(0, valuePos) + value;
    }

    if (!found) {
        const std::string keyLine = std::string("LogEnabled=") + value;
        if (firstLoggingHeader >= 0) {
            const size_t at = static_cast<size_t>(firstLoggingHeader);
            if (lines[at].eol.empty()) lines[at].eol = defaultEol;
            const std::string eol = lines[at].eol;
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(at) + 1, Line{ keyLine, eol });
        } else {
            if (!lines.empty() && lines.back().eol.empty()) lines.back().eol = defaultEol;
            lines.push_back({ "[Logging]", defaultEol });
            lines.push_back({ keyLine, defaultEol });
        }
    }

    std::string out = content.substr(0, bodyStart);
    for (const auto& line : lines) {
        out += line.text;
        out += line.eol;
    }
    return out;
}

void UnLeafConfig::ApplySettings(ParsedSettings&& settings) {
    targets_            = std::move(settings.targets);
    logLevel_           = settings.logLevel;
    logEnabled_         = settings.logEnabled;
    crashDumpEnabled_   = settings.crashDumpEnabled;
    managerWindowState_ = settings.managerWindowState;
    logColumnOrder_     = settings.logColumnOrder;
    managerLanguage_    = std::move(settings.managerLanguage);
    managerTheme_       = std::move(settings.managerTheme);
}

bool UnLeafConfig::ParseIni(const std::string& content) {
    ParsedSettings parsed;
    if (!ParseIniInto(content, parsed)) {
        return false;
    }
    ApplySettings(std::move(parsed));
    return true;
}

// INI Parser
bool UnLeafConfig::ParseIniInto(const std::string& contentIn, ParsedSettings& out) {
    try {
        std::string content = contentIn;
        StripUtf8Bom(content);

        out = ParsedSettings{};

        std::istringstream stream(content);
        std::string line;
        std::string currentSection;

        while (std::getline(stream, line)) {
            // Trim whitespace
            size_t start = line.find_first_not_of(" \t\r\n");
            if (start == std::string::npos) continue;
            size_t end = line.find_last_not_of(" \t\r\n");
            line = line.substr(start, end - start + 1);

            // Skip empty lines and comments
            if (line.empty() || line[0] == ';' || line[0] == '#') {
                continue;
            }

            // Section header
            if (line[0] == '[' && line.back() == ']') {
                currentSection = line.substr(1, line.size() - 2);
                // Convert to lowercase for comparison
                std::transform(currentSection.begin(), currentSection.end(),
                              currentSection.begin(),
                              [](unsigned char c) { return static_cast<char>(::tolower(c)); });

                // Warn on unknown sections
                if (currentSection != "targets" && currentSection != "logging" && currentSection != "manager") {
                    // Convert section name to wide string for logging
                    std::wstring wideSection(currentSection.begin(), currentSection.end());
                    LOG_ALERT(L"Config: Unknown section ignored: [" + wideSection + L"]");
                }
                continue;
            }

            // Key=Value pair
            size_t eqPos = line.find('=');
            if (eqPos == std::string::npos) continue;

            std::string key = line.substr(0, eqPos);
            std::string value = line.substr(eqPos + 1);

            // Trim key and value
            size_t keyEnd = key.find_last_not_of(" \t");
            if (keyEnd != std::string::npos) key = key.substr(0, keyEnd + 1);
            size_t valStart = value.find_first_not_of(" \t");
            if (valStart != std::string::npos) value = value.substr(valStart);

            if (currentSection == "targets") {
                // key = process name, value = 1 (enabled) or 0 (disabled)
                bool enabled = (value == "1" || value == "true");

                // Convert to wide string. Bytes that are not valid UTF-8 (e.g. a Shift_JIS
                // path) are not turned into U+FFFD and applied: such a target is skipped.
                // (Saving is blocked for that file as well, so its bytes are kept.)
                int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, key.c_str(),
                                               static_cast<int>(key.size()), nullptr, 0);
                if (size <= 0 && !key.empty()) {
                    LOG_ALERT(L"Config: Target that is not valid UTF-8 ignored");
                    continue;
                }
                std::wstring wideName(size, L'\0');
                if (size > 0) {
                    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, key.c_str(),
                                       static_cast<int>(key.size()), &wideName[0], size);
                }

                // Validate entry (name or absolute path)
                if (!IsValidTargetEntry(wideName)) {
                    LOG_ALERT(L"Config: Invalid target ignored: " + wideName);
                    continue;
                }
                // For path entries, check the filename portion against critical list
                std::wstring checkName = IsPathEntry(wideName) ? ExtractFileName(wideName) : wideName;
                if (IsCriticalProcess(checkName)) {
                    LOG_ALERT(L"Config: Critical process blocked: " + wideName);
                    continue;
                }

                out.targets.emplace_back(wideName, enabled);
            }
            else if (currentSection == "logging") {
                std::string lowerKey = key;
                std::transform(lowerKey.begin(), lowerKey.end(), lowerKey.begin(),
                              [](unsigned char c) { return static_cast<char>(::tolower(c)); });

                if (lowerKey == "loglevel") {
                    std::string lowerValue = value;
                    std::transform(lowerValue.begin(), lowerValue.end(), lowerValue.begin(),
                                  [](unsigned char c) { return static_cast<char>(::toupper(c)); });

                    if (lowerValue == "ERROR") {
                        out.logLevel = LogLevel::LOG_ERROR;
                    } else if (lowerValue == "ALERT") {
                        out.logLevel = LogLevel::LOG_ALERT;
                    } else if (lowerValue == "INFO") {
                        out.logLevel = LogLevel::LOG_INFO;
                    } else if (lowerValue == "DEBUG") {
                        out.logLevel = LogLevel::LOG_DEBUG;
                    } else {
                        // Warn on invalid LogLevel value
                        std::wstring wideValue(value.begin(), value.end());
                        LOG_ALERT(L"Config: Invalid LogLevel ignored (using INFO): " + wideValue);
                    }
                }
                else if (lowerKey == "logenabled") {
                    out.logEnabled = IsTruthy(value);
                }
                else if (lowerKey == "crashdump") {
                    out.crashDumpEnabled = IsTruthy(value);
                }
                else {
                    // Warn on unknown keys in [Logging]
                    std::wstring wideKey(key.begin(), key.end());
                    LOG_DEBUG(L"Config: Unknown key in [Logging]: " + wideKey);
                }
            }
            else if (currentSection == "manager") {
                try {
                    if      (key == "WindowX")          out.managerWindowState.x         = std::stoi(value);
                    else if (key == "WindowY")          out.managerWindowState.y         = std::stoi(value);
                    else if (key == "WindowWidth")      out.managerWindowState.width     = std::stoi(value);
                    else if (key == "WindowHeight")     out.managerWindowState.height    = std::stoi(value);
                    else if (key == "Maximized")        out.managerWindowState.maximized = (value == "1");
                    else if (key == "LogColumnOrder0")  out.logColumnOrder.order[0]      = std::stoi(value);
                    else if (key == "LogColumnOrder1")  out.logColumnOrder.order[1]      = std::stoi(value);
                    else if (key == "LogColumnOrder2")  out.logColumnOrder.order[2]      = std::stoi(value);
                    else {
                        // "Language" and "Theme" are matched case-insensitively on both key and
                        // value (the [Manager] settings realistically hand-edited).
                        // WindowX/Maximized/LogColumnOrderN above stay case-sensitive,
                        // unchanged from their existing behavior.
                        std::string lowerKeyMgr = key;
                        std::transform(lowerKeyMgr.begin(), lowerKeyMgr.end(), lowerKeyMgr.begin(),
                                      [](unsigned char c) { return static_cast<char>(::tolower(c)); });
                        if (lowerKeyMgr == "language") {
                            std::string lowerValueMgr = value;
                            std::transform(lowerValueMgr.begin(), lowerValueMgr.end(), lowerValueMgr.begin(),
                                          [](unsigned char c) { return static_cast<char>(::tolower(c)); });
                            out.managerLanguage = unleaf::Utf8ToWide(lowerValueMgr.c_str());
                        } else if (lowerKeyMgr == "theme") {
                            std::string lowerValueMgr = value;
                            std::transform(lowerValueMgr.begin(), lowerValueMgr.end(), lowerValueMgr.begin(),
                                          [](unsigned char c) { return static_cast<char>(::tolower(c)); });
                            out.managerTheme = unleaf::Utf8ToWide(lowerValueMgr.c_str());
                        }
                    }
                } catch (...) { /* 破損値は無視 */ }
                // x/y >= -32768: 極端な負値での誤復元を防ぐ
                if (out.managerWindowState.width > 0 && out.managerWindowState.height > 0 &&
                    out.managerWindowState.x >= -32768 && out.managerWindowState.y >= -32768) {
                    out.managerWindowState.valid = true;
                }
            }
        }

        return true;
    }
    catch (const std::exception& e) {
        // Log exception details
        LOG_ERROR(std::wstring(L"Config: Parse error - ") +
                  unleaf::Utf8ToWide(e.what()));
        return false;
    }
    catch (...) {
        LOG_ERROR(L"Config: Parse error - unknown exception");
        return false;
    }
}

// INI Serializer
std::string UnLeafConfig::SerializeIni() const {
    std::ostringstream oss;

    // Header comment
    oss << "; UnLeaf Configuration\n";
    oss << "; Auto-generated - Do not edit while service is running\n\n";

    oss << "[Logging]\n";
    oss << "; Log level: ERROR, ALERT, INFO, DEBUG\n";
    switch (logLevel_) {
        case LogLevel::LOG_ERROR: oss << "LogLevel=ERROR\n"; break;
        case LogLevel::LOG_ALERT: oss << "LogLevel=ALERT\n"; break;
        case LogLevel::LOG_INFO:  oss << "LogLevel=INFO\n";  break;
        case LogLevel::LOG_DEBUG: oss << "LogLevel=DEBUG\n"; break;
    }
    oss << "; Log output: 1=enabled, 0=disabled\n";
    oss << "LogEnabled=" << (logEnabled_ ? "1" : "0") << "\n";
    oss << "; Crash dump (MiniDump) on unhandled exception: 1=enabled, 0=disabled\n";
    oss << "; Dumps are written to <install dir>\\crash\\UnLeaf_Service_<timestamp>.dmp\n";
    oss << "CrashDump=" << (crashDumpEnabled_ ? "1" : "0") << "\n";
    oss << "\n";

    // Manager section (window state + column order)
    const bool hasColOrder  = (logColumnOrder_.order[0] >= 0 ||
                               logColumnOrder_.order[1] >= 0 ||
                               logColumnOrder_.order[2] >= 0);
    if (managerWindowState_.valid || hasColOrder || !managerLanguage_.empty() || !managerTheme_.empty()) {
        oss << "[Manager]\n";
        bool wroteWindowOrColumns = false;
        if (managerWindowState_.valid) {
            oss << "WindowX="      << managerWindowState_.x         << "\n";
            oss << "WindowY="      << managerWindowState_.y         << "\n";
            oss << "WindowWidth="  << managerWindowState_.width     << "\n";
            oss << "WindowHeight=" << managerWindowState_.height    << "\n";
            oss << "Maximized="    << (managerWindowState_.maximized ? "1" : "0") << "\n";
            wroteWindowOrColumns = true;
        }
        if (logColumnOrder_.order[0] >= 0) { oss << "LogColumnOrder0=" << logColumnOrder_.order[0] << "\n"; wroteWindowOrColumns = true; }
        if (logColumnOrder_.order[1] >= 0) { oss << "LogColumnOrder1=" << logColumnOrder_.order[1] << "\n"; wroteWindowOrColumns = true; }
        if (logColumnOrder_.order[2] >= 0) { oss << "LogColumnOrder2=" << logColumnOrder_.order[2] << "\n"; wroteWindowOrColumns = true; }
        if (!managerLanguage_.empty()) {
            // Blank line before this sub-group, but only when something else was already
            // written above it — keeps the block from starting with a leading blank line
            // on a fresh install where the window has never been moved yet.
            if (wroteWindowOrColumns) oss << "\n";
            oss << "; UI language: ja / en (Manager only; falls back to OS locale if unset)\n";
            oss << "Language=" << unleaf::WideToUtf8(managerLanguage_.c_str()) << "\n";
            wroteWindowOrColumns = true;
        }
        if (!managerTheme_.empty()) {
            if (wroteWindowOrColumns) oss << "\n";
            oss << "; Colors: standard / windows (Manager only; standard if unset)\n";
            oss << "Theme=" << unleaf::WideToUtf8(managerTheme_.c_str()) << "\n";
        }
        oss << "\n";
    }

    // Targets section
    oss << "[Targets]\n";
    for (const auto& target : targets_) {
        // Convert wide string to UTF-8
        std::string name;
        int size = WideCharToMultiByte(CP_UTF8, 0, target.name.c_str(),
                                       static_cast<int>(target.name.size()),
                                       nullptr, 0, nullptr, nullptr);
        if (size > 0) {
            name.resize(size);
            WideCharToMultiByte(CP_UTF8, 0, target.name.c_str(),
                               static_cast<int>(target.name.size()),
                               &name[0], size, nullptr, nullptr);
        }

        oss << name << "=" << (target.enabled ? "1" : "0") << "\n";
    }

    return oss.str();
}

// Legacy JSON parser (for migration only).
// The whole document must be valid JSON with a "targets" array whose elements are objects
// carrying a non-empty string "name" and, optionally, a boolean "enabled". Anything else
// (a truncated file, an element of another shape) fails the migration rather than
// silently dropping entries.
bool UnLeafConfig::ParseJsonTargets(const std::string& contentIn, std::vector<TargetProcess>& out) {
    out.clear();
    try {
        std::string content = contentIn;
        StripUtf8Bom(content);

        const nlohmann::json doc = nlohmann::json::parse(content, nullptr, /*allow_exceptions=*/false);
        if (doc.is_discarded() || !doc.is_object()) {
            return false;
        }
        const auto targets = doc.find("targets");
        if (targets == doc.end() || !targets->is_array()) {
            return false;
        }

        std::vector<TargetProcess> parsed;
        for (const auto& item : *targets) {
            if (!item.is_object()) {
                return false;
            }
            const auto nameIt = item.find("name");
            if (nameIt == item.end() || !nameIt->is_string()) {
                return false;
            }
            const std::string name = nameIt->get<std::string>();
            if (name.empty()) {
                return false;
            }
            bool enabled = true;
            const auto enabledIt = item.find("enabled");
            if (enabledIt != item.end()) {
                if (!enabledIt->is_boolean()) {
                    return false;
                }
                enabled = enabledIt->get<bool>();
            }

            // Convert to wide string
            int size = MultiByteToWideChar(CP_UTF8, 0, name.c_str(),
                                           static_cast<int>(name.size()), nullptr, 0);
            std::wstring wideName(size, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, name.c_str(),
                               static_cast<int>(name.size()), &wideName[0], size);

            // A name that cannot be written to UnLeaf.ini and read back unchanged (NUL or a
            // line break decoded from \u0000 / \n, '=', a leading '[' ';' '#' or blank) would
            // be lost or break the INI, so the migration stops instead.
            if (!IsIniSafeTargetKey(wideName)) {
                LOG_ERROR(L"Config: Legacy target name cannot be stored in UnLeaf.ini: \"" +
                          wideName + L"\"");
                return false;
            }

            parsed.emplace_back(wideName, enabled);
        }

        out = std::move(parsed);
        return true;
    }
    catch (const std::exception& e) {
        // Log exception details
        LOG_ERROR(std::wstring(L"Config: JSON parse error - ") +
                  unleaf::Utf8ToWide(e.what()));
        return false;
    }
    catch (...) {
        LOG_ERROR(L"Config: JSON parse error - unknown exception");
        return false;
    }
}

AddTargetResult UnLeafConfig::AddTarget(const std::wstring& name) {
    // Same checks, in the same terms, as ParseIniInto applies when reading the file back,
    // so a target that is added is never dropped on the next reload.
    if (!IsValidTargetEntry(name)) {
        return AddTargetResult::Invalid;
    }
    const std::wstring checkName = IsPathEntry(name) ? ExtractFileName(name) : name;
    if (IsCriticalProcess(checkName)) {
        return AddTargetResult::Protected;
    }

    CSLockGuard lock(cs_);

    // Check if already exists
    std::wstring lowerName = FoldCase(name);
    for (const auto& target : targets_) {
        if (FoldCase(target.name) == lowerName) {
            return AddTargetResult::Duplicate;
        }
    }

    targets_.emplace_back(name, true);
    return AddTargetResult::Added;
}

bool UnLeafConfig::RemoveTarget(const std::wstring& name) {
    CSLockGuard lock(cs_);

    std::wstring lowerName = FoldCase(name);
    auto it = std::remove_if(targets_.begin(), targets_.end(),
        [&lowerName](const TargetProcess& t) {
            return FoldCase(t.name) == lowerName;
        });

    if (it != targets_.end()) {
        targets_.erase(it, targets_.end());
        return true;
    }
    return false;
}

bool UnLeafConfig::IsTargetEnabled(const std::wstring& name) const {
    CSLockGuard lock(cs_);

    std::wstring lowerName = FoldCase(name);
    for (const auto& target : targets_) {
        if (FoldCase(target.name) == lowerName) {
            return target.enabled;
        }
    }
    return false;
}

bool UnLeafConfig::SetTargetEnabled(const std::wstring& name, bool enabled) {
    CSLockGuard lock(cs_);

    std::wstring lowerName = FoldCase(name);
    for (auto& target : targets_) {
        if (FoldCase(target.name) == lowerName) {
            target.enabled = enabled;
            return true;
        }
    }
    return false;
}

bool UnLeafConfig::MoveTarget(size_t index, int delta) {
    CSLockGuard lock(cs_);
    if (index >= targets_.size() || delta == 0) return false;
    const long long to = static_cast<long long>(index) + delta;
    if (to < 0 || to >= static_cast<long long>(targets_.size())) return false;
    std::swap(targets_[index], targets_[static_cast<size_t>(to)]);
    return true;
}

void UnLeafConfig::SetTargets(const std::vector<TargetProcess>& targets) {
    CSLockGuard lock(cs_);
    targets_ = targets;
}

bool UnLeafConfig::IsTrustedFile(const FileSecurityInfo& security, bool newFile,
                                 std::wstring& why) const {
    // programPath_ and trustOverride_ are set before use (Initialize, tests) and not changed after
    if (trustOverride_) {
        if (trustOverride_(security, newFile)) return true;
        why = L"refused by the test";
        return false;
    }
    FileSecurityInfo program;
    const bool haveProgram = ReadFileSecurityOf(programPath_, program);
    if (!security.aclsSupported) {
        // No ACLs: nothing to compare, and nothing to protect when the program is on the same volume.
        // A file only linked from the program's folder to another volume is not accepted.
        if (SameVolumeWithoutAcls(security, program)) {
            return true;
        }
        why = L"it is on a volume without access control lists, and the Service program is not on "
              L"that same volume";
        return false;
    }
    return NoWeakerThanProgram(security, haveProgram ? &program : nullptr, TrustedAdminSids(), &why);
}

AtomicWriteResult UnLeafConfig::WriteIni(const std::wstring& path, const std::string& bytes,
                                         bool createOnly, DWORD& err) const {
    AtomicWriteGuard guard;
    guard.ownerAdministrators = true;   // not the personal SID of the administrator who saved
    guard.acceptBeforeRename = [this, &path](const FileSecurityInfo& security) {
        std::wstring why;
        if (IsTrustedFile(security, /*newFile=*/true, why)) return true;
        LOG_ALERT(L"Config: " + path + L" is not replaced: the new file is refused (" + why + L")" + kUntrustedFix);
        return false;
    };
    return WriteFileAtomically(path, bytes, createOnly, &err, nullptr, false, &guard);
}

bool UnLeafConfig::HasFileChanged() const {
    return reloadPending_ || GetFileModTime() != lastModTime_;
}

uint64_t UnLeafConfig::GetFileModTime() const {
    try {
        if (fs::exists(configPath_)) {
            auto ftime = fs::last_write_time(configPath_);
            return static_cast<uint64_t>(ftime.time_since_epoch().count());
        }
    }
    catch (const std::exception& e) {
        // Log at debug level (expected during rotation)
        LOG_DEBUG(std::wstring(L"Config: GetFileModTime - ") +
                  unleaf::Utf8ToWide(e.what()));
    }
    catch (...) {
        LOG_DEBUG(L"Config: GetFileModTime - unknown exception");
    }
    return 0;
}

void UnLeafConfig::SetChangeCallback(ConfigChangeCallback callback) {
    CSLockGuard lock(cs_);
    changeCallback_ = std::move(callback);
}

void UnLeafConfig::SetLogEnabled(bool enabled) {
    CSLockGuard lock(cs_);
    logEnabled_ = enabled;
}

ManagerWindowState UnLeafConfig::GetManagerWindowState() const {
    CSLockGuard lock(cs_);
    return managerWindowState_;
}

void UnLeafConfig::SetManagerWindowState(const ManagerWindowState& state) {
    CSLockGuard lock(cs_);
    managerWindowState_ = state;
}

LogColumnOrder UnLeafConfig::GetLogColumnOrder() const {
    CSLockGuard lock(cs_);
    return logColumnOrder_;
}

void UnLeafConfig::SetLogColumnOrder(const LogColumnOrder& order) {
    CSLockGuard lock(cs_);
    logColumnOrder_ = order;
}

std::wstring UnLeafConfig::GetManagerLanguage() const {
    CSLockGuard lock(cs_);
    return managerLanguage_;
}

void UnLeafConfig::SetManagerLanguage(const std::wstring& code) {
    CSLockGuard lock(cs_);
    managerLanguage_ = code;
}

std::wstring UnLeafConfig::GetManagerTheme() const {
    CSLockGuard lock(cs_);
    return managerTheme_;
}

void UnLeafConfig::SetManagerTheme(const std::wstring& code) {
    CSLockGuard lock(cs_);
    managerTheme_ = code;
}

} // namespace unleaf
