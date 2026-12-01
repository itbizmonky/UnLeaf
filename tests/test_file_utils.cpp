// UnLeaf Unit Tests - Crash-safe file helpers
// Tests: WriteFileAtomically, ReadWholeFile

#include <gtest/gtest.h>
#include "common/file_utils.h"
#include <aclapi.h>
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace unleaf;
namespace fs = std::filesystem;

namespace {

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void WriteRaw(const fs::path& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

size_t CountTempFiles(const fs::path& dir) {
    size_t n = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() == L".tmp") ++n;
    }
    return n;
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

std::wstring DaclSddl(const fs::path& p) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    PACL dacl = nullptr;
    if (GetNamedSecurityInfoW(p.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS) {
        return L"";
    }
    LPWSTR str = nullptr;
    std::wstring result;
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1,
            DACL_SECURITY_INFORMATION, &str, nullptr)) {
        result = str;
        LocalFree(str);
    }
    LocalFree(sd);
    return result;
}

bool SetProtectedDacl(const fs::path& p, const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    const DWORD err = SetNamedSecurityInfoW(const_cast<LPWSTR>(p.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr);
    LocalFree(sd);
    return err == ERROR_SUCCESS;
}

// Sets an UNPROTECTED DACL by name: `sddl` gives the explicit ACEs; Windows adds the inherited
// ones from the parent folder and marks the DACL auto-inherited ("AI"), as Explorer does.
bool SetUnprotectedDacl(const fs::path& p, const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    const DWORD err = SetNamedSecurityInfoW(const_cast<LPWSTR>(p.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr);
    LocalFree(sd);
    return err == ERROR_SUCCESS;
}

// Replaces a folder's DACL WITHOUT propagating it to existing files (SetKernelObjectSecurity
// does no inheritance work), leaving the folder and its existing children out of step.
bool SetFolderDaclWithoutPropagation(const fs::path& dir, const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    HANDLE h = CreateFileW(dir.c_str(), READ_CONTROL | WRITE_DAC,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    bool ok = false;
    if (h != INVALID_HANDLE_VALUE) {
        ok = SetKernelObjectSecurity(h, DACL_SECURITY_INFORMATION, sd) != FALSE;
        CloseHandle(h);
    }
    LocalFree(sd);
    return ok;
}

} // anonymous namespace

class FileUtilsTest : public ::testing::Test {
protected:
    fs::path dir_;
    fs::path file_;

    void SetUp() override {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = fs::path(tmp) / (L"UnLeafFileUtilsTest-" + std::to_wstring(GetCurrentProcessId()) +
                                L"-" + fs::path(info->name()).wstring());
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_);
        file_ = dir_ / L"target.ini";
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
};

// --- WriteFileAtomically ---

TEST_F(FileUtilsTest, ReplaceWritesContentAndLeavesNoTempFile) {
    WriteRaw(file_, "old content");
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "new content", false), AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "new content");
    EXPECT_EQ(CountTempFiles(dir_), 0u);
}

TEST_F(FileUtilsTest, ReplaceCreatesMissingFile) {
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "fresh", false), AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "fresh");
    EXPECT_EQ(CountTempFiles(dir_), 0u);
}

TEST_F(FileUtilsTest, EmptyContentIsWritten) {
    WriteRaw(file_, "something");
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "", false), AtomicWriteResult::Ok);
    EXPECT_TRUE(fs::exists(file_));
    EXPECT_EQ(fs::file_size(file_), 0u);
}

TEST_F(FileUtilsTest, CreateOnlyCreatesMissingFile) {
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "created", true), AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "created");
}

TEST_F(FileUtilsTest, CreateOnlyKeepsExistingFile) {
    WriteRaw(file_, "existing");
    DWORD err = 0;
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "replacement", true, &err),
              AtomicWriteResult::AlreadyExists);
    EXPECT_EQ(ReadAll(file_), "existing");
    EXPECT_EQ(CountTempFiles(dir_), 0u);
}

