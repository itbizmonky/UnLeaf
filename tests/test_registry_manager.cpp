// UnLeaf Unit Tests - Registry policy manager (ownership records, manifest, removal)
// The registry tests run against a throw-away key under HKEY_CURRENT_USER (no admin rights
// needed); the product code only ever uses HKEY_LOCAL_MACHINE.

#include <gtest/gtest.h>
#include "common/registry_manager.h"
#include <aclapi.h>
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace unleaf;
namespace fs = std::filesystem;

namespace {

constexpr wchar_t kSystemSid[] = L"S-1-5-18";
constexpr wchar_t kAdminsSid[] = L"S-1-5-32-544";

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

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void WriteRaw(const fs::path& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

// ---- registry helpers (keys are relative to HKEY_CURRENT_USER) ----

bool RegGet(const std::wstring& key, const std::wstring& name, DWORD& value) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_QUERY_VALUE, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0, size = sizeof(DWORD);
    const LONG r = RegQueryValueExW(h, name.c_str(), nullptr, &type, reinterpret_cast<BYTE*>(&value), &size);
    RegCloseKey(h);
    return r == ERROR_SUCCESS && type == REG_DWORD;
}

void RegPut(const std::wstring& key, const std::wstring& name, DWORD value) {
    HKEY h = nullptr;
    ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE,
                              nullptr, &h, nullptr), ERROR_SUCCESS);
    ASSERT_EQ(RegSetValueExW(h, name.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                             sizeof(DWORD)), ERROR_SUCCESS);
    RegCloseKey(h);
}

void RegPutString(const std::wstring& key, const std::wstring& name, const std::wstring& value) {
    HKEY h = nullptr;
    ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE,
                              nullptr, &h, nullptr), ERROR_SUCCESS);
    ASSERT_EQ(RegSetValueExW(h, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                             static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))), ERROR_SUCCESS);
    RegCloseKey(h);
}

void RegCreate(const std::wstring& key) {
    HKEY h = nullptr;
    ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE,
                              nullptr, &h, nullptr), ERROR_SUCCESS);
    RegCloseKey(h);
}

void RegDel(const std::wstring& key, const std::wstring& name) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_SET_VALUE, &h) == ERROR_SUCCESS) {
        RegDeleteValueW(h, name.c_str());
        RegCloseKey(h);
    }
}

bool RegHasKey(const std::wstring& key) {
    HKEY h = nullptr;
    const LONG r = RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &h);
    if (r == ERROR_SUCCESS) RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

bool SetKeyDacl(const std::wstring& key, const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    HKEY h = nullptr;
    bool ok = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, WRITE_DAC, &h) == ERROR_SUCCESS) {
        ok = RegSetKeySecurity(h, DACL_SECURITY_INFORMATION, sd) == ERROR_SUCCESS;
        RegCloseKey(h);
    }
    LocalFree(sd);
    return ok;
}

// Replaces the DACL of a file by exactly `sddl` (protected)
bool SetFileDacl(const fs::path& path, const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    const DWORD err = SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, dacl, nullptr);
    LocalFree(sd);
    return err == ERROR_SUCCESS;
}

// ---- manifest helpers ----

bool SameEntry(const manifest::Entry& a, const manifest::Entry& b) {
    return a.kind == b.kind && a.exeName == b.exeName && a.valueName == b.valueName &&
           a.original == b.original && a.createdKeys == b.createdKeys;
}

manifest::Entry IfeoEntry(const std::wstring& name, std::optional<DWORD> original = std::nullopt,
                          uint8_t created = 0) {
    manifest::Entry e;
    e.kind = PolicyKind::IFEO;
    e.exeName = name;
    e.original = original;
    e.createdKeys = created;
    return e;
}

manifest::Entry PtEntry(const std::wstring& name, const std::wstring& path,
                        std::optional<DWORD> original = std::nullopt) {
    manifest::Entry e;
    e.kind = PolicyKind::POWER_THROTTLING;
    e.exeName = name;
    e.valueName = path;
    e.original = original;
    return e;
}

} // anonymous namespace

// ============================================================
// Manifest format (pure functions)
// ============================================================

TEST(ManifestFormatTest, CurrentFormatRoundTripsAnyName) {
    const std::vector<manifest::Entry> in = {
        IfeoEntry(L"chrome.exe", std::nullopt, 3),
        IfeoEntry(L";odd.exe", 2, 1),                         // would be a comment as a bare line
        IfeoEntry(L"[helper].exe", 3, 0),                     // would be a section header
        IfeoEntry(L"\u30C6\u30B9\u30C8.exe", 5, 2),           // Japanese
        PtEntry(L"chrome.exe", L"c:\\program files\\=odd\\chrome.exe", 1),   // '=' in the path
        PtEntry(L"\u30C6\u30B9\u30C8.exe", L"c:\\\u30A2\u30D7\u30EA\\\u30C6\u30B9\u30C8.exe"),
    };
    std::string bytes;
    ASSERT_TRUE(manifest::Serialize(in, bytes));
    ASSERT_GE(bytes.size(), 3u);
    EXPECT_EQ(bytes.substr(0, 3), "\xEF\xBB\xBF");

    const manifest::ParseResult out = manifest::Parse(bytes);
    ASSERT_TRUE(out.ok) << out.line;
    EXPECT_EQ(out.format, manifest::Format::Current);
    ASSERT_EQ(out.entries.size(), in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        manifest::Entry expected = in[i];
        expected.exeName = FoldCase(expected.exeName);   // names are stored folded
        EXPECT_TRUE(SameEntry(out.entries[i], expected)) << i;
    }
}

TEST(ManifestFormatTest, LegacyFormatIsReadWithoutRestoreInformation) {
    // Latin-1 byte 0xE9 (é) in the path, as the legacy writer produced it
    const std::string bytes =
        "; UnLeaf Registry Policy Manifest - Auto-managed\r\n"
        "[IFEOPolicies]\r\n"
        "chrome.exe\r\n"
        "\r\n"
        "[PowerThrottlePolicies]\r\n"
        "c:\\program files\\caf\xE9\\chrome.exe=chrome.exe\r\n";
    const manifest::ParseResult out = manifest::Parse(bytes);
    ASSERT_TRUE(out.ok) << out.reason;
    EXPECT_EQ(out.format, manifest::Format::Legacy);
    ASSERT_EQ(out.entries.size(), 2u);
    EXPECT_TRUE(SameEntry(out.entries[0], IfeoEntry(L"chrome.exe")));
    EXPECT_TRUE(SameEntry(out.entries[1], PtEntry(L"chrome.exe", L"c:\\program files\\caf\u00E9\\chrome.exe")));
}

TEST(ManifestFormatTest, LegacyAppliedPoliciesSectionIsRead) {
    const manifest::ParseResult out = manifest::Parse(
        "[AppliedPolicies]\r\nchrome.exe=c:\\x\\chrome.exe\r\n");
    ASSERT_TRUE(out.ok) << out.reason;
    ASSERT_EQ(out.entries.size(), 2u);
    EXPECT_TRUE(SameEntry(out.entries[0], IfeoEntry(L"chrome.exe")));
    EXPECT_TRUE(SameEntry(out.entries[1], PtEntry(L"chrome.exe", L"c:\\x\\chrome.exe")));
}

// The legacy writer wrote exe names as they were: "[helper].exe" and ";odd.exe" are names
TEST(ManifestFormatTest, LegacyNamesThatLookLikeHeadersAreReadTogetherWithPtLines) {
    const std::string bytes =
        "; UnLeaf Registry Policy Manifest - Auto-managed\r\n"
        "[IFEOPolicies]\r\n"
        ";odd.exe\r\n"
        "[helper].exe\r\n"
        "chrome.exe\r\n"
        "\r\n"
        "[PowerThrottlePolicies]\r\n"
        "c:\\apps\\chrome.exe=chrome.exe\r\n";
    const manifest::ParseResult out = manifest::Parse(bytes);
    ASSERT_TRUE(out.ok) << out.reason << " line " << out.line;
    ASSERT_EQ(out.entries.size(), 4u);
    EXPECT_EQ(out.entries[0].exeName, L";odd.exe");
    EXPECT_EQ(out.entries[1].exeName, L"[helper].exe");
    EXPECT_EQ(out.entries[2].exeName, L"chrome.exe");
    EXPECT_EQ(out.entries[3].kind, PolicyKind::POWER_THROTTLING);
}

