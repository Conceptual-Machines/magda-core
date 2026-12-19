// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace magda {

/**
 * @brief Ends the process with @p code without running static destructors or, on Windows,
 *        loaded DLLs' detach handlers, either of which a plugin can hang or crash (#3737).
 */
[[noreturn]] void exitWithoutTeardown(int code);

}  // namespace magda
