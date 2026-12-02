// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <random>
#include <vector>

#include "magda/daw/audio/analysis/ClipHealth.hpp"

/// @file Clipping, DC offset and the noise floor on synthetic takes (#3496).

using Catch::Approx;
using magda::audio::ClipHealthAnalyser;
using magda::audio::ClipHealthResult;

namespace {

constexpr double kRate = 48000.0;

std::size_t at(double seconds) {
    return static_cast<std::size_t>(seconds * kRate);
}

/// @p seconds of noise at @p floorDb dBFS RMS.
std::vector<float> room(double seconds, double floorDb) {
    std::mt19937 engine(3496);
    std::normal_distribution<double> gaussian;
    std::vector<float> samples(at(seconds));
    const double amplitude = std::pow(10.0, floorDb / 20.0);
    for (auto& sample : samples)
        sample = static_cast<float>(amplitude * gaussian(engine));
    return samples;
}

void tone(std::vector<float>& samples, double start, double end, double peak) {
    for (auto i = at(start); i < at(end); ++i)
        samples[i] += static_cast<float>(
            peak * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kRate));
}

ClipHealthResult analyse(const std::vector<float>& samples, int block = 4096) {
    ClipHealthAnalyser analyser(kRate, 1);
    for (std::size_t i = 0; i < samples.size(); i += static_cast<std::size_t>(block)) {
        const float* channel = samples.data() + i;
        analyser.process(&channel,
                         static_cast<int>(std::min<std::size_t>(block, samples.size() - i)));
    }
    return analyser.finish();
}

}  // namespace

TEST_CASE("A clean take reports its peak and floor and no clipping", "[clip_health]") {
    auto take = room(4.0, -70.0);
    tone(take, 1.0, 3.0, 0.5);
    const auto result = analyse(take);

    CHECK(result.peakDb == Approx(-6.02).margin(0.1));
    REQUIRE(result.noiseFloorDb.has_value());
    CHECK(*result.noiseFloorDb == Approx(-70.0).margin(1.0));
    CHECK(result.clipped.empty());
    CHECK(result.clippedSamples == 0);
    CHECK(result.dcOffsetDb < -80.0);
    CHECK(result.durationSeconds == Approx(4.0).margin(1.0e-3));
}

TEST_CASE("Flat tops at full scale are clipping, found where they are", "[clip_health]") {
    auto take = room(4.0, -70.0);
    tone(take, 1.0, 1.5, 1.5);
    tone(take, 3.0, 3.2, 1.5);
    for (auto& sample : take)
        sample = std::clamp(sample, -1.0f, 1.0f);
    const auto result = analyse(take);

    REQUIRE(result.clipped.size() == 2);
    CHECK(result.clipped[0].start == Approx(1.0).margin(0.01));
    CHECK(result.clipped[0].end == Approx(1.5).margin(0.01));
    CHECK(result.clipped[1].start == Approx(3.0).margin(0.01));
    CHECK(result.clippedSamples > 0);
    CHECK(result.peakDb == Approx(0.0).margin(0.01));
}

TEST_CASE("A single sample at full scale is not clipping", "[clip_health]") {
    auto take = room(1.0, -70.0);
    take[at(0.5)] = 1.0f;
    take[at(0.5) + 1] = 0.5f;
    const auto result = analyse(take);

    CHECK(result.clipped.empty());
    CHECK(result.peakDb == Approx(0.0).margin(0.01));
}

TEST_CASE("A constant offset reads as DC", "[clip_health]") {
    auto take = room(2.0, -70.0);
    tone(take, 0.5, 1.5, 0.5);
    for (auto& sample : take)
        sample += 0.01f;
    CHECK(analyse(take).dcOffsetDb == Approx(-40.0).margin(0.2));
}

TEST_CASE("A take with no quiet gaps has no measured floor", "[clip_health]") {
    auto take = room(3.0, -70.0);
    tone(take, 0.0, 3.0, 0.5);
    CHECK_FALSE(analyse(take).noiseFloorDb.has_value());
}

TEST_CASE("Digital silence is left out of the floor", "[clip_health]") {
    auto take = room(4.0, -50.0);
    std::fill(take.begin(), take.begin() + static_cast<std::ptrdiff_t>(at(2.0)), 0.0f);
    tone(take, 3.0, 3.5, 0.5);
    const auto result = analyse(take);

    REQUIRE(result.noiseFloorDb.has_value());
    CHECK(*result.noiseFloorDb == Approx(-50.0).margin(1.0));
}

TEST_CASE("The block size the audio arrives in does not change the report", "[clip_health]") {
    auto take = room(2.0, -70.0);
    tone(take, 0.5, 1.0, 1.5);
    for (auto& sample : take)
        sample = std::clamp(sample, -1.0f, 1.0f);
    const auto whole = analyse(take, static_cast<int>(take.size()));
    const auto streamed = analyse(take, 333);

    CHECK(whole.clippedSamples == streamed.clippedSamples);
    REQUIRE(whole.clipped.size() == streamed.clipped.size());
    CHECK(whole.noiseFloorDb == streamed.noiseFloorDb);
}