// A legacy line is split with the legacy comparison (ASCII-only lower-casing): the halves
// "Ä.exe=x.exe" and "ä.exe=x.exe" differ there, so the split is at the last '='
TEST(ManifestFormatTest, LegacyPtLineIsSplitWithTheLegacyRule) {
    const std::string bytes =
        "[IFEOPolicies]\r\n\r\n"
        "[PowerThrottlePolicies]\r\n"
        "c:\\x\\\xC4.exe=x.exe=\xE4.exe=x.exe\r\n";
    const manifest::ParseResult out = manifest::Parse(bytes);
    ASSERT_TRUE(out.ok) << out.reason;
    ASSERT_EQ(out.entries.size(), 1u);
    EXPECT_EQ(out.entries[0].valueName, L"c:\\x\\\u00C4.exe=x.exe=\u00E4.exe");
    EXPECT_EQ(out.entries[0].exeName, L"x.exe");
}

TEST(ManifestFormatTest, ContentThatCannotBeInterpretedCompletelyIsRejected) {
    const std::string bom = "\xEF\xBB\xBF";
    std::string nulInPath = bom + "[Format]\nVersion=2\nT\tchrome.exe\t-\tc:\\x";
    nulInPath.push_back('\0');
    nulInPath += "y.exe\n";
    const std::vector<std::pair<const char*, std::string>> cases = {
        {"version", bom + "[Format]\nVersion=3\n"},
        {"no version", bom + "[Format]\n"},
        {"bad utf-8", bom + "[Format]\nVersion=2\nI\t\xFF\xFE.exe\t-\t0\n"},
        {"unknown line", bom + "[Format]\nVersion=2\nX\tfoo\n"},
        {"fields", bom + "[Format]\nVersion=2\nI\tchrome.exe\t-\n"},
        {"original", bom + "[Format]\nVersion=2\nI\tchrome.exe\tx\t0\n"},
        {"created bits", bom + "[Format]\nVersion=2\nI\tchrome.exe\t-\t9\n"},
        {"ifeo backslash", bom + "[Format]\nVersion=2\nI\ta\\b.exe\t-\t0\n"},
        {"entry before version", bom + "I\tchrome.exe\t-\t0\n"},
        // the BOM was lost from a current-format file
        {"bom lost", "[Format]\nVersion=2\nI\tchrome.exe\t-\t0\n"},
        // truncated / damaged legacy content
        {"pt line without =", "[PowerThrottlePolicies]\r\nc:\\x\\chrome.exe\r\n"},
        {"line before any header", "c:\\x\r\n[IFEOPolicies]\r\n"},
        {"unknown header", "[Other]\r\nfoo\r\n"},
        {"ifeo name with backslash", "[IFEOPolicies]\r\na\\b.exe\r\n"},
        {"ifeo name too long", "[IFEOPolicies]\r\n" + std::string(260, 'a') + ".exe\r\n"},
        {"header-like non-exe", "[IFEOPolicies]\r\n[chrome\r\n"},
        {"applied without =", "[AppliedPolicies]\r\nchrome.exe\r\n"},
        // cut off before the sections, or never had any
        {"empty file", ""},
        {"only a comment", "; UnLeaf Registry Policy Manifest - Auto-managed\r\n"},
        {"only the IFEO header", "[IFEOPolicies]\r\nchrome.exe\r\n"},
        // current format: whole lines only, real paths, no control characters
        {"no final newline", bom + "[Format]\nVersion=2\nT\tchrome.exe\t-\tc:\\x\\chrome.exe"},
        {"cut inside the path", bom + "[Format]\nVersion=2\nT\tchrome.exe\t-\tc:\\x\\chro"},
        {"relative path", bom + "[Format]\nVersion=2\nT\tchrome.exe\t-\tchrome.exe\n"},
        {"nul in a path", nulInPath},
    };
    for (const auto& [label, bytes] : cases) {
        EXPECT_FALSE(manifest::Parse(bytes).ok) << label;
    }
}

TEST(ManifestFormatTest, LegacyContentCutInsideALineOrWithControlCharactersIsRejected) {
    // No newline at the end: the writer ended every line with one
    EXPECT_FALSE(manifest::Parse("[IFEOPolicies]\r\nchrome.exe\r\n\r\n"
                                 "[PowerThrottlePolicies]\r\nc:\\x\\chrome.exe=chrome.exe").ok);
    EXPECT_FALSE(manifest::Parse("[IFEOPolicies]\r\nchro").ok);
    // A control character would cut a registry value name short
    std::string nul = "[IFEOPolicies]\r\n\r\n[PowerThrottlePolicies]\r\nc:\\x";
    nul.push_back('\0');
    nul += "y\\a.exe=a.exe\r\n";
    EXPECT_FALSE(manifest::Parse(nul).ok);
    EXPECT_FALSE(manifest::Parse("[AppliedPolicies]\r\na.exe=c:\\x\x01\\a.exe\r\n").ok);
    // The same content with whole lines is fine
    EXPECT_TRUE(manifest::Parse("[IFEOPolicies]\r\nchrome.exe\r\n\r\n"
                                "[PowerThrottlePolicies]\r\nc:\\x\\chrome.exe=chrome.exe\r\n").ok);
}

TEST(ManifestFormatTest, SerializeRefusesWhatCannotBeReadBack) {
    std::string out;
    EXPECT_FALSE(manifest::Serialize({ IfeoEntry(L"a\tb.exe") }, out));
    EXPECT_FALSE(manifest::Serialize({ IfeoEntry(L"a\nb.exe") }, out));
    EXPECT_FALSE(manifest::Serialize({ IfeoEntry(L"a\\b.exe") }, out));
    EXPECT_FALSE(manifest::Serialize({ PtEntry(L"a.exe", L"c:\\x\r\\a.exe") }, out));
    EXPECT_FALSE(manifest::Serialize({ PtEntry(L"a.exe", L"c:\\x\\\xD800.exe") }, out));   // lone surrogate
    EXPECT_FALSE(manifest::Serialize({ IfeoEntry(std::wstring(256, L'a')) }, out));
    EXPECT_TRUE(manifest::Serialize({ IfeoEntry(std::wstring(255, L'a')) }, out));
}

TEST(ManifestFormatTest, TrustRequiresOwnerAndExactProtectedDacl) {
    const std::vector<std::wstring> sids = { kSystemSid, kAdminsSid };
    FileSecurityInfo ok;
    ok.aclsSupported = true;
    ok.valid = true;
    ok.ownerSid = kSystemSid;
    ok.daclPresent = true;
    ok.daclProtected = true;
    for (const wchar_t* sid : { kSystemSid, kAdminsSid }) {
        FileAceInfo ace;
        ace.type = ACCESS_ALLOWED_ACE_TYPE;
        ace.mask = FILE_ALL_ACCESS;
        ace.sid = sid;
        ok.aces.push_back(ace);
    }
    EXPECT_TRUE(manifest::IsTrusted(ok, sids));

    FileSecurityInfo s = ok; s.ownerSid = L"S-1-5-21-1-2-3-1001";
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "owner is an ordinary user";
    s = ok; s.daclProtected = false;
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "inherits from the folder";
    s = ok; s.daclPresent = false;
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "NULL DACL";
    s = ok; s.aclsSupported = false;
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "no ACLs on the volume";
    s = ok; s.valid = false;
    EXPECT_FALSE(manifest::IsTrusted(s, sids));
    s = ok; s.aces.push_back({ ACCESS_ALLOWED_ACE_TYPE, 0, FILE_GENERIC_READ, L"S-1-1-0" });
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "Everyone may read";
    s = ok; s.aces.pop_back();
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "Administrators missing";
    s = ok; s.aces[1].mask = FILE_GENERIC_READ | FILE_GENERIC_WRITE;
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "not full control";
    s = ok; s.aces[0].type = ACCESS_DENIED_ACE_TYPE;
    EXPECT_FALSE(manifest::IsTrusted(s, sids)) << "deny ACE";
}

TEST(ManifestFormatTest, ProtectedSddlNamesOnlyTheGivenSids) {
    EXPECT_EQ(manifest::BuildProtectedSddl({ kSystemSid, kAdminsSid }),
              L"D:P(A;;FA;;;S-1-5-18)(A;;FA;;;S-1-5-32-544)");
}

// ============================================================
// Registry behaviour against a throw-away HKCU key
// ============================================================

namespace unleaf {

class RegistryPolicyManagerTest : public ::testing::Test {
public:
    using Mgr = std::unique_ptr<RegistryPolicyManager, void (*)(RegistryPolicyManager*)>;

protected:
    std::wstring root_;     // key under HKCU
    fs::path dir_;          // manifest folder
    std::wstring user_;

    static void Destroy(RegistryPolicyManager* p) { delete p; }

    void SetUp() override {
        static int counter = 0;
        const std::wstring id = std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(++counter);
        root_ = L"Software\\UnLeafRegTest_" + id;
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        dir_ = fs::path(tmp) / (L"UnLeafRegTest_" + id);
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_);
        user_ = CurrentUserSid();
        ASSERT_FALSE(user_.empty());
        RegDeleteTreeW(HKEY_CURRENT_USER, root_.c_str());
        RegCreate(root_ + L"\\IFEO");
        RegCreate(root_ + L"\\PT");
    }

