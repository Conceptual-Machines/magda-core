// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>

#include "magda/daw/audio/plugins/MidiNoteRules.hpp"

namespace rules = magda::daw::audio::midi_rules;

namespace {
constexpr std::array<int, 7> kMajor{0, 2, 4, 5, 7, 9, 11};
constexpr std::array<int, 5> kMinorPentatonic{0, 3, 5, 7, 10};
}  // namespace

TEST_CASE("Key leaves a note alone with nothing set", "[midi][key][3756]") {
    for (int note = 0; note < 128; ++note)
        CHECK(rules::keyNote(note, {}, kMajor) == note);
}

TEST_CASE("Key fits a note outside the scale by the chosen rule", "[midi][key][3756]") {
    rules::KeySettings key{.root = 0};
    key.outOfScale = rules::OutOfScale::Up;
    CHECK(rules::keyNote(61, key, kMajor) == 62);  // C#4 -> D4
    key.outOfScale = rules::OutOfScale::Down;
    CHECK(rules::keyNote(61, key, kMajor) == 60);
    key.outOfScale = rules::OutOfScale::Drop;
    CHECK(rules::keyNote(61, key, kMajor) == -1);
    CHECK(rules::keyNote(62, key, kMajor) == 62);
    key.outOfScale = rules::OutOfScale::Nearest;
    CHECK(rules::keyNote(61, key, kMajor) == 60);  // a tie goes down
    // In C minor pentatonic, D is nearer Eb than C; E sits between Eb and F, so it goes down.
    CHECK(rules::keyNote(62, key, kMinorPentatonic) == 63);
    CHECK(rules::keyNote(64, key, kMinorPentatonic) == 63);
}

TEST_CASE("Key follows its root", "[midi][key][3756]") {
    const rules::KeySettings key{.root = 7, .outOfScale = rules::OutOfScale::Down};  // G major
    CHECK(rules::keyNote(66, key, kMajor) == 66);  // F# is in G major
    CHECK(rules::keyNote(65, key, kMajor) == 64);  // F -> E
}

TEST_CASE("Key steps by scale degrees across octaves", "[midi][key][3756]") {
    rules::KeySettings key{.root = 0, .steps = 2};
    CHECK(rules::keyNote(60, key, kMajor) == 64);  // C -> E
    CHECK(rules::keyNote(71, key, kMajor) == 74);  // B -> D above
    key.steps = -1;
    CHECK(rules::keyNote(60, key, kMajor) == 59);  // C -> B below
    key.steps = 7;
    CHECK(rules::keyNote(62, key, kMajor) == 74);  // an octave of degrees
}

TEST_CASE("Key keeps an accidental's distance when it steps", "[midi][key][3756]") {
    const rules::KeySettings key{.root = 0, .steps = 1};
    CHECK(rules::keyNote(61, key, kMajor) == 63);  // C# -> D#
    CHECK(rules::keyNote(66, key, kMajor) == 68);  // F# -> G#
}

TEST_CASE("Key steps below the root's octave", "[midi][key][3756]") {
    const rules::KeySettings key{.root = 2, .steps = -1};  // D major
    CHECK(rules::keyNote(2, key, kMajor) == 1);            // D0 -> C#0
    CHECK(rules::keyNote(1, key, kMajor) == -1);           // C#0 -> B below note 0
}

TEST_CASE("Key adds semitones and octaves last and drops what leaves the range",
          "[midi][key][3756]") {
    rules::KeySettings key{.root = 0, .steps = 1, .semitones = 1, .octaves = 1};
    CHECK(rules::keyNote(60, key, kMajor) == 62 + 1 + 12);
    key = {.octaves = 1};
    CHECK(rules::keyNote(120, key, kMajor) == -1);
    key = {.semitones = -1};
    CHECK(rules::keyNote(0, key, kMajor) == -1);
}

