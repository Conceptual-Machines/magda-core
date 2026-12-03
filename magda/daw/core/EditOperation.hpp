// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <initializer_list>
#include <utility>
#include <vector>

namespace magda {

/** @brief One Remote API call: an operation name and its params, in the wire form. */
struct EditOperation {
    juce::String method;
    juce::var params;
};

/**
 * @brief A command as Remote API calls: what reproduces it on another copy, and what reverses it.
 *
 * Both lists hold absolute values, so applying them to a copy in the same state gives the same
 * result (#3511).
 */
struct EditForm {
    std::vector<EditOperation> forward;
    std::vector<EditOperation> inverse;

    /// Appends @p next after this form; its inverse runs before this one's.
    void append(EditForm next) {
        for (auto& operation : next.forward)
            forward.push_back(std::move(operation));
        next.inverse.insert(next.inverse.end(), std::make_move_iterator(inverse.begin()),
                            std::make_move_iterator(inverse.end()));
        inverse = std::move(next.inverse);
    }
};

/// Params as one JSON object, built from name/value pairs.
inline juce::var editParams(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* object = new juce::DynamicObject();
    for (const auto& [name, value] : fields)
        object->setProperty(name, value);
    return juce::var(object);
}

/// The form of a command that one method both sets and restores.
inline EditForm setterForm(const juce::String& method, const juce::var& forwardParams,
                           const juce::var& inverseParams) {
    return {{{method, forwardParams}}, {{method, inverseParams}}};
}

}  // namespace magda