    void TearDown() override {
        SetKeyDacl(root_ + L"\\IFEO", L"D:(A;;KA;;;" + user_ + L")");   // in case a test left it denied
        RegDeleteTreeW(HKEY_CURRENT_USER, root_.c_str());
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    // A manager (one "process") using the test key and the given manifest folder
    // `trust`: SIDs that may own the manifest instead of the default (SYSTEM, Administrators, and
    // this user, because tests may run without elevation)
    Mgr MakeFor(const std::wstring& rootKey, const std::wstring& user, const fs::path& dir,
                std::optional<AclSupport> acl = std::nullopt,
                const std::vector<std::wstring>* trust = nullptr) {
        Mgr m(new RegistryPolicyManager(), &Destroy);
        m->loc_.root = HKEY_CURRENT_USER;
        m->loc_.ifeoPath = rootKey + L"\\IFEO";
        m->loc_.ptPath = rootKey + L"\\PT";
        m->loc_.ifeoFlushPath = rootKey;
        m->loc_.ptFlushPath = rootKey;
        if (trust) {
            m->trustedSids_ = *trust;
        } else {
            m->trustedSids_.push_back(user);
        }
        m->aclSupportOverride_ = acl;
        m->Initialize(dir.wstring());
        return m;
    }
    Mgr Make(const fs::path& dir, std::optional<AclSupport> acl = std::nullopt,
             const std::vector<std::wstring>* trust = nullptr) {
        return MakeFor(root_, user_, dir, acl, trust);
    }
    Mgr Make() { return Make(dir_); }

    static void FillIfeo(const Mgr& m, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            PolicyEntry e;
            e.kind = PolicyKind::IFEO;
            e.state = PolicyState::COMMITTED;
            e.exeName = std::to_wstring(i) + std::wstring(240, L'a') + L".exe";
            m->ifeoMap_[e.exeName] = e;
        }
    }
    static bool SaveNow(const Mgr& m) { return m->SaveManifest(); }
    static bool RemoveEverything(const Mgr& m, bool* manifestFailed) {
        const auto sum = m->RemoveEntries(m->AllTargets());
        if (manifestFailed) *manifestFailed = sum.manifestFailed;
        return sum.failed == 0;
    }

    static bool IsNormal(const Mgr& m)   { return m->manifestState_ == RegistryPolicyManager::ManifestState::NORMAL; }
    static bool IsNoAcl(const Mgr& m)    { return m->manifestState_ == RegistryPolicyManager::ManifestState::NO_ACL; }
    static bool IsUnusable(const Mgr& m) { return m->manifestState_ == RegistryPolicyManager::ManifestState::UNUSABLE; }
    static size_t IfeoCount(const Mgr& m) { return m->ifeoMap_.size(); }
    static size_t PtCount(const Mgr& m)   { return m->policyMap_.size(); }
    static void FailFlush(const Mgr& m, unsigned mask) { m->flushFailMask_ = mask; }

    // ---- paths and values ----
    std::wstring IfeoParent(const std::wstring& name) const { return root_ + L"\\IFEO\\" + name; }
    std::wstring IfeoPerf(const std::wstring& name) const { return IfeoParent(name) + L"\\PerfOptions"; }
    std::wstring PtKey() const { return root_ + L"\\PT"; }
    fs::path ManifestFile() const { return dir_ / POLICY_MANIFEST_FILENAME; }

    bool IfeoValue(const std::wstring& name, DWORD& v) const { return RegGet(IfeoPerf(name), L"CpuPriorityClass", v); }
    bool PtValue(const std::wstring& path, DWORD& v) const { return RegGet(PtKey(), path, v); }

    // Writes a current-format manifest as UnLeaf itself would (protected DACL)
    void WriteManifest(const std::vector<manifest::Entry>& entries) {
        std::string bytes;
        ASSERT_TRUE(manifest::Serialize(entries, bytes));
        const std::wstring sddl = manifest::BuildProtectedSddl({ kSystemSid, kAdminsSid, user_ });
        ASSERT_EQ(WriteFileAtomically(ManifestFile().wstring(), bytes, false, nullptr, sddl.c_str()),
                  AtomicWriteResult::Ok);
    }

    manifest::ParseResult ReadManifest() const {
        return manifest::Parse(ReadAll(ManifestFile()));
    }

    // Denies SET_VALUE / CREATE_SUB_KEY on a key; the destructor allows everything again
    struct DenyGuard {
        std::wstring key, user;
        DenyGuard(const std::wstring& k, const std::wstring& u) : key(k), user(u) {
            EXPECT_TRUE(SetKeyDacl(key, L"D:P(D;;0x6;;;" + user + L")(A;;KA;;;" + user + L")"));
        }
        ~DenyGuard() { SetKeyDacl(key, L"D:(A;;KA;;;" + user + L")"); }
    };
};

} // namespace unleaf

TEST_F(RegistryPolicyManagerTest, ApplyAndRemoveLeaveOthersDataAlone) {
    // Another tool's data under the same exe name (A2)
    RegPut(IfeoParent(L"chrome.exe"), L"MitigationOptions", 0x1000);
    RegPut(IfeoPerf(L"chrome.exe"), L"IoPriority", 2);

    auto m = Make();
    ASSERT_TRUE(IsNormal(m));
    ASSERT_TRUE(m->ApplyIFEOOnly(L"chrome.exe"));
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"chrome.exe", v));
    EXPECT_EQ(v, 3u);

    m->CleanupAllPolicies();
    EXPECT_FALSE(IfeoValue(L"chrome.exe", v));                      // our value is gone
    EXPECT_TRUE(RegGet(IfeoParent(L"chrome.exe"), L"MitigationOptions", v)); EXPECT_EQ(v, 0x1000u);
    EXPECT_TRUE(RegGet(IfeoPerf(L"chrome.exe"), L"IoPriority", v));          EXPECT_EQ(v, 2u);
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

TEST_F(RegistryPolicyManagerTest, OriginalValueIsRestored) {
    RegPut(IfeoPerf(L"two.exe"), L"CpuPriorityClass", 2);
    RegPut(IfeoPerf(L"three.exe"), L"CpuPriorityClass", 3);   // same as what UnLeaf writes

    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"two.exe"));
    ASSERT_TRUE(m->ApplyIFEOOnly(L"three.exe"));
    ASSERT_TRUE(m->ApplyIFEOOnly(L"none.exe"));
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"two.exe", v));   EXPECT_EQ(v, 3u);

    m->CleanupAllPolicies();
    ASSERT_TRUE(IfeoValue(L"two.exe", v));    EXPECT_EQ(v, 2u);      // back to what it was
    ASSERT_TRUE(IfeoValue(L"three.exe", v));  EXPECT_EQ(v, 3u);      // was 3 before UnLeaf: stays
    EXPECT_FALSE(IfeoValue(L"none.exe", v));                          // there was nothing
    // Keys UnLeaf created are gone, keys that were there stay
    EXPECT_FALSE(RegHasKey(IfeoParent(L"none.exe")));
    EXPECT_TRUE(RegHasKey(IfeoPerf(L"two.exe")));
    EXPECT_TRUE(RegHasKey(IfeoPerf(L"three.exe")));
}

TEST_F(RegistryPolicyManagerTest, OnlyKeysUnLeafCreatedAreRemoved) {
    RegPut(IfeoParent(L"app.exe"), L"MitigationOptions", 1);   // the parent is somebody else's
    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));                 // UnLeaf creates PerfOptions only
    m->CleanupAllPolicies();
    EXPECT_TRUE(RegHasKey(IfeoParent(L"app.exe")));
    EXPECT_FALSE(RegHasKey(IfeoPerf(L"app.exe")));
}

TEST_F(RegistryPolicyManagerTest, ValueChangedByOthersIsLeftAlone) {
    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 5);      // somebody changed it

    m->CleanupAllPolicies();
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 5u);
    EXPECT_TRUE(RegHasKey(IfeoPerf(L"app.exe")));              // not empty: kept
    EXPECT_FALSE(fs::exists(ManifestFile()));                  // nothing of UnLeaf's left to track
}

