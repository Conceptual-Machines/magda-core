// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file JsonWriter.hpp
 * @brief MAGDA's JSON documents, byte for byte as juce::JSON::toString(value, true) (#3675).
 *
 * JUCE's writer makes a String per escaped character: 14 s for a 134 MB project.
 */

#pragma once

#include <juce_core/juce_core.h>

namespace magda::ser {

/** @brief Writes @p value to @p out exactly as juce::JSON::toString(value, true) would. */
void writeJson(juce::OutputStream& out, const juce::var& value);

/** @brief The text juce::JSON::toString(value, true) returns, written by writeJson(). */
juce::String toJsonText(const juce::var& value);

}  // namespace magda::ser
