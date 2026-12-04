// UnLeaf - Tests for the process list of the scans (process_list.cpp)
// The real lists of this PC, and the basic list's fallbacks with a stand-in query. No privilege needed.

#include <gtest/gtest.h>
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <vector>
#include "service/process_list.h"

using unleaf::ListedProcess;
using unleaf::ListProcessesWithToolhelp;
using unleaf::ProcessListDetail;
using unleaf::ProcessListMethod;
using unleaf::ProcessListMode;
using unleaf::ProcessLister;

namespace {

DWORD ToolhelpParentOfThisProcess() {
    std::vector<ListedProcess> all;
    if (!ListProcessesWithToolhelp(all)) return 0;
    for (const auto& p : all) if (p.pid == GetCurrentProcessId()) return p.parentPid;
    return 0;
}

void ExpectThisProcess(const std::vector<ListedProcess>& list) {
    const ListedProcess* self = nullptr;
    for (const auto& p : list) if (p.pid == GetCurrentProcessId()) self = &p;
    ASSERT_NE(self, nullptr);
    EXPECT_EQ(self->parentPid, ToolhelpParentOfThisProcess());
    EXPECT_EQ(_wcsicmp(self->name.c_str(), L"UnLeaf_Tests.exe"), 0) << ::testing::PrintToString(self->name);
}

// --- A stand-in for the query: replies from a script, counts the calls ---
struct Reply {
    int32_t status;
    ULONG returned;        // the return length to report
    bool writeList;        // on success: write one entry (this process) into the buffer
    uint32_t nextOffset;   // the entry's offset to the next one (0: the last)
};
std::vector<Reply> g_script;
int g_calls = 0;

int32_t ScriptedQuery(void* buffer, ULONG size, ULONG* returnLength) {
    const Reply r = g_script.empty() ? Reply{ 0, 0, false, 0 } : g_script[std::min<size_t>(g_calls, g_script.size() - 1)];
    ++g_calls;
    if (r.writeList && size >= 128) {
        auto* b = static_cast<uint8_t*>(buffer);
        std::memset(b, 0, 128);
        const uint64_t pid = GetCurrentProcessId(), parent = 1234;
        const wchar_t name[] = L"stand-in.exe";
        const uint16_t nameBytes = static_cast<uint16_t>((sizeof(name) / sizeof(wchar_t) - 1) * 2);
        const uint64_t nameAt = reinterpret_cast<uintptr_t>(b + 48);
        std::memcpy(b + 0, &r.nextOffset, 4);
        std::memcpy(b + 8, &pid, 8);
        std::memcpy(b + 16, &parent, 8);
        std::memcpy(b + 32, &nameBytes, 2);
        std::memcpy(b + 34, &nameBytes, 2);
        std::memcpy(b + 40, &nameAt, 8);
        std::memcpy(b + 48, name, nameBytes);
    }
    if (returnLength) *returnLength = r.returned;
    return r.status;
}

constexpr int32_t kSuccess        = 0;
constexpr int32_t kLengthMismatch = static_cast<int32_t>(0xC0000004u);
constexpr int32_t kInvalidClass   = static_cast<int32_t>(0xC0000003u);
constexpr int32_t kNoMemory       = static_cast<int32_t>(0xC0000017u);

class ScriptedListerTest : public ::testing::Test {
protected:
    void SetUp() override { g_script.clear(); g_calls = 0; }
};

} // namespace

// --- The real lists of this PC ---

TEST(ProcessListTest, AutoListsThisProcess) {
    std::vector<ListedProcess> out;
    const ProcessListMethod method = unleaf::ListProcesses(out);
    std::cout << "[ INFO     ] the Service's list here: "
              << (method == ProcessListMethod::Basic ? "basic" : method == ProcessListMethod::Toolhelp ? "toolhelp" : "none")
              << " (" << out.size() << " processes)\n";
    ASSERT_NE(method, ProcessListMethod::None);
    ExpectThisProcess(out);
}

TEST(ProcessListTest, ToolhelpOnlyListsThisProcess) {
    ProcessLister lister(&ScriptedQuery);
    g_calls = 0;
    std::vector<ListedProcess> out;
    EXPECT_EQ(lister.List(out, ProcessListMode::ToolhelpOnly), ProcessListMethod::Toolhelp);
    EXPECT_EQ(g_calls, 0);
    ExpectThisProcess(out);
}

