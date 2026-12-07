// UnLeaf Unit Tests - Config parser/serializer/target management/file handling
// Tests: ParseIni, SerializeIni, AddTarget, RemoveTarget, IsTargetEnabled, SetTargetEnabled,
//        Initialize/Reload/Save on disk, legacy JSON migration, PersistLogEnabled

#include <gtest/gtest.h>
#include "common/config.h"
#include <aclapi.h>
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

using namespace unleaf;
namespace fs = std::filesystem;

// ============================================================
// ConfigParserTest - friend access to private ParseIni/SerializeIni
// ============================================================

class ConfigParserTest : public ::testing::Test {
protected:
    UnLeafConfig& config() { return UnLeafConfig::Instance(); }

    bool callParseIni(const std::string& content) {
        return config().ParseIni(content);
    }

    std::string callSerializeIni() {
        return config().SerializeIni();
    }

    static int callFindMalformedSectionHeader(const std::string& content) {
        return UnLeafConfig::FindMalformedSectionHeader(content);
    }

    static int callFindInvalidUtf8Line(const std::string& content) {
        return UnLeafConfig::FindInvalidUtf8Line(content);
    }

    static std::string callPatchLogEnabled(const std::string& content, bool enabled) {
        return UnLeafConfig::PatchLogEnabled(content, enabled);
    }

    void setConfigPath(const std::wstring& path) { config().configPath_ = path; }

    // The singleton outlives each test: put every field back to its initial state.
    // Saves use a per-process lock name so a running UnLeaf service is never involved.
    void ResetConfigState() {
        auto& cfg = config();
        cfg.ApplySettings(UnLeafConfig::ParsedSettings{});
        cfg.configPath_.clear();
        cfg.lastModTime_ = 0;
        cfg.changeCallback_ = nullptr;
        cfg.AllowSaving();
        cfg.readFailureLogged_ = false;
        cfg.reloadPending_ = false;
        cfg.saveMutexName_ = L"Local\\UnLeafConfigSaveTest-" + std::to_wstring(GetCurrentProcessId());
        cfg.trustCheck_ = TrustCheck::GuardWrites;
        cfg.programPath_.clear();
        cfg.lastContentHash_ = 0;
        cfg.haveContentHash_ = false;
        cfg.untrustedLogged_ = false;
        cfg.settingsFromUntrusted_ = false;
        // The test folders hold no Service program: files are trusted unless a test says otherwise
        cfg.trustOverride_ = [](const FileSecurityInfo&, bool) { return true; };
    }

    // Judges every file read (newFile=false) and every new file (newFile=true) by `judge`;
    // nullptr: the real check against UnLeaf_Service.exe in the folder
    bool callIsTrustedFile(const FileSecurityInfo& sec, std::wstring& why) {
        return config().IsTrustedFile(sec, false, why);
    }
    void setProgramPath(const std::wstring& path) { config().programPath_ = path; }

    void setTrust(std::function<bool(const FileSecurityInfo&, bool)> judge) {
        config().trustOverride_ = std::move(judge);
    }

    void SetUp() override { ResetConfigState(); }
    void TearDown() override { ResetConfigState(); }
};

// --- ParseIni tests ---

TEST_F(ConfigParserTest, EmptyContent) {
    EXPECT_TRUE(callParseIni(""));
    EXPECT_TRUE(config().GetTargets().empty());
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_INFO);
}

TEST_F(ConfigParserTest, SingleTarget) {
    EXPECT_TRUE(callParseIni("[Targets]\nnotepad.exe=1\n"));
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"notepad.exe");
    EXPECT_TRUE(config().GetTargets()[0].enabled);
}

TEST_F(ConfigParserTest, MultipleTargets) {
    EXPECT_TRUE(callParseIni(
        "[Targets]\n"
        "notepad.exe=1\n"
        "calc.exe=1\n"
        "mspaint.exe=0\n"
    ));
    EXPECT_EQ(config().GetTargets().size(), 3u);
}

TEST_F(ConfigParserTest, DisabledTarget) {
    EXPECT_TRUE(callParseIni("[Targets]\napp.exe=0\n"));
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_FALSE(config().GetTargets()[0].enabled);
}

TEST_F(ConfigParserTest, LogLevelError) {
    EXPECT_TRUE(callParseIni("[Logging]\nLogLevel=ERROR\n"));
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_ERROR);
}

TEST_F(ConfigParserTest, LogLevelDebug) {
    EXPECT_TRUE(callParseIni("[Logging]\nLogLevel=DEBUG\n"));
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_DEBUG);
}

TEST_F(ConfigParserTest, LogEnabledFalse) {
    EXPECT_TRUE(callParseIni("[Logging]\nLogEnabled=0\n"));
    EXPECT_FALSE(config().IsLogEnabled());
}

TEST_F(ConfigParserTest, InvalidTargetIgnored) {
    EXPECT_TRUE(callParseIni("[Targets]\n..\\evil.exe=1\n"));
    EXPECT_TRUE(config().GetTargets().empty());
}

TEST_F(ConfigParserTest, CriticalProcessBlocked) {
    EXPECT_TRUE(callParseIni("[Targets]\ncsrss.exe=1\n"));
    EXPECT_TRUE(config().GetTargets().empty());
}

TEST_F(ConfigParserTest, CommentAndBlankLines) {
    EXPECT_TRUE(callParseIni(
        "; This is a comment\n"
        "\n"
        "[Targets]\n"
        "notepad.exe=1\n"
    ));
    EXPECT_EQ(config().GetTargets().size(), 1u);
}

TEST_F(ConfigParserTest, UnknownSectionIgnored) {
    EXPECT_TRUE(callParseIni("[Unknown]\nkey=val\n"));
    EXPECT_TRUE(config().GetTargets().empty());
}

TEST_F(ConfigParserTest, InvalidLogLevelDefaultsToInfo) {
    EXPECT_TRUE(callParseIni("[Logging]\nLogLevel=INVALID\n"));
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_INFO);
}

TEST_F(ConfigParserTest, WhitespaceHandling) {
    EXPECT_TRUE(callParseIni("[Targets]\n notepad.exe = 1 \n"));
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"notepad.exe");
}

// --- UTF-8 BOM tests ---

TEST_F(ConfigParserTest, Utf8BomStripped) {
    std::string bom = "\xEF\xBB\xBF";
    EXPECT_TRUE(callParseIni(bom + "[Targets]\nnotepad.exe=1\n"));
    EXPECT_EQ(config().GetTargets().size(), 1u);
}

TEST_F(ConfigParserTest, Utf8BomWithLoggingSection) {
    std::string bom = "\xEF\xBB\xBF";
    EXPECT_TRUE(callParseIni(bom + "[Logging]\nLogLevel=DEBUG\n[Targets]\napp.exe=1\n"));
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_DEBUG);
    EXPECT_EQ(config().GetTargets().size(), 1u);
}

TEST_F(ConfigParserTest, NoBomStillWorks) {
    EXPECT_TRUE(callParseIni("[Targets]\nnotepad.exe=1\n"));
    EXPECT_EQ(config().GetTargets().size(), 1u);
}

// --- SerializeIni tests ---

TEST_F(ConfigParserTest, SerializeEmptyTargets) {
    std::string ini = callSerializeIni();
    EXPECT_NE(ini.find("[Logging]"), std::string::npos);
    EXPECT_NE(ini.find("[Targets]"), std::string::npos);
    EXPECT_NE(ini.find("LogLevel=INFO"), std::string::npos);
}

