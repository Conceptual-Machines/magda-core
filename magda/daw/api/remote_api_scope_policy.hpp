// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <span>

#include "remote_scopes.hpp"

namespace magda::remote {

/// One write operation and the scope it needs (#1860).
struct ScopePolicy {
    const char* operation;
    Scope scope;
};

/** @brief The scope of every write operation, as one table for review. */
std::span<const ScopePolicy> writeScopePolicy();

}  // namespace magda::remote
