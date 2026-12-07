#pragma once
// UnLeaf - Configuration Manager
// INI-based configuration with file watching

#include "types.h"
#include "scoped_handle.h"
#include "file_utils.h"
#include <string>
#include <vector>
#include <functional>
#include <atomic>

class ConfigParserTest;

namespace unleaf {

struct ManagerWindowState {
    int  x         = -1;    // -1 = 未保存 (起動時に中央配置)
    int  y         = -1;
    int  width     = 0;
    int  height    = 0;
    bool maximized = false;
    bool valid     = false; // false = 保存データなし
};

struct LogColumnOrder {
    int order[3] = { -1, -1, -1 };  // -1 = 未保存 (デフォルト順序を使用)
};

// Result of UnLeafConfig::AddTarget.
enum class AddTargetResult {
    Added,
    Duplicate,   // already registered (case-insensitive)
    Protected,   // critical system process (for a path, judged by its file name)
    Invalid      // not a valid name or absolute path (IsValidTargetEntry)
};

// How the process that loads the configuration treats a file that is weaker than the Service
// program (NoWeakerThanProgram: someone who cannot change UnLeaf_Service.exe can write it).
enum class TrustCheck {
    Enforce,      // the Service: such a file is not used (as if unreadable) and not written
    GuardWrites   // the Manager: shown, so that an administrator can see and fix it, but not written
};

// Result of reading UnLeaf.ini from disk.
enum class ConfigLoadResult {
    Ok,        // read and applied (saving may still be blocked by a malformed header)
    NotFound,  // file does not exist; previous settings kept
    Retry,     // another process is writing the file; previous settings kept, try again later
    Failed     // unreadable; previous settings kept and saving is blocked
};

class UnLeafConfig {
public:
    // Singleton access
    static UnLeafConfig& Instance();

    // Initialize with base directory.
    // Returns false if the file exists but cannot be read, if a legacy JSON migration fails,
    // or if a new default file cannot be created. A malformed section header returns true
    // (settings are applied as before) but blocks saving: check IsSaveAllowed().
    // `trust`: see TrustCheck (Enforce also returns false for a file weaker than the program).
    bool Initialize(const std::wstring& baseDir, TrustCheck trust);

    // Reload configuration from file. Settings are replaced only on Ok.
    ConfigLoadResult Reload();

    // Save current configuration to file (atomic replace, serialized across UnLeaf
    // processes). Returns false without writing while IsSaveAllowed() is false, except that a
    // block for a file weaker than the Service program (SaveBlock::Untrusted) is judged again
    // here on the file as it is now: once fixed, this call saves. Also returns false when the
    // file on disk is no longer what was last read or written (changed since: it is read again
    // at the next check), is weaker than the Service program, or is gone while the settings
    // shown came from a file that was refused.
    bool Save();

    // False while the file on disk could not be read or has a malformed section header,
    // so that a full Save() never overwrites content UnLeaf did not understand.
    // Becomes true again after the next successful read of a well-formed file.
    // Also false while the file was last found weaker than the Service program; that state is
    // the last judgment only: Save() judges the file again (see Save()).
    bool IsSaveAllowed() const;

    // Why saving is blocked, for logs (e.g. "malformed section header at line 3"); empty
    // while saving is allowed.
    std::wstring DescribeSaveBlock() const;

    // Rewrites only the LogEnabled line(s) of [Logging] in the file on disk (adding the key
    // or section if missing). Other bytes are kept as-is and in-memory settings are not
    // touched. Fails without writing if the file cannot be read, has a malformed header or is
    // weaker than the Service program.
    bool PersistLogEnabled(bool enabled);

    // Manager window state (position/size persistence)
    ManagerWindowState GetManagerWindowState() const;
    void SetManagerWindowState(const ManagerWindowState& state);

    // LiveLog column order persistence
    LogColumnOrder GetLogColumnOrder() const;
    void SetLogColumnOrder(const LogColumnOrder& order);

    // Manager UI language persistence ([Manager] Language=ja/en).
    // Empty string = not set (Manager falls back to OS locale detection).
    // Stored as an opaque code string rather than a Manager-side enum: config.h/.cpp are
    // shared with the public Service build, which has no access to Manager's private
    // (gitignored) Strings::Language type.
    std::wstring GetManagerLanguage() const;
    void SetManagerLanguage(const std::wstring& code);

    // Manager color theme ([Manager] Theme=standard/windows), stored as a lower-case code like
    // the language. Empty string = not set (the Manager uses its standard colors).
    std::wstring GetManagerTheme() const;
    void SetManagerTheme(const std::wstring& code);

    // Getters
    const std::vector<TargetProcess>& GetTargets() const { return targets_; }
    const std::wstring& GetConfigPath() const { return configPath_; }
    LogLevel GetLogLevel() const { return logLevel_; }
    bool IsLogEnabled() const { return logEnabled_; }
    bool IsCrashDumpEnabled() const { return crashDumpEnabled_; }

    // Target management
    AddTargetResult AddTarget(const std::wstring& name);
    bool RemoveTarget(const std::wstring& name);
    bool IsTargetEnabled(const std::wstring& name) const;
    bool SetTargetEnabled(const std::wstring& name, bool enabled);
    // Swaps the target at `index` with its neighbour `delta` places away (the Manager's up/down,
    // delta = -1 or +1). The order is only the order of the list: matching does not depend on it.
    // False (nothing changed) if either position is outside the list.
    bool MoveTarget(size_t index, int delta);
    // Replaces the whole target list (used to roll back an in-memory change after a failed save)
    void SetTargets(const std::vector<TargetProcess>& targets);

    void SetLogEnabled(bool enabled);

    // Check if file has been modified since last load (always true while the last read
    // could not complete, so that a fixed file is picked up even with its old timestamp)
    bool HasFileChanged() const;