TEST_F(ConfigParserTest, RoundTrip) {
    std::string input =
        "[Logging]\n"
        "LogLevel=DEBUG\n"
        "LogEnabled=0\n"
        "\n"
        "[Targets]\n"
        "notepad.exe=1\n"
        "calc.exe=0\n";

    EXPECT_TRUE(callParseIni(input));
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_DEBUG);
    EXPECT_FALSE(config().IsLogEnabled());
    EXPECT_EQ(config().GetTargets().size(), 2u);

    std::string serialized = callSerializeIni();

    // Re-parse the serialized output
    EXPECT_TRUE(callParseIni(serialized));
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_DEBUG);
    EXPECT_FALSE(config().IsLogEnabled());
    EXPECT_EQ(config().GetTargets().size(), 2u);

    auto& targets = config().GetTargets();
    EXPECT_EQ(targets[0].name, L"notepad.exe");
    EXPECT_TRUE(targets[0].enabled);
    EXPECT_EQ(targets[1].name, L"calc.exe");
    EXPECT_FALSE(targets[1].enabled);
}

TEST_F(ConfigParserTest, ManagerThemeIsReadIgnoringCaseAndWrittenBack) {
    EXPECT_TRUE(callParseIni("[Manager]\nTHEME=Windows\n\n[Targets]\nnotepad.exe=1\n"));
    EXPECT_EQ(config().GetManagerTheme(), L"windows");
    const std::string ini = callSerializeIni();
    EXPECT_NE(ini.find("Theme=windows\n"), std::string::npos);
    EXPECT_TRUE(callParseIni(ini));
    EXPECT_EQ(config().GetManagerTheme(), L"windows");
}

TEST_F(ConfigParserTest, ManagerThemeNextToLanguage) {
    config().SetManagerLanguage(L"en");
    config().SetManagerTheme(L"standard");
    const std::string ini = callSerializeIni();
    EXPECT_NE(ini.find("Language=en\n"), std::string::npos);
    EXPECT_NE(ini.find("Theme=standard\n"), std::string::npos);
    EXPECT_TRUE(callParseIni(ini));
    EXPECT_EQ(config().GetManagerLanguage(), L"en");
    EXPECT_EQ(config().GetManagerTheme(), L"standard");
}

TEST_F(ConfigParserTest, ManagerThemeUnsetWritesNothing) {
    EXPECT_TRUE(callParseIni("[Targets]\nnotepad.exe=1\n"));
    EXPECT_TRUE(config().GetManagerTheme().empty());
    EXPECT_EQ(callSerializeIni().find("Theme="), std::string::npos);
}

// ============================================================
// ConfigTargetTest - target management via public API
// (inherits ConfigParserTest for SetUp cleanup via friend access)
// ============================================================

class ConfigTargetTest : public ConfigParserTest {};

TEST_F(ConfigTargetTest, AddAndQuery) {
    EXPECT_EQ(config().AddTarget(L"notepad.exe"), AddTargetResult::Added);
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad.exe"));
}

TEST_F(ConfigTargetTest, AddDuplicate) {
    EXPECT_EQ(config().AddTarget(L"notepad.exe"), AddTargetResult::Added);
    EXPECT_EQ(config().AddTarget(L"notepad.exe"), AddTargetResult::Duplicate);
    EXPECT_EQ(config().AddTarget(L"NOTEPAD.EXE"), AddTargetResult::Duplicate);
}

TEST_F(ConfigTargetTest, AddCritical) {
    EXPECT_EQ(config().AddTarget(L"csrss.exe"), AddTargetResult::Protected);
    // A path is judged by its file name, as when the INI is read back
    EXPECT_EQ(config().AddTarget(L"C:\\Windows\\System32\\csrss.exe"), AddTargetResult::Protected);
    EXPECT_TRUE(config().GetTargets().empty());
}

TEST_F(ConfigTargetTest, AddInvalid) {
    EXPECT_EQ(config().AddTarget(L"notepad"), AddTargetResult::Invalid);
    EXPECT_EQ(config().AddTarget(L"a=b.exe"), AddTargetResult::Invalid);
    EXPECT_EQ(config().AddTarget(L"[game].exe"), AddTargetResult::Invalid);
    EXPECT_EQ(config().AddTarget(L"relative\\app.exe"), AddTargetResult::Invalid);
    EXPECT_EQ(config().AddTarget(L"C:\\" + std::wstring(MAX_PATH, L'a') + L".exe"),
              AddTargetResult::Invalid);
    EXPECT_TRUE(config().GetTargets().empty());
}

TEST_F(ConfigTargetTest, AddLongestValidPath) {
    // 260 characters: accepted whole (the Manager no longer cuts input at 255)
    const std::wstring path = L"C:\\" + std::wstring(MAX_PATH - 7, L'a') + L".exe";
    ASSERT_EQ(path.size(), static_cast<size_t>(MAX_PATH));
    EXPECT_EQ(config().AddTarget(path), AddTargetResult::Added);
}

TEST_F(ConfigTargetTest, RemoveExisting) {
    config().AddTarget(L"notepad.exe");
    EXPECT_TRUE(config().RemoveTarget(L"notepad.exe"));
    EXPECT_FALSE(config().IsTargetEnabled(L"notepad.exe"));
}

TEST_F(ConfigTargetTest, RemoveNonExistent) {
    EXPECT_FALSE(config().RemoveTarget(L"nonexistent.exe"));
}

TEST_F(ConfigTargetTest, CaseInsensitiveQuery) {
    config().AddTarget(L"notepad.exe");
    EXPECT_TRUE(config().IsTargetEnabled(L"NOTEPAD.EXE"));
}

TEST_F(ConfigTargetTest, SetTargetEnabled) {
    config().AddTarget(L"notepad.exe");
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad.exe"));
    EXPECT_TRUE(config().SetTargetEnabled(L"notepad.exe", false));
    EXPECT_FALSE(config().IsTargetEnabled(L"notepad.exe"));
}

TEST_F(ConfigTargetTest, SetTargetEnabledNotFound) {
    EXPECT_FALSE(config().SetTargetEnabled(L"nonexistent.exe", true));
}

TEST_F(ConfigTargetTest, SetTargetsRestoresList) {
    config().AddTarget(L"notepad.exe");
    const auto before = config().GetTargets();
    config().AddTarget(L"calc.exe");
    config().SetTargets(before);
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"notepad.exe");
}

TEST_F(ConfigTargetTest, MoveTargetSwapsWithTheNeighbour) {
    config().AddTarget(L"a.exe");
    config().AddTarget(L"b.exe");
    config().AddTarget(L"c.exe");
    config().SetTargetEnabled(L"c.exe", false);
    EXPECT_TRUE(config().MoveTarget(2, -1));          // c up
    ASSERT_EQ(config().GetTargets().size(), 3u);
    EXPECT_EQ(config().GetTargets()[1].name, L"c.exe");
    EXPECT_FALSE(config().GetTargets()[1].enabled);   // the flag moves with its entry
    EXPECT_EQ(config().GetTargets()[2].name, L"b.exe");
    EXPECT_TRUE(config().MoveTarget(0, 1));           // a down
    EXPECT_EQ(config().GetTargets()[0].name, L"c.exe");
    EXPECT_EQ(config().GetTargets()[1].name, L"a.exe");
}

TEST_F(ConfigTargetTest, MoveTargetAtTheEndsChangesNothing) {
    config().AddTarget(L"a.exe");
    config().AddTarget(L"b.exe");
    const auto before = config().GetTargets();
    EXPECT_FALSE(config().MoveTarget(0, -1));
    EXPECT_FALSE(config().MoveTarget(1, 1));
    EXPECT_FALSE(config().MoveTarget(2, -1));          // outside the list
    EXPECT_FALSE(config().MoveTarget(0, 0));
    ASSERT_EQ(config().GetTargets().size(), before.size());
    EXPECT_EQ(config().GetTargets()[0].name, L"a.exe");
    EXPECT_EQ(config().GetTargets()[1].name, L"b.exe");
}