TEST_F(RegistryPolicyManagerTest, ForeignNonDwordValueIsNeverTouched) {
    RegPutString(IfeoPerf(L"app.exe"), L"CpuPriorityClass", L"high");
    auto m = Make();
    EXPECT_FALSE(m->ApplyIFEOOnly(L"app.exe"));
    EXPECT_EQ(IfeoCount(m), 0u);
    DWORD v = 0;
    EXPECT_FALSE(IfeoValue(L"app.exe", v));                    // still the string
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

TEST_F(RegistryPolicyManagerTest, NothingIsWrittenWhenTheRecordCannotBeSaved) {
    auto m = Make(dir_ / L"missing");                          // the folder does not exist
    ASSERT_TRUE(IsNormal(m));
    EXPECT_FALSE(m->ApplyIFEOOnly(L"app.exe"));
    EXPECT_FALSE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));
    EXPECT_FALSE(RegHasKey(IfeoParent(L"app.exe")));
    DWORD v = 0;
    EXPECT_FALSE(PtValue(L"c:\\apps\\app.exe", v));
    EXPECT_EQ(IfeoCount(m), 0u);
    EXPECT_EQ(PtCount(m), 0u);
}

TEST_F(RegistryPolicyManagerTest, ManifestIsWrittenBeforeTheRegistryAndProtected) {
    auto m = Make();
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));

    std::string bytes;
    FileSecurityInfo sec;
    ASSERT_EQ(ReadWholeFile(ManifestFile().wstring(), 1 << 20, bytes, nullptr, &sec), ReadFileResult::Ok);
    EXPECT_EQ(bytes.substr(0, 3), "\xEF\xBB\xBF");
    EXPECT_TRUE(sec.valid);
    EXPECT_TRUE(sec.daclProtected);
    EXPECT_TRUE(manifest::IsTrusted(sec, { kSystemSid, kAdminsSid, user_ }));
    const manifest::ParseResult parsed = manifest::Parse(bytes);
    ASSERT_TRUE(parsed.ok);
    EXPECT_EQ(parsed.entries.size(), 2u);                      // IFEO + PT
}

TEST_F(RegistryPolicyManagerTest, ApplyingACommittedEntryAgainDoesNotRewriteTheManifest) {
    auto m = Make();
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));
    const std::string before = ReadAll(ManifestFile());
    WIN32_FILE_ATTRIBUTE_DATA a1 = {};
    ASSERT_TRUE(GetFileAttributesExW(ManifestFile().c_str(), GetFileExInfoStandard, &a1));
    Sleep(30);
    EXPECT_TRUE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));
    EXPECT_TRUE(m->HasPolicy(L"c:\\apps\\app.exe"));
    WIN32_FILE_ATTRIBUTE_DATA a2 = {};
    ASSERT_TRUE(GetFileAttributesExW(ManifestFile().c_str(), GetFileExInfoStandard, &a2));
    EXPECT_EQ(ReadAll(ManifestFile()), before);
    EXPECT_EQ(CompareFileTime(&a1.ftLastWriteTime, &a2.ftLastWriteTime), 0);
}

// R5: one half fails; the other half stays recorded and is undone later
TEST_F(RegistryPolicyManagerTest, PartialSuccessKeepsTheCommittedSideTracked) {
    auto m = Make();
    const std::wstring path = L"c:\\apps\\app.exe";
    {
        DenyGuard deny(root_ + L"\\IFEO", user_);              // IFEO\<exe> cannot be created
        EXPECT_FALSE(m->ApplyPolicy(L"app.exe", path));
        DWORD v = 0;
        ASSERT_TRUE(PtValue(path, v));                          // the PT half did get written
        EXPECT_EQ(v, 1u);
        EXPECT_FALSE(m->HasPolicy(path));                       // incomplete: the engine retries
        const manifest::ParseResult parsed = ReadManifest();
        ASSERT_TRUE(parsed.ok);
        ASSERT_EQ(parsed.entries.size(), 1u);                   // ... and it is recorded
        EXPECT_EQ(parsed.entries[0].kind, PolicyKind::POWER_THROTTLING);
    }

    // The IFEO half is retried by the periodic check once it can be done
    m->VerifyAndRepair();
    EXPECT_TRUE(m->HasPolicy(path));
    EXPECT_TRUE(m->IsPolicyValid(path));

    m->CleanupAllPolicies();
    DWORD v = 0;
    EXPECT_FALSE(PtValue(path, v));
    EXPECT_FALSE(IfeoValue(L"app.exe", v));
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

// R6: a removal that fails keeps its record, and is finished later
TEST_F(RegistryPolicyManagerTest, FailedRemovalKeepsTheRecordAndIsRetried) {
    {
        auto m = Make();
        ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
        {
            DenyGuard deny(IfeoPerf(L"app.exe"), user_);
            m->ReconcileWithConfig({}, {});
            EXPECT_EQ(IfeoCount(m), 1u);                        // still tracked
            const manifest::ParseResult parsed = ReadManifest();
            ASSERT_TRUE(parsed.ok);
            EXPECT_EQ(parsed.entries.size(), 1u);               // and recorded
            DWORD v = 0;
            ASSERT_TRUE(IfeoValue(L"app.exe", v));
            EXPECT_EQ(v, 3u);
        }
        // Same process, later: the periodic check retries
        m->VerifyAndRepair();
        DWORD v = 0;
        EXPECT_FALSE(IfeoValue(L"app.exe", v));
        EXPECT_EQ(IfeoCount(m), 0u);
        EXPECT_FALSE(fs::exists(ManifestFile()));
    }

    // And across a restart: the new process reads the record and finishes it
    auto a = Make();
    ASSERT_TRUE(a->ApplyIFEOOnly(L"app.exe"));
    {
        DenyGuard deny(IfeoPerf(L"app.exe"), user_);
        a->CleanupAllPolicies();
        EXPECT_TRUE(fs::exists(ManifestFile()));
    }
    a.reset();
    auto b = Make();
    EXPECT_EQ(IfeoCount(b), 1u);
    b->ReconcileWithConfig({}, {});
    DWORD v = 0;
    EXPECT_FALSE(IfeoValue(L"app.exe", v));
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

// ---- restart: what is left behind by a process that stopped at an unlucky moment ----

TEST_F(RegistryPolicyManagerTest, RecordWithoutTheRegistryWriteIsCompletedAndKeepsTheOriginal) {
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 2);
    WriteManifest({ IfeoEntry(L"app.exe", 2, 0) });             // recorded, the write never happened

    auto m = Make();
    ASSERT_TRUE(IsNormal(m));
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 3u);
    m->CleanupAllPolicies();
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 2u);
}

TEST_F(RegistryPolicyManagerTest, RecordWithTheWriteDoneIsConfirmedWithoutLosingTheOriginal) {
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 3);       // written
    WriteManifest({ IfeoEntry(L"app.exe", 2, 0) });             // ... and recorded with original 2

    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
    EXPECT_TRUE(m->IsPolicyApplied(L"app.exe"));
    m->CleanupAllPolicies();
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 2u);
}

TEST_F(RegistryPolicyManagerTest, RecordsOfTargetsThatAreGoneAreUndoneOrDroppedSafely) {
    RegPut(IfeoPerf(L"written.exe"), L"CpuPriorityClass", 3);   // UnLeaf wrote it
    RegPut(IfeoPerf(L"unwritten.exe"), L"CpuPriorityClass", 2); // the write never happened
    WriteManifest({ IfeoEntry(L"written.exe", 2, 0), IfeoEntry(L"unwritten.exe", 2, 0) });

    auto m = Make();
    m->ReconcileWithConfig({}, {});
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"written.exe", v));   EXPECT_EQ(v, 2u);   // undone
    ASSERT_TRUE(IfeoValue(L"unwritten.exe", v)); EXPECT_EQ(v, 2u);   // not touched
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

// A removal that stopped after restoring the value: the record is still there
TEST_F(RegistryPolicyManagerTest, InterruptedRemovalIsFinishedOrRecaptured) {
    RegCreate(IfeoPerf(L"gone.exe"));                           // keys UnLeaf created, empty now
    RegCreate(IfeoPerf(L"kept.exe"));
    WriteManifest({ IfeoEntry(L"gone.exe", std::nullopt, 3), IfeoEntry(L"kept.exe", std::nullopt, 3) });

    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"kept.exe"));                 // still in the config
    m->ReconcileWithConfig({ L"kept.exe" }, {});                // gone.exe is not
    EXPECT_FALSE(RegHasKey(IfeoParent(L"gone.exe")));           // its empty keys are cleaned up
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"kept.exe", v));
    EXPECT_EQ(v, 3u);

    m->CleanupAllPolicies();
    EXPECT_FALSE(RegHasKey(IfeoParent(L"kept.exe")));           // the created-key record survived
}

// ---- manifests that must not be acted on ----

