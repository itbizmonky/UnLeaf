// UnLeaf Unit Tests - types.h utility functions
// Tests: FoldCase, IsValidProcessName, IsCriticalProcess, GetCriticalProcesses

#include <gtest/gtest.h>
#include "common/types.h"
#include "common/registry_manager.h"   // SplitPowerThrottleManifestLine

using namespace unleaf;

// ============================================================
// FoldCaseTest
// ============================================================

TEST(FoldCaseTest, EmptyString) {
    EXPECT_EQ(FoldCase(L""), L"");
}

TEST(FoldCaseTest, AllLowercase) {
    EXPECT_EQ(FoldCase(L"notepad.exe"), L"notepad.exe");
}

TEST(FoldCaseTest, AllUppercase) {
    EXPECT_EQ(FoldCase(L"NOTEPAD.EXE"), L"notepad.exe");
}

TEST(FoldCaseTest, MixedCase) {
    EXPECT_EQ(FoldCase(L"NotePad.Exe"), L"notepad.exe");
}

TEST(FoldCaseTest, NonAlphabetic) {
    EXPECT_EQ(FoldCase(L"app_123-v2.exe"), L"app_123-v2.exe");
}

// Names are the same exactly when the registry treats them as the same key (the exhaustive
// comparison with the real registry is in test_registry_manager.cpp).
TEST(FoldCaseTest, NonAsciiLettersFoldTogether) {
    EXPECT_EQ(FoldCase(L"\u00C4pp.exe"), FoldCase(L"\u00E4pp.exe"));            // Ä / ä
    EXPECT_EQ(FoldCase(L"\u0416.exe"), FoldCase(L"\u0436.exe"));                // Ж / ж
    EXPECT_EQ(FoldCase(L"\u00C9.exe"), FoldCase(L"\u00E9.exe"));                // É / é
    EXPECT_EQ(FoldCase(L"\u03A3.exe"), FoldCase(L"\u03C3.exe"));                // Σ / σ
}

TEST(FoldCaseTest, AsciiStaysLowerCaseAndOthersAreNotMixedIn) {
    EXPECT_EQ(FoldCase(L"ABC.EXE"), L"abc.exe");
    // The OS table (the one the registry uses) keeps these apart, so FoldCase does too
    EXPECT_NE(FoldCase(L"\u017F.exe"), FoldCase(L"s.exe"));                     // LONG S / s
    EXPECT_NE(FoldCase(L"\u03C2.exe"), FoldCase(L"\u03C3.exe"));                // final sigma / sigma
    EXPECT_NE(FoldCase(L"\u212A.exe"), FoldCase(L"k.exe"));                     // KELVIN SIGN is its own letter
    EXPECT_EQ(FoldCase(L"\u30C6\u30B9\u30C8.exe"), L"\u30C6\u30B9\u30C8.exe");  // no case: unchanged
}

TEST(FoldCaseTest, SurrogatePairsAreLeftAlone) {
    // The registry compares UTF-16 code units: the two halves of a pair are not case folded
    const std::wstring upper = L"\xD801\xDC00.exe";   // U+10400 DESERET CAPITAL LETTER LONG I
    const std::wstring lower = L"\xD801\xDC28.exe";   // U+10428 DESERET SMALL LETTER LONG I
    EXPECT_EQ(FoldCase(upper), upper);
    EXPECT_NE(FoldCase(upper), FoldCase(lower));
}

// The engine looks up a path target by its file name (from CanonicalizePath) with the folded
// process name: both sides must give the same spelling.
TEST(FoldCaseTest, CanonicalPathFileNameMatchesTheFoldedProcessName) {
    const std::wstring canon = CanonicalizePath(L"C:\\Apps\\\u00C4pp.exe");
    EXPECT_EQ(ExtractFileName(canon), FoldCase(L"\u00E4pp.exe"));
    EXPECT_EQ(ExtractFileName(canon), FoldCase(L"\u00C4PP.EXE"));
}

TEST(FoldCaseTest, PathsDifferingOnlyByNonAsciiCaseCanonicalizeEqual) {
    EXPECT_EQ(CanonicalizePath(L"C:\\\u00C4rger\\app.exe"), CanonicalizePath(L"c:\\\u00E4rger\\APP.exe"));
    EXPECT_EQ(NormalizePath(L"C:\\\u00C4rger\\app.exe"), NormalizePath(L"c:\\\u00E4rger\\APP.exe"));
}