TEST_F(ConfigTargetTest, MovedOrderIsWrittenToTheFileContent) {
    config().AddTarget(L"a.exe");
    config().AddTarget(L"b.exe");
    ASSERT_TRUE(config().MoveTarget(1, -1));
    const std::string ini = callSerializeIni();
    const size_t posB = ini.find("b.exe=");
    const size_t posA = ini.find("a.exe=");
    ASSERT_NE(posB, std::string::npos);
    ASSERT_NE(posA, std::string::npos);
    EXPECT_LT(posB, posA);
}

// --- Malformed section header detection / LogEnabled patching (pure functions) ---

TEST_F(ConfigParserTest, MalformedHeaderDetected) {
    EXPECT_EQ(callFindMalformedSectionHeader("[Logging]\nLogLevel=INFO\n[Targets\nnotepad.exe=1\n"), 3);
    EXPECT_EQ(callFindMalformedSectionHeader("\xEF\xBB\xBF[Targets] ; comment\r\n"), 1);
    EXPECT_EQ(callFindMalformedSectionHeader("[Logging]\r\n; [not a header\r\n#[nor this\r\n  [Targets]  \r\n"), 0);
    EXPECT_EQ(callFindMalformedSectionHeader(""), 0);
}

TEST_F(ConfigParserTest, InvalidUtf8LineDetected) {
    // "テスト" in Shift_JIS inside a path (not valid UTF-8)
    EXPECT_EQ(callFindInvalidUtf8Line("[Targets]\nC:\\\x83\x65\x83\x58\x83\x67\\a.exe=1\n"), 2);
    // Shift_JIS only in a comment: comments are never written back, so not reported
    EXPECT_EQ(callFindInvalidUtf8Line("; \x83\x65\x83\x58\x83\x67\n[Targets]\nnotepad.exe=1\n"), 0);
    // Valid UTF-8 ("テスト") with a BOM
    EXPECT_EQ(callFindInvalidUtf8Line("\xEF\xBB\xBF[Targets]\nC:\\\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88\\a.exe=1\n"), 0);
    EXPECT_EQ(callFindInvalidUtf8Line(""), 0);
}

TEST_F(ConfigParserTest, PatchLogEnabledLeavesMatchingValueUntouched) {
    const std::string content = "[Logging]\r\nLogEnabled = yes\r\n[Targets]\r\nnotepad.exe=1";
    EXPECT_EQ(callPatchLogEnabled(content, true), content);
}

// ============================================================
// ConfigFileTest - Initialize / Reload / Save / migration on a temp directory
// ============================================================

namespace {

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void WriteRaw(const fs::path& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

std::wstring CurrentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return L"";
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    std::vector<BYTE> buf(len);
    std::wstring result;
    if (GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
        LPWSTR sid = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &sid)) {
            result = sid;
            LocalFree(sid);
        }
    }
    CloseHandle(token);
    return result;
}

// UTF-16LE with BOM, as an editor's "Unicode" encoding writes it
std::string Utf16LeWithBom(const std::wstring& text) {
    std::string bytes = "\xFF\xFE";
    bytes.append(reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
    return bytes;
}

// Sets a protected DACL on a file or directory
bool SetDirectoryDacl(const fs::path& dir, const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    const DWORD err = SetNamedSecurityInfoW(const_cast<LPWSTR>(dir.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr);
    LocalFree(sd);
    return err == ERROR_SUCCESS;
}

} // anonymous namespace

class ConfigFileTest : public ConfigParserTest {
protected:
    fs::path dir_;

    void SetUp() override {
        ConfigParserTest::SetUp();
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = fs::path(tmp) / (L"UnLeafConfigTest-" + std::to_wstring(GetCurrentProcessId()) +
                                L"-" + fs::path(info->name()).wstring());
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_);
    }

    void TearDown() override {
        ConfigParserTest::TearDown();
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    fs::path iniPath() const { return dir_ / L"UnLeaf.ini"; }
    fs::path jsonPath() const { return dir_ / L"UnLeaf.json"; }
    bool init(TrustCheck trust = TrustCheck::GuardWrites) {
        return config().Initialize(dir_.wstring(), trust);
    }

    // Simulates a fresh process start on the same directory
    bool reinit(TrustCheck trust = TrustCheck::GuardWrites) {
        ResetConfigState();
        return init(trust);
    }
};

// --- Initialize / Save ---

TEST_F(ConfigFileTest, InitializeCreatesDefaultFile) {
    EXPECT_TRUE(init());
    EXPECT_TRUE(fs::exists(iniPath()));
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_NE(ReadAll(iniPath()).find("[Targets]"), std::string::npos);
}

TEST_F(ConfigFileTest, SaveReportsResult) {
    ASSERT_TRUE(init());
    ASSERT_EQ(config().AddTarget(L"notepad.exe"), AddTargetResult::Added);
    EXPECT_TRUE(config().Save());
    EXPECT_NE(ReadAll(iniPath()).find("notepad.exe=1"), std::string::npos);

    setConfigPath((dir_ / L"no-such-dir" / L"UnLeaf.ini").wstring());
    EXPECT_FALSE(config().Save());
}

TEST_F(ConfigFileTest, ReloadWhileFileIsBeingWrittenKeepsPreviousSettings) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    ASSERT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 1u);

    // Another program holds the file open for writing and is part-way through new content
    HANDLE h = CreateFileW(iniPath().c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(h, INVALID_HANDLE_VALUE);
    WriteRaw(iniPath(), "[Targets]\ncalc.exe=1\nmspaint.exe=1\n");

    EXPECT_EQ(config().Reload(), ConfigLoadResult::Retry);
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"notepad.exe");
    EXPECT_TRUE(config().HasFileChanged());   // still pending: retried on the next check

    CloseHandle(h);
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_EQ(config().GetTargets().size(), 2u);
}

TEST_F(ConfigFileTest, UnreadableFileBlocksSavingUntilFixed) {
    // Larger than the 1 MB limit
    std::string huge = "[Targets]\nnotepad.exe=1\n";
    huge += std::string(1100000, ';');
    WriteRaw(iniPath(), huge);

    EXPECT_FALSE(init());
    EXPECT_FALSE(config().IsSaveAllowed());
    EXPECT_FALSE(config().Save());
    EXPECT_EQ(ReadAll(iniPath()), huge);

    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_TRUE(config().Save());
}

TEST_F(ConfigFileTest, FailedReloadKeepsPreviousSettingsAndBlocksSaving) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    ASSERT_TRUE(init());

    const std::string huge = std::string(1100000, ';');
    WriteRaw(iniPath(), huge);
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Failed);
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_FALSE(config().Save());
    EXPECT_EQ(ReadAll(iniPath()), huge);
}

TEST_F(ConfigFileTest, MalformedHeaderAppliesSettingsButBlocksSaving) {
    const std::string broken =
        "[Logging]\nLogLevel=DEBUG\n[Targets\nnotepad.exe=1\n";
    WriteRaw(iniPath(), broken);

    EXPECT_TRUE(init());                                   // same as before: the file is used
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_DEBUG);
    EXPECT_FALSE(config().IsSaveAllowed());
    EXPECT_FALSE(config().Save());
    EXPECT_EQ(ReadAll(iniPath()), broken);

    WriteRaw(iniPath(), "[Logging]\nLogLevel=DEBUG\n[Targets]\nnotepad.exe=1\n");
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_TRUE(config().Save());
}

