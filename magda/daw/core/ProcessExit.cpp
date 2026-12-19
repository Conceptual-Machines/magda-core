// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ProcessExit.hpp"

#include <juce_core/juce_core.h>

#include <cstdlib>
#if JUCE_WINDOWS
    #include <windows.h>
#endif

namespace magda {

void exitWithoutTeardown(int code) {
#if JUCE_WINDOWS
    // _Exit goes through ExitProcess, which still runs every DLL's DLL_PROCESS_DETACH.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
#endif
    std::_Exit(code);
}

}  // namespace magda
