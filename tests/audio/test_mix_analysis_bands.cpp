// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "../../magda/daw/audio/analysis/MaskingDetector.hpp"
#include "../../magda/daw/audio/analysis/MixAnalysisInput.hpp"

using magda::daw::audio::MixAnalysisInput;

namespace {

constexpr double kSr = 48000.0;
constexpr double kPi = 3.14159265358979323846;

juce::AudioBuffer<float> tone(double hz, double seconds = 2.0) {
    juce::AudioBuffer<float> buf(2, static_cast<int>(seconds * kSr));
    for (int i = 0; i < buf.getNumSamples(); ++i) {
        const auto s = static_cast<float>(0.25 * std::sin(2.0 * kPi * hz * i / kSr));
        buf.setSample(0, i, s);
        buf.setSample(1, i, s);
    }
    return buf;
}

}  // namespace

TEST_CASE("Mix analysis keeps each track's 1/3-octave bands", "[mix_analysis][bands]") {
    const auto track = MixAnalysisInput::fingerprint(tone(1000.0), kSr, "Tone", "");
    REQUIRE(track.bandsDb.size() == magda::daw::audio::kNumMaskingBands);
    const auto loudest =
        std::distance(track.bandsDb.begin(), std::ranges::max_element(track.bandsDb));
    const auto band = static_cast<int>(loudest);
    CHECK(magda::daw::audio::maskingBandEdgeHz(band) <= 1000.0f);
    CHECK(magda::daw::audio::maskingBandEdgeHz(band + 1) >= 1000.0f);
}

TEST_CASE("Masking names the tracks by their place in the measured list", "[mix_analysis][bands]") {
    const juce::AudioBuffer<float> empty;
    const auto first = tone(1000.0);
    const auto second = tone(1000.0);
    // The empty source is not measured, so the others move up a place.
    const auto measured = MixAnalysisInput::build(
        kSr, {{"Silent", "", &empty}, {"Left", "", &first}, {"Right", "", &second}}, nullptr, {});
    REQUIRE(measured.tracks.size() == 2);
    REQUIRE(!measured.masking.empty());
    for (const auto& pair : measured.masking) {
        REQUIRE(pair.indexA >= 0);
        REQUIRE(pair.indexB >= 0);
        CHECK(measured.tracks[static_cast<std::size_t>(pair.indexA)].name == pair.a);
        CHECK(measured.tracks[static_cast<std::size_t>(pair.indexB)].name == pair.b);
    }
}
