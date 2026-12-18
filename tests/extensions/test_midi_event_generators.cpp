// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/MidiEventGenerators.hpp"

// Extensions that add MIDI events to clip playback (#3640).

using namespace magda;

namespace {

ClipInfo midiClip(ClipId id) {
    ClipInfo clip;
    clip.id = id;
    clip.setMidiContent();
    clip.setPlacementBeats(0.0, 4.0);
    return clip;
}

MidiEventGenerators::Generator noteAt(double beat) {
    return [beat](const ClipInfo&) {
        return std::vector<GeneratedMidiEvent>{{beat, 0x90, 60, 100, 1.0}};
    };
}

struct Fixture {
    MidiEventGenerators& generators = MidiEventGenerators::getInstance();
    ~Fixture() {
        for (const auto* id : {"a", "b"})
            generators.remove(id);
    }
};

}  // namespace

TEST_CASE("Every generator's events come back in generator id order",
          "[extensions][midi-generators]") {
    Fixture f;
    f.generators.add("b", noteAt(2.0));
    f.generators.add("a", noteAt(1.0));

    const auto events = f.generators.generate(midiClip(1));
    REQUIRE(events.size() == 2);
    CHECK(events[0].beat == 1.0);
    CHECK(events[1].beat == 2.0);
}

TEST_CASE("A generator sees the clip it generates for", "[extensions][midi-generators]") {
    Fixture f;
    f.generators.add("a", [](const ClipInfo& clip) {
        return std::vector<GeneratedMidiEvent>{
            {0.0, 0xb0, 1, static_cast<std::uint8_t>(clip.id), 0.0}};
    });
    CHECK(f.generators.generate(midiClip(7)).front().data2 == 7);
}

TEST_CASE("An audio clip and a removed generator give nothing", "[extensions][midi-generators]") {
    Fixture f;
    f.generators.add("a", noteAt(1.0));

    ClipInfo audio;
    audio.id = 2;
    audio.setAudioContent();
    CHECK(f.generators.generate(audio).empty());

    f.generators.remove("a");
    CHECK(f.generators.generate(midiClip(1)).empty());
}

TEST_CASE("Export bakes generated events into the clip, keyswitches first",
          "[extensions][midi-generators]") {
    Fixture f;
    f.generators.add("a", [](const ClipInfo&) {
        return std::vector<GeneratedMidiEvent>{{0.0, 0x90, 24, 100, 0.25},
                                               {0.0, 0xb0, 1, 64, 0.0},
                                               {1.0, 0xe0, 0x00, 0x50, 0.0},
                                               {2.0, 0x80, 24, 0, 0.0}};
    });

    auto clip = midiClip(3);
    MidiNote authored;
    authored.noteNumber = 60;
    authored.startBeat = 0.0;
    clip.midiNotes.push_back(authored);

    f.generators.bakeInto(clip);
    REQUIRE(clip.midiNotes.size() == 2);
    CHECK(clip.midiNotes[0].noteNumber == 24);
    CHECK(clip.midiNotes[0].lengthBeats == Catch::Approx(0.25));
    CHECK(clip.midiNotes[1].noteNumber == 60);
    REQUIRE(clip.midiCCData.size() == 1);
    CHECK(clip.midiCCData[0].value == 64);
    REQUIRE(clip.midiPitchBendData.size() == 1);
    CHECK(clip.midiPitchBendData[0].value == (0x50 << 7));
}

TEST_CASE("A baked keyswitch repeats on every loop pass", "[extensions][midi-generators]") {
    Fixture f;
    f.generators.add("a", [](const ClipInfo&) {
        return std::vector<GeneratedMidiEvent>{{0.0, 0x90, 24, 100, 0.25}};
    });

    auto clip = midiClip(4);
    clip.setPlacementBeats(0.0, 8.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 0.0, 2.0);

    f.generators.bakeInto(clip);
    ClipOperations::flattenMidiClip(clip);
    REQUIRE(clip.midiNotes.size() == 4);
    CHECK(clip.midiNotes[3].startBeat == Catch::Approx(6.0));
}

TEST_CASE("A baked controller leaves the clip's own value last, as playback does",
          "[extensions][midi-generators]") {
    Fixture f;
    f.generators.add("a", [](const ClipInfo&) {
        return std::vector<GeneratedMidiEvent>{{1.0, 0xb0, 1, 20, 0.0}, {3.0, 0xb0, 1, 30, 0.0}};
    });

    auto clip = midiClip(5);
    clip.midiCCData.push_back({.controller = 1, .value = 100, .beatPosition = 1.0});
    clip.midiCCData.push_back({.controller = 1, .value = 110, .beatPosition = 2.0});

    f.generators.bakeInto(clip);
    REQUIRE(clip.midiCCData.size() == 4);
    CHECK(clip.midiCCData[0].value == 20);
    CHECK(clip.midiCCData[1].value == 100);
    CHECK(clip.midiCCData[2].value == 110);
    CHECK(clip.midiCCData[3].value == 30);
}
