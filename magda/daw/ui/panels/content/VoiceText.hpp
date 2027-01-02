// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file VoiceText.hpp
 * @brief What the speech model is told to expect, and where its words go in the input box (#3944).
 */

#include <juce_core/juce_core.h>

namespace magda::daw::ui {

/// Whisper reads at most 224 tokens of prompt, and drops the start of a longer one.
constexpr int kVoicePromptLength = 600;

namespace detail {
/// Adds @p names as "<label>: a, b, c." while they fit in @p maxLength characters of @p prompt.
inline void appendVoiceNames(juce::String& prompt, const juce::String& label,
                             const juce::StringArray& names, juce::StringArray& seen,
                             int maxLength) {
    juce::String list;
    for (const auto& raw : names) {
        const auto name = raw.trim();
        if (name.isEmpty() || seen.contains(name, true))
            continue;
        const int separators = label.length() + 6;
        if (prompt.length() + separators + list.length() + name.length() > maxLength)
            break;
        seen.add(name);
        list << (list.isEmpty() ? "" : ", ") << name;
    }
    if (list.isNotEmpty())
        prompt << " " << label << ": " << list << ".";
}
}  // namespace detail

/** @brief The words to expect: mixing terms, the track names, then as many plug-ins as fit. */
inline juce::String voicePrompt(const juce::StringArray& tracks, const juce::StringArray& plugins) {
    juce::String prompt =
        "Turn the hi-hats down 3 dB, pan left, mute, solo, add reverb, EQ, sidechain, MIDI, BPM.";
    juce::StringArray seen;
    detail::appendVoiceNames(prompt, "Tracks", tracks, seen, kVoicePromptLength * 2 / 3);
    detail::appendVoiceNames(prompt, "Plug-ins", plugins, seen, kVoicePromptLength);
    return prompt;
}

/** @brief @p spoken with the spaces it needs between @p before and @p after the caret. */
inline juce::String spokenInsertion(const juce::String& before, const juce::String& after,
                                    const juce::String& spoken) {
    const auto words = spoken.trim();
    if (words.isEmpty())
        return {};
    const auto isSpace = [](juce::juce_wchar c) {
        return juce::CharacterFunctions::isWhitespace(c);
    };
    return (before.isNotEmpty() && !isSpace(before.getLastCharacter()) ? " " : "") + words +
           (after.isNotEmpty() && !isSpace(after[0]) ? " " : "");
}

/** @brief The channel to listen on: @p chosen while it is open, else the first open one, or -1. */
inline int voiceInputChannel(const juce::BigInteger& open, int chosen) {
    return chosen >= 0 && open[chosen] ? chosen : open.findNextSetBit(0);
}

}  // namespace magda::daw::ui
