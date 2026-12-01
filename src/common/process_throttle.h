#pragma once
// UnLeaf - Process power throttling (EcoQoS) control

#include "types.h"

namespace unleaf {

struct ThrottleResult {
    bool  ok;      // SetProcessInformation succeeded
    DWORD error;   // GetLastError() right after a failure; ERROR_SUCCESS on success
};

// Turns the given power throttling controls OFF for the process (StateMask = 0).
// The error code of a failure is read right after the call, before any later API call
// (SetPriorityClass, the thread walk) can overwrite the thread's last error.
inline ThrottleResult SetProcessThrottleOff(HANDLE hProcess, ULONG controlMask) {
    UnleafThrottleState state;
    state.Version     = UNLEAF_THROTTLE_VERSION;
    state.ControlMask = controlMask;
    state.StateMask   = 0;  // Force OFF

    const BOOL result = SetProcessInformation(hProcess,
        static_cast<PROCESS_INFORMATION_CLASS>(UNLEAF_PROCESS_POWER_THROTTLING),
        &state, sizeof(state));
    if (result == FALSE) {
        return { false, GetLastError() };
    }
    return { true, ERROR_SUCCESS };
}

} // namespace unleaf
