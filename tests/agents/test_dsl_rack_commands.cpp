// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/agents/dsl_interpreter.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"

using namespace magda;
using Catch::Approx;

TEST_CASE("DSL creates and configures a rack and its chains", "[dsl][racks]") {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    const auto trackId = tracks.createTrack("Bass", TrackType::Media);

    MagdaApiLive api;
    dsl::Interpreter interpreter(api);
    REQUIRE(interpreter.execute("track(id=1).rack.new(name=\"Parallel\")"
                                ".rack.set(volume_db=-3)"
                                ".rack.chain_new(name=\"Wet\")"
                                ".rack.chain_set(muted=true, pan=0.25, output=1)"));

    const auto* track = tracks.getTrack(trackId);
    REQUIRE(track != nullptr);
    REQUIRE(track->chain.fxChainElements.size() == 1);
    REQUIRE(isRack(track->chain.fxChainElements.front()));
    const auto& rack = getRack(track->chain.fxChainElements.front());
    CHECK(rack.name == "Parallel");
    CHECK(rack.volume == Approx(-3.0f));
    REQUIRE(rack.chains.size() == 2);
    const auto& wet = rack.chains.back();
    CHECK(wet.name == "Wet");
    CHECK(wet.muted);
    CHECK(wet.pan == Approx(0.25f));
    CHECK(wet.outputIndex == 1);

    const auto snapshot = dsl::Interpreter::buildStateSnapshot(api);
    CHECK(snapshot.contains("\"racks\""));
    CHECK(snapshot.contains("\"Parallel\""));

    const auto deleteRack = "track(id=1).rack.delete(id=" + juce::String(rack.id) + ")";
    REQUIRE(interpreter.execute(deleteRack.toRawUTF8()));
    CHECK(track->chain.fxChainElements.empty());
    tracks.clearAllTracks();
}

TEST_CASE("DSL sets a rack's variations and how they take turns", "[dsl][racks][3915]") {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    const auto trackId = tracks.createTrack("Drums", TrackType::Media);

    MagdaApiLive api;
    dsl::Interpreter interpreter(api);
    const auto run = [&interpreter](const juce::String& code) {
        return interpreter.execute(code.toRawUTF8());
    };
    REQUIRE(run("track(id=1).rack.new(name=\"Snare\")"
                ".rack.chain_new(name=\"B\").rack.chain_new(name=\"C\")"
                ".rack.chain_set(variation=2)"
                ".rack.set(variation_order=\"backward\", cut_repeats=true,"
                " variation_keys=true, variation_key=12)"));
    const auto& rack = getRack(tracks.getTrack(trackId)->chain.fxChainElements.front());
    CHECK(rack.variationOrder == VariationOrder::Backward);
    CHECK(rack.cutRepeats);
    CHECK(rack.variationKeys);
    CHECK(rack.variationKey == 12);
    REQUIRE(rack.chains.size() == 3);
    CHECK(rack.chains[1].variation == 0);
    CHECK(rack.chains[2].variation == 2);

    CHECK_FALSE(run("track(id=1).rack.set(id=" + juce::String(rack.id) +
                    ", variation_order=\"sideways\")"));
    tracks.clearAllTracks();
}

TEST_CASE("DSL fx.add after rack.new lands inside the rack chain", "[dsl][racks]") {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    const auto trackId = tracks.createTrack("Bass", TrackType::Media);

    MagdaApiLive api;
    dsl::Interpreter interpreter(api);
    // "create a rack with @eq": rack.new establishes chain scope, so the device
    // must land inside the rack's chain, not on the track's top-level chain.
    REQUIRE(interpreter.execute("track(id=1).rack.new(name=\"R\").fx.add(name=\"eq\")"));

    const auto* track = tracks.getTrack(trackId);
    REQUIRE(track != nullptr);
    REQUIRE(track->chain.fxChainElements.size() == 1);  // just the rack, not rack+eq
    REQUIRE(isRack(track->chain.fxChainElements.front()));
    const auto& rack = getRack(track->chain.fxChainElements.front());
    REQUIRE(!rack.chains.empty());
    CHECK(rack.chains.front().elements.size() == 1);  // eq is inside the chain

    // A following track() head resets chain scope: a bare fx.add hits the track.
    REQUIRE(interpreter.execute("track(id=1).fx.add(name=\"reverb\")"));
    CHECK(track->chain.fxChainElements.size() == 2);  // rack + reverb on the track
    tracks.clearAllTracks();
}

TEST_CASE("DSL sets a rack's chain selector and a chain's zones", "[dsl][racks][1808]") {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    const auto trackId = tracks.createTrack("Keys", TrackType::Media);

    MagdaApiLive api;
    dsl::Interpreter interpreter(api);
    REQUIRE(interpreter.execute("track(id=1).rack.new(name=\"Split\")"
                                ".rack.set(chain_selector=70)"
                                ".rack.chain_set(key_high=59, key_fade_high=4, selector_low=64,"
                                " selector_fade_low=200, round_robin=true)"));

    const auto& rack = getRack(tracks.getTrack(trackId)->chain.fxChainElements.front());
    CHECK(rack.chainSelector == Approx(70.0f));
    const auto& zones = rack.chains.front().zones;
    CHECK(zones.keyHigh == 59);
    CHECK(zones.keyFadeHigh == 4);
    CHECK(zones.selectorLow == 64);
    CHECK(zones.selectorFadeLow == 63);  // clamped to the selector span
    CHECK_FALSE(zones.roundRobin);
    CHECK(rack.chains.front().variation == 1);
    tracks.clearAllTracks();
}

TEST_CASE("DSL makes a rack multichannel and puts notes on its channels",
          "[dsl][racks][channels][3938]") {
    auto& tracks = TrackManager::getInstance();
    auto& clips = ClipManager::getInstance();
    clips.clearAllClips();
    tracks.clearAllTracks();
    const auto trackId = tracks.createTrack("Keys", TrackType::Media);

    MagdaApiLive api;
    dsl::Interpreter interpreter(api);
    REQUIRE(interpreter.execute("track(id=1).rack.new(name=\"Hands\").rack.chain_new(name=\"B\")"
                                ".rack.chain_set(colour=\"#336699\")"
                                ".rack.set(multichannel=true, live_channel=2)"));
    const auto& rack = getRack(tracks.getTrack(trackId)->chain.fxChainElements.front());
    CHECK(rack.multichannel);
    CHECK(rack.liveChannel == 2);
    CHECK((rack.chains.back().colour & 0xffffffu) == 0x336699u);

    REQUIRE(interpreter.execute("track(id=1).clip.new(bar=1, length_bars=1)"
                                ".notes.add(pitch=C4, beat=0, length=1)"
                                ".notes.add(pitch=E4, beat=0, length=1, channel=2)"));
    const auto clipIds = clips.getClipsOnTrack(trackId);
    REQUIRE(clipIds.size() == 1);
    const auto& notes = clips.getClip(clipIds.front())->midiNotes;
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].rackChannel == 0);
    CHECK(notes[1].rackChannel == 2);

    REQUIRE(interpreter.execute(
        "track(id=1).notes.select(note.channel == 2).notes.set_channel(channel=1)"));
    CHECK(notes[1].rackChannel == 1);
    CHECK(dsl::Interpreter::buildStateSnapshot(api).contains("\"multichannel\""));
    CHECK_FALSE(interpreter.execute("track(id=1).notes.set_channel()"));

    clips.clearAllClips();
    tracks.clearAllTracks();
}
