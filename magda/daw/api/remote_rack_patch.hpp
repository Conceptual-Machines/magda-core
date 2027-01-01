// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include "../core/TrackCommands.hpp"

namespace magda::remote {

/// The rack properties @p input sets, for racks.update and racks.setState. An absent or null field
/// is left out.
RackPropertyPatch rackPatchFromJson(const juce::var& input);

/// Whether @p patch leaves @p rack as it is. Looks at the properties racks.update takes.
bool changesNothing(const RackPropertyPatch& patch, const RackInfo& rack);

}  // namespace magda::remote