TEST_F(FileUtilsTest, FailsWhileTargetIsOpenWithoutDeleteSharing) {
    WriteRaw(file_, "original");
    HANDLE h = CreateFileW(file_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(h, INVALID_HANDLE_VALUE);

    DWORD err = 0;
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "replacement", false, &err),
              AtomicWriteResult::Failed);
    EXPECT_NE(err, 0u);
    CloseHandle(h);

    EXPECT_EQ(ReadAll(file_), "original");
    EXPECT_EQ(CountTempFiles(dir_), 0u);

    // Works again once the other handle is gone
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "replacement", false), AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "replacement");
}

TEST_F(FileUtilsTest, ReplaceSucceedsWhileReaderHoldsFile) {
    // A reader opened like ReadWholeFile (read + delete sharing) must not block a save
    WriteRaw(file_, "before");
    HANDLE h = CreateFileW(file_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(h, INVALID_HANDLE_VALUE);
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "after", false), AtomicWriteResult::Ok);
    CloseHandle(h);
    EXPECT_EQ(ReadAll(file_), "after");
}

TEST_F(FileUtilsTest, ReplaceKeepsProtectedDacl) {
    WriteRaw(file_, "secured");
    const std::wstring user = CurrentUserSid();
    ASSERT_FALSE(user.empty());
    ASSERT_TRUE(SetProtectedDacl(file_,
        L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user + L")(A;;FR;;;WD)"));

    const std::wstring before = DaclSddl(file_);
    ASSERT_NE(before.find(L"D:P"), std::wstring::npos);

    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "updated", false), AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "updated");
    EXPECT_EQ(DaclSddl(file_), before);
}

// Gives the test folder a known, protected, inheritable DACL (set by name, so files created in
// it carry an auto-inherited "AI" DACL, as on the CI machines) instead of depending on %TEMP%.
static bool UseKnownFolderDacl(const fs::path& dir) {
    const std::wstring user = CurrentUserSid();
    return !user.empty() &&
           SetProtectedDacl(dir, L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + user + L")");
}

TEST_F(FileUtilsTest, ReplaceKeepsInheritedDacl) {
    ASSERT_TRUE(UseKnownFolderDacl(dir_));
    WriteRaw(file_, "plain");

    const std::wstring before = DaclSddl(file_);
    ASSERT_EQ(before.rfind(L"D:AI", 0), 0u) << before;        // auto-inherited, not protected
    ASSERT_NE(before.find(L";ID;"), std::wstring::npos) << before;   // has inherited ACEs

    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "plain 2", false), AtomicWriteResult::Ok);
    EXPECT_EQ(DaclSddl(file_), before);
}

TEST_F(FileUtilsTest, ReplaceKeepsExplicitAcesInUnprotectedDacl) {
    ASSERT_TRUE(UseKnownFolderDacl(dir_));
    WriteRaw(file_, "explicit");
    ASSERT_TRUE(SetUnprotectedDacl(file_, L"D:(A;;FR;;;WD)"));   // Everyone: read (explicit)

    const std::wstring before = DaclSddl(file_);
    ASSERT_EQ(before.rfind(L"D:AI", 0), 0u) << before;
    ASSERT_NE(before.find(L"(A;;FR;;;WD)"), std::wstring::npos) << before;
    ASSERT_NE(before.find(L";ID;"), std::wstring::npos) << before;

    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "explicit 2", false), AtomicWriteResult::Ok);
    EXPECT_EQ(DaclSddl(file_), before);
}

