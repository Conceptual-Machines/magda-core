// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <random>
#include <vector>

#include "magda/daw/audio/analysis/PhaseAlignment.hpp"

/// @file Offset and polarity between two mics on one source, with known delays (#3495).

using Catch::Approx;
using magda::audio::findPhaseAlignment;

namespace {

constexpr double kRate = 48000.0;
constexpr int kLength = 72000;  // 1.5 s, across several correlation blocks

/// Sines between 100 Hz and 4 kHz at random phases, @p delay samples late and scaled by @p gain.
std::vector<float> source(double delay, double gain = 1.0) {
    std::mt19937 engine(3495);
    std::uniform_real_distribution<double> frequency(100.0, 4000.0);
    std::uniform_real_distribution<double> phase(0.0, 2.0 * std::numbers::pi);
    std::vector<float> samples(kLength, 0.0f);
    for (int s = 0; s < 50; ++s) {
        const double f = frequency(engine);
        const double p = phase(engine);
        for (int n = 0; n < kLength; ++n)
            samples[static_cast<std::size_t>(n)] += static_cast<float>(
                gain * 0.02 * std::sin(2.0 * std::numbers::pi * f * (n - delay) / kRate + p));
    }
    return samples;
}

}  // namespace

TEST_CASE("A late mic reads its delay in samples", "[phase_alignment]") {
    const auto result = findPhaseAlignment(source(0.0), source(37.0), 480);

    REQUIRE(result.valid);
    CHECK(result.offsetSamples == Approx(37.0).margin(0.1));
    CHECK_FALSE(result.inverted);
    CHECK(result.correlation > 0.95);
    CHECK(result.confidence > 0.3);
}

TEST_CASE("An early, inverted mic reads a negative fractional offset", "[phase_alignment]") {
    const auto result = findPhaseAlignment(source(0.0), source(-12.5, -0.5), 480);

    REQUIRE(result.valid);
    CHECK(result.offsetSamples == Approx(-12.5).margin(0.15));
    CHECK(result.inverted);
    CHECK(result.correlation < -0.9);
}

TEST_CASE("An offset past the lag limit is not found", "[phase_alignment]") {
    const auto broadband = findPhaseAlignment(source(0.0), source(300.0), 100);
    REQUIRE(broadband.valid);
    CHECK(std::abs(broadband.correlation) < 0.5);

    // A slow wave still rises toward its offset at the limit: the peak sits on it.
    std::vector<float> slow(kLength);
    std::vector<float> late(kLength);
    for (int n = 0; n < kLength; ++n) {
        slow[static_cast<std::size_t>(n)] =
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 20.0 * n / kRate));
        late[static_cast<std::size_t>(n)] =
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 20.0 * (n - 300) / kRate));
    }
    const auto limited = findPhaseAlignment(slow, late, 100);
    REQUIRE(limited.valid);
    CHECK(limited.offsetSamples == 100.0);
    CHECK(limited.confidence == 0.0);
}

TEST_CASE("A steady tone repeats every period, so its offset is not trusted", "[phase_alignment]") {
    std::vector<float> tone(kLength);
    std::vector<float> late(kLength);
    for (int n = 0; n < kLength; ++n) {
        tone[static_cast<std::size_t>(n)] =
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 200.0 * n / kRate));
        late[static_cast<std::size_t>(n)] =
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 200.0 * (n - 30) / kRate));
    }
    const auto result = findPhaseAlignment(tone, late, 960);

    REQUIRE(result.valid);
    CHECK(result.confidence < 0.1);
}

TEST_CASE("A silent signal has no alignment", "[phase_alignment]") {
    const std::vector<float> silence(kLength, 0.0f);
    CHECK_FALSE(findPhaseAlignment(source(0.0), silence, 480).valid);
}
