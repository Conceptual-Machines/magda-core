// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <vector>

#include "DeviceTestBlock.hpp"
#include "devices/faust/effects/Transient.hpp"

// The Transient device (#3721).

namespace {

using Transient = magda::devices::faust::Transient;
using Catch::Approx;
constexpr int kBlock = 256;
constexpr double kRate = 48000.0;
constexpr int kHitAt = 4800;
constexpr int kLength = 38400;

int ms(double value) {
    return static_cast<int>(value * kRate / 1000.0);
}

struct Settings {
    float attack = 0.0f;
    float sustain = 0.0f;
    float speedMs = 20.0f;
    bool guard = false;
};

std::vector<float> render(const std::vector<float>& input, const Settings& settings) {
    Transient device;
    const auto set = [&](int slot, float value) {
        device.setParameterValue(slot, device.displayToNormalized(slot, value));
    };
    set(Transient::kAttackSlot, settings.attack);
    set(Transient::kSustainSlot, settings.sustain);
    set(Transient::kSpeedSlot, settings.speedMs);
    set(Transient::kClipGuardSlot, settings.guard ? 1.0f : 0.0f);
    device.prepare({.sampleRate = kRate, .maximumBlockSize = kBlock});

    const int total = static_cast<int>(input.size());
    juce::AudioBuffer<float> audio(2, total);
    audio.copyFrom(0, 0, input.data(), total);
    audio.copyFrom(1, 0, input.data(), total);
    for (int start = 0; start < total; start += kBlock) {
        const int count = std::min(kBlock, total - start);
        juce::AudioBuffer<float> chunk(audio.getArrayOfWritePointers(), 2, start, count);
        magda::test::DeviceTestBlock block(chunk, count);
        device.process(block.context);
    }
    return {audio.getReadPointer(0), audio.getReadPointer(0) + total};
}

/// A 180 Hz drum: an instant onset that decays by half every 60 ms.
std::vector<float> drumHit(float level) {
    std::vector<float> hit(kLength, 0.0f);
    for (int i = kHitAt; i < kLength; ++i) {
        const double t = (i - kHitAt) / kRate;
        hit[i] = static_cast<float>(level * std::exp2(-t / 0.06) *
                                    std::cos(2.0 * std::numbers::pi * 180.0 * t));
    }
    return hit;
}

/// Output over input, in dB, across a stretch measured from the onset.
double gainDb(const std::vector<float>& out, const std::vector<float>& in, double fromMs,
              double toMs) {
    double outPower = 0.0;
    double inPower = 0.0;
    for (int i = kHitAt + ms(fromMs); i < kHitAt + ms(toMs); ++i) {
        outPower += double(out[i]) * out[i];
        inPower += double(in[i]) * in[i];
    }
    return 10.0 * std::log10(outPower / inPower);
}

}  // namespace

TEST_CASE("Transient at 0% attack and sustain passes the input through", "[transient][dsp]") {
    const auto input = drumHit(0.8f);
    const auto out = render(input, {});
    const bool same = out == input;  // a bare comparison prints both signals on failure
    CHECK(same);
}

TEST_CASE("Transient attack changes only the start of a hit", "[transient][dsp]") {
    const auto input = drumHit(0.25f);
    for (const float amount : {100.0f, -100.0f}) {
        const auto out = render(input, {.attack = amount, .speedMs = 10.0f});
        const double start = gainDb(out, input, 1.0, 5.0);
        INFO("amount " << amount << " start " << start);
        CHECK((amount > 0 ? start > 8.0 : start < -8.0));
        CHECK(gainDb(out, input, 150.0, 400.0) == Approx(0.0).margin(0.2));
    }
}

TEST_CASE("Transient sustain changes only what follows the hit", "[transient][dsp]") {
    const auto input = drumHit(0.25f);
    for (const float amount : {100.0f, -100.0f}) {
        const auto out = render(input, {.sustain = amount});
        const double tail = gainDb(out, input, 150.0, 400.0);
        INFO("amount " << amount << " tail " << tail);
        CHECK((amount > 0 ? tail > 8.0 : tail < -8.0));
        CHECK(gainDb(out, input, 0.0, 15.0) == Approx(0.0).margin(0.2));
    }
}