TEST_F(ConfigFileTest, Utf16IniIsNeitherUsedNorOverwritten) {
    const std::string utf16 = Utf16LeWithBom(L"[Logging]\r\nLogEnabled=1\r\n[Targets]\r\nnotepad.exe=1\r\n");
    WriteRaw(iniPath(), utf16);

    EXPECT_FALSE(init());
    EXPECT_FALSE(config().IsSaveAllowed());
    EXPECT_FALSE(config().Save());
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), utf16);
}

TEST_F(ConfigFileTest, Utf16AtRuntimeKeepsPreviousSettings) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    ASSERT_TRUE(init());

    const std::string utf16 = Utf16LeWithBom(L"[Targets]\r\n");
    WriteRaw(iniPath(), utf16);
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Failed);
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_FALSE(config().Save());
    EXPECT_EQ(ReadAll(iniPath()), utf16);
}

TEST_F(ConfigFileTest, ReadPermissionFixResumesWithoutTimestampChange) {
    const std::string ini = "[Targets]\nnotepad.exe=1\n";
    WriteRaw(iniPath(), ini);
    const std::wstring user = CurrentUserSid();
    ASSERT_FALSE(user.empty());

    // Deny reading the contents only (attributes and timestamps stay visible)
    ASSERT_TRUE(SetDirectoryDacl(iniPath(), L"D:P(D;;0x1;;;" + user + L")(A;;FA;;;" + user + L")"));
    const auto stamp = fs::last_write_time(iniPath());
    EXPECT_FALSE(init());
    EXPECT_FALSE(config().IsSaveAllowed());

    // Fixing the permissions does not touch the last write time ...
    ASSERT_TRUE(SetDirectoryDacl(iniPath(), L"D:P(A;;FA;;;" + user + L")"));
    ASSERT_EQ(fs::last_write_time(iniPath()), stamp);

    // ... yet the next check still re-reads (the Manager's 1 s timer) and saving resumes
    EXPECT_TRUE(config().HasFileChanged());
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_TRUE(config().Save());
}

TEST_F(ConfigFileTest, RestoredFileWithOriginalTimestampIsReloaded) {
    const std::string good = "[Targets]\nnotepad.exe=1\n";
    WriteRaw(iniPath(), good);
    ASSERT_TRUE(init());
    const auto goodStamp = fs::last_write_time(iniPath());

    // Replaced by an unreadable file with a different timestamp
    WriteRaw(iniPath(), std::string(1100000, ';'));
    fs::last_write_time(iniPath(), goodStamp + std::chrono::seconds(10));
    ASSERT_TRUE(config().HasFileChanged());
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Failed);
    EXPECT_FALSE(config().IsSaveAllowed());

    // A good copy comes back with its original timestamp (e.g. restored from a backup)
    WriteRaw(iniPath(), good);
    fs::last_write_time(iniPath(), goodStamp);
    EXPECT_TRUE(config().HasFileChanged());
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_FALSE(config().HasFileChanged());
    EXPECT_TRUE(config().Save());
}

TEST_F(ConfigFileTest, InvalidUtf8TargetLineAppliesSettingsButBlocksSaving) {
    // Shift_JIS path in a target line: a full save would rewrite those bytes
    const std::string ini =
        "[Logging]\nLogLevel=DEBUG\nLogEnabled=1\n[Targets]\nC:\\\x83\x65\x83\x58\x83\x67\\a.exe=1\nnotepad.exe=1\n";
    WriteRaw(iniPath(), ini);

    EXPECT_TRUE(init());                                   // same as before: the file is used
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_DEBUG);
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad.exe"));
    EXPECT_FALSE(config().IsSaveAllowed());
    EXPECT_FALSE(config().Save());
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), ini);
}

TEST_F(ConfigFileTest, NonUtf8CommentDoesNotBlockSaving) {
    WriteRaw(iniPath(), "; \x83\x65\x83\x58\x83\x67\n[Targets]\nnotepad.exe=1\n");
    EXPECT_TRUE(init());
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_TRUE(config().Save());
}

TEST_F(ConfigFileTest, Utf8JapanesePathAllowsSaving) {
    WriteRaw(iniPath(), "\xEF\xBB\xBF[Targets]\nC:\\\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88\\a.exe=1\n");
    EXPECT_TRUE(init());
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_TRUE(config().Save());
    EXPECT_TRUE(config().PersistLogEnabled(false));
}

TEST_F(ConfigFileTest, MissingFileKeepsSettingsAndAllowsSaving) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    ASSERT_TRUE(init());
    fs::remove(iniPath());
    EXPECT_EQ(config().Reload(), ConfigLoadResult::NotFound);
    EXPECT_EQ(config().GetTargets().size(), 1u);
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_TRUE(config().Save());
    EXPECT_NE(ReadAll(iniPath()).find("notepad.exe=1"), std::string::npos);
}

// --- Legacy JSON migration ---

TEST_F(ConfigFileTest, JsonMigrationSucceedsAndKeepsJson) {
    const std::string json =
        R"({"version":1,"targets":[{"name":"notepad.exe","enabled":true},{"name":"calc.exe","enabled":false}]})";
    WriteRaw(jsonPath(), json);

    ASSERT_TRUE(init());
    EXPECT_TRUE(fs::exists(iniPath()));
    EXPECT_EQ(ReadAll(jsonPath()), json);
    ASSERT_EQ(config().GetTargets().size(), 2u);
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad.exe"));
    EXPECT_FALSE(config().IsTargetEnabled(L"calc.exe"));
    EXPECT_TRUE(config().IsSaveAllowed());

    // Later starts use the INI; the JSON is left alone
    ASSERT_EQ(config().AddTarget(L"mspaint.exe"), AddTargetResult::Added);
    ASSERT_TRUE(config().Save());
    ASSERT_TRUE(reinit());
    EXPECT_EQ(config().GetTargets().size(), 3u);
    EXPECT_EQ(ReadAll(jsonPath()), json);
}

TEST_F(ConfigFileTest, JsonMigrationFailsWhenIniCannotBeWritten) {
    const std::string json = R"({"targets":[{"name":"notepad.exe","enabled":true}]})";
    WriteRaw(jsonPath(), json);

    const std::wstring user = CurrentUserSid();
    ASSERT_FALSE(user.empty());
    // Deny "create file" in the directory while keeping read access
    ASSERT_TRUE(SetDirectoryDacl(dir_, L"D:P(D;;0x2;;;" + user + L")(A;OICI;FA;;;" + user +
                                       L")(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"));

    EXPECT_FALSE(init());
    EXPECT_FALSE(fs::exists(iniPath()));
    EXPECT_EQ(ReadAll(jsonPath()), json);
    EXPECT_FALSE(config().IsSaveAllowed());

    ASSERT_TRUE(SetDirectoryDacl(dir_, L"D:P(A;OICI;FA;;;" + user + L")(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"));
}

TEST_F(ConfigFileTest, JsonWithoutTargetsArrayFails) {
    const std::string json = R"({"version":1})";
    WriteRaw(jsonPath(), json);
    EXPECT_FALSE(init());
    EXPECT_FALSE(fs::exists(iniPath()));
    EXPECT_EQ(ReadAll(jsonPath()), json);
    EXPECT_FALSE(config().IsSaveAllowed());
}

TEST_F(ConfigFileTest, TruncatedJsonFails) {
    const std::string json = R"({"targets":[{"name":"notepad.exe","enabled":true}])";
    WriteRaw(jsonPath(), json);
    EXPECT_FALSE(init());
    EXPECT_FALSE(fs::exists(iniPath()));
    EXPECT_EQ(ReadAll(jsonPath()), json);
    EXPECT_FALSE(config().IsSaveAllowed());
}

