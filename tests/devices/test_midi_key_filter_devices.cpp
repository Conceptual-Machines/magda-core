// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <initializer_list>

#include "DeviceTestBlock.hpp"
#include "TestDeviceMidiBuffer.hpp"
#include "magda/daw/audio/plugins/MidiFilterPlugin.hpp"
#include "magda/daw/audio/plugins/MidiKeyPlugin.hpp"

namespace {
namespace audio = magda::daw::audio;

magda::test::DeviceMidiBuffer run(audio::MagdaDevice& device,
                                  std::initializer_list<juce::MidiMessage> input,
                                  std::size_t capacity = static_cast<std::size_t>(-1)) {
    magda::test::DeviceMidiBuffer in;
    for (const auto& message : input)
        in.events.push_back({message, 5});
    magda::test::DeviceMidiBuffer out;
    out.capacity = capacity;
    juce::AudioBuffer<float> audioBuffer(1, 256);
    audioBuffer.clear();
    magda::test::DeviceTestBlock block(audioBuffer);
    block.context.midiIn = &in;
    block.context.midiOut = &out;
    device.process(block.context);
    return out;
}

void prepare(audio::MagdaDevice& device) {
    device.prepare({.sampleRate = 48000.0, .maximumBlockSize = 256});
}

/// Sets @p index to its real value @p value through the parameter's own range.
void setReal(audio::MagdaDevice& device, int index, float value) {
    const auto info = device.parameterDescriptor(index);
    device.setParameterValue(index, (value - info.minValue) / (info.maxValue - info.minValue));
}

juce::MidiMessage on(int channel, int note, int velocity = 100) {
    return juce::MidiMessage::noteOn(channel, note, static_cast<juce::uint8>(velocity));
}
juce::MidiMessage off(int channel, int note) {
    return juce::MidiMessage::noteOff(channel, note);
}
}  // namespace

TEST_CASE("Key moves a held note as soon as the key changes", "[midi][key][3756]") {
    audio::MidiKeyPlugin key;
    prepare(key);
    setReal(key, audio::MidiKeyPlugin::kSteps, 2.0f);  // C major, two degrees up

    auto first = run(key, {on(1, 60, 90)});
    REQUIRE(first.size() == 1);
    CHECK(first.message(0).getNoteNumber() == 64);

    setReal(key, audio::MidiKeyPlugin::kSteps, 4.0f);
    auto moved = run(key, {});
    REQUIRE(moved.size() == 2);
    CHECK(moved.message(0).isNoteOff());
    CHECK(moved.message(0).getNoteNumber() == 64);
    CHECK(moved.message(1).isNoteOn());
    CHECK(moved.message(1).getNoteNumber() == 67);
    CHECK(moved.message(1).getVelocity() == 90);
    CHECK(moved.sourceId(1) == 5);

    auto released = run(key, {off(1, 60)});
    REQUIRE(released.size() == 1);
    CHECK(released.message(0).getNoteNumber() == 67);
}

TEST_CASE("Key leaves a held note alone when a change doesn't move it", "[midi][key][3756]") {
    audio::MidiKeyPlugin key;
    prepare(key);
    run(key, {on(1, 60)});
    setReal(key, audio::MidiKeyPlugin::kOutOfScale, 1.0f);  // C is in the scale either way
    CHECK(run(key, {}).size() == 0);
}

TEST_CASE("Key passes what isn't a note and keeps its source", "[midi][key][3756]") {
    audio::MidiKeyPlugin key;
    prepare(key);
    setReal(key, audio::MidiKeyPlugin::kSemitones, 3.0f);
    auto out = run(key, {juce::MidiMessage::controllerEvent(1, 74, 64), on(1, 60)});
    REQUIRE(out.size() == 2);
    CHECK(out.message(0).isController());
    CHECK(out.message(1).getNoteNumber() == 63);
    CHECK(out.sourceId(1) == 5);
}

TEST_CASE("Key drops a note outside the scale and starts it once the scale lets it",
          "[midi][key][3756]") {
    audio::MidiKeyPlugin key;
    prepare(key);
    setReal(key, audio::MidiKeyPlugin::kOutOfScale, 4.0f);  // Drop
    CHECK(run(key, {on(1, 61)}).size() == 0);
    setReal(key, audio::MidiKeyPlugin::kOutOfScale, 0.0f);
    auto started = run(key, {});
    REQUIRE(started.size() == 1);
    CHECK(started.message(0).isNoteOn());
    CHECK(started.message(0).getNoteNumber() == 61);
    CHECK(run(key, {off(1, 61)}).size() == 1);
}