TEST_F(FileUtilsTest, ReplaceDoesNotWidenWhenFolderInheritanceDiffers) {
    ASSERT_TRUE(UseKnownFolderDacl(dir_));
    WriteRaw(file_, "narrow");
    const std::wstring before = DaclSddl(file_);
    const std::wstring addedAce = L"FW;;;WD)";   // Everyone: generic write (0x120116)
    ASSERT_EQ(before.find(addedAce), std::wstring::npos) << before;

    // The folder now hands Everyone write access to NEW files, but the existing file was not
    // updated (no propagation)
    const std::wstring dirSddl = DaclSddl(dir_);
    ASSERT_TRUE(SetFolderDaclWithoutPropagation(dir_, dirSddl + L"(A;OICI;0x120116;;;WD)"));
    ASSERT_EQ(DaclSddl(file_), before);                         // existing file unchanged
    const fs::path probe = dir_ / L"probe.txt";
    WriteRaw(probe, "probe");
    ASSERT_NE(DaclSddl(probe).find(addedAce), std::wstring::npos) << DaclSddl(probe);   // new files get it

    // Replacing the existing file must not take over the wider folder inheritance
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "still narrow", false), AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "still narrow");
    const std::wstring after = DaclSddl(file_);
    EXPECT_EQ(after.find(addedAce), std::wstring::npos) << after;
    // Same ACEs as before (the auto-inherited flag may differ on this fallback path)
    auto stripFlags = [](const std::wstring& s) {
        const size_t paren = s.find(L'(');
        return paren == std::wstring::npos ? s : s.substr(paren);
    };
    EXPECT_EQ(stripFlags(after), stripFlags(before));
}

TEST_F(FileUtilsTest, FailsWhenDirectoryIsMissing) {
    const fs::path missing = dir_ / L"no-such-dir" / L"x.ini";
    DWORD err = 0;
    EXPECT_EQ(WriteFileAtomically(missing.wstring(), "data", false, &err), AtomicWriteResult::Failed);
    EXPECT_NE(err, 0u);
}

// --- ReadWholeFile ---

TEST_F(FileUtilsTest, ReadReturnsWholeContent) {
    const std::string content = "[Targets]\r\nnotepad.exe=1\r\n";
    WriteRaw(file_, content);
    std::string out;
    EXPECT_EQ(ReadWholeFile(file_.wstring(), 1024, out), ReadFileResult::Ok);
    EXPECT_EQ(out, content);
}

TEST_F(FileUtilsTest, ReadMissingFileIsNotFound) {
    std::string out;
    EXPECT_EQ(ReadWholeFile(file_.wstring(), 1024, out), ReadFileResult::NotFound);
    EXPECT_EQ(ReadWholeFile((dir_ / L"no-such-dir" / L"x.ini").wstring(), 1024, out),
              ReadFileResult::NotFound);
}

TEST_F(FileUtilsTest, ReadRetriesWhileWriterHoldsFile) {
    WriteRaw(file_, "partial");
    HANDLE h = CreateFileW(file_.c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(h, INVALID_HANDLE_VALUE);
    std::string out;
    EXPECT_EQ(ReadWholeFile(file_.wstring(), 1024, out), ReadFileResult::Retry);
    CloseHandle(h);
    EXPECT_EQ(ReadWholeFile(file_.wstring(), 1024, out), ReadFileResult::Ok);
    EXPECT_EQ(out, "partial");
}

TEST_F(FileUtilsTest, ReadTooLargeFails) {
    WriteRaw(file_, "0123456789");
    std::string out;
    DWORD err = 0;
    EXPECT_EQ(ReadWholeFile(file_.wstring(), 4, out, &err), ReadFileResult::Failed);
    EXPECT_EQ(err, static_cast<DWORD>(ERROR_FILE_TOO_LARGE));
    EXPECT_TRUE(out.empty());
}

// --- Protected DACL option, security info of a read file, volume ACL support ---

TEST_F(FileUtilsTest, WriteWithProtectedDaclSetsExactlyThatDacl) {
    ASSERT_TRUE(UseKnownFolderDacl(dir_));
    const std::wstring user = CurrentUserSid();
    ASSERT_FALSE(user.empty());
    const std::wstring sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user + L")";

    ASSERT_EQ(WriteFileAtomically(file_.wstring(), "secret", false, nullptr, sddl.c_str()),
              AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "secret");
    const std::wstring dacl = DaclSddl(file_);
    EXPECT_NE(dacl.find(L"D:P"), std::wstring::npos) << dacl;
    EXPECT_NE(dacl.find(L"(A;;FA;;;SY)"), std::wstring::npos) << dacl;
    EXPECT_NE(dacl.find(L"(A;;FA;;;BA)"), std::wstring::npos) << dacl;
    EXPECT_EQ(CountTempFiles(dir_), 0u);
}

TEST_F(FileUtilsTest, ProtectedDaclReplacesALooseDaclOfTheOldFile) {
    ASSERT_TRUE(UseKnownFolderDacl(dir_));
    const std::wstring user = CurrentUserSid();
    ASSERT_FALSE(user.empty());
    WriteRaw(file_, "old");
    ASSERT_TRUE(SetProtectedDacl(file_, L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user + L")(A;;FRFW;;;WD)"));
    ASSERT_NE(DaclSddl(file_).find(L";;;WD)"), std::wstring::npos);

    const std::wstring sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user + L")";
    ASSERT_EQ(WriteFileAtomically(file_.wstring(), "new", false, nullptr, sddl.c_str()),
              AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "new");
    EXPECT_EQ(DaclSddl(file_).find(L";;;WD)"), std::wstring::npos);   // Everyone is gone
}

TEST_F(FileUtilsTest, ProtectedDaclThatCannotBeAppliedFailsAndKeepsTheOldFile) {
    WriteRaw(file_, "keep");
    // Not a valid SDDL string
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "x", false, nullptr, L"not sddl"),
              AtomicWriteResult::Failed);
    EXPECT_EQ(ReadAll(file_), "keep");
    EXPECT_EQ(CountTempFiles(dir_), 0u);
}