TEST_F(RegistryPolicyManagerTest, DamagedManifestIsPreservedAndNothingIsChanged) {
    const std::string damaged = "[PowerThrottlePolicies]\r\nc:\\x\\chrome.exe\r\n";   // cut off
    WriteRaw(ManifestFile(), damaged);

    auto m = Make();
    EXPECT_TRUE(IsUnusable(m));
    EXPECT_FALSE(m->ApplyIFEOOnly(L"app.exe"));
    EXPECT_FALSE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));
    EXPECT_FALSE(RegHasKey(IfeoParent(L"app.exe")));
    m->CleanupAllPolicies();
    EXPECT_FALSE(m->RemoveAllPolicies());
    EXPECT_EQ(ReadAll(ManifestFile()), damaged);
}

TEST_F(RegistryPolicyManagerTest, CurrentFormatNotProtectedLikeUnLeafProtectsItIsNotTrusted) {
    std::string bytes;
    ASSERT_TRUE(manifest::Serialize({ IfeoEntry(L"app.exe", 4, 0) }, bytes));
    // Written without the protected DACL: it inherits the folder's permissions
    ASSERT_EQ(WriteFileAtomically(ManifestFile().wstring(), bytes, false), AtomicWriteResult::Ok);
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 3);

    auto m = Make();
    EXPECT_TRUE(IsUnusable(m));
    EXPECT_FALSE(m->ApplyIFEOOnly(L"other.exe"));
    m->ReconcileWithConfig({}, {});
    m->CleanupAllPolicies();
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 3u);                                            // the recorded 4 was not written back
    EXPECT_EQ(ReadAll(ManifestFile()), bytes);
}

TEST_F(RegistryPolicyManagerTest, VolumeWithoutAclsStopsApplyingButStillRemovesLegacyRecords) {
    // A legacy manifest (no restore information), as an older UnLeaf wrote it
    RegPut(IfeoPerf(L"old.exe"), L"CpuPriorityClass", 3);
    WriteRaw(ManifestFile(), "[IFEOPolicies]\r\nold.exe\r\n\r\n[PowerThrottlePolicies]\r\n");

    auto m = Make(dir_, AclSupport::No);
    EXPECT_TRUE(IsNoAcl(m));
    EXPECT_FALSE(m->ApplyIFEOOnly(L"app.exe"));
    EXPECT_FALSE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));
    EXPECT_FALSE(RegHasKey(IfeoParent(L"app.exe")));

    m->CleanupAllPolicies();
    DWORD v = 0;
    EXPECT_FALSE(IfeoValue(L"old.exe", v));                      // the old record was undone
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

TEST_F(RegistryPolicyManagerTest, CurrentFormatRecordsAreNotUsedOnAVolumeWithoutAcls) {
    WriteManifest({ IfeoEntry(L"app.exe", 4, 0) });
    const std::string before = ReadAll(ManifestFile());
    auto m = Make(dir_, AclSupport::No);
    EXPECT_TRUE(IsUnusable(m));
    m->CleanupAllPolicies();
    EXPECT_EQ(ReadAll(ManifestFile()), before);
}

// ---- durability of removals ----

TEST_F(RegistryPolicyManagerTest, RecordsGoOnlyAfterTheHiveIsFlushed) {
    auto a = Make();
    ASSERT_TRUE(a->ApplyIFEOOnly(L"app.exe"));
    FailFlush(a, 1);                                             // the IFEO hive cannot be flushed
    a->ReconcileWithConfig({}, {});
    DWORD v = 0;
    EXPECT_FALSE(IfeoValue(L"app.exe", v));                      // the value was restored ...
    EXPECT_EQ(IfeoCount(a), 1u);                                 // ... but the record stays
    EXPECT_TRUE(fs::exists(ManifestFile()));

    // Another process (the Manager) finishes it: nothing to write, the flush still comes first
    a.reset();
    auto b = Make();
    EXPECT_TRUE(b->RemoveAllPolicies());
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

TEST_F(RegistryPolicyManagerTest, FlushOfOneHiveDoesNotHoldBackTheOther) {
    auto m = Make();
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));
    FailFlush(m, 2);                                             // only the PT hive fails
    m->ReconcileWithConfig({}, {});
    EXPECT_EQ(IfeoCount(m), 0u);                                 // IFEO went
    EXPECT_EQ(PtCount(m), 1u);                                   // PT stays
    const manifest::ParseResult parsed = ReadManifest();
    ASSERT_TRUE(parsed.ok);
    ASSERT_EQ(parsed.entries.size(), 1u);
    EXPECT_EQ(parsed.entries[0].kind, PolicyKind::POWER_THROTTLING);
}

// ---- another process removes what the first one applied (A3) ----

TEST_F(RegistryPolicyManagerTest, AnotherProcessRemovesWhatAnotherAppliedFromANonAsciiFolder) {
    const fs::path folder = dir_ / L"\u30A2\u30D7\u30EA";        // a Japanese folder name
    fs::create_directories(folder);
    const std::wstring path = L"c:\\\u30A2\u30D7\u30EA\\app.exe"; // ASCII name, Japanese path
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 2);

    {
        auto service = Make(folder);
        ASSERT_TRUE(service->ApplyPolicy(L"app.exe", path));
        const manifest::ParseResult parsed = manifest::Parse(ReadAll(folder / POLICY_MANIFEST_FILENAME));
        ASSERT_TRUE(parsed.ok);
        bool sawPath = false;
        for (const auto& e : parsed.entries) sawPath = sawPath || e.valueName == path;
        EXPECT_TRUE(sawPath);                                    // the Japanese path was stored intact
    }   // the service stops (without cleaning up)

    auto manager = Make(folder);
    EXPECT_EQ(PtCount(manager), 1u);
    EXPECT_TRUE(manager->RemoveAllPolicies());
    DWORD v = 0;
    EXPECT_FALSE(PtValue(path, v));
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 2u);                                            // the original came back
    EXPECT_FALSE(fs::exists(folder / POLICY_MANIFEST_FILENAME));
}

TEST_F(RegistryPolicyManagerTest, NonAsciiNameAndPathAreRemovedByAnotherProcess) {
    const std::wstring name = L"\u30C6\u30B9\u30C8.exe";
    const std::wstring path = L"c:\\\u30A2\u30D7\u30EA\\\u30C6\u30B9\u30C8.exe";
    {
        auto service = Make();
        ASSERT_TRUE(service->ApplyPolicy(name, path));
        ASSERT_TRUE(service->IsPolicyValid(path));
    }
    auto manager = Make();
    ASSERT_TRUE(manager->RemoveAllPolicies());
    DWORD v = 0;
    EXPECT_FALSE(PtValue(path, v));
    EXPECT_FALSE(RegHasKey(IfeoParent(name)));
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

TEST_F(RegistryPolicyManagerTest, RemoveAllPoliciesWithNothingToRemoveSucceeds) {
    auto m = Make();
    EXPECT_TRUE(m->RemoveAllPolicies());
}

// ---- names and identity ----

TEST_F(RegistryPolicyManagerTest, NameOverTheKeyLimitUsesPowerThrottlingOnly) {
    const std::wstring name = std::wstring(252, L'a') + L".exe";   // 256 characters
    const std::wstring path = L"c:\\apps\\" + name;
    auto m = Make();
    EXPECT_FALSE(m->ApplyIFEOOnly(name));
    EXPECT_TRUE(m->ApplyPolicy(name, path));
    EXPECT_TRUE(m->HasPolicy(path));
    EXPECT_TRUE(m->IsPolicyValid(path));
    const manifest::ParseResult parsed = ReadManifest();
    ASSERT_TRUE(parsed.ok);
    ASSERT_EQ(parsed.entries.size(), 1u);
    EXPECT_EQ(parsed.entries[0].kind, PolicyKind::POWER_THROTTLING);
}

TEST_F(RegistryPolicyManagerTest, NamesThatDifferOnlyInNonAsciiCaseAreOneEntry) {
    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"\u00C4pp.exe"));
    ASSERT_TRUE(m->ApplyIFEOOnly(L"\u00E4pp.exe"));
    EXPECT_EQ(m->GetAppliedPolicies().size(), 1u);
    EXPECT_TRUE(m->IsPolicyApplied(L"\u00C4PP.EXE"));
    m->CleanupAllPolicies();
    EXPECT_EQ(IfeoCount(m), 0u);
    EXPECT_FALSE(RegHasKey(IfeoParent(FoldCase(L"\u00E4pp.exe"))));
}

// R1-3: two spellings of one path must not leave a value behind
TEST_F(RegistryPolicyManagerTest, PathsDifferingOnlyInNonAsciiCaseShareOneRecord) {
    const std::wstring a = CanonicalizePath(L"C:\\\u00C4rger\\app.exe");
    const std::wstring b = CanonicalizePath(L"c:\\\u00E4rger\\APP.exe");
    auto m = Make();
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", a));
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", b));
    EXPECT_EQ(PtCount(m), 1u);
    m->VerifyAndRepair();
    m->CleanupAllPolicies();
    DWORD v = 0;
    EXPECT_FALSE(PtValue(a, v));
    EXPECT_FALSE(PtValue(b, v));
}