TEST_F(ConfigFileTest, JsonWithUnreadableElementFails) {
    const std::string json =
        R"({"targets":[{"name":"notepad.exe","enabled":true},{"name":"calc.exe","enabled":1}]})";
    WriteRaw(jsonPath(), json);
    EXPECT_FALSE(init());
    EXPECT_FALSE(fs::exists(iniPath()));
    EXPECT_EQ(ReadAll(jsonPath()), json);
    EXPECT_FALSE(config().IsSaveAllowed());
}

TEST_F(ConfigFileTest, JsonWithUnexpectedElementsFails) {
    for (const std::string json : { std::string(R"({"targets":[null]})"),
                                    std::string(R"({"targets":["notepad.exe"]})"),
                                    std::string(R"({"targets":[{"name":""}]})"),
                                    std::string(R"({"targets":[{"name":"a\u0000.exe"}]})"),
                                    std::string(R"({"targets":[{"name":"a\n.exe"}]})"),
                                    std::string(R"({"targets":{"name":"notepad.exe"}})") }) {
        ResetConfigState();
        WriteRaw(jsonPath(), json);
        EXPECT_FALSE(init()) << json;
        EXPECT_FALSE(fs::exists(iniPath())) << json;
        EXPECT_EQ(ReadAll(jsonPath()), json);
    }
}

TEST_F(ConfigFileTest, JsonPathContainingBracketMigrates) {
    WriteRaw(jsonPath(), R"({"targets":[{"name":"C:\\Apps\\[Beta]\\a.exe","enabled":false}]})");
    ASSERT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"C:\\Apps\\[Beta]\\a.exe");
    EXPECT_FALSE(config().GetTargets()[0].enabled);
}

TEST_F(ConfigFileTest, JsonWithEmptyTargetsMigrates) {
    WriteRaw(jsonPath(), R"({"targets": []})");
    EXPECT_TRUE(init());
    EXPECT_TRUE(fs::exists(iniPath()));
    EXPECT_TRUE(config().GetTargets().empty());
    EXPECT_TRUE(config().IsSaveAllowed());
}

TEST_F(ConfigFileTest, JsonPathContainingBraceMigrates) {
    WriteRaw(jsonPath(), R"({"targets":[{"name":"C:\\Apps\\{x}\\a.exe","enabled":true}]})");
    ASSERT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"C:\\Apps\\{x}\\a.exe");

    // The migrated INI reads back to the same entry
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"C:\\Apps\\{x}\\a.exe");
}

TEST_F(ConfigFileTest, ExistingIniWinsOverUnmigratedJson) {
    const std::string ini = "[Targets]\nnotepad.exe=1\n";
    const std::string json = R"({"targets":[{"name":"calc.exe","enabled":true}]})";
    WriteRaw(iniPath(), ini);
    WriteRaw(jsonPath(), json);

    ASSERT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"notepad.exe");
    EXPECT_EQ(ReadAll(iniPath()), ini);
    EXPECT_EQ(ReadAll(jsonPath()), json);
}

// --- PersistLogEnabled ---

TEST_F(ConfigFileTest, PersistLogEnabledChangesOnlyThatLine) {
    const std::string ini =
        "; my notes\r\n[Logging]\r\nLogLevel=DEBUG\r\nLogEnabled = 1\r\n\r\n[Targets]\r\nnotepad.exe=1\r\n";
    WriteRaw(iniPath(), ini);
    ASSERT_TRUE(init());
    ASSERT_TRUE(config().IsLogEnabled());

    EXPECT_TRUE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()),
        "; my notes\r\n[Logging]\r\nLogLevel=DEBUG\r\nLogEnabled = 0\r\n\r\n[Targets]\r\nnotepad.exe=1\r\n");
    EXPECT_TRUE(config().IsLogEnabled());   // memory untouched until the next reload

    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_FALSE(config().IsLogEnabled());
    EXPECT_EQ(config().GetLogLevel(), LogLevel::LOG_DEBUG);
}

TEST_F(ConfigFileTest, PersistLogEnabledHandlesBomCaseDuplicatesAndSections) {
    const std::string ini =
        "\xEF\xBB\xBF[LOGGING]\nlogenabled=1\n[Targets]\nnotepad.exe=1\n[logging]\n  LOGENABLED=yes\nLogEnabled=on\n";
    WriteRaw(iniPath(), ini);
    ASSERT_TRUE(init());

    EXPECT_TRUE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()),
        "\xEF\xBB\xBF[LOGGING]\nlogenabled=0\n[Targets]\nnotepad.exe=1\n[logging]\n  LOGENABLED=0\nLogEnabled=0\n");

    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_FALSE(config().IsLogEnabled());
    EXPECT_EQ(config().GetTargets().size(), 1u);
}

TEST_F(ConfigFileTest, PersistLogEnabledAddsMissingKey) {
    WriteRaw(iniPath(), "[Logging]\nLogLevel=INFO\n[Targets]\nnotepad.exe=1\n");
    ASSERT_TRUE(init());
    EXPECT_TRUE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), "[Logging]\nLogEnabled=0\nLogLevel=INFO\n[Targets]\nnotepad.exe=1\n");
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_FALSE(config().IsLogEnabled());
}

TEST_F(ConfigFileTest, PersistLogEnabledAddsMissingSection) {
    WriteRaw(iniPath(), "[Targets]\r\nnotepad.exe=1");
    ASSERT_TRUE(init());
    EXPECT_TRUE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), "[Targets]\r\nnotepad.exe=1\r\n[Logging]\r\nLogEnabled=0\r\n");
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_FALSE(config().IsLogEnabled());
    EXPECT_EQ(config().GetTargets().size(), 1u);
}

TEST_F(ConfigFileTest, PersistLogEnabledSameValueDoesNotWrite) {
    const std::string ini = "[Logging]\nLogEnabled=0\n[Targets]\n";
    WriteRaw(iniPath(), ini);
    ASSERT_TRUE(init());
    const auto before = fs::last_write_time(iniPath());
    EXPECT_TRUE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), ini);
    EXPECT_EQ(fs::last_write_time(iniPath()), before);
}

TEST_F(ConfigFileTest, PersistLogEnabledRefusesMalformedHeader) {
    const std::string ini = "[Logging\nLogEnabled=1\n[Targets]\nnotepad.exe=1\n";
    WriteRaw(iniPath(), ini);
    ASSERT_TRUE(init());
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), ini);
}

// --- Registration names (B5) ---

TEST_F(ConfigFileTest, WidenedNamesSurviveSaveAndReload) {
    ASSERT_TRUE(init());
    for (const wchar_t* name : { L"notepad++.exe", L"League of Legends.exe", L"a[1].exe" }) {
        ASSERT_EQ(config().AddTarget(name), AddTargetResult::Added) << name;
    }
    ASSERT_TRUE(config().Save());

    ASSERT_TRUE(reinit());
    ASSERT_EQ(config().GetTargets().size(), 3u);
    EXPECT_EQ(config().GetTargets()[0].name, L"notepad++.exe");
    EXPECT_EQ(config().GetTargets()[1].name, L"League of Legends.exe");
    EXPECT_EQ(config().GetTargets()[2].name, L"a[1].exe");
}

