// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/utils/OverwritePrompt.hpp"

using namespace magda::daw::ui;

TEST_CASE("A save that changes the typed extension reports the file it replaces",
          "[ui][save][3776]") {
    const juce::TemporaryFile temp(".wav");
    const auto wav = temp.getFile();
    const auto typed = wav.withFileExtension(".mp3");

    const auto target = withSaveExtension(typed, ".wav");
    REQUIRE(target == wav);
    CHECK_FALSE(replacesUnasked(target, typed));

    REQUIRE(wav.replaceWithText("a mix"));
    CHECK(replacesUnasked(target, typed));
    CHECK(replacesUnasked(target, wav.withFileExtension("")));
    // The dialog checked this one itself.
    CHECK_FALSE(replacesUnasked(withSaveExtension(wav, ".wav"), wav));
}

TEST_CASE("A chosen file is written straight away when nothing is replaced", "[ui][save][3776]") {
    const juce::TemporaryFile temp(".wav");
    const auto wav = temp.getFile();
    juce::File written;
    const auto write = [&written](const juce::File& file) { written = file; };

    writeChosenFile({}, ".wav", write);
    CHECK(written == juce::File());

    writeChosenFile(wav.withFileExtension(".mp3"), ".wav", write);
    CHECK(written == wav);
}