// ---- queries and repair ----

TEST_F(RegistryPolicyManagerTest, VerifyAndRepairRewritesAValueThatWentMissing) {
    auto m = Make();
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));
    RegDel(IfeoPerf(L"app.exe"), L"CpuPriorityClass");
    EXPECT_FALSE(m->IsPolicyValid(L"c:\\apps\\app.exe"));
    m->VerifyAndRepair();
    EXPECT_TRUE(m->IsPolicyValid(L"c:\\apps\\app.exe"));
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 3u);
}

TEST_F(RegistryPolicyManagerTest, VerifyAndRepairLeavesAChangedValueAlone) {
    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 5);
    m->VerifyAndRepair();
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 5u);
}

TEST_F(RegistryPolicyManagerTest, RecordsLoadedFromTheManifestAreNotTakenForApplied) {
    WriteManifest({ IfeoEntry(L"app.exe", std::nullopt, 3), PtEntry(L"app.exe", L"c:\\apps\\app.exe") });
    auto m = Make();
    EXPECT_FALSE(m->IsPolicyApplied(L"app.exe"));
    EXPECT_FALSE(m->HasPolicy(L"c:\\apps\\app.exe"));
    EXPECT_TRUE(m->ApplyPolicy(L"app.exe", L"c:\\apps\\app.exe"));   // confirmed by writing
    EXPECT_TRUE(m->HasPolicy(L"c:\\apps\\app.exe"));
    EXPECT_TRUE(m->IsPolicyApplied(L"app.exe"));
}

// ---- review follow-ups ----

TEST_F(RegistryPolicyManagerTest, LegacyManifestOwnedBySomebodyElseIsNotUsed) {
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 3);
    const std::string legacy = "[IFEOPolicies]\r\napp.exe\r\n\r\n[PowerThrottlePolicies]\r\n";
    WriteRaw(ManifestFile(), legacy);

    // Nobody here is the owner it expects (the file is owned by this user or by Administrators)
    const std::vector<std::wstring> others = { L"S-1-5-32-545" };
    auto m = Make(dir_, std::nullopt, &others);
    EXPECT_TRUE(IsUnusable(m));
    m->ReconcileWithConfig({}, {});
    m->CleanupAllPolicies();
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 3u);                                            // not touched
    EXPECT_EQ(ReadAll(ManifestFile()), legacy);
}

TEST_F(RegistryPolicyManagerTest, LegacyManifestIsConvertedToTheProtectedFormat) {
    WriteRaw(ManifestFile(),
             "[IFEOPolicies]\r\napp.exe\r\n\r\n[PowerThrottlePolicies]\r\nc:\\apps\\app.exe=app.exe\r\n");
    // Writable only by the trusted principals (the folder's own permissions vary by machine)
    ASSERT_TRUE(SetFileDacl(ManifestFile(), L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user_ + L")"));
    auto m = Make();
    ASSERT_TRUE(IsNormal(m));
    EXPECT_EQ(IfeoCount(m), 1u);
    EXPECT_EQ(PtCount(m), 1u);

    std::string bytes;
    FileSecurityInfo sec;
    ASSERT_EQ(ReadWholeFile(ManifestFile().wstring(), 1 << 20, bytes, nullptr, &sec), ReadFileResult::Ok);
    EXPECT_EQ(bytes.substr(0, 3), "\xEF\xBB\xBF");                // the current format now
    EXPECT_TRUE(manifest::IsTrusted(sec, { kSystemSid, kAdminsSid, user_ }));
    const manifest::ParseResult parsed = manifest::Parse(bytes);
    ASSERT_TRUE(parsed.ok);
    EXPECT_EQ(parsed.entries.size(), 2u);
    EXPECT_FALSE(m->HasPolicy(L"c:\\apps\\app.exe"));            // still only a record
}

TEST_F(RegistryPolicyManagerTest, ManifestOverTheSizeLimitIsNotSaved) {
    auto m = Make();
    FillIfeo(m, 20000);                                          // about 5 MB of lines
    EXPECT_FALSE(SaveNow(m));
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

// A value somebody else deleted after the apply: the repair records afresh, so the old
// original is not brought back at removal, and keys it creates again are removed again
TEST_F(RegistryPolicyManagerTest, RepairRecordsAgainInsteadOfRestoringAStaleOriginal) {
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 2);
    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
    RegDel(IfeoPerf(L"app.exe"), L"CpuPriorityClass");           // another tool removes the value
    m->VerifyAndRepair();
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 3u);
    m->CleanupAllPolicies();
    EXPECT_FALSE(IfeoValue(L"app.exe", v));                      // not 2: it was gone
}

TEST_F(RegistryPolicyManagerTest, RepairMarksKeysItCreatesAgainAsItsOwn) {
    RegPut(IfeoParent(L"app.exe"), L"MitigationOptions", 1);     // keys existed: not UnLeaf's
    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
    RegDeleteTreeW(HKEY_CURRENT_USER, IfeoParent(L"app.exe").c_str());   // another tool removes them
    m->VerifyAndRepair();
    EXPECT_TRUE(RegHasKey(IfeoPerf(L"app.exe")));
    m->CleanupAllPolicies();
    EXPECT_FALSE(RegHasKey(IfeoParent(L"app.exe")));             // UnLeaf created them, now it removes them
}

// Taking one path out of the config removes its record even if another path has the same
// exe name; a name-only target of that name keeps the records of all its paths
TEST_F(RegistryPolicyManagerTest, RemovedPathLosesItsRecordWhileAnotherPathOfTheNameStays) {
    const std::wstring a = L"c:\\a\\app.exe";
    const std::wstring b = L"c:\\b\\app.exe";
    auto m = Make();
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", a));
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", b));
    ASSERT_EQ(PtCount(m), 2u);

    // The config keeps only path a (path targets also bring their file name into desiredNames)
    m->ReconcileWithConfig({ L"app.exe" }, { a }, {});
    EXPECT_EQ(PtCount(m), 1u);
    DWORD v = 0;
    EXPECT_TRUE(PtValue(a, v));
    EXPECT_FALSE(PtValue(b, v));
    EXPECT_TRUE(m->IsPolicyApplied(L"app.exe"));                 // the shared IFEO record stays

    // A name-only target for the name covers every path of it
    ASSERT_TRUE(m->ApplyPolicy(L"app.exe", b));
    m->ReconcileWithConfig({ L"app.exe" }, {}, { L"app.exe" });
    EXPECT_EQ(PtCount(m), 2u);
}