TEST_CASE("Transient acts the same on quiet and loud hits", "[transient][dsp]") {
    const Settings settings{.attack = 70.0f, .sustain = -60.0f};
    const auto loud = drumHit(0.5f);
    const auto reference = render(loud, settings);
    for (const float levelDb : {-12.0f, -24.0f, -40.0f}) {
        const auto quiet = drumHit(0.5f * std::pow(10.0f, levelDb / 20.0f));
        const auto out = render(quiet, settings);
        INFO("level " << levelDb);
        for (const auto [from, to] : {std::pair{0.0, 5.0}, {5.0, 40.0}, {40.0, 200.0}})
            CHECK(gainDb(out, quiet, from, to) ==
                  Approx(gainDb(reference, loud, from, to)).margin(0.1));
    }
}

TEST_CASE("Transient speed sets how long the attack lasts", "[transient][dsp]") {
    const auto input = drumHit(0.25f);
    const auto tight = render(input, {.attack = 100.0f, .speedMs = 3.0f});
    const auto slow = render(input, {.attack = 100.0f, .speedMs = 60.0f});
    CHECK(gainDb(slow, input, 15.0, 30.0) > gainDb(tight, input, 15.0, 30.0) + 5.0);
}

TEST_CASE("Transient leaves steady signals and silence alone", "[transient][dsp]") {
    const Settings settings{.attack = 100.0f, .sustain = 100.0f};

    const auto silence = render(std::vector<float>(kLength, 0.0f), settings);
    CHECK(std::ranges::all_of(silence, [](float sample) { return sample == 0.0f; }));

    const auto constant = render(std::vector<float>(kLength, 0.25f), settings);
    CHECK(constant.back() == Approx(0.25f).epsilon(0.001));

    std::vector<float> bass(kLength);
    for (int i = 0; i < kLength; ++i)
        bass[i] = 0.25f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 50.0 * i / kRate));
    const auto out = render(bass, settings);
    CHECK(gainDb(out, bass, 500.0, 680.0) == Approx(0.0).margin(0.1));
}

TEST_CASE("Transient clip guard holds a boosted attack under 0 dBFS", "[transient][dsp]") {
    const auto input = drumHit(0.8f);
    const auto peak = [](const std::vector<float>& audio) {
        return std::abs(
            *std::ranges::max_element(audio, {}, [](float sample) { return std::abs(sample); }));
    };
    CHECK(peak(render(input, {.attack = 100.0f})) > 1.5f);
    CHECK(peak(render(input, {.attack = 100.0f, .guard = true})) <= 1.0f);
}

TEST_CASE("Transient publishes its levels and gains", "[transient][dsp]") {
    using Telemetry = magda::devices::faust::TransientTelemetry;
    Transient device;
    device.setParameterValue(Transient::kAttackSlot, 1.0f);
    device.prepare({.sampleRate = kRate, .maximumBlockSize = kBlock});

    // Four channels: the gain outputs stay off the third and fourth.
    juce::AudioBuffer<float> audio(4, kBlock);
    for (int channel = 0; channel < 4; ++channel)
        juce::FloatVectorOperations::fill(audio.getWritePointer(channel), 0.25f, kBlock);
    magda::test::DeviceTestBlock block(audio, kBlock);
    device.process(block.context);
    CHECK(audio.getSample(2, 100) == 0.25f);
    CHECK(audio.getSample(3, 100) == 0.25f);

    auto* source = dynamic_cast<Telemetry*>(device.telemetry(Telemetry::kKey));
    REQUIRE(source != nullptr);
    const int frames = kBlock / 24;
    REQUIRE(source->writePosition() == static_cast<std::size_t>(frames * Telemetry::kFrameSize));
    std::vector<float> read(static_cast<std::size_t>(frames * Telemetry::kFrameSize));
    source->readLatest(read.data(), static_cast<int>(read.size()));
    CHECK(read[4] == Approx(0.25f));
    CHECK(read[5] > 0.5f);
    CHECK(read[6] > 8.0f);
    CHECK(read[7] == 0.0f);
}
