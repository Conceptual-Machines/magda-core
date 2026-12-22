// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core/ChainNodePath.hpp"
#include "core/TrackManager.hpp"

namespace magda::daw::ui {

/**
 * @brief The node whose macros and modifiers reach @p path from just outside it.
 *
 * The innermost rack around it, or the Drum Grid whose pad holds it: a pad rack is synthesized
 * and owns no modulation. Invalid when neither encloses it.
 */
inline magda::ChainNodePath enclosingModulationOwner(const magda::ChainNodePath& path) {
    magda::ChainNodePath owner;
    owner.trackId = path.trackId;
    owner.steps = path.steps;
    while (!owner.steps.empty() && !magda::isRackStep(owner.steps.back().type))
        owner.steps.pop_back();

    if (owner.steps.empty() || owner.steps.back().type != magda::ChainStepType::PadRack)
        return owner;
    return magda::TrackManager::getInstance().findDevicePath(owner.getPadOwnerDeviceId());
}

inline magda::ChainNodePath modulationOwnerPathForSelection(
    const magda::ChainNodePath& selectionPath) {
    return selectionPath.getType() == magda::ChainNodeType::Track
               ? magda::ChainNodePath::trackLevel(selectionPath.trackId)
               : selectionPath;
}

}  // namespace magda::daw::ui