TEST_F(FileUtilsTest, ReadReportsOwnerAndDaclOfTheFileRead) {
    ASSERT_TRUE(UseKnownFolderDacl(dir_));
    const std::wstring user = CurrentUserSid();
    const std::wstring sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user + L")";
    ASSERT_EQ(WriteFileAtomically(file_.wstring(), "data", false, nullptr, sddl.c_str()),
              AtomicWriteResult::Ok);

    std::string out;
    FileSecurityInfo sec;
    ASSERT_EQ(ReadWholeFile(file_.wstring(), 1024, out, nullptr, &sec), ReadFileResult::Ok);
    EXPECT_EQ(out, "data");
    EXPECT_TRUE(sec.aclsSupported);
    ASSERT_TRUE(sec.valid);
    EXPECT_FALSE(sec.ownerSid.empty());
    EXPECT_TRUE(sec.daclPresent);
    EXPECT_TRUE(sec.daclProtected);
    ASSERT_EQ(sec.aces.size(), 3u);
    for (const FileAceInfo& ace : sec.aces) {
        EXPECT_EQ(ace.type, ACCESS_ALLOWED_ACE_TYPE);
        EXPECT_EQ(ace.flags, 0);
        EXPECT_EQ(ace.mask & FILE_ALL_ACCESS, static_cast<DWORD>(FILE_ALL_ACCESS));
    }
}

TEST_F(FileUtilsTest, VolumeOfTheTempFolderKeepsAclsOrIsUnknown) {
    const AclSupport support = VolumeAclSupport(dir_.wstring());
    EXPECT_NE(support, AclSupport::Unknown);
    EXPECT_EQ(VolumeAclSupport((dir_ / L"missing").wstring()), AclSupport::Unknown);
}

TEST_F(FileUtilsTest, FlushRenameOptionStillWritesTheFileAndLeavesNoTempFile) {
    ASSERT_TRUE(UseKnownFolderDacl(dir_));
    const std::wstring user = CurrentUserSid();
    const std::wstring sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + user + L")";
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "durable", false, nullptr, sddl.c_str(), true),
              AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "durable");
    EXPECT_EQ(WriteFileAtomically(file_.wstring(), "again", false, nullptr, nullptr, true),
              AtomicWriteResult::Ok);
    EXPECT_EQ(ReadAll(file_), "again");
    EXPECT_EQ(CountTempFiles(dir_), 0u);
}
