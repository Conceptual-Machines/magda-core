// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "../core/EditOperation.hpp"
#include "ProjectInfo.hpp"

namespace magda {

/// The changes as a project file and the remote API write them (#3858).
inline juce::var timeSignatureChangesJson(const std::vector<ProjectTimeSignatureChange>& changes) {
    juce::Array<juce::var> items;
    for (const auto& change : changes)
        items.add(editParams({{"bar", change.bar},
                              {"numerator", change.numerator},
                              {"denominator", change.denominator}}));
    return items;
}

inline EditForm timeSignatureChangesForm(const std::vector<ProjectTimeSignatureChange>& before,
                                         const std::vector<ProjectTimeSignatureChange>& after) {
    return setterForm("project.setTimeSignatureChanges",
                      editParams({{"changes", timeSignatureChangesJson(after)}}),
                      editParams({{"changes", timeSignatureChangesJson(before)}}));
}

}  // namespace magda
