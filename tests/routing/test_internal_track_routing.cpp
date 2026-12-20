// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <set>

#include "magda/daw/core/TrackManager.hpp"

using namespace magda;

// ============================================================================
// Test Fixture
// ============================================================================

struct InternalRoutingFixture {
    InternalRoutingFixture() {
        TrackManager::getInstance().clearAllTracks();
    }

    ~InternalRoutingFixture() {
        TrackManager::getInstance().clearAllTracks();
    }

    TrackManager& tm() {
        return TrackManager::getInstance();
    }

    TrackId createTrack(const juce::String& name = "Track") {
        return tm().createTrack(name, TrackType::Media);
    }

    static juce::String trackInput(TrackId id) {
        return "track:" + juce::String(id);
    }
};

// ============================================================================
// Rejected assignments (#1690)
// ============================================================================

TEST_CASE("Self-routing track input is rejected", "[routing][input]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");

    SECTION("audio input") {
        fixture.tm().setTrackAudioInput(trackA, fixture.trackInput(trackA));

        auto* a = fixture.tm().getTrack(trackA);
        REQUIRE(a != nullptr);
        REQUIRE(a->audioInputDevice.isEmpty());
    }

    SECTION("MIDI input") {
        // New tracks default to "all"; a rejected assignment must leave that unchanged
        const auto before = fixture.tm().getTrack(trackA)->midiInputDevice;
        fixture.tm().setTrackMidiInput(trackA, fixture.trackInput(trackA));

        auto* a = fixture.tm().getTrack(trackA);
        REQUIRE(a != nullptr);
        REQUIRE(a->midiInputDevice == before);
    }

    SECTION("a pre-existing valid input survives a rejected self-assignment") {
        auto trackB = fixture.createTrack("B");
        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));
        REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice == fixture.trackInput(trackA));

        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackB));
        REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice == fixture.trackInput(trackA));
    }
}

TEST_CASE("Unknown source track input is rejected", "[routing][input]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    const auto bogus = juce::String("track:99999");

    SECTION("audio input") {
        fixture.tm().setTrackAudioInput(trackA, bogus);
        REQUIRE(fixture.tm().getTrack(trackA)->audioInputDevice.isEmpty());
    }

    SECTION("MIDI input") {
        const auto before = fixture.tm().getTrack(trackA)->midiInputDevice;
        fixture.tm().setTrackMidiInput(trackA, bogus);
        REQUIRE(fixture.tm().getTrack(trackA)->midiInputDevice == before);
    }
}

TEST_CASE("Cycle-creating track input assignments are rejected", "[routing][input][cycle]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");

    // B takes its input from A
    fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));
    REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice == fixture.trackInput(trackA));

    SECTION("closing a two-node loop is rejected") {
        fixture.tm().setTrackAudioInput(trackA, fixture.trackInput(trackB));

        REQUIRE(fixture.tm().getTrack(trackA)->audioInputDevice.isEmpty());
        // B's original routing is untouched
        REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice == fixture.trackInput(trackA));
    }

    SECTION("closing a three-node loop is rejected") {
        auto trackC = fixture.createTrack("C");

        // A → B → C chain (each dest listens to the previous track)
        fixture.tm().setTrackAudioInput(trackC, fixture.trackInput(trackB));
        REQUIRE(fixture.tm().getTrack(trackC)->audioInputDevice == fixture.trackInput(trackB));

        // Closing edge C → A must be rejected
        fixture.tm().setTrackAudioInput(trackA, fixture.trackInput(trackC));
        REQUIRE(fixture.tm().getTrack(trackA)->audioInputDevice.isEmpty());

        // Intermediate edges are untouched
        REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice == fixture.trackInput(trackA));
        REQUIRE(fixture.tm().getTrack(trackC)->audioInputDevice == fixture.trackInput(trackB));
    }
}

