// UnLeaf - Tests for the IPC server's pipe I/O (pipe_io.cpp)
// Real pipes with names of this test process. No privilege needed.

#include <gtest/gtest.h>
#include <windows.h>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "service/pipe_io.h"
#include "common/security.h"

using unleaf::pipe_io::ConnectPipe;
using unleaf::pipe_io::CreatePipeInstance;
using unleaf::pipe_io::IoResult;
using unleaf::pipe_io::ReadPipe;
using unleaf::pipe_io::WritePipe;

namespace {

std::wstring TestPipeName() {
    static int counter = 0;
    return L"\\\\.\\pipe\\UnLeafTest_pipeio_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
           std::to_wstring(++counter);
}

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    ~Handle() { Close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void Close() { if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    bool Valid() const { return h != INVALID_HANDLE_VALUE && h != nullptr; }
};

HANDLE OpenClient(const std::wstring& name, DWORD flags = 0) {
    HANDLE c = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, flags, nullptr);
    if (c != INVALID_HANDLE_VALUE) {
        DWORD mode = PIPE_READMODE_MESSAGE;
        SetNamedPipeHandleState(c, &mode, nullptr, nullptr);
    }
    return c;
}

double MsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace

TEST(PipeIo, TheFirstInstanceIsRefusedWhileTheNameExists) {
    const std::wstring name = TestPipeName();
    Handle a(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(a.Valid());
    Handle b(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    EXPECT_FALSE(b.Valid());
    EXPECT_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));
    Handle c(CreatePipeInstance(name.c_str(), false, nullptr, 4096));   // a second instance
    EXPECT_TRUE(c.Valid());
}

TEST(PipeIo, TheNameStaysWhileTheNextInstanceIsHeld) {
    const std::wstring name = TestPipeName();
    Handle served(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(served.Valid());
    Handle next(CreatePipeInstance(name.c_str(), false, nullptr, 4096));
    ASSERT_TRUE(next.Valid());
    served.Close();
    Handle other(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    EXPECT_FALSE(other.Valid());
    // and a client finds the held instance
    Handle client(OpenClient(name));
    EXPECT_TRUE(client.Valid());
    EXPECT_EQ(ConnectPipe(next.h, 1000, nullptr), IoResult::Done);
}

TEST(PipeIo, ClosingTheOnlyInstanceFreesTheNameEvenWhileItsClientIsOpen) {
    // Why the server makes the next instance before it closes the served one: once the server
    // has closed its last instance, the name is free (an open client end does not keep it)
    const std::wstring name = TestPipeName();
    Handle served(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(served.Valid());
    Handle client(OpenClient(name));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(served.h, 1000, nullptr), IoResult::Done);
    served.Close();
    Handle again(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    EXPECT_TRUE(again.Valid());
}

TEST(PipeIo, AReadEndsAtItsTimeLimitWithNoIoLeft) {
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(server.Valid());
    Handle client(OpenClient(name));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(server.h, 1000, nullptr), IoResult::Done);

    char buf[8] = {};
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(ReadPipe(server.h, buf, sizeof(buf), 100, nullptr), IoResult::Timeout);
    const double ms = MsSince(t0);
    EXPECT_GE(ms, 90.0);
    EXPECT_LT(ms, 2000.0);

    // Nothing was left pending: the same pipe reads the next message
    const char msg[8] = { 'u', 'n', 'l', 'e', 'a', 'f', '0', '1' };
    DWORD written = 0;
    ASSERT_TRUE(WriteFile(client.h, msg, sizeof(msg), &written, nullptr));
    EXPECT_EQ(ReadPipe(server.h, buf, sizeof(buf), 1000, nullptr), IoResult::Done);
    EXPECT_EQ(std::memcmp(buf, msg, sizeof(msg)), 0);
}

TEST(PipeIo, AReadEndsAtOnceWhenTheStopEventIsSet) {
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(server.Valid());
    Handle client(OpenClient(name));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(server.h, 1000, nullptr), IoResult::Done);
    Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::thread setter([&] { Sleep(50); SetEvent(stop.h); });

    char buf[8] = {};
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(ReadPipe(server.h, buf, sizeof(buf), 5000, stop.h), IoResult::Stopped);
    EXPECT_LT(MsSince(t0), 2000.0);
    setter.join();
    server.Close();   // closing is safe: nothing is pending
}

TEST(PipeIo, AMessageLargerThanTheReadFails) {
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(server.Valid());
    Handle client(OpenClient(name));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(server.h, 1000, nullptr), IoResult::Done);
    const char msg[16] = {};
    DWORD written = 0;
    ASSERT_TRUE(WriteFile(client.h, msg, sizeof(msg), &written, nullptr));
    char buf[8] = {};
    EXPECT_EQ(ReadPipe(server.h, buf, sizeof(buf), 1000, nullptr), IoResult::Failed);
}

TEST(PipeIo, AWriteTheClientDoesNotReadEndsAtItsTimeLimit) {
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 64));   // a small buffer
    ASSERT_TRUE(server.Valid());
    Handle client(OpenClient(name));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(server.h, 1000, nullptr), IoResult::Done);

    std::vector<char> big(64 * 1024, 'x');
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(WritePipe(server.h, big.data(), static_cast<DWORD>(big.size()), 200, nullptr),
              IoResult::Timeout);
    const double ms = MsSince(t0);
    EXPECT_GE(ms, 180.0);
    EXPECT_LT(ms, 3000.0);

    // The next instance is made, the stuck one closed: the next client gets an answer
    Handle next(CreatePipeInstance(name.c_str(), false, nullptr, 4096));
    ASSERT_TRUE(next.Valid());
    server.Close();
    client.Close();
    Handle client2(OpenClient(name));
    ASSERT_TRUE(client2.Valid());
    ASSERT_EQ(ConnectPipe(next.h, 1000, nullptr), IoResult::Done);
    const char req[4] = { 1, 2, 3, 4 };
    DWORD n = 0;
    ASSERT_TRUE(WriteFile(client2.h, req, sizeof(req), &n, nullptr));
    char got[4] = {};
    ASSERT_EQ(ReadPipe(next.h, got, sizeof(got), 1000, nullptr), IoResult::Done);
    ASSERT_EQ(WritePipe(next.h, got, sizeof(got), 1000, nullptr), IoResult::Done);
    char back[4] = {};
    ASSERT_TRUE(ReadFile(client2.h, back, sizeof(back), &n, nullptr));
    EXPECT_EQ(std::memcmp(back, req, sizeof(req)), 0);
}

