// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>

#include "DeviceTestBlock.hpp"
#include "devices/faust/effects/Eq.hpp"

namespace {

using Eq = magda::devices::faust::Eq;
constexpr float kRate = 48000.0f;

/** @brief A band's cascade at @p hz, in dB. */
double responseDb(const Eq::Stages& stages, double hz) {
    const double w = 2.0 * std::numbers::pi * hz / kRate;
    double db = 0.0;
    for (int s = 0; s < stages.count; ++s) {
        const auto& c = stages.coeffs[static_cast<size_t>(s)];
        const double numR = c.b0 + c.b1 * std::cos(w) + c.b2 * std::cos(2 * w);
        const double numI = -(c.b1 * std::sin(w) + c.b2 * std::sin(2 * w));
        const double denR = 1.0 + c.a1 * std::cos(w) + c.a2 * std::cos(2 * w);
        const double denI = -(c.a1 * std::sin(w) + c.a2 * std::sin(2 * w));
        db += 10.0 * std::log10((numR * numR + numI * numI) / (denR * denR + denI * denI));
    }
    return db;
}

/** @brief The level a sine at @p hz leaves @p eq with, in dB, once settled. */
double levelDb(Eq& eq, double hz, bool rendering = false) {
    constexpr int kBlock = 480;
    constexpr int kBlocks = 40;
    double sum = 0.0;
    for (int b = 0; b < kBlocks; ++b) {
        juce::AudioBuffer<float> audio(2, kBlock);
        for (int i = 0; i < kBlock; ++i) {
            const auto phase = 2.0 * std::numbers::pi * hz * (b * kBlock + i) / kRate;
            for (int c = 0; c < 2; ++c)
                audio.setSample(c, i, static_cast<float>(0.25 * std::sin(phase)));
        }
        magda::test::DeviceTestBlock block(audio);
        block.context.isRendering = rendering;
        eq.process(block.context);
        if (b >= kBlocks / 2)
            for (int i = 0; i < kBlock; ++i)
                sum += audio.getSample(1, i) * audio.getSample(1, i);
    }
    const double rms = std::sqrt(sum / (kBlock * kBlocks / 2));
    return 20.0 * std::log10(rms / (0.25 / std::numbers::sqrt2));
}

void setBand(Eq& eq, int band, Eq::BandType type, float freq, float gainDb, float q) {
    const auto set = [&](int offset, float value) {
        const int slot = Eq::bandSlot(band, offset);
        eq.setParameterValue(slot, eq.displayToNormalized(slot, value));
    };
    set(Eq::kBandEnabledOffset, 1.0f);
    set(Eq::kBandTypeOffset, static_cast<float>(type));
    set(Eq::kBandFreqOffset, freq);
    set(Eq::kBandGainOffset, gainDb);
    set(Eq::kBandQOffset, q);
}

}  // namespace

TEST_CASE("A soloed EQ band is heard through the part of the spectrum it works on", "[eq][dsp]") {
    using T = Eq::BandType;
    const auto at = [](T type, double hz) {
        return responseDb(Eq::designSolo(type, 1000.0f, 4.0f, kRate), hz);
    };
    for (const auto type : {T::Bell, T::Notch}) {
        CHECK(at(type, 1000.0) == Catch::Approx(0.0).margin(0.05));
        CHECK(at(type, 100.0) < -20.0);
        CHECK(at(type, 10000.0) < -20.0);
    }
    // A cut plays what it removes, at its own slope.
    for (const auto type : {T::Highpass, T::LowShelf, T::Highpass24}) {
        CHECK(at(type, 50.0) == Catch::Approx(0.0).margin(0.1));
        CHECK(at(type, 4000.0) < (type == T::Highpass24 ? -45.0 : -22.0));
    }
    for (const auto type : {T::Lowpass, T::HighShelf, T::Lowpass24}) {
        CHECK(at(type, 15000.0) == Catch::Approx(0.0).margin(0.1));
        CHECK(at(type, 250.0) < (type == T::Lowpass24 ? -45.0 : -22.0));
    }
}