// ============================================================
// ResolveFinalPathTest
// ============================================================

// A registered path that goes through a junction: a process reports the real path
TEST(ResolveFinalPathTest, ResolvesAJunctionToTheRealFile) {
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring base = std::wstring(tmp) + L"UnLeafFinalPathTest_" + std::to_wstring(GetCurrentProcessId());
    const std::wstring real = base + L"\\real";
    const std::wstring link = base + L"\\link";
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW(real.c_str(), nullptr);
    HANDLE f = CreateFileW((real + L"\\app.exe").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(f, INVALID_HANDLE_VALUE);
    CloseHandle(f);

    const std::wstring cmd = L"cmd /c mklink /J \"" + link + L"\" \"" + real + L"\" >nul 2>&1";
    const int rc = _wsystem(cmd.c_str());

    if (rc == 0) {
        const std::wstring viaLink = ResolveFinalPath(link + L"\\app.exe");
        const std::wstring direct = ResolveFinalPath(real + L"\\app.exe");
        EXPECT_FALSE(direct.empty());
        EXPECT_EQ(viaLink, direct);                                       // same real path
        EXPECT_NE(CanonicalizePath(link + L"\\app.exe"), viaLink);         // the registered spelling differs
        RemoveDirectoryW(link.c_str());                                    // only the junction itself
    }
    EXPECT_EQ(ResolveFinalPath(base + L"\\missing.exe"), L"");
    DeleteFileW((real + L"\\app.exe").c_str());
    RemoveDirectoryW(real.c_str());
    RemoveDirectoryW(base.c_str());
    if (rc != 0) GTEST_SKIP() << "mklink /J is not available here";
}

namespace {

// A folder for the path length tests, in the spelling its final path has (so the lengths are exact)
class LongFinalPathTest : public ::testing::Test {
protected:
    void SetUp() override {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring made = std::wstring(tmp) + L"UnLeafLongPath_" + std::to_wstring(GetCurrentProcessId());
        CreateDirectoryW(made.c_str(), nullptr);
        base_ = ResolveFinalPath(made);
        ASSERT_FALSE(base_.empty());
    }
    void TearDown() override {
        for (auto it = made_.rbegin(); it != made_.rend(); ++it) {
            const std::wstring p = L"\\\\?\\" + *it;
            if (!DeleteFileW(p.c_str())) RemoveDirectoryW(p.c_str());
        }
        RemoveDirectoryW((L"\\\\?\\" + base_).c_str());
    }
    std::wstring Dir(const std::wstring& name) {
        const std::wstring dir = base_ + L"\\" + name;
        CreateDirectoryW((L"\\\\?\\" + dir).c_str(), nullptr);
        made_.push_back(dir);
        return dir;
    }
    // An empty .exe in `dir` whose path is exactly `length` characters (created through \\?\ so
    // it may be longer than MAX_PATH)
    std::wstring FileOfLength(const std::wstring& dir, size_t length) {
        const size_t pad = length - dir.size() - 1 - 4;
        EXPECT_TRUE(pad >= 1 && pad <= 250) << "length " << length;
        const std::wstring path = dir + L"\\" + std::wstring(pad, L'a') + L".exe";
        HANDLE f = CreateFileW((L"\\\\?\\" + path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        EXPECT_NE(f, INVALID_HANDLE_VALUE);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        made_.push_back(path);
        EXPECT_EQ(path.size(), length);
        return path;
    }
    std::wstring base_;
    std::vector<std::wstring> made_;
};

} // namespace

// Paths of 257 to 260 characters (the \\?\ the API adds made them fail before)
TEST_F(LongFinalPathTest, ResolvesPathsUpToMaxPath) {
    const std::wstring dir = Dir(L"d");
    for (size_t length : { size_t{256}, size_t{257}, size_t{258}, size_t{259} }) {
        const std::wstring path = FileOfLength(dir, length);
        EXPECT_EQ(ResolveFinalPath(path), CanonicalizePath(path)) << "length " << length;
    }
    const std::wstring path260 = FileOfLength(dir, 260);   // opened through \\?\ (one past a plain path)
    EXPECT_EQ(ResolveFinalPath(L"\\\\?\\" + path260), CanonicalizePath(path260));
}

// A real path longer than MAX_PATH is not resolved (the product's length limit)
TEST_F(LongFinalPathTest, LongerThanMaxPathIsEmpty) {
    const std::wstring path = FileOfLength(Dir(L"d"), 261);
    EXPECT_EQ(ResolveFinalPath(L"\\\\?\\" + path), L"");
}

// A short link to a long real file: the real path is resolved up to MAX_PATH, not past it
TEST_F(LongFinalPathTest, ShortLinkToALongRealFile) {
    const std::wstring real = Dir(L"real");
    const std::wstring at257 = FileOfLength(real, 257);
    const std::wstring at261 = FileOfLength(real, 261);
    const std::wstring link = base_ + L"\\l";
    const std::wstring cmd = L"cmd /c mklink /J \"" + link + L"\" \"" + real + L"\" >nul 2>&1";
    if (_wsystem(cmd.c_str()) != 0) GTEST_SKIP() << "mklink /J is not available here";
    made_.insert(made_.begin(), link);   // removed last (after the files, before the base)
    auto viaLink = [&](const std::wstring& p) { return link + p.substr(real.size()); };
    EXPECT_EQ(ResolveFinalPath(viaLink(at257)), CanonicalizePath(at257));
    EXPECT_EQ(ResolveFinalPath(viaLink(at261)), L"");
}

// ============================================================
// IsValidProcessNameTest
// ============================================================

TEST(IsValidProcessNameTest, ValidSimple) {
    EXPECT_TRUE(IsValidProcessName(L"notepad.exe"));
}

TEST(IsValidProcessNameTest, ValidUnderscore) {
    EXPECT_TRUE(IsValidProcessName(L"my_app.exe"));
}

TEST(IsValidProcessNameTest, ValidHyphen) {
    EXPECT_TRUE(IsValidProcessName(L"app-test.exe"));
}

TEST(IsValidProcessNameTest, ValidDot) {
    EXPECT_TRUE(IsValidProcessName(L"app.v1.exe"));
}

TEST(IsValidProcessNameTest, EmptyString) {
    EXPECT_FALSE(IsValidProcessName(L""));
}

TEST(IsValidProcessNameTest, TooLong) {
    std::wstring name(257, L'a');
    name += L".exe";
    EXPECT_FALSE(IsValidProcessName(name));
}

TEST(IsValidProcessNameTest, NoExeExtension) {
    EXPECT_FALSE(IsValidProcessName(L"notepad.txt"));
}

TEST(IsValidProcessNameTest, NoExtension) {
    EXPECT_FALSE(IsValidProcessName(L"notepad"));
}

TEST(IsValidProcessNameTest, PathTraversal) {
    EXPECT_FALSE(IsValidProcessName(L"..\\notepad.exe"));
}

TEST(IsValidProcessNameTest, AbsolutePathDrive) {
    EXPECT_FALSE(IsValidProcessName(L"C:\\notepad.exe"));
}

TEST(IsValidProcessNameTest, AbsolutePathUNC) {
    EXPECT_FALSE(IsValidProcessName(L"\\\\server\\notepad.exe"));
}

TEST(IsValidProcessNameTest, ForwardSlash) {
    EXPECT_FALSE(IsValidProcessName(L"dir/notepad.exe"));
}

TEST(IsValidProcessNameTest, Backslash) {
    EXPECT_FALSE(IsValidProcessName(L"dir\\notepad.exe"));
}

// ASCII names may contain blanks and the file-name-legal symbols (2026-11: "notepad++.exe"
// and friends used to be dropped by the Service on reload)
TEST(IsValidProcessNameTest, AsciiSymbolsAccepted) {
    EXPECT_TRUE(IsValidProcessName(L"note pad.exe"));
    EXPECT_TRUE(IsValidProcessName(L"note@pad.exe"));
    EXPECT_TRUE(IsValidProcessName(L"notepad++.exe"));
    EXPECT_TRUE(IsValidProcessName(L"League of Legends.exe"));
    EXPECT_TRUE(IsValidProcessName(L"a[1].exe"));
    EXPECT_TRUE(IsValidProcessName(L"app (x64).exe"));
    EXPECT_TRUE(IsValidProcessName(L"a!#$%&'+,;^`{}~.exe"));
}

// Names that already were valid stay valid (iswalnum is Unicode-aware in MSVC)
TEST(IsValidProcessNameTest, NonAsciiLettersStillAccepted) {
    EXPECT_TRUE(IsValidProcessName(L"テスト.exe"));        // テスト.exe
    EXPECT_TRUE(IsValidProcessName(L"Äpp.exe"));                  // Äpp.exe
    EXPECT_TRUE(IsValidProcessName(L"テスト_v1-2.exe"));   // テスト_v1-2.exe
}

// Symbols are not widened for names that contain non-ASCII characters (yet)
// The ASCII symbols are accepted in names with non-ASCII letters too (the registry manifest
// stores any name now)
TEST(IsValidProcessNameTest, NonAsciiWithNewSymbolsAccepted) {
    EXPECT_TRUE(IsValidProcessName(L"テスト (x64).exe"));  // テスト (x64).exe
    EXPECT_TRUE(IsValidProcessName(L"Ä+app.exe"));                // Ä+app.exe
    EXPECT_TRUE(IsValidProcessName(L"Ä[1].exe"));                 // Ä[1].exe
}

TEST(IsValidProcessNameTest, NonAsciiWithBlockedCharsStillRejected) {
    EXPECT_FALSE(IsValidProcessName(L"[テスト].exe"));    // leading '[' (INI header)
    EXPECT_FALSE(IsValidProcessName(L"テ=スト.exe"));          // '='
    EXPECT_FALSE(IsValidProcessName(L"テ:スト.exe"));          // ':'
    EXPECT_FALSE(IsValidProcessName(L"テスト \x01.exe"));     // control character (literal)
}

TEST(IsValidProcessNameTest, FileNameIllegalCharsRejected) {
    for (const wchar_t* name : { L"a:b.exe", L"a*b.exe", L"a?b.exe", L"a\"b.exe",
                                 L"a<b.exe", L"a>b.exe", L"a|b.exe" }) {
        EXPECT_FALSE(IsValidProcessName(name)) << name;
    }
}

TEST(IsValidProcessNameTest, IniUnsafeNamesRejected) {
    EXPECT_FALSE(IsValidProcessName(L"a=b.exe"));        // key/value separator
    EXPECT_FALSE(IsValidProcessName(L";app.exe"));       // comment
    EXPECT_FALSE(IsValidProcessName(L"#app.exe"));       // comment
    EXPECT_FALSE(IsValidProcessName(L"[app].exe"));      // section header
    EXPECT_FALSE(IsValidProcessName(L" app.exe"));       // trimmed by the parser
    EXPECT_FALSE(IsValidProcessName(L"a\tb.exe"));       // control character
    EXPECT_FALSE(IsValidProcessName(L"a\x7F" L"b.exe")); // DEL
}

TEST(IsValidProcessNameTest, NonAlnumNonAsciiRejected) {
    EXPECT_FALSE(IsValidProcessName(L"a�b.exe"));   // replacement character
    EXPECT_FALSE(IsValidProcessName(L"a\xD800" L"b.exe")); // unpaired surrogate
}

TEST(IsValidProcessNameTest, CaseInsensitiveExe) {
    EXPECT_TRUE(IsValidProcessName(L"notepad.EXE"));
}

TEST(IsValidProcessNameTest, MinimumLength) {
    EXPECT_TRUE(IsValidProcessName(L"a.exe"));
}

TEST(IsValidProcessNameTest, DotExeOnly) {
    // ".exe" passes current validation (length==4, valid chars, ends with .exe)
    // Edge case: no name part before extension, but accepted by implementation
    EXPECT_TRUE(IsValidProcessName(L".exe"));
}

TEST(IsValidProcessNameTest, TooShort) {
    EXPECT_FALSE(IsValidProcessName(L"exe"));
    EXPECT_FALSE(IsValidProcessName(L"ab"));
}

// ============================================================
// IsCriticalProcessTest
// ============================================================

TEST(IsCriticalProcessTest, KnownCriticalCsrss) {
    EXPECT_TRUE(IsCriticalProcess(L"csrss.exe"));
}

TEST(IsCriticalProcessTest, KnownCriticalLsass) {
    EXPECT_TRUE(IsCriticalProcess(L"lsass.exe"));
}

TEST(IsCriticalProcessTest, KnownCriticalSvchost) {
    EXPECT_TRUE(IsCriticalProcess(L"svchost.exe"));
}

TEST(IsCriticalProcessTest, CaseInsensitive) {
    EXPECT_TRUE(IsCriticalProcess(L"CSRSS.EXE"));
}

TEST(IsCriticalProcessTest, NotCritical) {
    EXPECT_FALSE(IsCriticalProcess(L"notepad.exe"));
}

TEST(IsCriticalProcessTest, UnleafServiceSelf) {
    EXPECT_TRUE(IsCriticalProcess(L"unleaf_service.exe"));
}

TEST(IsCriticalProcessTest, UnleafManagerSelf) {
    EXPECT_TRUE(IsCriticalProcess(L"unleaf_manager.exe"));
}

TEST(IsCriticalProcessTest, KnownCriticalFontdrvhost) {
    EXPECT_TRUE(IsCriticalProcess(L"fontdrvhost.exe"));
    EXPECT_TRUE(IsCriticalProcess(L"FONTDRVHOST.EXE"));
}

TEST(IsCriticalProcessTest, KnownCriticalAudiodg) {
    EXPECT_TRUE(IsCriticalProcess(L"audiodg.exe"));
    EXPECT_TRUE(IsCriticalProcess(L"AudioDg.exe"));
}

// ============================================================
// GetCriticalProcessesTest
// ============================================================

TEST(GetCriticalProcessesTest, ReturnsNonEmpty) {
    const auto& procs = GetCriticalProcesses();
    EXPECT_FALSE(procs.empty());
}

TEST(GetCriticalProcessesTest, ContainsExpected) {
    const auto& procs = GetCriticalProcesses();
    EXPECT_TRUE(procs.count(L"csrss.exe") > 0);
    EXPECT_TRUE(procs.count(L"lsass.exe") > 0);
    EXPECT_TRUE(procs.count(L"svchost.exe") > 0);
    EXPECT_TRUE(procs.count(L"explorer.exe") > 0);
    EXPECT_TRUE(procs.count(L"fontdrvhost.exe") > 0);
    EXPECT_TRUE(procs.count(L"audiodg.exe") > 0);
    EXPECT_TRUE(procs.count(L"conhost.exe") > 0);
    EXPECT_TRUE(procs.count(L"securityhealthservice.exe") > 0);
    EXPECT_TRUE(procs.count(L"msmpeng.exe") > 0);
}

TEST(GetCriticalProcessesTest, ExpectedCount) {
    EXPECT_EQ(GetCriticalProcesses().size(), 18u);
}

TEST(GetCriticalProcessesTest, ReturnsSameReference) {
    const auto& ref1 = GetCriticalProcesses();
    const auto& ref2 = GetCriticalProcesses();
    EXPECT_EQ(&ref1, &ref2);
}

// ============================================================
// NormalizePathTest
// ============================================================

TEST(NormalizePathTest, EmptyString) {
    EXPECT_EQ(NormalizePath(L""), L"");
}

TEST(NormalizePathTest, StripExtendedPrefix) {
    EXPECT_EQ(NormalizePath(L"\\\\?\\C:\\foo\\bar.exe"), L"c:\\foo\\bar.exe");
}

TEST(NormalizePathTest, StripNtDevicePrefix) {
    EXPECT_EQ(NormalizePath(L"\\??\\C:\\foo\\bar.exe"), L"c:\\foo\\bar.exe");
}

TEST(NormalizePathTest, StripUNCPrefix) {
    EXPECT_EQ(NormalizePath(L"\\\\?\\UNC\\server\\share\\foo.exe"), L"\\\\server\\share\\foo.exe");
}

TEST(NormalizePathTest, ForwardSlashToBackslash) {
    EXPECT_EQ(NormalizePath(L"C:/foo/bar.exe"), L"c:\\foo\\bar.exe");
}

TEST(NormalizePathTest, TrailingBackslashRemoved) {
    EXPECT_EQ(NormalizePath(L"C:\\foo\\bar\\"), L"c:\\foo\\bar");
}

TEST(NormalizePathTest, Lowercase) {
    EXPECT_EQ(NormalizePath(L"C:\\FOO\\BAR.EXE"), L"c:\\foo\\bar.exe");
}

TEST(NormalizePathTest, PlainPathUnchangedExceptCase) {
    EXPECT_EQ(NormalizePath(L"C:\\Windows\\System32\\notepad.exe"), L"c:\\windows\\system32\\notepad.exe");
}

// ============================================================
// IsPathEntryTest
// ============================================================

TEST(IsPathEntryTest, DriveAbsolutePath) {
    EXPECT_TRUE(IsPathEntry(L"C:\\foo\\game.exe"));
}

TEST(IsPathEntryTest, UNCPath) {
    EXPECT_TRUE(IsPathEntry(L"\\\\server\\share\\game.exe"));
}

TEST(IsPathEntryTest, RelativePathWithBackslash) {
    EXPECT_TRUE(IsPathEntry(L"foo\\bar.exe"));
}

TEST(IsPathEntryTest, ForwardSlashPath) {
    EXPECT_TRUE(IsPathEntry(L"foo/bar.exe"));
}

TEST(IsPathEntryTest, NameOnly) {
    EXPECT_FALSE(IsPathEntry(L"game.exe"));
}

TEST(IsPathEntryTest, EmptyString) {
    EXPECT_FALSE(IsPathEntry(L""));
}

// ============================================================
// ExtractFileNameTest
// ============================================================

TEST(ExtractFileNameTest, WithBackslash) {
    EXPECT_EQ(ExtractFileName(L"c:\\path\\to\\game.exe"), L"game.exe");
}

TEST(ExtractFileNameTest, WithForwardSlash) {
    EXPECT_EQ(ExtractFileName(L"c:/path/to/game.exe"), L"game.exe");
}

TEST(ExtractFileNameTest, NameOnly) {
    EXPECT_EQ(ExtractFileName(L"game.exe"), L"game.exe");
}

TEST(ExtractFileNameTest, TrailingBackslash) {
    EXPECT_EQ(ExtractFileName(L"c:\\path\\"), L"");
}

TEST(ExtractFileNameTest, EmptyString) {
    EXPECT_EQ(ExtractFileName(L""), L"");
}

// ============================================================
// IsValidTargetEntryTest
// ============================================================

TEST(IsValidTargetEntryTest, ValidNameOnly) {
    EXPECT_TRUE(IsValidTargetEntry(L"chrome.exe"));
}

TEST(IsValidTargetEntryTest, ValidNameOnlyUpperExt) {
    EXPECT_TRUE(IsValidTargetEntry(L"chrome.EXE"));
}

TEST(IsValidTargetEntryTest, ValidAbsolutePathDrive) {
    EXPECT_TRUE(IsValidTargetEntry(L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe"));
}

TEST(IsValidTargetEntryTest, ValidAbsolutePathWithSpaces) {
    EXPECT_TRUE(IsValidTargetEntry(L"C:\\Program Files (x86)\\game\\game.exe"));
}

TEST(IsValidTargetEntryTest, RelativePathRejected) {
    EXPECT_FALSE(IsValidTargetEntry(L"foo\\bar.exe"));
}

TEST(IsValidTargetEntryTest, RelativePathForwardSlashRejected) {
    EXPECT_FALSE(IsValidTargetEntry(L"foo/bar.exe"));
}

TEST(IsValidTargetEntryTest, DotDotSegmentRejected) {
    EXPECT_FALSE(IsValidTargetEntry(L"C:\\foo\\..\\bar.exe"));
}

TEST(IsValidTargetEntryTest, NoExeExtensionPath) {
    EXPECT_FALSE(IsValidTargetEntry(L"C:\\foo\\bar.txt"));
}

TEST(IsValidTargetEntryTest, EmptyString) {
    EXPECT_FALSE(IsValidTargetEntry(L""));
}

// Paths with Win32 namespace prefixes were accepted before and must stay valid
TEST(IsValidTargetEntryTest, PrefixedPathsAccepted) {
    EXPECT_TRUE(IsValidTargetEntry(L"\\\\?\\C:\\Apps\\app.exe"));
    EXPECT_TRUE(IsValidTargetEntry(L"\\\\?\\UNC\\server\\share\\app.exe"));
    EXPECT_TRUE(IsValidTargetEntry(L"\\\\.\\C:\\Apps\\app.exe"));
    EXPECT_TRUE(IsValidTargetEntry(L"\\\\server\\share\\app.exe"));
    EXPECT_TRUE(IsValidTargetEntry(L"C:\\\u30C6\u30B9\u30C8\\{x} [y]\\a.exe"));  // non-ASCII unchanged
    // Forward slashes after a prefixed drive (CanonicalizePath turns them into '\')
    EXPECT_TRUE(IsValidTargetEntry(L"\\\\?\\C:/Apps/app.exe"));
    EXPECT_TRUE(IsValidTargetEntry(L"\\\\.\\C:/Apps/app.exe"));
    // Unprefixed "C:/" was never accepted (unchanged)
    EXPECT_FALSE(IsValidTargetEntry(L"C:/Apps/app.exe"));
}

TEST(IsValidTargetEntryTest, Utf16SurrogatesInPaths) {
    EXPECT_TRUE(IsValidTargetEntry(L"C:\\Apps\\\U0001F600\\a.exe"));         // valid pair
    EXPECT_FALSE(IsValidTargetEntry(L"C:\\Apps\\\xD800" L"x\\a.exe"));       // lone high
    EXPECT_FALSE(IsValidTargetEntry(L"C:\\Apps\\\xDC00" L"x\\a.exe"));       // lone low
}

// [PowerThrottlePolicies] lines: "<path>=<exe name>"; a folder may contain '='
TEST(PowerThrottleManifestLineTest, SplitsAtLastEquals) {
    std::wstring path;
    std::wstring name;
    ASSERT_TRUE(SplitPowerThrottleManifestLine(L"C:\\Apps=Portable\\notepad++.exe=notepad++.exe", path, name));
    EXPECT_EQ(path, L"C:\\Apps=Portable\\notepad++.exe");
    EXPECT_EQ(name, L"notepad++.exe");

    // Existing manifests (a single '=') split exactly as before
    ASSERT_TRUE(SplitPowerThrottleManifestLine(L"C:\\Apps\\app.exe=app.exe", path, name));
    EXPECT_EQ(path, L"C:\\Apps\\app.exe");
    EXPECT_EQ(name, L"app.exe");

    EXPECT_FALSE(SplitPowerThrottleManifestLine(L"no separator", path, name));
    EXPECT_FALSE(SplitPowerThrottleManifestLine(L"=app.exe", path, name));
    EXPECT_FALSE(SplitPowerThrottleManifestLine(L"C:\\Apps\\app.exe=", path, name));
}

// A tracked child process can have '=' in its own file name (not a registered name)
TEST(PowerThrottleManifestLineTest, FileNameWithEqualsSplitsExactly) {
    std::wstring path;
    std::wstring name;
    ASSERT_TRUE(SplitPowerThrottleManifestLine(
        L"C:\\Apps=Portable\\helper=worker.exe=helper=worker.exe", path, name));
    EXPECT_EQ(path, L"C:\\Apps=Portable\\helper=worker.exe");
    EXPECT_EQ(name, L"helper=worker.exe");

    // The recorded name is lower case; the path may not be
    ASSERT_TRUE(SplitPowerThrottleManifestLine(L"C:\\Apps\\A=B.exe=a=b.exe", path, name));
    EXPECT_EQ(path, L"C:\\Apps\\A=B.exe");
    EXPECT_EQ(name, L"a=b.exe");
}

TEST(PowerThrottleManifestLineTest, WrittenPairsReadBackUnchanged) {
    // What ApplyPolicy checks before writing: "<path>=<lowercase file name>" round-trips
    for (const wchar_t* p : { L"c:\\program files\\google\\chrome\\application\\chrome.exe",
                              L"c:\\apps=portable\\notepad++.exe",
                              L"c:\\a=b\\c=d\\x=y=z.exe",
                              L"\\\\server\\share=1\\app.exe" }) {
        const std::wstring fullPath = p;
        const std::wstring lowerName = FoldCase(fullPath.substr(fullPath.find_last_of(L'\\') + 1));
        std::wstring path;
        std::wstring name;
        ASSERT_TRUE(SplitPowerThrottleManifestLine(fullPath + L"=" + lowerName, path, name)) << p;
        EXPECT_EQ(path, fullPath) << p;
        EXPECT_EQ(name, lowerName) << p;
    }
}

TEST(IsValidTargetEntryTest, IllegalPathCharsRejected) {
    for (const wchar_t* path : { L"C:\\Apps\\a*b.exe", L"C:\\Apps\\a?b.exe", L"C:\\Apps\\a\"b.exe",
                                 L"C:\\Apps\\a<b.exe", L"C:\\Apps\\a>b.exe", L"C:\\Apps\\a|b.exe",
                                 L"C:\\Apps\\a=b.exe", L"C:\\Apps\\a\tb.exe",
                                 L"C:\\Apps\\a:b.exe", L"\\\\server\\share:x\\a.exe",
                                 L"\\\\?\\UNC\\server\\C:\\a.exe", L"\\\\?\\C:\\a\\b:c.exe" }) {
        EXPECT_FALSE(IsValidTargetEntry(path)) << path;
    }
}

TEST(IsValidTargetEntryTest, OverLongPathRejected) {
    const std::wstring path = L"C:\\" + std::wstring(MAX_PATH, L'a') + L".exe";
    EXPECT_FALSE(IsValidTargetEntry(path));
}

TEST(IsIniSafeTargetKeyTest, Rules) {
    EXPECT_TRUE(IsIniSafeTargetKey(L"notepad++.exe"));
    EXPECT_TRUE(IsIniSafeTargetKey(L"a;b#c[d].exe"));    // only leading ; # [ are special
    EXPECT_FALSE(IsIniSafeTargetKey(L""));
    EXPECT_FALSE(IsIniSafeTargetKey(L"[game].exe"));
    EXPECT_FALSE(IsIniSafeTargetKey(L";a.exe"));
    EXPECT_FALSE(IsIniSafeTargetKey(L"#a.exe"));
    EXPECT_FALSE(IsIniSafeTargetKey(L"a=b.exe"));
    EXPECT_FALSE(IsIniSafeTargetKey(L" a.exe"));
    EXPECT_FALSE(IsIniSafeTargetKey(L"a.exe "));
    EXPECT_FALSE(IsIniSafeTargetKey(std::wstring(L"a\0b.exe", 7)));
    EXPECT_FALSE(IsIniSafeTargetKey(L"a\nb.exe"));
}

// ============================================================
// IsCanonicalPathImplTest
// ============================================================

TEST(IsCanonicalPathImplTest, ValidDrivePath) {
    EXPECT_TRUE(IsCanonicalPathImpl(L"c:\\program files\\chrome.exe"));
}

TEST(IsCanonicalPathImplTest, ValidUNCPath) {
    EXPECT_TRUE(IsCanonicalPathImpl(L"\\\\server\\share\\app.exe"));
}

TEST(IsCanonicalPathImplTest, EmptyString) {
    EXPECT_FALSE(IsCanonicalPathImpl(L""));
}

TEST(IsCanonicalPathImplTest, HasUppercase) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"C:\\foo\\bar.exe"));
}

TEST(IsCanonicalPathImplTest, HasForwardSlash) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"c:/foo/bar.exe"));
}

TEST(IsCanonicalPathImplTest, HasDotDot) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"c:\\foo\\..\\bar.exe"));
}

TEST(IsCanonicalPathImplTest, HasExtendedPrefix) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"\\\\?\\c:\\foo\\bar.exe"));
}

TEST(IsCanonicalPathImplTest, HasNtDevicePrefix) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"\\??\\c:\\foo\\bar.exe"));
}

TEST(IsCanonicalPathImplTest, IncompleteUNC_NoShare) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"\\\\server\\"));
}

TEST(IsCanonicalPathImplTest, IncompleteUNC_NoServer) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"\\\\\\share"));
}

TEST(IsCanonicalPathImplTest, UNC_EmptyShareName) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"\\\\server\\\\file.exe"));
}

TEST(IsCanonicalPathImplTest, RelativePath) {
    EXPECT_FALSE(IsCanonicalPathImpl(L"foo\\bar.exe"));
}