TEST_CASE("Filter switches message kinds", "[midi][filter][3756]") {
    rules::FilterSettings filter;
    const std::array<std::uint8_t, 3> cc{0xB0, 74, 64};
    const std::array<std::uint8_t, 2> program{0xC0, 12};
    const std::array<std::uint8_t, 1> clock{0xF8};
    CHECK(rules::filterPasses(cc, filter));
    filter.kinds[static_cast<std::size_t>(rules::MessageKind::Controller)] = false;
    CHECK_FALSE(rules::filterPasses(cc, filter));
    CHECK(rules::filterPasses(program, filter));
    filter.kinds[static_cast<std::size_t>(rules::MessageKind::Other)] = false;
    CHECK_FALSE(rules::filterPasses(clock, filter));
}

TEST_CASE("Filter checks the note range, velocity and channel", "[midi][filter][3756]") {
    const rules::FilterSettings filter{
        .noteLow = 36, .noteHigh = 48, .velocityLow = 20, .velocityHigh = 100, .channel = 10};
    const auto passes = [&filter](std::uint8_t status, std::uint8_t a, std::uint8_t b) {
        const std::array<std::uint8_t, 3> bytes{status, a, b};
        return rules::filterPasses(bytes, filter);
    };
    CHECK(passes(0x99, 36, 90));
    CHECK_FALSE(passes(0x99, 35, 90));
    CHECK_FALSE(passes(0x99, 49, 90));
    CHECK_FALSE(passes(0x99, 40, 10));
    CHECK_FALSE(passes(0x99, 40, 110));
    CHECK_FALSE(passes(0x90, 40, 90));  // channel 1
    CHECK_FALSE(passes(0xA9, 30, 50));  // poly pressure outside the range
    CHECK(passes(0xB9, 1, 0));          // a controller has no note
    const std::array<std::uint8_t, 1> clock{0xF8};
    CHECK(rules::filterPasses(clock, filter));  // no channel to check
}

TEST_CASE("Held notes end at the pitch they went out at", "[midi][3756]") {
    rules::HeldNotes held;
    held.press(0, 61, 100, 7);
    held.sound(0, 61, 62);
    CHECK(held.isHeld(0, 61));
    CHECK(held.noteOff(0, 61) == 62);
    CHECK_FALSE(held.isPressed(0, 61));
    CHECK(held.noteOff(0, 61) == rules::HeldNotes::kNoNote);
}

TEST_CASE("Two input notes on one output note end with the last of them", "[midi][3756]") {
    rules::HeldNotes held;
    held.press(0, 60, 100, 0);
    held.sound(0, 60, 60);
    held.press(0, 61, 100, 0);
    held.sound(0, 61, 60);
    CHECK(held.noteOff(0, 60) == rules::HeldNotes::kNoNote);
    CHECK(held.noteOff(0, 61) == 60);
}

TEST_CASE("A silenced note stays pressed with its velocity and source", "[midi][3756]") {
    rules::HeldNotes held;
    held.press(9, 36, 90, 7);
    held.sound(9, 36, 38);
    CHECK(held.silence(9, 36) == 38);
    CHECK(held.isPressed(9, 36));
    CHECK_FALSE(held.isHeld(9, 36));
    int visits = 0;
    held.forEachPressed(
        [&visits](int channel, int note, int sent, int velocity, std::uint32_t source) {
            ++visits;
            CHECK(channel == 9);
            CHECK(note == 36);
            CHECK(sent == rules::HeldNotes::kNoNote);
            CHECK(velocity == 90);
            CHECK(source == 7);
        });
    CHECK(visits == 1);
}

TEST_CASE("Sounding notes are reported by pitch class", "[midi][3756]") {
    rules::HeldNotes held;
    held.press(0, 60, 100, 0);
    held.sound(0, 60, 62);  // D
    held.press(9, 36, 100, 0);
    held.sound(9, 36, 47);      // B
    held.press(0, 61, 100, 0);  // pressed, silent
    CHECK(held.soundingPitchClasses() == ((1u << 2) | (1u << 11)));
}