TEST(ProcessListTest, AutoAndToolhelpAgreeOnThisProcessAndItsParent) {
    std::vector<ListedProcess> autoList, toolhelp;
    ASSERT_NE(unleaf::ListProcesses(autoList), ProcessListMethod::None);
    ASSERT_TRUE(ListProcessesWithToolhelp(toolhelp));
    ExpectThisProcess(autoList);
    ExpectThisProcess(toolhelp);
    // The parent, when still running, is in both lists with the same name
    const DWORD parent = ToolhelpParentOfThisProcess();
    std::wstring inAuto, inToolhelp;
    for (const auto& p : autoList) if (p.pid == parent) inAuto = p.name;
    for (const auto& p : toolhelp) if (p.pid == parent) inToolhelp = p.name;
    if (!inToolhelp.empty()) EXPECT_EQ(_wcsicmp(inAuto.c_str(), inToolhelp.c_str()), 0);
}

// --- The list the scans use: the creation order and the reused parent links ---

namespace {

const ListedProcess* Find(const std::vector<ListedProcess>& list, DWORD pid) {
    for (const auto& p : list) if (p.pid == pid) return &p;
    return nullptr;
}

DWORD g_fakeParent = 0;
// Reads the parent of this process as created after everything else
uint64_t ParentLooksNewer(uint32_t pid) { return pid == g_fakeParent ? 200u : 100u; }

} // namespace

TEST(ListForScanTest, AutoListOrdersThisProcessAfterItsParent) {
    std::vector<ListedProcess> out;
    const ProcessListMethod method = unleaf::ListProcesses(out);
    ASSERT_NE(method, ProcessListMethod::None);
    ExpectThisProcess(out);   // the real parent link stays
    const ListedProcess* self = Find(out, GetCurrentProcessId());
    ASSERT_NE(self, nullptr);
    EXPECT_NE(self->birthOrder, 0u);
    const ListedProcess* parent = Find(out, self->parentPid);
    if (!parent || parent->birthOrder == 0) return;
    if (method == ProcessListMethod::Basic) EXPECT_LT(parent->birthOrder, self->birthOrder);
    else EXPECT_LE(parent->birthOrder, self->birthOrder);
}

TEST(ListForScanTest, ToolhelpListGetsCreationTimesAndKeepsTheRealLink) {
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ASSERT_EQ(unleaf::ListForScan(lister, out, ProcessListMode::ToolhelpOnly), ProcessListMethod::Toolhelp);
    ExpectThisProcess(out);
    const ListedProcess* self = Find(out, GetCurrentProcessId());
    ASSERT_NE(self, nullptr);
    EXPECT_EQ(self->birthOrder, unleaf::ReadProcessCreationTime(GetCurrentProcessId()));
    EXPECT_NE(self->birthOrder, 0u);
    const ListedProcess* parent = Find(out, self->parentPid);
    if (parent && parent->birthOrder != 0) EXPECT_LE(parent->birthOrder, self->birthOrder);
}

TEST(ListForScanTest, ToolhelpLinkToAProcessCreatedLaterIsDropped) {
    g_fakeParent = ToolhelpParentOfThisProcess();
    std::vector<ListedProcess> raw;
    ASSERT_TRUE(ListProcessesWithToolhelp(raw));
    if (g_fakeParent == 0 || !Find(raw, g_fakeParent)) GTEST_SKIP() << "the parent of this process is not running";

    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ASSERT_EQ(unleaf::ListForScan(lister, out, ProcessListMode::ToolhelpOnly, nullptr, &ParentLooksNewer),
              ProcessListMethod::Toolhelp);
    const ListedProcess* self = Find(out, GetCurrentProcessId());
    ASSERT_NE(self, nullptr);
    EXPECT_EQ(self->parentPid, 0u);
}

// --- The basic list's fallbacks ---

TEST_F(ScriptedListerTest, SuccessIsTheBasicList) {
    g_script = { { kSuccess, 128, true, 0 } };
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ProcessListDetail d;
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Basic);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].pid, GetCurrentProcessId());
    EXPECT_EQ(out[0].parentPid, 1234u);
    EXPECT_EQ(out[0].name, L"stand-in.exe");
    EXPECT_TRUE(d.basicTried);
    EXPECT_FALSE(d.becameUnavailable);
}

