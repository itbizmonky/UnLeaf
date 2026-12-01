// tests/test_process_throttle.cpp
// SetProcessThrottleOff: the error code of a failure is the one SetProcessInformation set,
// read right after the call (B1: it used to be read after the thread walk, which leaves
// ERROR_NO_MORE_FILES).

#include <gtest/gtest.h>
#include "common/process_throttle.h"

using namespace unleaf;

TEST(SetProcessThrottleOffTest, HandleWithoutSetInformationRightIsAccessDenied) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
    ASSERT_NE(h, nullptr);

    const ThrottleResult r = SetProcessThrottleOff(h, UNLEAF_THROTTLE_EXECUTION_SPEED);
    // Overwrite the thread's last error the way the engine's later steps do; the result
    // must keep the value of the failure.
    SetLastError(ERROR_NO_MORE_FILES);
    CloseHandle(h);

    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.error, static_cast<DWORD>(ERROR_ACCESS_DENIED));
}

TEST(SetProcessThrottleOffTest, NullHandleIsInvalidHandle) {
    // nullptr, not an arbitrary value: an arbitrary value may be a valid handle of this process
    const ThrottleResult r = SetProcessThrottleOff(nullptr, UNLEAF_THROTTLE_EXECUTION_SPEED);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.error, static_cast<DWORD>(ERROR_INVALID_HANDLE));
}

TEST(SetProcessThrottleOffTest, OwnProcessSucceeds) {
    // The pseudo handle has all access rights (power throttling exists since Windows 10 1709)
    const ThrottleResult r = SetProcessThrottleOff(GetCurrentProcess(), UNLEAF_THROTTLE_EXECUTION_SPEED);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.error, static_cast<DWORD>(ERROR_SUCCESS));
}
