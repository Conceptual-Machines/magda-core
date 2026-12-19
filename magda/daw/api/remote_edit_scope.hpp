// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "../core/EditOperation.hpp"
#include "../core/TypeIds.hpp"

namespace magda::remote {

/** @brief The tracks a step changes, and whether it changes project-wide state (#3561). */
struct EditScope {
    std::vector<TrackId> tracks;  ///< ascending, no repeats
    bool projectWide = false;
};

/**
 * @brief The scope of a step from its operations and their inverse.
 *
 * A clip or lane named only by id resolves to its track in the project as it is now. An operation
 * that names no track, the master included, makes the step project-wide.
 */
EditScope editScope(const std::vector<EditOperation>& operations,
                    const std::vector<EditOperation>& inverse);

}  // namespace magda::remote