TEST_F(RegistryPolicyManagerTest, RemovalIsNotReportedAsDoneWhileTheManifestCannotBeDeleted) {
    {
        auto a = Make();
        ASSERT_TRUE(a->ApplyIFEOOnly(L"app.exe"));
    }
    // A handle that lets the file be read but not deleted
    HANDLE blocker = CreateFileW(ManifestFile().c_str(), GENERIC_READ,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(blocker, INVALID_HANDLE_VALUE);
    auto b = Make();
    EXPECT_EQ(IfeoCount(b), 1u);
    EXPECT_FALSE(b->RemoveAllPolicies());                        // the value is back, the record is not gone
    DWORD v = 0;
    EXPECT_FALSE(IfeoValue(L"app.exe", v));
    CloseHandle(blocker);

    // Nothing left to undo in the registry; the next run only drops the stale record
    EXPECT_TRUE(b->RemoveAllPolicies());
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

// A separate process (this executable run again) reads the manifest of a writer that has
// ended and undoes its registry changes
TEST_F(RegistryPolicyManagerTest, ChildRole_RemoveAll) {
    wchar_t rootKey[512] = {};
    wchar_t folder[MAX_PATH * 2] = {};
    wchar_t user[256] = {};
    if (GetEnvironmentVariableW(L"UNLEAF_TEST_CHILD_ROOT", rootKey, 512) == 0) {
        GTEST_SKIP() << "only runs as the child of AnotherProcessRemovesWhatThisOneApplied";
    }
    GetEnvironmentVariableW(L"UNLEAF_TEST_CHILD_DIR", folder, MAX_PATH * 2);
    GetEnvironmentVariableW(L"UNLEAF_TEST_CHILD_USER", user, 256);
    auto m = MakeFor(rootKey, user, folder);
    EXPECT_EQ(PtCount(m), 1u);
    EXPECT_TRUE(m->RemoveAllPolicies());
}

TEST_F(RegistryPolicyManagerTest, AnotherProcessRemovesWhatThisOneApplied) {
    const fs::path folder = dir_ / L"\u30A2\u30D7\u30EA";
    fs::create_directories(folder);
    const std::wstring path = L"c:\\\u30A2\u30D7\u30EA\\\u30C6\u30B9\u30C8.exe";
    RegPut(IfeoPerf(L"\u30C6\u30B9\u30C8.exe"), L"CpuPriorityClass", 2);
    {
        auto writer = Make(folder);
        ASSERT_TRUE(writer->ApplyPolicy(L"\u30C6\u30B9\u30C8.exe", path));
    }

    SetEnvironmentVariableW(L"UNLEAF_TEST_CHILD_ROOT", root_.c_str());
    SetEnvironmentVariableW(L"UNLEAF_TEST_CHILD_DIR", folder.c_str());
    SetEnvironmentVariableW(L"UNLEAF_TEST_CHILD_USER", user_.c_str());
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    std::wstring cmd = L"\"" + std::wstring(exe) +
                       L"\" --gtest_filter=RegistryPolicyManagerTest.ChildRole_RemoveAll";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    const BOOL started = CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &si, &pi);
    SetEnvironmentVariableW(L"UNLEAF_TEST_CHILD_ROOT", nullptr);
    ASSERT_TRUE(started);
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    EXPECT_EQ(code, 0u);

    DWORD v = 0;
    EXPECT_FALSE(PtValue(path, v));
    ASSERT_TRUE(IfeoValue(L"\u30C6\u30B9\u30C8.exe", v));
    EXPECT_EQ(v, 2u);                                            // the original is back
    EXPECT_FALSE(fs::exists(folder / POLICY_MANIFEST_FILENAME));
}

// ---- second review round ----

// A legacy file is trusted only if nobody can write it who could not also write the Service
// program in the same folder
TEST_F(RegistryPolicyManagerTest, LegacyManifestWritableByMoreThanTheExecutableIsNotUsed) {
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 3);
    const std::string legacy = "[IFEOPolicies]\r\napp.exe\r\n\r\n[PowerThrottlePolicies]\r\n";
    WriteRaw(ManifestFile(), legacy);
    ASSERT_TRUE(SetFileDacl(ManifestFile(),
        L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user_ + L")(A;;FRFW;;;WD)"));   // Everyone may write

    auto m = Make();                                             // no Service program next to it
    EXPECT_TRUE(IsUnusable(m));
    m->CleanupAllPolicies();
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 3u);
    EXPECT_EQ(ReadAll(ManifestFile()), legacy);
}

TEST_F(RegistryPolicyManagerTest, LegacyManifestNoWeakerThanTheExecutableIsUsed) {
    const std::wstring weak = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user_ + L")(A;;FRFW;;;WD)";
    WriteRaw(ManifestFile(), "[IFEOPolicies]\r\napp.exe\r\n\r\n[PowerThrottlePolicies]\r\n");
    WriteRaw(dir_ / L"UnLeaf_Service.exe", "stand-in for the Service program");
    ASSERT_TRUE(SetFileDacl(ManifestFile(), weak));
    ASSERT_TRUE(SetFileDacl(dir_ / L"UnLeaf_Service.exe", weak));   // the program is just as open

    auto m = Make();
    EXPECT_TRUE(IsNormal(m));
    EXPECT_EQ(IfeoCount(m), 1u);
}

// A deny entry on the program: the accounts its allow entries name are not counted as able to
// rewrite it, so the same open permissions on the legacy file are not accepted
TEST_F(RegistryPolicyManagerTest, LegacyManifestIsNotUsedWhenTheProgramDeniesItsWriters) {
    const std::wstring weak = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user_ + L")(A;;FRFW;;;WD)";
    WriteRaw(ManifestFile(), "[IFEOPolicies]\r\napp.exe\r\n\r\n[PowerThrottlePolicies]\r\n");
    WriteRaw(dir_ / L"UnLeaf_Service.exe", "stand-in for the Service program");
    ASSERT_TRUE(SetFileDacl(ManifestFile(), weak));
    ASSERT_TRUE(SetFileDacl(dir_ / L"UnLeaf_Service.exe", L"D:P(D;;FW;;;BG)" + weak.substr(3)));

    auto m = Make();
    EXPECT_TRUE(IsUnusable(m));
}

// R2-1: a repair that could not record keeps being tried
TEST_F(RegistryPolicyManagerTest, RepairIsTriedAgainAfterTheManifestCouldNotBeSaved) {
    RegPut(IfeoPerf(L"app.exe"), L"CpuPriorityClass", 2);
    auto m = Make();
    ASSERT_TRUE(m->ApplyIFEOOnly(L"app.exe"));
    RegDel(IfeoPerf(L"app.exe"), L"CpuPriorityClass");           // another tool removes the value

    {
        // Held open without delete sharing, the manifest cannot be replaced: no record, no write
        HANDLE blocker = CreateFileW(ManifestFile().c_str(), GENERIC_READ,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(blocker, INVALID_HANDLE_VALUE);
        m->VerifyAndRepair();
        DWORD v = 0;
        EXPECT_FALSE(IfeoValue(L"app.exe", v));
        EXPECT_FALSE(m->IsPolicyApplied(L"app.exe"));            // not reported as applied meanwhile
        CloseHandle(blocker);
    }
    m->VerifyAndRepair();                                        // the next round finishes it
    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"app.exe", v));
    EXPECT_EQ(v, 3u);
    m->CleanupAllPolicies();
    EXPECT_FALSE(IfeoValue(L"app.exe", v));
}

// A registered link to a file with another name: an earlier version recorded the real path under
// the real file's name. The fixed version does not keep that path (BuildPolicyPaths), so the
// first config sync undoes both records, and nothing under that name comes back
TEST_F(RegistryPolicyManagerTest, RecordsOfALinksDifferentlyNamedRealFileAreUndoneAtTheFirstSync) {
    const std::wstring registered = L"c:\\apps\\current\\tool.exe";
    const std::wstring real = L"c:\\apps\\v2\\updater.exe";
    RegPut(IfeoPerf(L"tool.exe"), L"CpuPriorityClass", 3);
    RegPut(IfeoPerf(L"updater.exe"), L"CpuPriorityClass", 3);
    RegPut(PtKey(), registered, 1);
    RegPut(PtKey(), real, 1);
    WriteManifest({ IfeoEntry(L"tool.exe", std::nullopt, 3), PtEntry(L"tool.exe", registered),
                    IfeoEntry(L"updater.exe", std::nullopt, 3), PtEntry(L"updater.exe", real) });

    auto m = Make();
    ASSERT_TRUE(IsNormal(m));
    ASSERT_TRUE(m->ApplyPolicy(L"tool.exe", registered));        // what ApplyProactivePolicies does
    m->ReconcileWithConfig({ L"tool.exe" }, { registered }, {});
    m->VerifyAndRepair();

    DWORD v = 0;
    EXPECT_FALSE(PtValue(real, v));
    EXPECT_FALSE(RegHasKey(IfeoParent(L"updater.exe")));          // UnLeaf had created it
    ASSERT_TRUE(IfeoValue(L"tool.exe", v));   EXPECT_EQ(v, 3u);
    ASSERT_TRUE(PtValue(registered, v));      EXPECT_EQ(v, 1u);
    EXPECT_EQ(IfeoCount(m), 1u);
    EXPECT_EQ(PtCount(m), 1u);
}

// ---- update from a version that also wrote the children of a target ----

// The records the current format left for a child that is not a target (another tool had
// CpuPriorityClass=2 and IoPriority there) go at the first config sync of the fixed version;
// the target's records stay.
TEST_F(RegistryPolicyManagerTest, ChildRecordsOfTheCurrentFormatAreUndoneAtTheFirstSync) {
    const std::wstring targetPath = L"c:\\apps\\claude.exe";
    const std::wstring childPath = L"c:\\windows\\system32\\cmd.exe";
    RegPut(IfeoPerf(L"claude.exe"), L"CpuPriorityClass", 3);
    RegPut(IfeoPerf(L"cmd.exe"), L"CpuPriorityClass", 3);       // UnLeaf wrote it over the 2
    RegPut(IfeoPerf(L"cmd.exe"), L"IoPriority", 2);             // another tool's value
    RegPut(PtKey(), targetPath, 1);
    RegPut(PtKey(), childPath, 1);
    WriteManifest({ IfeoEntry(L"claude.exe", std::nullopt, 3), PtEntry(L"claude.exe", targetPath),
                    IfeoEntry(L"cmd.exe", 2, 0), PtEntry(L"cmd.exe", childPath) });

    auto m = Make();
    ASSERT_TRUE(IsNormal(m));
    // What ApplyProactivePolicies does for a config with one name-only target
    ASSERT_TRUE(m->ApplyIFEOOnly(L"claude.exe"));
    m->ReconcileWithConfig({ L"claude.exe" }, {}, { L"claude.exe" });

    DWORD v = 0;
    ASSERT_TRUE(IfeoValue(L"cmd.exe", v));  EXPECT_EQ(v, 2u);    // back to the other tool's value
    ASSERT_TRUE(RegGet(IfeoPerf(L"cmd.exe"), L"IoPriority", v)); EXPECT_EQ(v, 2u);
    EXPECT_FALSE(PtValue(childPath, v));
    ASSERT_TRUE(IfeoValue(L"claude.exe", v)); EXPECT_EQ(v, 3u);   // the target keeps its records
    ASSERT_TRUE(PtValue(targetPath, v));      EXPECT_EQ(v, 1u);
    EXPECT_EQ(IfeoCount(m), 1u);
    EXPECT_EQ(PtCount(m), 1u);
    const manifest::ParseResult parsed = ReadManifest();
    ASSERT_TRUE(parsed.ok);
    EXPECT_EQ(parsed.entries.size(), 2u);
}

