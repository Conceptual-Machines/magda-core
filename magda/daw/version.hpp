// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/// Defined in the configured version.cpp: it can hold a commit hash, and a header with that in it
/// would recompile every file that includes it on each commit.
extern const char* const MAGDA_VERSION;
