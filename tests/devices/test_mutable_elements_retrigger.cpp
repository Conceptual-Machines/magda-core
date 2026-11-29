// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <vector>

#include "DeviceTestBlock.hpp"
#include "TestDeviceMidiBuffer.hpp"
#include "magda/daw/audio/plugins/mutable/MutableElementsPlugin.hpp"
#include "magda/daw/core/ParameterUtils.hpp"

// Elements strikes on a gate edge between its 16-sample blocks. A note-off and a
// note-on on one sample rendered nothing between them, so the second note only
// changed the pitch (#3474).

namespace {

using magda::daw::audio::MutableElementsPlugin;

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;
constexpr int kSecondNote = 12000;  // 0.25 s: the first strike has died at Damping 0
constexpr int kWindow = 4800;

struct Event {
    int sample;
    juce::MidiMessage message;
};

/// The peak the second note reaches against the first, struck only, shortest decay.
float secondAgainstFirst(const std::vector<Event>& events) {
    MutableElementsPlugin elements;
    elements.prepare({.sampleRate = kRate, .maximumBlockSize = kBlock});
    const auto set = [&elements](int slot, float value) {
        elements.setParameterValue(
            slot, magda::ParameterUtils::realToNormalized(value, elements.parameterInfo(slot)));
    };
    set(MutableElementsPlugin::kDamping, 0.0f);
    set(MutableElementsPlugin::kSpace, 0.0f);

    std::vector<float> out;
    for (int start = 0; start < kSecondNote + 2 * kWindow; start += kBlock) {
        magda::test::DeviceMidiBuffer midi;
        for (const auto& e : events)
            if (e.sample >= start && e.sample < start + kBlock)
                midi.events.push_back({e.message, static_cast<std::uint32_t>(e.sample - start)});

        juce::AudioBuffer<float> audio(2, kBlock);
        audio.clear();
        magda::test::DeviceMidiBuffer midiOut;
        magda::test::DeviceTestBlock contextBlock(audio, kBlock);
        auto& context = contextBlock.context;
        context.midiIn = &midi;
        context.midiOut = &midiOut;
        context.isPlaying = true;
        elements.process(context);
        out.insert(out.end(), audio.getReadPointer(0), audio.getReadPointer(0) + kBlock);
    }

    const auto peak = [&out](int from) {
        float p = 0.0f;
        for (int i = from; i < from + kWindow; ++i)
            p = std::max(p, std::abs(out[static_cast<size_t>(i)]));
        return p;
    };
    const int latency = elements.latencySamples();
    return peak(kSecondNote + latency) / peak(latency);
}

}  // namespace

TEST_CASE("Materia strikes a note that starts where the previous one ends",
          "[devices][mutable][3474]") {
    const auto ratio = secondAgainstFirst({
        {0, juce::MidiMessage::noteOn(1, 60, 0.9f)},
        {kSecondNote, juce::MidiMessage::noteOff(1, 60)},
        {kSecondNote, juce::MidiMessage::noteOn(1, 67, 0.9f)},
    });
    CHECK(ratio > 0.3f);
}

TEST_CASE("Materia strikes after a gap shorter than its block", "[devices][mutable][3474]") {
    const auto ratio = secondAgainstFirst({
        {0, juce::MidiMessage::noteOn(1, 60, 0.9f)},
        {kSecondNote - 5, juce::MidiMessage::noteOff(1, 60)},
        {kSecondNote, juce::MidiMessage::noteOn(1, 67, 0.9f)},
    });
    CHECK(ratio > 0.3f);
}

TEST_CASE("Materia glides into a note that starts before the previous one ends",
          "[devices][mutable][3474]") {
    const auto ratio = secondAgainstFirst({
        {0, juce::MidiMessage::noteOn(1, 60, 0.9f)},
        {kSecondNote, juce::MidiMessage::noteOn(1, 67, 0.9f)},
        {kSecondNote + 480, juce::MidiMessage::noteOff(1, 60)},
    });
    CHECK(ratio < 0.05f);
}
