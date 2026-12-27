// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "DeviceTestBlock.hpp"
#include "TestDeviceMidiBuffer.hpp"
#include "magda/daw/audio/plugins/compiled/MagdaPianoforteCompiledPlugin.hpp"

using magda::daw::audio::compiled::MagdaPianoforteCompiledPlugin;

namespace {

constexpr double kSampleRate = 48000.0;

struct Event {
    int sample;
    juce::MidiMessage message;
};

/** @brief The left channel of @p events played for @p numSamples, @p blockSize at a time. */
std::vector<float> play(MagdaPianoforteCompiledPlugin& piano, const std::vector<Event>& events,
                        int numSamples, int blockSize = 256, int panicAtSample = -1) {
    const juce::ScopedNoDenormals noDenormals;
    piano.prepare({.sampleRate = kSampleRate, .maximumBlockSize = blockSize});

    std::vector<float> samples;
    for (int start = 0; start < numSamples; start += blockSize) {
        magda::test::DeviceMidiBuffer midi;
        for (const auto& event : events)
            if (event.sample >= start && event.sample < start + blockSize)
                midi.events.push_back(
                    {event.message.withTimeStamp((event.sample - start) / kSampleRate), 0});
        midi.allNotesOff = panicAtSample >= start && panicAtSample < start + blockSize;

        juce::AudioBuffer<float> audio(2, blockSize);
        audio.clear();
        magda::test::DeviceMidiBuffer out;
        magda::test::DeviceTestBlock contextBlock(audio, blockSize);
        auto& context = contextBlock.context;
        context.midiIn = &midi;
        context.midiOut = &out;
        context.isPlaying = true;
        piano.process(context);
        samples.insert(samples.end(), audio.getReadPointer(0), audio.getReadPointer(0) + blockSize);
    }
    return samples;
}

std::vector<float> render(const std::vector<Event>& events, int numSamples, int blockSize = 256,
                          int panicAtSample = -1) {
    MagdaPianoforteCompiledPlugin piano;
    return play(piano, events, numSamples, blockSize, panicAtSample);
}

float peak(const std::vector<float>& samples, double fromSeconds, double toSeconds) {
    float loudest = 0.0f;
    for (auto i = static_cast<size_t>(fromSeconds * kSampleRate);
         i < static_cast<size_t>(toSeconds * kSampleRate) && i < samples.size(); ++i)
        loudest = std::max(loudest, std::abs(samples[i]));
    return loudest;
}

constexpr int kSecond = 48000;
const Event kStrike{0, juce::MidiMessage::noteOn(1, 48, 0.8f)};
const Event kRelease{kSecond / 2, juce::MidiMessage::noteOff(1, 48)};
const Event kPedalDown{0, juce::MidiMessage::controllerEvent(1, 64, 127)};

}  // namespace

TEST_CASE("The sustain pedal holds a released Pianoforte note", "[devices][compiled][pianoforte]") {
    const auto dry = render({kStrike, kRelease}, 2 * kSecond);
    const auto held = render({kPedalDown, kStrike, kRelease}, 2 * kSecond);
    const auto lifted = render(
        {kPedalDown, kStrike, kRelease, {kSecond, juce::MidiMessage::controllerEvent(1, 64, 0)}},
        2 * kSecond);

    REQUIRE(peak(dry, 0.0, 0.5) > 0.01f);
    CHECK(peak(dry, 1.6, 2.0) < 0.05f * peak(held, 1.6, 2.0));
    CHECK(peak(lifted, 1.8, 2.0) < 0.05f * peak(held, 1.8, 2.0));
}

TEST_CASE("All-notes-off lifts the Pianoforte's pedal", "[devices][compiled][pianoforte]") {
    const auto held = render({kPedalDown, kStrike}, 2 * kSecond);
    const auto panicked = render({kPedalDown, kStrike}, 2 * kSecond, 256, kSecond);
    CHECK(peak(panicked, 1.8, 2.0) < 0.05f * peak(held, 1.8, 2.0));
}

TEST_CASE("All Sound Off silences the Pianoforte's resonance too",
          "[devices][compiled][pianoforte]") {
    const Event soundOff{kSecond, juce::MidiMessage::allSoundOff(1)};
    const auto samples = render({kPedalDown, kStrike, soundOff}, 2 * kSecond);
    REQUIRE(peak(samples, 0.9, 1.0) > 0.001f);
    CHECK(peak(samples, 1.0, 2.0) == 0.0f);
}

TEST_CASE("The Pianoforte stays finite and under the ceiling with every voice taken",
          "[devices][compiled][pianoforte]") {
    std::vector<Event> events{kPedalDown};
    for (int i = 0; i < 40; ++i)
        events.push_back({i * 480, juce::MidiMessage::noteOn(1, 24 + 2 * i, 1.0f)});
    const auto samples = render(events, kSecond);
    CHECK(std::ranges::all_of(samples,
                              [](float s) { return std::isfinite(s) && std::abs(s) <= 0.9f; }));
}

TEST_CASE("The Pianoforte reports its keys held, ringing and the pedal",
          "[devices][compiled][pianoforte]") {
    using magda::devices::keys::KeysTelemetry;
    MagdaPianoforteCompiledPlugin piano;
    const auto* keys = dynamic_cast<const KeysTelemetry*>(piano.telemetry(KeysTelemetry::kKey));
    REQUIRE(keys != nullptr);

    play(piano, {kStrike}, kSecond / 4);
    CHECK(keys->down(48));
    const float struck = keys->level(48);
    CHECK(struck > 0.1f);
    CHECK(struck <= 1.0f);
    CHECK(keys->level(49) == 0.0f);
    CHECK(keys->sustain() == 0.0f);

    // Half a pedal keeps the released string ringing, and reads as half.
    play(piano,
         {{0, juce::MidiMessage::controllerEvent(1, 64, 64)}, kStrike, {4800, kRelease.message}},
         kSecond / 4);
    CHECK_FALSE(keys->down(48));
    CHECK(keys->level(48) > 0.0f);
    CHECK(std::abs(keys->sustain() - 64.0f / 127.0f) < 1.0e-4f);

    play(piano, {kStrike, {4800, kRelease.message}}, 4 * kSecond);
    CHECK(keys->level(48) == 0.0f);
}
