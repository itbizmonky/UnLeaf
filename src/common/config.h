#pragma once
// UnLeaf - Configuration Manager
// INI-based configuration with file watching

#include "types.h"
#include "scoped_handle.h"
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
    bool Initialize(const std::wstring& baseDir);

    // Reload configuration from file. Settings are replaced only on Ok.
    ConfigLoadResult Reload();

    // Save current configuration to file (atomic replace, serialized across UnLeaf
    // processes). Returns false without writing while IsSaveAllowed() is false.
    bool Save();

    // False while the file on disk could not be read or has a malformed section header,
    // so that a full Save() never overwrites content UnLeaf did not understand.
    // Becomes true again after the next successful read of a well-formed file.
    bool IsSaveAllowed() const;

    // Why saving is blocked, for logs (e.g. "malformed section header at line 3"); empty
    // while saving is allowed.
    std::wstring DescribeSaveBlock() const;

    // Rewrites only the LogEnabled line(s) of [Logging] in the file on disk (adding the key
    // or section if missing). Other bytes are kept as-is and in-memory settings are not
    // touched. Fails without writing if the file cannot be read or has a malformed header.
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
        MigrationFailed    // legacy UnLeaf.json could not be migrated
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

    std::wstring configPath_;
    std::vector<TargetProcess> targets_;
    LogLevel logLevel_;
    bool logEnabled_;
    bool crashDumpEnabled_;    // [Logging] CrashDump=0/1 — default disabled
    ManagerWindowState managerWindowState_;
    LogColumnOrder     logColumnOrder_;
    std::wstring       managerLanguage_;  // [Manager] Language=ja/en ("" = not set)

    mutable CriticalSection cs_;
    uint64_t lastModTime_;
    ConfigChangeCallback changeCallback_;
    SaveBlock saveBlock_;         // SaveBlock::None = saving allowed
    int       saveBlockLine_;     // line number for MalformedHeader / InvalidUtf8Line
    DWORD     saveBlockError_;    // Win32 error for Unreadable (0 if none)
    bool readFailureLogged_;      // suppresses repeated errors while the file stays unreadable
    bool reloadPending_;          // last read was Retry/Failed: re-read even if the timestamp is unchanged
    std::wstring saveMutexName_;  // inter-process save lock (tests substitute their own name)
};

} // namespace unleaf