TEST_F(ConfigFileTest, ExistingWidenedNamesAndPrefixedPathsAreKept) {
    WriteRaw(iniPath(),
        "[Targets]\n"
        "notepad++.exe=1\n"
        "\\\\?\\C:\\Apps\\app.exe=1\n"
        "\\\\?\\UNC\\server\\share\\app.exe=0\n"
        "\\\\?\\C:/Apps/app2.exe=1\n");
    ASSERT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 4u);

    // Changing another target and saving keeps all of them
    ASSERT_EQ(config().AddTarget(L"calc.exe"), AddTargetResult::Added);
    ASSERT_TRUE(config().Save());
    ASSERT_TRUE(reinit());
    EXPECT_EQ(config().GetTargets().size(), 5u);
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad++.exe"));
    EXPECT_TRUE(config().IsTargetEnabled(L"\\\\?\\C:\\Apps\\app.exe"));
    EXPECT_FALSE(config().IsTargetEnabled(L"\\\\?\\UNC\\server\\share\\app.exe"));
    EXPECT_TRUE(config().IsTargetEnabled(L"\\\\?\\C:/Apps/app2.exe"));
    EXPECT_TRUE(config().IsTargetEnabled(L"calc.exe"));
}

TEST_F(ConfigFileTest, ExistingLongNameIsKept) {
    // The 259-character name an older Manager registered (255 'a' + ".exe"): still loaded and
    // kept through a save of another change (the name limit stays at 260)
    const std::string name = std::string(255, 'a') + ".exe";
    WriteRaw(iniPath(), "[Targets]\n" + name + "=1\nnotepad.exe=1\n");
    ASSERT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 2u);
    ASSERT_EQ(config().AddTarget(L"calc.exe"), AddTargetResult::Added);
    ASSERT_TRUE(config().Save());
    ASSERT_TRUE(reinit());
    EXPECT_EQ(config().GetTargets().size(), 3u);
    EXPECT_TRUE(config().IsTargetEnabled(std::wstring(255, L'a') + L".exe"));
}

TEST_F(ConfigFileTest, ExistingPathWithDelIsKept) {
    // U+007F is a legal file name character and was accepted before: keep it on save
    WriteRaw(iniPath(), "[Targets]\nC:\\Apps\\a\x7F" "b\\app.exe=1\n");
    ASSERT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 1u);
    ASSERT_EQ(config().AddTarget(L"calc.exe"), AddTargetResult::Added);
    ASSERT_TRUE(config().Save());
    ASSERT_TRUE(reinit());
    EXPECT_EQ(config().GetTargets().size(), 2u);
    EXPECT_TRUE(config().IsTargetEnabled(L"C:\\Apps\\a\x7F" L"b\\app.exe"));
}

TEST_F(ConfigFileTest, SurrogatePairPathSurvivesSaveAndReload) {
    const std::wstring path = L"C:\\Apps\\\U0001F600\\a.exe";
    ASSERT_TRUE(init());
    ASSERT_EQ(config().AddTarget(path), AddTargetResult::Added);
    EXPECT_EQ(config().AddTarget(L"C:\\Apps\\\xD800" L"x\\a.exe"), AddTargetResult::Invalid);
    ASSERT_TRUE(config().Save());
    ASSERT_TRUE(reinit());
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, path);
}

TEST_F(ConfigFileTest, InvalidUtf8TargetKeyIsNotApplied) {
    // Shift_JIS path: not turned into U+FFFD and applied; the other lines still are
    WriteRaw(iniPath(), "[Targets]\nC:\\\x83\x65\x83\x58\x83\x67\\a.exe=1\nnotepad.exe=1\n");
    EXPECT_TRUE(init());
    ASSERT_EQ(config().GetTargets().size(), 1u);
    EXPECT_EQ(config().GetTargets()[0].name, L"notepad.exe");
    EXPECT_FALSE(config().IsSaveAllowed());
}

TEST_F(ConfigFileTest, JsonWithNamesTheIniCannotStoreFails) {
    for (const std::string json : { std::string(R"({"targets":[{"name":"[game].exe"}]})"),
                                    std::string(R"({"targets":[{"name":"a=b.exe"}]})"),
                                    std::string(R"({"targets":[{"name":";app.exe"}]})"),
                                    std::string(R"({"targets":[{"name":" app.exe"}]})") }) {
        ResetConfigState();
        WriteRaw(jsonPath(), json);
        EXPECT_FALSE(init()) << json;
        EXPECT_FALSE(fs::exists(iniPath())) << json;
        EXPECT_EQ(ReadAll(jsonPath()), json);
        EXPECT_NE(config().DescribeSaveBlock().find(L"could not be migrated"), std::wstring::npos);
    }
}

TEST_F(ConfigFileTest, JsonWithWidenedNameMigrates) {
    WriteRaw(jsonPath(), R"({"targets":[{"name":"notepad++.exe"},{"name":"League of Legends.exe","enabled":false}]})");
    ASSERT_TRUE(init());
    ASSERT_TRUE(reinit());   // read back from the INI
    ASSERT_EQ(config().GetTargets().size(), 2u);
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad++.exe"));
    EXPECT_EQ(config().GetTargets()[1].name, L"League of Legends.exe");
    EXPECT_FALSE(config().GetTargets()[1].enabled);
}

// --- Why saving is blocked (kept specific through Initialize and Reload) ---

TEST_F(ConfigFileTest, SaveBlockReasonIsSpecific) {
    struct Case { std::string content; const wchar_t* expected; bool initOk; };
    const Case cases[] = {
        { "[Targets]\n" + std::string(1100000, ';'), L"could not be read", false },
        { Utf16LeWithBom(L"[Targets]\r\nnotepad.exe=1\r\n"), L"not UTF-8 text", false },
        { "[Logging]\nLogLevel=INFO\n[Targets\nnotepad.exe=1\n", L"malformed section header at line 3", true },
        { "[Targets]\nC:\\\x83\x65\\a.exe=1\n", L"line 2 is not valid UTF-8", true },
    };
    for (const auto& c : cases) {
        ResetConfigState();
        WriteRaw(iniPath(), c.content);
        EXPECT_EQ(init(), c.initOk) << c.expected;
        EXPECT_FALSE(config().IsSaveAllowed()) << c.expected;
        EXPECT_FALSE(config().Save()) << c.expected;
        EXPECT_NE(config().DescribeSaveBlock().find(c.expected), std::wstring::npos)
            << "got: " << config().DescribeSaveBlock();

        // The same reason after a reload of the unchanged file
        config().Reload();
        EXPECT_NE(config().DescribeSaveBlock().find(c.expected), std::wstring::npos) << c.expected;

        // Fixed file: saving comes back and the reason is cleared
        WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
        EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
        EXPECT_TRUE(config().IsSaveAllowed());
        EXPECT_TRUE(config().DescribeSaveBlock().empty());
        EXPECT_TRUE(config().Save());
    }
}

TEST_F(ConfigFileTest, SaveBlockReasonWhenFileStaysBusyAtStartup) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    HANDLE h = CreateFileW(iniPath().c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(h, INVALID_HANDLE_VALUE);
    EXPECT_FALSE(init());   // gives up after ~2 s of retries
    CloseHandle(h);
    EXPECT_NE(config().DescribeSaveBlock().find(L"being written"), std::wstring::npos);
    EXPECT_TRUE(config().HasFileChanged());
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_TRUE(config().IsSaveAllowed());
}

TEST_F(ConfigFileTest, PersistLogEnabledRefusesMissingFile) {
    WriteRaw(iniPath(), "[Targets]\n");
    ASSERT_TRUE(init());
    fs::remove(iniPath());
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_FALSE(fs::exists(iniPath()));
}

// --- A file weaker than the Service program, and a file changed after it was read ---