TEST(PipeIo, AWriteEndsAtOnceWhenTheStopEventIsSet) {
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 64));
    ASSERT_TRUE(server.Valid());
    Handle client(OpenClient(name));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(server.h, 1000, nullptr), IoResult::Done);
    Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::thread setter([&] { Sleep(50); SetEvent(stop.h); });

    std::vector<char> big(64 * 1024, 'x');
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(WritePipe(server.h, big.data(), static_cast<DWORD>(big.size()), 5000, stop.h),
              IoResult::Stopped);
    EXPECT_LT(MsSince(t0), 2000.0);
    setter.join();
}

TEST(PipeIo, AConnectWaitEndsWhenTheStopEventIsSet) {
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(server.Valid());
    Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::thread setter([&] { Sleep(50); SetEvent(stop.h); });
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(ConnectPipe(server.h, INFINITE, stop.h), IoResult::Stopped);
    EXPECT_LT(MsSince(t0), 2000.0);
    setter.join();
}

TEST(PipeIo, TheAnswerIsReadAfterTheServerClosed) {
    // The header and the body are two messages; the server closes without flushing
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 65536));
    ASSERT_TRUE(server.Valid());
    Handle client(OpenClient(name));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(server.h, 1000, nullptr), IoResult::Done);

    const std::string body(300, 'b');
    const uint32_t header[2] = { 0, static_cast<uint32_t>(body.size()) };
    ASSERT_EQ(WritePipe(server.h, header, sizeof(header), 1000, nullptr), IoResult::Done);
    ASSERT_EQ(WritePipe(server.h, body.data(), static_cast<DWORD>(body.size()), 1000, nullptr), IoResult::Done);
    server.Close();

    uint32_t gotHeader[2] = {};
    DWORD n = 0;
    ASSERT_TRUE(ReadFile(client.h, gotHeader, sizeof(gotHeader), &n, nullptr));
    EXPECT_EQ(n, sizeof(gotHeader));
    EXPECT_EQ(gotHeader[1], body.size());
    std::string gotBody(gotHeader[1], '\0');
    ASSERT_TRUE(ReadFile(client.h, &gotBody[0], gotHeader[1], &n, nullptr));
    EXPECT_EQ(n, gotHeader[1]);
    EXPECT_EQ(gotBody, body);
}

TEST(PipeIo, AnIdentificationLevelClientTokenOpensAsSelf) {
    const std::wstring name = TestPipeName();
    Handle server(CreatePipeInstance(name.c_str(), true, nullptr, 4096));
    ASSERT_TRUE(server.Valid());
    Handle client(OpenClient(name, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION));
    ASSERT_TRUE(client.Valid());
    ASSERT_EQ(ConnectPipe(server.h, 1000, nullptr), IoResult::Done);
    const char one = 1;
    DWORD n = 0;
    ASSERT_TRUE(WriteFile(client.h, &one, 1, &n, nullptr));
    char got = 0;
    ASSERT_EQ(ReadPipe(server.h, &got, 1, 1000, nullptr), IoResult::Done);

    // The expected answer: this process's own membership of Administrators
    BOOL selfAdmin = FALSE;
    {
        SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
        PSID admins = nullptr;
        ASSERT_TRUE(AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                             0, 0, 0, 0, 0, 0, &admins));
        CheckTokenMembership(nullptr, admins, &selfAdmin);
        FreeSid(admins);
    }

    ASSERT_TRUE(ImpersonateNamedPipeClient(server.h));
    HANDLE token = nullptr;
    const BOOL opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token);
    bool admin = false;
    BOOL worldChecked = FALSE;
    BOOL worldMember = FALSE;
    if (opened) {
        admin = unleaf::IsTokenAdmin(token);
        // A group every token has (Everyone): the query itself must succeed and say "member",
        // so a failing query (which reads as "not an administrator") cannot pass here
        BYTE world[SECURITY_MAX_SID_SIZE];
        DWORD worldSize = sizeof(world);
        if (CreateWellKnownSid(WinWorldSid, nullptr, world, &worldSize)) {
            worldChecked = CheckTokenMembership(token, world, &worldMember);
        }
        CloseHandle(token);
    }
    RevertToSelf();

    ASSERT_TRUE(opened);   // opened with the process's rights (OpenAsSelf)
    EXPECT_TRUE(worldChecked);
    EXPECT_TRUE(worldMember);
    EXPECT_EQ(admin, selfAdmin != FALSE);
}
