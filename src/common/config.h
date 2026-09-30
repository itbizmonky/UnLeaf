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

class UnLeafConfig {
public:
    // Singleton access
    static UnLeafConfig& Instance();

    // Initialize with base directory
    bool Initialize(const std::wstring& baseDir);

    // Reload configuration from file
    bool Reload();

    // Save current configuration to file
    bool Save();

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
    bool AddTarget(const std::wstring& name);
    bool RemoveTarget(const std::wstring& name);
    bool IsTargetEnabled(const std::wstring& name) const;
    bool SetTargetEnabled(const std::wstring& name, bool enabled);

    void SetLogEnabled(bool enabled);

    // Check if file has been modified since last load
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

    // Parse INI content
    bool ParseIni(const std::string& content);

    // Serialize to INI
    std::string SerializeIni() const;

    // Migrate from old JSON format
    bool MigrateFromJson(const std::wstring& baseDir);

    // Parse legacy JSON content (for migration)
    bool ParseJson(const std::string& content);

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
};

} // namespace unleaf