namespace {
size_t CountTempFiles(const fs::path& dir) {
    size_t n = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() == L".tmp") ++n;
    }
    return n;
}
bool IsElevatedToken() {
    HANDLE token = nullptr;
    TOKEN_ELEVATION elevation = {};
    DWORD size = 0;
    const bool ok = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
        GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) &&
        elevation.TokenIsElevated != 0;
    if (token) CloseHandle(token);
    return ok;
}
std::wstring OwnerOf(const fs::path& p) {
    FileSecurityInfo sec;
    return ReadFileSecurityOf(p.wstring(), sec) ? sec.ownerSid : std::wstring();
}
const auto kRefuse = [](const FileSecurityInfo&, bool) { return false; };
const auto kAccept = [](const FileSecurityInfo&, bool) { return true; };
}  // namespace

// The Service does not start on such a file and does not touch it
TEST_F(ConfigFileTest, EnforceRefusesAnUntrustedFileAtStartup) {
    const std::string ini = "[Targets]\nnotepad.exe=1\n";
    WriteRaw(iniPath(), ini);
    setTrust(kRefuse);
    EXPECT_FALSE(init(TrustCheck::Enforce));
    EXPECT_TRUE(config().GetTargets().empty());
    EXPECT_FALSE(config().IsSaveAllowed());
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), ini);
}

// A reload keeps the previous settings, and the fixed file is read even with the same timestamp
TEST_F(ConfigFileTest, EnforceReloadOfAnUntrustedFileKeepsThePreviousSettings) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    ASSERT_TRUE(init(TrustCheck::Enforce));
    WriteRaw(iniPath(), "[Targets]\ncalc.exe=1\n");
    setTrust(kRefuse);
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Failed);
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad.exe"));
    EXPECT_FALSE(config().IsTargetEnabled(L"calc.exe"));
    EXPECT_TRUE(config().HasFileChanged());
    setTrust(kAccept);
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_TRUE(config().IsTargetEnabled(L"calc.exe"));
}

// The Manager shows the file but does not write it until it is fixed
TEST_F(ConfigFileTest, GuardWritesShowsAnUntrustedFileButDoesNotSaveIt) {
    const std::string ini = "[Targets]\nnotepad.exe=1\n";
    WriteRaw(iniPath(), ini);
    setTrust(kRefuse);
    ASSERT_TRUE(init(TrustCheck::GuardWrites));
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad.exe"));
    EXPECT_FALSE(config().IsSaveAllowed());
    EXPECT_FALSE(config().HasFileChanged());   // not read again at every check
    ASSERT_EQ(config().AddTarget(L"calc.exe"), AddTargetResult::Added);
    EXPECT_FALSE(config().Save());
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), ini);

    setTrust(kAccept);   // the permissions were fixed
    EXPECT_TRUE(config().Save());
    EXPECT_TRUE(config().IsSaveAllowed());
    EXPECT_NE(ReadAll(iniPath()).find("calc.exe=1"), std::string::npos);
}

// The new file is checked before it replaces the INI: refused, the INI and no temp file remain
TEST_F(ConfigFileTest, ARefusedNewFileKeepsTheIni) {
    ASSERT_TRUE(init());
    const std::string before = ReadAll(iniPath());
    bool newFileJudged = false;
    setTrust([&](const FileSecurityInfo&, bool newFile) {
        if (!newFile) return true;
        newFileJudged = true;
        return false;
    });
    ASSERT_EQ(config().AddTarget(L"notepad.exe"), AddTargetResult::Added);
    EXPECT_FALSE(config().Save());
    EXPECT_TRUE(newFileJudged);
    EXPECT_EQ(ReadAll(iniPath()), before);
    EXPECT_EQ(CountTempFiles(dir_), 0u);
    newFileJudged = false;
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_TRUE(newFileJudged);
    EXPECT_EQ(ReadAll(iniPath()), before);
}

// The legacy JSON of such a file becomes no INI, for the Service and for the Manager
TEST_F(ConfigFileTest, AnUntrustedLegacyJsonIsNotMigrated) {
    const std::string json = R"({"version":1,"targets":[{"name":"notepad.exe","enabled":true}]})";
    for (const TrustCheck trust : { TrustCheck::Enforce, TrustCheck::GuardWrites }) {
        WriteRaw(jsonPath(), json);
        ResetConfigState();
        setTrust(kRefuse);
        EXPECT_FALSE(init(trust));
        EXPECT_FALSE(fs::exists(iniPath()));
        EXPECT_EQ(ReadAll(jsonPath()), json);
        EXPECT_FALSE(config().IsSaveAllowed());
    }
}

// A full save does not overwrite a file that changed after it was read (same timestamp included)
TEST_F(ConfigFileTest, SaveRefusesAFileChangedAfterItWasRead) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    ASSERT_TRUE(init());
    const auto stamp = fs::last_write_time(iniPath());
    const std::string edited = "[Targets]\ncalc.exe=1\n";
    WriteRaw(iniPath(), edited);
    fs::last_write_time(iniPath(), stamp);
    ASSERT_EQ(config().AddTarget(L"mspaint.exe"), AddTargetResult::Added);
    EXPECT_FALSE(config().Save());
    EXPECT_EQ(ReadAll(iniPath()), edited);
    EXPECT_TRUE(config().HasFileChanged());   // read again at the next check
    EXPECT_EQ(config().Reload(), ConfigLoadResult::Ok);
    EXPECT_TRUE(config().IsTargetEnabled(L"calc.exe"));
    EXPECT_TRUE(config().Save());
}

TEST_F(ConfigFileTest, SaveWritesAnUnchangedOrMissingFile) {
    ASSERT_TRUE(init());
    ASSERT_EQ(config().AddTarget(L"notepad.exe"), AddTargetResult::Added);
    EXPECT_TRUE(config().Save());
    ASSERT_EQ(config().AddTarget(L"calc.exe"), AddTargetResult::Added);
    EXPECT_TRUE(config().Save());   // its own write is what it last wrote
    // a line update by the Service with the same value leaves the bytes as they are
    EXPECT_TRUE(config().PersistLogEnabled(config().IsLogEnabled()));
    ASSERT_EQ(config().AddTarget(L"mspaint.exe"), AddTargetResult::Added);
    EXPECT_TRUE(config().Save());
    fs::remove(iniPath());
    EXPECT_TRUE(config().Save());
    EXPECT_NE(ReadAll(iniPath()).find("mspaint.exe=1"), std::string::npos);
}

// The Manager showed a refused file and the file is gone: the settings shown never become an INI
TEST_F(ConfigFileTest, SettingsShownFromARefusedFileAreNotSavedWhenItIsGone) {
    WriteRaw(iniPath(), "[Targets]\nnotepad.exe=1\n");
    setTrust(kRefuse);
    ASSERT_TRUE(init(TrustCheck::GuardWrites));
    fs::remove(iniPath());
    setTrust(kAccept);   // whatever a new file would be
    EXPECT_FALSE(config().Save());
    EXPECT_FALSE(fs::exists(iniPath()));
    EXPECT_EQ(config().Reload(), ConfigLoadResult::NotFound);
    EXPECT_FALSE(config().Save());
    EXPECT_FALSE(fs::exists(iniPath()));
    EXPECT_FALSE(config().IsSaveAllowed());
}

// A file on a volume without ACLs is accepted only when the program is on one too
TEST_F(ConfigFileTest, ANoAclFileIsRefusedWhenTheProgramKeepsAcls) {
    setTrust(nullptr);
    const fs::path program = dir_ / L"UnLeaf_Service.exe";
    WriteRaw(program, "stand-in");
    setProgramPath(program.wstring());
    ASSERT_EQ(VolumeAclSupport(program.wstring()), AclSupport::Yes);   // the temp folder is on NTFS
    FileSecurityInfo programSec;
    ASSERT_TRUE(ReadFileSecurityOf(program.wstring(), programSec));
    ASSERT_FALSE(programSec.volumeId.empty());
    // As ReadWholeFile reports a file on FAT32/exFAT, given the program's own volume id so that
    // only the program keeping ACLs refuses it (the volume comparison: SameVolumeWithoutAclsTest)
    FileSecurityInfo noAcls;
    noAcls.aclsSupported = false;
    noAcls.volumeKnown = true;
    noAcls.volumeId = programSec.volumeId;
    std::wstring why;
    EXPECT_FALSE(callIsTrustedFile(noAcls, why));
    EXPECT_FALSE(why.empty());
    setProgramPath((dir_ / L"missing.exe").wstring());
    EXPECT_FALSE(callIsTrustedFile(noAcls, why));
}