TEST_F(ScriptedListerTest, UnknownClassFallsBackAndIsNotTriedAgain) {
    g_script = { { kInvalidClass, 0, false, 0 } };
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ProcessListDetail d;
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    ExpectThisProcess(out);
    EXPECT_TRUE(d.becameUnavailable);
    EXPECT_FALSE(d.malformed);
    EXPECT_EQ(d.basicStatus, kInvalidClass);
    EXPECT_TRUE(lister.BasicUnavailable());
    EXPECT_EQ(lister.UnavailableStatus(), kInvalidClass);
    EXPECT_FALSE(lister.UnavailableMalformed());
    EXPECT_EQ(g_calls, 1);

    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    EXPECT_EQ(g_calls, 1);   // not called again
    EXPECT_FALSE(d.basicTried);
    EXPECT_FALSE(d.becameUnavailable);
}

TEST_F(ScriptedListerTest, TooSmallTwiceThenTheBasicList) {
    g_script = { { kLengthMismatch, 100000, false, 0 }, { kLengthMismatch, 200000, false, 0 }, { kSuccess, 128, true, 0 } };
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    EXPECT_EQ(lister.List(out), ProcessListMethod::Basic);
    EXPECT_EQ(g_calls, 3);
    EXPECT_EQ(out.size(), 1u);
}

TEST_F(ScriptedListerTest, AskingAbove16MBFallsBackThisCallOnly) {
    g_script = { { kLengthMismatch, 15 * 1024 * 1024, false, 0 } };   // +25% is above 16 MB
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ProcessListDetail d;
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    EXPECT_FALSE(d.becameUnavailable);
    EXPECT_FALSE(lister.BasicUnavailable());
    EXPECT_EQ(g_calls, 1);

    g_script = { { kSuccess, 128, true, 0 } };
    g_calls = 0;
    EXPECT_EQ(lister.List(out), ProcessListMethod::Basic);   // tried again
}

TEST_F(ScriptedListerTest, AlwaysTooSmallStopsAfterTheAttempts) {
    g_script = { { kLengthMismatch, 0, false, 0 } };   // no size given: doubles each time
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    EXPECT_EQ(lister.List(out), ProcessListMethod::Toolhelp);
    EXPECT_EQ(g_calls, ProcessLister::kMaxAttempts);
    EXPECT_FALSE(lister.BasicUnavailable());
}

TEST_F(ScriptedListerTest, MalformedContentFallsBackAndIsNotTriedAgain) {
    g_script = { { kSuccess, 128, true, 20 } };   // offset to the next entry smaller than an entry
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ProcessListDetail d;
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    ExpectThisProcess(out);   // the Toolhelp list, nothing of the bad content
    EXPECT_TRUE(d.malformed);
    EXPECT_TRUE(d.becameUnavailable);
    EXPECT_TRUE(lister.UnavailableMalformed());
    EXPECT_EQ(lister.List(out), ProcessListMethod::Toolhelp);
    EXPECT_EQ(g_calls, 1);
}

TEST_F(ScriptedListerTest, SuccessWithNoBytesIsMalformed) {
    g_script = { { kSuccess, 0, true, 0 } };
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ProcessListDetail d;
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    EXPECT_TRUE(d.malformed);
}

TEST_F(ScriptedListerTest, OtherFailureFallsBackThisCallOnly) {
    g_script = { { kNoMemory, 0, false, 0 } };
    ProcessLister lister(&ScriptedQuery);
    std::vector<ListedProcess> out;
    ProcessListDetail d;
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    EXPECT_FALSE(d.becameUnavailable);
    EXPECT_FALSE(lister.BasicUnavailable());

    g_script = { { kSuccess, 128, true, 0 } };
    g_calls = 0;
    EXPECT_EQ(lister.List(out), ProcessListMethod::Basic);
    EXPECT_EQ(g_calls, 1);
}

TEST(ProcessListerTest, NoQueryIsUnavailableOnce) {
    ProcessLister lister(nullptr);
    std::vector<ListedProcess> out;
    ProcessListDetail d;
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    EXPECT_TRUE(d.becameUnavailable);
    EXPECT_EQ(lister.List(out, ProcessListMode::Auto, &d), ProcessListMethod::Toolhelp);
    EXPECT_FALSE(d.becameUnavailable);
}