TEST_CASE("wouldCreateInputRoutingCycle walks mixed audio and MIDI edges",
          "[routing][input][cycle]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");
    auto trackC = fixture.createTrack("C");
    auto trackD = fixture.createTrack("D");

    // MIDI edge: B listens to A; audio edge: C listens to B
    fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));
    fixture.tm().setTrackAudioInput(trackC, fixture.trackInput(trackB));
    REQUIRE(fixture.tm().getTrack(trackB)->midiInputDevice == fixture.trackInput(trackA));
    REQUIRE(fixture.tm().getTrack(trackC)->audioInputDevice == fixture.trackInput(trackB));

    // Routing C into A closes the loop across both edge kinds
    REQUIRE(fixture.tm().wouldCreateInputRoutingCycle(trackA, trackC));
    // Self-routing is always a cycle
    REQUIRE(fixture.tm().wouldCreateInputRoutingCycle(trackA, trackA));
    // An unrelated track is not part of the chain
    REQUIRE_FALSE(fixture.tm().wouldCreateInputRoutingCycle(trackA, trackD));
    // Downstream direction is fine: A listening nowhere, D may listen to C
    REQUIRE_FALSE(fixture.tm().wouldCreateInputRoutingCycle(trackD, trackC));

    // The setter enforces the same check for the closing edge
    fixture.tm().setTrackAudioInput(trackA, fixture.trackInput(trackC));
    REQUIRE(fixture.tm().getTrack(trackA)->audioInputDevice.isEmpty());
    const auto midiBefore = fixture.tm().getTrack(trackA)->midiInputDevice;
    fixture.tm().setTrackMidiInput(trackA, fixture.trackInput(trackC));
    REQUIRE(fixture.tm().getTrack(trackA)->midiInputDevice == midiBefore);
}

// ============================================================================
// Valid assignments and mutual exclusivity
// ============================================================================

TEST_CASE("Valid track input assignment updates the model", "[routing][input]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");

    SECTION("audio input") {
        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));

        auto* b = fixture.tm().getTrack(trackB);
        REQUIRE(b != nullptr);
        REQUIRE(b->audioInputDevice == fixture.trackInput(trackA));
    }

    SECTION("MIDI input") {
        fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));

        auto* b = fixture.tm().getTrack(trackB);
        REQUIRE(b != nullptr);
        REQUIRE(b->midiInputDevice == fixture.trackInput(trackA));
    }
}

TEST_CASE("Track audio and MIDI inputs are mutually exclusive", "[routing][input]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");

    SECTION("setting a track MIDI input clears the audio input") {
        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));
        REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice == fixture.trackInput(trackA));

        fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));

        auto* b = fixture.tm().getTrack(trackB);
        REQUIRE(b->midiInputDevice == fixture.trackInput(trackA));
        REQUIRE(b->audioInputDevice.isEmpty());
    }

    SECTION("setting a track audio input clears the MIDI input") {
        fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));
        REQUIRE(fixture.tm().getTrack(trackB)->midiInputDevice == fixture.trackInput(trackA));

        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));

        auto* b = fixture.tm().getTrack(trackB);
        REQUIRE(b->audioInputDevice == fixture.trackInput(trackA));
        REQUIRE(b->midiInputDevice.isEmpty());
    }

    SECTION("setting the audio input back to none puts back the MIDI input it cleared") {
        fixture.tm().setTrackMidiInput(trackB, "all");
        fixture.tm().setTrackAudioInput(trackB, "default");
        REQUIRE(fixture.tm().getTrack(trackB)->midiInputDevice.isEmpty());

        fixture.tm().setTrackAudioInput(trackB, "");

        auto* b = fixture.tm().getTrack(trackB);
        CHECK(b->audioInputDevice.isEmpty());
        CHECK(b->midiInputDevice == "all");
    }

    SECTION("a MIDI input chosen while the audio input is on is the one that stays") {
        fixture.tm().setTrackMidiInput(trackB, "all");
        fixture.tm().setTrackAudioInput(trackB, "default");
        fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));

        fixture.tm().setTrackAudioInput(trackB, "");

        CHECK(fixture.tm().getTrack(trackB)->midiInputDevice == fixture.trackInput(trackA));
    }

    SECTION("deleting the track the MIDI input came from does not put that input back") {
        fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));
        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));

        fixture.tm().deleteTrack(trackA);

        auto* b = fixture.tm().getTrack(trackB);
        CHECK(b->audioInputDevice.isEmpty());
        CHECK(b->midiInputDevice.isEmpty());
    }

    SECTION("a routing change that sets the MIDI input replaces the one put aside") {
        fixture.tm().setTrackMidiInput(trackB, "all");
        fixture.tm().setTrackAudioInput(trackB, "default");
        auto state = fixture.tm().getTrack(trackB)->routingState();
        state.midiInput = fixture.trackInput(trackA);
        REQUIRE(fixture.tm().applyTrackRoutingStates({state}));

        fixture.tm().setTrackAudioInput(trackB, "");

        CHECK(fixture.tm().getTrack(trackB)->midiInputDevice == fixture.trackInput(trackA));
    }
}