namespace {
// Sets the owner of a file (the token must be able to: its own SID, or Administrators when elevated)
bool SetOwner(const fs::path& p, const std::wstring& sidText) {
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText.c_str(), &sid)) return false;
    const DWORD err = SetNamedSecurityInfoW(const_cast<LPWSTR>(p.c_str()), SE_FILE_OBJECT,
                                            OWNER_SECURITY_INFORMATION, sid, nullptr, nullptr, nullptr);
    LocalFree(sid);
    return err == ERROR_SUCCESS;
}
// Sets the mandatory integrity label of a file from an SDDL "S:(ML;;NW;;;HI)"
bool SetLabel(const fs::path& p, const wchar_t* sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) return false;
    BOOL present = FALSE, defaulted = FALSE;
    PACL sacl = nullptr;
    GetSecurityDescriptorSacl(sd, &present, &sacl, &defaulted);
    const DWORD err = SetNamedSecurityInfoW(const_cast<LPWSTR>(p.c_str()), SE_FILE_OBJECT,
                                            LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, sacl);
    LocalFree(sd);
    return err == ERROR_SUCCESS;
}
DWORD WriteLevelOf(const fs::path& p) {
    FileSecurityInfo sec;
    return ReadFileSecurityOf(p.wstring(), sec) ? sec.writeLevel : 0xFFFFFFFF;
}

// While alive, new objects of this process get `sidText` as their default owner
class DefaultOwner {
public:
    explicit DefaultOwner(const std::wstring& sidText) {
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, &token_)) return;
        DWORD len = 0;
        GetTokenInformation(token_, TokenOwner, nullptr, 0, &len);
        saved_.resize(len);
        if (!GetTokenInformation(token_, TokenOwner, saved_.data(), len, &len)) return;
        PSID sid = nullptr;
        if (!ConvertStringSidToSidW(sidText.c_str(), &sid)) return;
        TOKEN_OWNER owner{ sid };
        ok_ = SetTokenInformation(token_, TokenOwner, &owner, sizeof(owner)) != FALSE;
        LocalFree(sid);
    }
    ~DefaultOwner() {
        if (ok_) SetTokenInformation(token_, TokenOwner, saved_.data(), static_cast<DWORD>(saved_.size()));
        if (token_) CloseHandle(token_);
    }
    bool ok() const { return ok_; }
private:
    HANDLE token_ = nullptr;
    std::vector<BYTE> saved_;
    bool ok_ = false;
};
}  // namespace

// The real check, with real permissions (needs an elevated token to set the owners)
TEST_F(ConfigFileTest, RealPermissionsAreComparedWithTheServiceProgram) {
    if (!IsElevatedToken()) GTEST_SKIP() << "needs an elevated token";
    const std::wstring user = CurrentUserSid();
    const std::wstring admins = L"S-1-5-32-544";
    const std::wstring guarded = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200a9;;;BU)";
    const fs::path program = dir_ / L"UnLeaf_Service.exe";
    WriteRaw(program, "stand-in for the Service program");
    ASSERT_TRUE(SetDirectoryDacl(program, guarded));   // users only run it
    ASSERT_TRUE(SetOwner(program, admins));
    const std::string ini = "[Targets]\nnotepad.exe=1\n";
    WriteRaw(iniPath(), ini);

    // 1. Users may write the INI, not the program
    ASSERT_TRUE(SetDirectoryDacl(iniPath(), L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1301bf;;;AU)"));
    ASSERT_TRUE(SetOwner(iniPath(), admins));
    ResetConfigState();
    setTrust(nullptr);
    EXPECT_FALSE(init(TrustCheck::Enforce));

    // 2. Refused only for its owner (the same permissions as the program): not used, not rewritten
    ASSERT_TRUE(SetDirectoryDacl(iniPath(), guarded));
    ASSERT_TRUE(SetOwner(iniPath(), user));
    ASSERT_EQ(OwnerOf(iniPath()), user);
    ResetConfigState();
    setTrust(nullptr);
    EXPECT_FALSE(init(TrustCheck::Enforce));
    ResetConfigState();
    setTrust(nullptr);
    ASSERT_TRUE(init(TrustCheck::GuardWrites));
    ASSERT_EQ(config().AddTarget(L"calc.exe"), AddTargetResult::Added);
    EXPECT_FALSE(config().Save());
    EXPECT_FALSE(config().PersistLogEnabled(false));
    EXPECT_EQ(ReadAll(iniPath()), ini);
    EXPECT_EQ(OwnerOf(iniPath()), user);

    // 3. Owned by Administrators: accepted. A save by a process whose default owner is the user
    //    still leaves Administrators as the owner, and the Service accepts what was saved
    ASSERT_TRUE(SetOwner(iniPath(), admins));
    ResetConfigState();
    setTrust(nullptr);
    ASSERT_TRUE(init(TrustCheck::GuardWrites));
    {
        DefaultOwner asUser(user);
        ASSERT_TRUE(asUser.ok());
        const fs::path probe = dir_ / L"probe.txt";
        WriteRaw(probe, "x");
        ASSERT_EQ(OwnerOf(probe), user);   // the premise: new files would be the user's
        ASSERT_EQ(config().AddTarget(L"calc.exe"), AddTargetResult::Added);
        ASSERT_TRUE(config().Save());
        EXPECT_EQ(OwnerOf(iniPath()), admins);
        ASSERT_EQ(config().AddTarget(L"mspaint.exe"), AddTargetResult::Added);
        EXPECT_TRUE(config().Save());
        EXPECT_TRUE(config().PersistLogEnabled(false));
        EXPECT_EQ(OwnerOf(iniPath()), admins);
    }
    ResetConfigState();
    setTrust(nullptr);
    EXPECT_TRUE(init(TrustCheck::Enforce));
    EXPECT_TRUE(config().IsTargetEnabled(L"mspaint.exe"));
    EXPECT_FALSE(config().IsLogEnabled());

    // 4. The program and the INI both labelled High (no-write-up): a save keeps the INI's label
    ASSERT_TRUE(SetLabel(program, L"S:(ML;;NW;;;HI)"));
    ASSERT_TRUE(SetLabel(iniPath(), L"S:(ML;;NW;;;HI)"));
    ASSERT_EQ(WriteLevelOf(iniPath()), 0x3000u);
    ResetConfigState();
    setTrust(nullptr);
    ASSERT_TRUE(init(TrustCheck::GuardWrites));
    ASSERT_EQ(config().AddTarget(L"notepad2.exe"), AddTargetResult::Added);
    EXPECT_TRUE(config().Save());
    EXPECT_EQ(WriteLevelOf(iniPath()), 0x3000u);
    EXPECT_TRUE(config().PersistLogEnabled(true));
    EXPECT_EQ(WriteLevelOf(iniPath()), 0x3000u);
    ResetConfigState();
    setTrust(nullptr);
    EXPECT_TRUE(init(TrustCheck::Enforce));
    EXPECT_TRUE(config().IsTargetEnabled(L"notepad2.exe"));
}