TEST_CASE("EQ solo replaces the EQ, returns to it, and stays out of a render", "[eq][dsp]") {
    Eq eq;
    eq.prepare({.sampleRate = kRate, .maximumBlockSize = 480});
    setBand(eq, 2, Eq::BandType::Bell, 1000.0f, 12.0f, 4.0f);
    CHECK(levelDb(eq, 1000.0) == Catch::Approx(12.0).margin(0.2));
    CHECK(levelDb(eq, 100.0) == Catch::Approx(0.0).margin(0.2));

    eq.setSoloBand(2);
    CHECK(eq.soloBand() == 2);
    // The band's surroundings as they came in, without the EQ's own boost.
    CHECK(levelDb(eq, 1000.0) == Catch::Approx(0.0).margin(0.2));
    CHECK(levelDb(eq, 100.0) < -20.0);
    CHECK(levelDb(eq, 100.0, true) == Catch::Approx(0.0).margin(0.2));

    // Band 6 is off, and can still be soloed.
    eq.setSoloBand(5);
    CHECK(levelDb(eq, 5000.0) == Catch::Approx(0.0).margin(0.2));

    eq.setSoloBand(Eq::kNoSolo);
    CHECK(levelDb(eq, 1000.0) == Catch::Approx(12.0).margin(0.2));
    eq.setSoloBand(Eq::kBandCount);
    CHECK(eq.soloBand() == Eq::kNoSolo);
}

TEST_CASE("Switching EQ solo does not click", "[eq][dsp]") {
    // At 100 Hz the EQ is flat and the solo filter nearly silent, so a hard switch would jump.
    Eq eq;
    eq.prepare({.sampleRate = kRate, .maximumBlockSize = 64});
    float last = 0.0f;
    float largestStep = 0.0f;
    for (int b = 0; b < 200; ++b) {
        if (b == 50)
            eq.setSoloBand(5);
        if (b == 120)
            eq.setSoloBand(Eq::kNoSolo);
        juce::AudioBuffer<float> audio(1, 64);
        for (int i = 0; i < 64; ++i)
            audio.setSample(0, i,
                            static_cast<float>(
                                std::cos(2.0 * std::numbers::pi * 100.0 * (b * 64 + i) / kRate)));
        magda::test::DeviceTestBlock block(audio);
        eq.process(block.context);
        for (int i = 0; i < 64; ++i) {
            if (b > 0 || i > 0)
                largestStep = std::max(largestStep, std::abs(audio.getSample(0, i) - last));
            last = audio.getSample(0, i);
        }
    }
    // The sine's own largest step is 0.0131; the 480-sample fade adds about 0.002.
    CHECK(largestStep < 0.02f);
}

TEST_CASE("EQ cuts fall at 12 and 24 dB per octave", "[eq][dsp]") {
    using T = Eq::BandType;
    const float q = 0.70711f;
    const auto hp12 = Eq::designBand(T::Highpass, 1000.0f, 0.0f, q, kRate);
    const auto hp24 = Eq::designBand(T::Highpass24, 1000.0f, 0.0f, q, kRate);
    const auto lp24 = Eq::designBand(T::Lowpass24, 1000.0f, 0.0f, q, kRate);
    REQUIRE(hp12.count == 1);
    REQUIRE(hp24.count == 2);

    // Two octaves past the corner.
    CHECK(responseDb(hp12, 250.0) == Catch::Approx(-24.0).margin(1.0));
    CHECK(responseDb(hp24, 250.0) == Catch::Approx(-48.0).margin(1.5));
    CHECK(responseDb(lp24, 4000.0) == Catch::Approx(-48.0).margin(1.5));

    // Q 0.707 is a 4-pole Butterworth: 3 dB down at the corner, flat in the passband.
    CHECK(responseDb(hp24, 1000.0) == Catch::Approx(-3.01).margin(0.2));
    CHECK(responseDb(hp24, 8000.0) == Catch::Approx(0.0).margin(0.1));
}
