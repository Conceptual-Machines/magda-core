// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/panels/content/VoiceText.hpp"

/// @file The text around talking to the AI chat (#3944).

using magda::daw::ui::kVoicePromptLength;
using magda::daw::ui::spokenInsertion;
using magda::daw::ui::voiceInputChannel;
using magda::daw::ui::voicePrompt;

TEST_CASE("The speech model is told the track and plug-in names once each", "[ui][voice]") {
    const auto prompt = voicePrompt({"Drums", "Bass", "", "drums"}, {"Serum 2", "Bass", "Pro-Q 4"});
    CHECK(prompt.endsWith(" Tracks: Drums, Bass. Plug-ins: Serum 2, Pro-Q 4."));
    CHECK_FALSE(voicePrompt({}, {}).contains(":"));
}

TEST_CASE("The speech prompt keeps to its length and leaves room for plug-ins", "[ui][voice]") {
    juce::StringArray tracks, plugins;
    for (int i = 0; i < 200; ++i) {
        tracks.add("Long track name " + juce::String(i));
        plugins.add("Plug-in " + juce::String(i));
    }
    const auto prompt = voicePrompt(tracks, plugins);
    CHECK(prompt.length() <= kVoicePromptLength);
    CHECK(prompt.contains("Long track name 0"));
    CHECK(prompt.contains("Plug-in 0"));
}

TEST_CASE("Spoken words get the spaces they need at the caret", "[ui][voice]") {
    CHECK(spokenInsertion("", "", " Mute the bass. ") == "Mute the bass.");
    CHECK(spokenInsertion("Please", "", "mute it") == " mute it");
    CHECK(spokenInsertion("Please ", "now", "mute it") == "mute it ");
    CHECK(spokenInsertion("a", "b", "  ").isEmpty());
}

TEST_CASE("The chosen voice input gives way to the first open one", "[ui][voice]") {
    juce::BigInteger open;
    CHECK(voiceInputChannel(open, 2) == -1);
    open.setBit(1);
    open.setBit(3);
    CHECK(voiceInputChannel(open, 3) == 3);
    CHECK(voiceInputChannel(open, 2) == 1);
    CHECK(voiceInputChannel(open, -1) == 1);
}
