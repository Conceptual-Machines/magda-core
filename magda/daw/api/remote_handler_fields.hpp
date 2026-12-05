// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <vector>

#include "remote_api.hpp"

/**
 * @file
 * @brief Readers and replies shared by the Remote API's handler files.
 *
 * Input has already passed schema validation, so a required field is present and of its
 * declared type. The readers are for optional fields, where absent and null both mean "not
 * supplied": JUCE parses a JSON null to a void var.
 */

namespace magda::remote::handlers {

inline bool has(const juce::var& input, const char* key) {
    return !input[key].isVoid();
}

inline int readInt(const juce::var& input, const char* key, int fallback = 0) {
    return has(input, key) ? static_cast<int>(input[key]) : fallback;
}

inline double readDouble(const juce::var& input, const char* key, double fallback = 0.0) {
    return has(input, key) ? static_cast<double>(input[key]) : fallback;
}

inline bool readBool(const juce::var& input, const char* key, bool fallback = false) {
    return has(input, key) ? static_cast<bool>(input[key]) : fallback;
}

inline juce::var toJsonArray(const std::vector<juce::var>& items) {
    juce::Array<juce::var> array;
    for (const auto& item : items)
        array.add(item);
    return array;
}

inline HandlerResult notFound(const juce::String& what, int id) {
    return HandlerResult::fail(ErrorCode::NotFound, what + " " + juce::String(id) + " not found");
}

}  // namespace magda::remote::handlers