// ============================================================================
// "MIDI To track": the source's own MIDI Out (#2209)
// ============================================================================

TEST_CASE("routeMidiOutputToTrack makes the destination the source's MIDI Out",
          "[routing][midi-out][2209]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");

    // One choice: a track replaces a hardware port, and the destination's own
    // input is left alone.
    fixture.tm().setTrackMidiOutput(trackA, "hw-midi-out");
    const auto bInputBefore = fixture.tm().getTrack(trackB)->midiInputDevice;

    fixture.tm().routeMidiOutputToTrack(trackA, trackB);

    REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == fixture.trackInput(trackB));
    REQUIRE(fixture.tm().getTrack(trackB)->midiInputDevice == bInputBefore);
}

TEST_CASE("Several tracks send their MIDI to one, each to one destination",
          "[routing][midi-out][2209]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");
    auto plugin = fixture.createTrack("Plugin");
    auto other = fixture.createTrack("Other");

    fixture.tm().routeMidiOutputToTrack(trackA, plugin);
    fixture.tm().routeMidiOutputToTrack(trackB, plugin);
    REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == fixture.trackInput(plugin));
    REQUIRE(fixture.tm().getTrack(trackB)->midiOutputDevice == fixture.trackInput(plugin));

    // Re-pointing one sender moves only that one.
    fixture.tm().routeMidiOutputToTrack(trackA, other);
    REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == fixture.trackInput(other));
    REQUIRE(fixture.tm().getTrack(trackB)->midiOutputDevice == fixture.trackInput(plugin));

    // Deleting the destination clears the senders that named it.
    fixture.tm().deleteTrack(plugin);
    REQUIRE(fixture.tm().getTrack(trackB)->midiOutputDevice.isEmpty());
    REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == fixture.trackInput(other));
}

TEST_CASE("A MIDI Out to a track is an edge the cycle check sees", "[routing][cycle][2209]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");
    auto trackC = fixture.createTrack("C");

    // A -> B by A's MIDI Out, B -> C by C pulling B's MIDI.
    fixture.tm().routeMidiOutputToTrack(trackA, trackB);
    fixture.tm().setTrackMidiInput(trackC, fixture.trackInput(trackB));

    CHECK(fixture.tm().wouldCreateInputRoutingCycle(trackA, trackC));
    fixture.tm().routeMidiOutputToTrack(trackC, trackA);
    CHECK(fixture.tm().getTrack(trackC)->midiOutputDevice.isEmpty());

    fixture.tm().setTrackMidiInput(trackA, fixture.trackInput(trackC));
    CHECK(fixture.tm().getTrack(trackA)->midiInputDevice != fixture.trackInput(trackC));
}

TEST_CASE("One walk answers what the cycle check answers pair by pair", "[routing][cycle]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");
    auto trackC = fixture.createTrack("C");
    auto trackD = fixture.createTrack("D");

    // A -> B by A's MIDI Out, B -> C by C's audio input; D stands apart.
    fixture.tm().routeMidiOutputToTrack(trackA, trackB);
    fixture.tm().setTrackAudioInput(trackC, fixture.trackInput(trackB));

    CHECK(fixture.tm().tracksFedBy(trackA) == std::set<magda::TrackId>{trackA, trackB, trackC});
    CHECK(fixture.tm().tracksFeeding(trackC) == std::set<magda::TrackId>{trackA, trackB, trackC});
    CHECK(fixture.tm().tracksFedBy(trackD) == std::set<magda::TrackId>{trackD});

    for (const auto dest : {trackA, trackB, trackC, trackD})
        for (const auto source : {trackA, trackB, trackC, trackD}) {
            const bool cycle = fixture.tm().wouldCreateInputRoutingCycle(dest, source);
            CHECK(fixture.tm().tracksFedBy(dest).contains(source) == cycle);
            CHECK(fixture.tm().tracksFeeding(source).contains(dest) == cycle);
        }
}