// The same records in the legacy format (public versions up to v1.1.9), undone by the
// Manager's unregistration: no original values are known, so a value of 3 is removed and
// the keys stay. A removal that cannot be made durable keeps the records and is retried.
TEST_F(RegistryPolicyManagerTest, ChildRecordsOfTheLegacyFormatAreUndoneAtUnregistration) {
    const std::wstring targetPath = L"c:\\apps\\claude.exe";
    const std::wstring childPath = L"c:\\windows\\system32\\cmd.exe";
    RegPut(IfeoPerf(L"claude.exe"), L"CpuPriorityClass", 3);
    RegPut(IfeoPerf(L"cmd.exe"), L"CpuPriorityClass", 3);
    RegPut(IfeoPerf(L"cmd.exe"), L"IoPriority", 2);
    RegPut(PtKey(), targetPath, 1);
    RegPut(PtKey(), childPath, 1);
    WriteRaw(ManifestFile(),
             "[IFEOPolicies]\r\nclaude.exe\r\ncmd.exe\r\n\r\n[PowerThrottlePolicies]\r\n"
             "c:\\apps\\claude.exe=claude.exe\r\nc:\\windows\\system32\\cmd.exe=cmd.exe\r\n");
    ASSERT_TRUE(SetFileDacl(ManifestFile(), L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user_ + L")"));

    auto m = Make();
    ASSERT_TRUE(IsNormal(m));
    ASSERT_EQ(IfeoCount(m), 2u);
    ASSERT_EQ(PtCount(m), 2u);

    FailFlush(m, 1);                                             // the IFEO hive cannot be flushed
    EXPECT_FALSE(m->RemoveAllPolicies());
    EXPECT_TRUE(fs::exists(ManifestFile()));                     // the records stay for a retry

    FailFlush(m, 0);
    EXPECT_TRUE(m->RemoveAllPolicies());                         // unregistration tried again
    DWORD v = 0;
    EXPECT_FALSE(IfeoValue(L"cmd.exe", v));
    EXPECT_FALSE(IfeoValue(L"claude.exe", v));
    ASSERT_TRUE(RegGet(IfeoPerf(L"cmd.exe"), L"IoPriority", v)); EXPECT_EQ(v, 2u);
    EXPECT_TRUE(RegHasKey(IfeoPerf(L"cmd.exe")));                // keys are not known as ours
    EXPECT_FALSE(PtValue(childPath, v));
    EXPECT_FALSE(PtValue(targetPath, v));
    EXPECT_FALSE(fs::exists(ManifestFile()));
}

// ============================================================
// FoldCase against the real registry
// ============================================================

namespace {

std::string DescribeChars(const std::vector<unsigned>& chars) {
    std::string list;
    for (size_t i = 0; i < chars.size() && i < 10; ++i) {
        char buf[16];
        sprintf_s(buf, "U+%04X ", chars[i]);
        list += buf;
    }
    return std::to_string(chars.size()) + " characters differ, first: " + list;
}

} // namespace

// One-character VALUE names in one key (the PowerThrottling side). The registry says "already
// there" exactly when an earlier character folds to the same name.
TEST(FoldCaseRegistryTest, ValueNamesAreTheSameExactlyWhenFoldCaseSaysSo) {
    const std::wstring root = L"Software\\UnLeafFoldValues_" + std::to_wstring(GetCurrentProcessId());
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    HKEY key = nullptr;
    ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, root.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS,
                              nullptr, &key, nullptr), ERROR_SUCCESS);

    // All characters that have a case (and their partners) -- every class with more than one
    // member -- plus a spread of the others. (A value takes about 1 ms, so not all 65,000; the
    // full check was run once by hand and gave the same answer.)
    std::set<unsigned> picked;
    for (unsigned ch = 1; ch <= 0xFFFF; ++ch) {
        if (ch >= 0xD800 && ch <= 0xDFFF) continue;     // surrogates are not characters on their own
        const std::wstring folded = FoldCase(std::wstring(1, static_cast<wchar_t>(ch)));
        if (folded[0] != static_cast<wchar_t>(ch)) {
            picked.insert(ch);
            picked.insert(folded[0]);
        } else if (ch % 61 == 0) {
            picked.insert(ch);
        }
    }

    std::set<std::wstring> seen;
    std::vector<unsigned> mismatches;
    unsigned tested = 0;
    const DWORD zero = 0;
    for (unsigned ch : picked) {
        const std::wstring name(1, static_cast<wchar_t>(ch));
        DWORD type = 0, size = 0;
        const LONG existing = RegQueryValueExW(key, name.c_str(), nullptr, &type, nullptr, &size);
        if (RegSetValueExW(key, name.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero),
                           sizeof(zero)) != ERROR_SUCCESS) {
            continue;
        }
        ++tested;
        const std::wstring folded = FoldCase(name);
        if ((existing == ERROR_SUCCESS) != (seen.count(folded) > 0)) mismatches.push_back(ch);
        seen.insert(folded);
    }
    RegCloseKey(key);
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());

    EXPECT_GT(tested, 2000u);
    EXPECT_TRUE(mismatches.empty()) << DescribeChars(mismatches);
}

// The same for KEY names (the IFEO side), on a sample: a spread of the characters that have a
// case with their partners, some special cases, and a few others. (Creating a key takes about
// 10 ms, so not all 65,000; the full check was run once by hand and gave the same answer.)
TEST(FoldCaseRegistryTest, KeyNamesAreTheSameExactlyWhenFoldCaseSaysSo) {
    const unsigned special[] = { 0x017F, 0x0130, 0x0131, 0x03C2, 0x03C3, 0x03A3, 0x00B5, 0x039C,
                                 0x00FF, 0x0178, 0x212A, 0x212B, 0x2126, 0x1E9E, 0x00DF };
    std::set<unsigned> picked(std::begin(special), std::end(special));
    unsigned casedSeen = 0;
    for (unsigned ch = 0x20; ch <= 0xFFFF; ++ch) {
        if (ch >= 0xD800 && ch <= 0xDFFF) continue;
        if (ch == 0x5C) continue;                       // key path separator
        const std::wstring folded = FoldCase(std::wstring(1, static_cast<wchar_t>(ch)));
        if (folded[0] != static_cast<wchar_t>(ch)) {
            if (casedSeen++ % 6 == 0) picked.insert(ch);   // every 6th character that has a case
        } else if (ch % 997 == 0) {
            picked.insert(ch);                          // a few without
        }
    }
    // Every picked character brings its partner, or a class would be only half present
    const std::set<unsigned> base = picked;
    for (unsigned ch : base) {
        picked.insert(FoldCase(std::wstring(1, static_cast<wchar_t>(ch)))[0]);
    }

    const std::wstring root = L"Software\\UnLeafFoldKeys_" + std::to_wstring(GetCurrentProcessId());
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    HKEY rootKey = nullptr;
    ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, root.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS,
                              nullptr, &rootKey, nullptr), ERROR_SUCCESS);

    std::set<std::wstring> seen;
    std::vector<unsigned> mismatches;
    unsigned tested = 0;
    for (unsigned ch : picked) {
        const std::wstring name(1, static_cast<wchar_t>(ch));
        HKEY h = nullptr;
        DWORD disposition = 0;
        if (RegCreateKeyExW(rootKey, name.c_str(), 0, nullptr, 0, KEY_READ, nullptr, &h,
                            &disposition) != ERROR_SUCCESS) {
            continue;
        }
        RegCloseKey(h);
        ++tested;
        const std::wstring folded = FoldCase(name);
        if ((disposition == REG_OPENED_EXISTING_KEY) != (seen.count(folded) > 0)) mismatches.push_back(ch);
        seen.insert(folded);
    }
    RegCloseKey(rootKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());

    EXPECT_GT(tested, 200u);
    EXPECT_TRUE(mismatches.empty()) << DescribeChars(mismatches);
}
