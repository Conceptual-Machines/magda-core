// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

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