TEST_CASE("A track's MIDI channels are clamped and saved with its routing",
          "[routing][midi-channel][2209]") {
    InternalRoutingFixture fixture;
    auto track = fixture.createTrack("A");

    fixture.tm().setTrackMidiInputChannel(track, 3);
    fixture.tm().setTrackMidiOutputChannel(track, 40);
    const auto* info = fixture.tm().getTrack(track);
    CHECK(info->midiInputChannel == 3);
    CHECK(info->midiOutputChannel == 16);
    CHECK(info->routingState().midiInputChannel == 3);
    CHECK(info->routingState().midiOutputChannel == 16);
}

TEST_CASE("A track's MIDI Out leaves the tracks taking it as input alone", "[routing][midi-out]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");
    auto trackC = fixture.createTrack("C");
    auto trackD = fixture.createTrack("D");

    // Fan-out created from the destination side: B and C both listen to A
    fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));
    fixture.tm().setTrackMidiInput(trackC, fixture.trackInput(trackA));

    SECTION("hardware device") {
        fixture.tm().setTrackMidiOutput(trackA, "hw-midi-out");
        REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == "hw-midi-out");
    }

    SECTION("another track") {
        fixture.tm().routeMidiOutputToTrack(trackA, trackD);
        REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == fixture.trackInput(trackD));
    }

    SECTION("none") {
        fixture.tm().setTrackMidiOutput(trackA, "");
        REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice.isEmpty());
    }

    CHECK(fixture.tm().getTrack(trackB)->midiInputDevice == fixture.trackInput(trackA));
    CHECK(fixture.tm().getTrack(trackC)->midiInputDevice == fixture.trackInput(trackA));
}

TEST_CASE("Rejected routeMidiOutputToTrack changes nothing", "[routing][midi-out][cycle]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");

    SECTION("self-routing is rejected") {
        fixture.tm().routeMidiOutputToTrack(trackA, trackB);
        fixture.tm().routeMidiOutputToTrack(trackA, trackA);
        REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == fixture.trackInput(trackB));
    }

    SECTION("unknown destination is rejected") {
        fixture.tm().setTrackMidiOutput(trackA, "hw-midi-out");
        fixture.tm().routeMidiOutputToTrack(trackA, 99999);
        REQUIRE(fixture.tm().getTrack(trackA)->midiOutputDevice == "hw-midi-out");
    }

    SECTION("cycle-closing route is rejected") {
        // B already listens to A (edge B <- A). Routing B's output into A would
        // close the loop A -> B -> A.
        fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));

        fixture.tm().routeMidiOutputToTrack(trackB, trackA);

        REQUIRE(fixture.tm().getTrack(trackB)->midiOutputDevice.isEmpty());
        REQUIRE(fixture.tm().getTrack(trackB)->midiInputDevice == fixture.trackInput(trackA));
    }
}

// ============================================================================
// Track deletion cleanup
// ============================================================================

TEST_CASE("Deleting a source track clears track-input references on listeners",
          "[routing][input][delete]") {
    InternalRoutingFixture fixture;

    auto trackA = fixture.createTrack("A");
    auto trackB = fixture.createTrack("B");

    SECTION("audio input") {
        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));
        REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice == fixture.trackInput(trackA));

        fixture.tm().deleteTrack(trackA);

        auto* b = fixture.tm().getTrack(trackB);
        REQUIRE(b != nullptr);
        REQUIRE(b->audioInputDevice.isEmpty());
    }

    SECTION("MIDI input") {
        fixture.tm().setTrackMidiInput(trackB, fixture.trackInput(trackA));
        REQUIRE(fixture.tm().getTrack(trackB)->midiInputDevice == fixture.trackInput(trackA));

        fixture.tm().deleteTrack(trackA);

        auto* b = fixture.tm().getTrack(trackB);
        REQUIRE(b != nullptr);
        REQUIRE(b->midiInputDevice.isEmpty());
    }

    SECTION("multiple listeners are all cleared") {
        auto trackC = fixture.createTrack("C");
        fixture.tm().setTrackAudioInput(trackB, fixture.trackInput(trackA));
        fixture.tm().setTrackMidiInput(trackC, fixture.trackInput(trackA));

        fixture.tm().deleteTrack(trackA);

        REQUIRE(fixture.tm().getTrack(trackB)->audioInputDevice.isEmpty());
        REQUIRE(fixture.tm().getTrack(trackC)->midiInputDevice.isEmpty());
    }
}
