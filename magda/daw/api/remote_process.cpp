// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_process.hpp"

#if JUCE_WINDOWS
    #include <windows.h>
#else
    #include <unistd.h>

    #include <cerrno>
    #include <csignal>
#endif

namespace magda::remote {

juce::int64 currentProcessId() {
#if JUCE_WINDOWS
    return static_cast<juce::int64>(GetCurrentProcessId());
#else
    return static_cast<juce::int64>(getpid());
#endif
}

bool isProcessAlive(juce::int64 processId) {
    if (processId <= 0)
        return false;
#if JUCE_WINDOWS
    auto* handle =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(processId));
    if (handle == nullptr)
        return false;
    DWORD exitCode = 0;
    const auto running = GetExitCodeProcess(handle, &exitCode) != 0 && exitCode == STILL_ACTIVE;
    CloseHandle(handle);
    return running;
#else
    // Signal 0 checks without delivering; EPERM means it exists under another user.
    return kill(static_cast<pid_t>(processId), 0) == 0 || errno == EPERM;
#endif
}

}  // namespace magda::remote