    // Callback for configuration changes
    using ConfigChangeCallback = std::function<void()>;
    void SetChangeCallback(ConfigChangeCallback callback);

private:
    friend class ::ConfigParserTest;

    UnLeafConfig();
    ~UnLeafConfig() = default;
    UnLeafConfig(const UnLeafConfig&) = delete;
    UnLeafConfig& operator=(const UnLeafConfig&) = delete;

    // Settings parsed from INI content, applied to the members only after a successful parse
    struct ParsedSettings {
        std::vector<TargetProcess> targets;
        LogLevel           logLevel         = LogLevel::LOG_INFO;
        bool               logEnabled       = true;
        bool               crashDumpEnabled = false;
        ManagerWindowState managerWindowState;
        LogColumnOrder     logColumnOrder;
        std::wstring       managerLanguage;
        std::wstring       managerTheme;
    };

    enum class MigrationResult { NoLegacyFile, Migrated, IniAppeared, Failed };

    // Why saving is blocked (None = saving allowed)
    enum class SaveBlock {
        None,
        Unreadable,        // could not be read (saveBlockError_ holds the Win32 error, if any)
        Busy,              // still being written by another process when initialization gave up
        NotUtf8Text,       // UTF-16/UTF-32 (BOM or NUL bytes)
        MalformedHeader,   // "[..." line without ']' (saveBlockLine_)
        InvalidUtf8Line,   // non-comment line that is not valid UTF-8 (saveBlockLine_)
        MigrationFailed,   // legacy UnLeaf.json could not be migrated
        Untrusted          // weaker than the Service program (NoWeakerThanProgram)
    };
    void BlockSaving(SaveBlock reason, int line = 0, DWORD error = 0);
    void AllowSaving();
    std::wstring DescribeSaveBlockLocked() const;

    // Parse INI content into `out` (no member changes)
    static bool ParseIniInto(const std::string& content, ParsedSettings& out);
    void ApplySettings(ParsedSettings&& settings);

    // Parse INI content and apply it to the members
    bool ParseIni(const std::string& content);

    // Serialize to INI
    std::string SerializeIni() const;

    // Reads configPath_ and applies it on success (cs_ must be held)
    ConfigLoadResult LoadFromDisk();

    // Writes a new default file without replacing an existing one (cs_ must be held)
    bool CreateDefaultFile(bool& alreadyExists);

    // Migrate from old JSON format (cs_ must be held). The JSON file is never deleted.
    MigrationResult MigrateFromJson(const std::wstring& baseDir);

    // Parse legacy JSON content (for migration). Fails unless the document is valid JSON
    // whose "targets" elements all have the expected shape.
    static bool ParseJsonTargets(const std::string& content, std::vector<TargetProcess>& out);

    // 1-based line number of the first "[..." line that does not end with ']', or 0
    static int FindMalformedSectionHeader(const std::string& content);

    // 1-based line number of the first non-comment line that is not valid UTF-8, or 0
    static int FindInvalidUtf8Line(const std::string& content);

    // Returns `content` with every [Logging] LogEnabled value set to `enabled`
    static std::string PatchLogEnabled(const std::string& content, bool enabled);

    // Get file modification time
    uint64_t GetFileModTime() const;

    // Whether a file read (or a new file about to replace the INI, `newFile`) is no weaker than
    // the Service program (NoWeakerThanProgram). On a volume without ACLs: true only when the
    // program is on that same volume (also without ACLs).
    // `why` receives the reason when not.
    bool IsTrustedFile(const FileSecurityInfo& security, bool newFile, std::wstring& why) const;

    // WriteFileAtomically for the INI: Administrators as the owner of the new file, and the new
    // file must pass IsTrustedFile before it replaces the INI (Rejected otherwise).
    AtomicWriteResult WriteIni(const std::wstring& path, const std::string& bytes, bool createOnly,
                               DWORD& err) const;

    std::wstring configPath_;
    std::vector<TargetProcess> targets_;
    LogLevel logLevel_;
    bool logEnabled_;
    bool crashDumpEnabled_;    // [Logging] CrashDump=0/1 — default disabled
    ManagerWindowState managerWindowState_;
    LogColumnOrder     logColumnOrder_;
    std::wstring       managerLanguage_;  // [Manager] Language=ja/en ("" = not set)
    std::wstring       managerTheme_;     // [Manager] Theme=standard/windows ("" = not set)

    mutable CriticalSection cs_;
    uint64_t lastModTime_;
    ConfigChangeCallback changeCallback_;
    SaveBlock saveBlock_;         // SaveBlock::None = saving allowed
    int       saveBlockLine_;     // line number for MalformedHeader / InvalidUtf8Line
    DWORD     saveBlockError_;    // Win32 error for Unreadable (0 if none)
    bool readFailureLogged_;      // suppresses repeated errors while the file stays unreadable
    bool reloadPending_;          // last read was Retry/Failed: re-read even if the timestamp is unchanged
    std::wstring saveMutexName_;  // inter-process save lock (tests substitute their own name)
    TrustCheck   trustCheck_;     // Initialize's argument
    std::wstring programPath_;    // UnLeaf_Service.exe in the base directory: what files are compared to
    uint64_t     lastContentHash_;  // FNV-1a of the bytes last read (Ok) or written by this process
    bool         haveContentHash_;
    bool         untrustedLogged_;  // suppresses repeated errors while the file stays untrusted
    bool         settingsFromUntrusted_;  // the settings in memory came from a refused file (GuardWrites)
    // Tests: replaces IsTrustedFile's judgment (file security, newFile) when set
    std::function<bool(const FileSecurityInfo&, bool)> trustOverride_;
};

} // namespace unleaf