TEST_CASE("Filter blocks by range and lets the note-off of a passed note through",
          "[midi][filter][3756]") {
    audio::MidiFilterPlugin filter;
    prepare(filter);
    setReal(filter, audio::MidiFilterPlugin::kNoteLow, 36.0f);
    setReal(filter, audio::MidiFilterPlugin::kNoteHigh, 36.0f);

    auto first = run(filter, {on(10, 36), on(10, 38)});
    REQUIRE(first.size() == 1);
    CHECK(first.message(0).getNoteNumber() == 36);

    // The range moves while both are held: the kick ends and the snare starts, at once.
    setReal(filter, audio::MidiFilterPlugin::kNoteLow, 38.0f);
    setReal(filter, audio::MidiFilterPlugin::kNoteHigh, 38.0f);
    auto moved = run(filter, {});
    REQUIRE(moved.size() == 2);
    CHECK(moved.message(0).isNoteOff());
    CHECK(moved.message(0).getNoteNumber() == 36);
    CHECK(moved.message(1).isNoteOn());
    CHECK(moved.message(1).getNoteNumber() == 38);

    CHECK(run(filter, {off(10, 36)}).size() == 0);
    CHECK(run(filter, {off(10, 38)}).size() == 1);
}

TEST_CASE("Filter blocks a note-on by velocity and its note-off with it", "[midi][filter][3756]") {
    audio::MidiFilterPlugin filter;
    prepare(filter);
    setReal(filter, audio::MidiFilterPlugin::kVelocityLow, 64.0f);
    CHECK(run(filter, {on(1, 60, 30), off(1, 60)}).size() == 0);
    CHECK(run(filter, {on(1, 60, 90), off(1, 60)}).size() == 2);
}

TEST_CASE("Filter's monitor shows every message and whether it passed", "[midi][filter][3756]") {
    audio::MidiFilterPlugin filter;
    prepare(filter);
    setReal(filter, audio::MidiFilterPlugin::kProgram, 0.0f);
    run(filter, {juce::MidiMessage::programChange(1, 12), on(1, 60)});

    std::array<audio::MidiFilterPlugin::MonitorEntry, 8> entries{};
    REQUIRE(filter.readMonitor(entries) == 2);
    CHECK((entries[0].bytes[0] & 0xF0) == 0xC0);
    CHECK_FALSE(entries[0].passed);
    CHECK(entries[1].passed);
    CHECK(filter.readMonitor(entries) == 0);
}

TEST_CASE("Key starts an output note two input notes share once, and ends it once",
          "[midi][key][3756]") {
    audio::MidiKeyPlugin key;
    prepare(key);
    setReal(key, audio::MidiKeyPlugin::kOutOfScale, 1.0f);  // Nearest: C# goes to C
    auto started = run(key, {on(1, 60), on(1, 61)});
    REQUIRE(started.size() == 1);
    CHECK(started.message(0).getNoteNumber() == 60);
    CHECK(run(key, {off(1, 60)}).size() == 0);
    auto ended = run(key, {off(1, 61)});
    REQUIRE(ended.size() == 1);
    CHECK(ended.message(0).isNoteOff());
}

TEST_CASE("An All Notes Off forgets the held notes, so a change doesn't bring them back",
          "[midi][3756]") {
    audio::MidiKeyPlugin key;
    prepare(key);
    run(key, {on(1, 60), juce::MidiMessage::allNotesOff(1)});
    setReal(key, audio::MidiKeyPlugin::kSemitones, 2.0f);
    CHECK(run(key, {}).size() == 0);

    audio::MidiFilterPlugin filter;
    prepare(filter);
    run(filter, {on(1, 60), juce::MidiMessage::allNotesOff(1)});
    setReal(filter, audio::MidiFilterPlugin::kNotes, 0.0f);
    CHECK(run(filter, {}).size() == 0);
    setReal(filter, audio::MidiFilterPlugin::kNotes, 1.0f);
    CHECK(run(filter, {}).size() == 0);
}

TEST_CASE("MIDI Filter keeps the held notes when it blocks their All Notes Off", "[midi][3756]") {
    audio::MidiFilterPlugin filter;
    prepare(filter);
    setReal(filter, audio::MidiFilterPlugin::kControllers, 0.0f);
    run(filter, {on(1, 60), juce::MidiMessage::allNotesOff(1)});
    CHECK(run(filter, {off(1, 60)}).size() == 1);
}

TEST_CASE("A full output ends every note rather than lose note-offs", "[midi][key][3756]") {
    audio::MidiKeyPlugin key;
    prepare(key);
    run(key, {on(1, 60), on(1, 62), on(1, 64)});
    setReal(key, audio::MidiKeyPlugin::kSemitones, 1.0f);
    auto moved = run(key, {}, 2);
    CHECK(moved.allNotesOff);
    // Forgotten, the notes' own note-offs pass keyed as the settings stand.
    CHECK(run(key, {off(1, 60)}).size() == 1);
    setReal(key, audio::MidiKeyPlugin::kSemitones, 2.0f);
    CHECK(run(key, {}).size() == 0);
}
