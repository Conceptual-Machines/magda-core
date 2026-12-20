// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <vector>

#include "magda/daw/audio/analysis/PitchTracker.hpp"

/// @file Notes and cents from synthetic tones (#3750).

using Catch::Approx;
using magda::audio::noteName;
using magda::audio::segmentNotes;
using magda::audio::trackPitch;

namespace {

constexpr double kRate = 44100.0;

/// Appends @p seconds of a tone @p cents off @p midi, or silence for midi 0.
void append(std::vector<float>& audio, double seconds, int midi, double cents = 0.0) {
    const double hz = 440.0 * std::pow(2.0, (midi - 69 + cents / 100.0) / 12.0);
    const auto count = static_cast<std::size_t>(seconds * kRate);
    for (std::size_t i = 0; i < count; ++i)
        audio.push_back(midi == 0
                            ? 0.0f
                            : static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * hz *
                                                                static_cast<double>(i) / kRate)));
}

}  // namespace

TEST_CASE("A held tone is one note with its cents off", "[audio][pitch]") {
    std::vector<float> audio;
    append(audio, 0.6, 57, 15.0);  // A3, 15 cents sharp
    const auto notes = segmentNotes(trackPitch(audio, kRate, 40.0, 1500.0), 440.0, 0.08);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].midi == 57);
    CHECK(notes[0].cents == Approx(15.0).margin(1.5));
    CHECK(notes[0].centsSpread < 2.0);
    CHECK(notes[0].start < 0.05);
    CHECK(notes[0].end > 0.5);
}

TEST_CASE("A change of note or a gap starts a new note", "[audio][pitch]") {
    std::vector<float> audio;
    append(audio, 0.4, 45, -20.0);  // A2, flat
    append(audio, 0.4, 52);         // E3, a fifth up, straight after
    append(audio, 0.2, 0);
    append(audio, 0.4, 52, 30.0);  // E3 again, sharp, after a gap
    const auto notes = segmentNotes(trackPitch(audio, kRate, 28.0, 450.0), 440.0, 0.08);
    REQUIRE(notes.size() == 3);
    CHECK(notes[0].midi == 45);
    CHECK(notes[0].cents == Approx(-20.0).margin(2.0));
    CHECK(notes[1].midi == 52);
    CHECK(notes[1].start == Approx(0.4).margin(0.03));
    CHECK(notes[2].midi == 52);
    CHECK(notes[2].cents == Approx(30.0).margin(2.0));
    CHECK(notes[2].start == Approx(1.0).margin(0.03));
}

TEST_CASE("Silence and a different reference pitch", "[audio][pitch]") {
    std::vector<float> silent;
    append(silent, 0.5, 0);
    CHECK(segmentNotes(trackPitch(silent, kRate, 40.0, 1500.0), 440.0, 0.08).empty());

    std::vector<float> audio;
    append(audio, 0.5, 69);  // 440 Hz reads 31.8 cents sharp against A = 432
    const auto notes = segmentNotes(trackPitch(audio, kRate, 40.0, 1500.0), 432.0, 0.08);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].midi == 69);
    CHECK(notes[0].cents == Approx(31.8).margin(1.5));
}

TEST_CASE("High notes read in tune from 44.1 and 48 kHz files", "[audio][pitch]") {
    // At 16 kHz alone they read sharp: +2.5 cents at 880 Hz, +6 at 1320 Hz.
    for (const double rate : {44100.0, 48000.0})
        for (const double hz : {660.0, 880.0, 1000.0, 1320.0}) {
            std::vector<float> audio(static_cast<std::size_t>(0.5 * rate));
            for (std::size_t i = 0; i < audio.size(); ++i)
                audio[i] = static_cast<float>(
                    0.3 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
            const auto notes = segmentNotes(trackPitch(audio, rate, 40.0, 1500.0), hz, 0.08);
            INFO(rate << " Hz file, " << hz << " Hz tone");
            REQUIRE(notes.size() == 1);
            CHECK(notes[0].midi == 69);
            CHECK(std::abs(notes[0].cents) < 0.1);
        }
}

TEST_CASE("Note names follow scientific pitch", "[audio][pitch]") {
    CHECK(noteName(69) == "A4");
    CHECK(noteName(60) == "C4");
    CHECK(noteName(61) == "C#4");
    CHECK(noteName(11) == "B-1");
}
