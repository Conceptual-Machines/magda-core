// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <span>
#include <vector>

#include "compiled/CompiledPluginPresentation.hpp"

namespace magda::daw::ui {

/// The spec for @p pluginId among @p builtIns, else among the registered ones (#3620).
const CompiledPresentationSpec* findPresentationIn(
    std::span<const CompiledPresentationSpec* const> builtIns, const juce::String& pluginId);

/// @p builtIns, then the registered specs none of them shadows.
std::vector<const CompiledPresentationSpec*> allPresentationsWith(
    std::span<const CompiledPresentationSpec* const> builtIns);

}  // namespace magda::daw::ui
