// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <magda/sdk/lockfree/SidechainTriggerBus.hpp>
#include <memory>

#include "../../magda/daw/core/ModInfo.hpp"
#include "../../magda/daw/core/TrackManager.hpp"

using namespace magda;

// ============================================================================
// Cross-track MIDI Sidechain Tests
// ============================================================================

TEST_CASE("MIDI trigger - cross-track sidechain routes source track MIDI",
          "[sidechain][midi-trigger][cross-track]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    TrackId sourceTrackId = tm.createTrack();
    TrackId destTrackId = tm.createTrack();

    DeviceInfo device;
    device.name = "DestSynth";
    device.sidechain.type = SidechainConfig::Type::MIDI;
    device.sidechain.sourceTrackId = sourceTrackId;
    DeviceId deviceId = tm.addDeviceToTrack(destTrackId, device);

    ChainNodePath devicePath;
    devicePath.trackId = destTrackId;
    devicePath.topLevelDeviceId = deviceId;

    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];

    // Simulate MIDI note-on on source track via bus
    bus.triggerNoteOn(sourceTrackId);

    tm.updateAllMods(0.016, 120.0, false, false, false);

    // Mod on dest track should trigger from source MIDI
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);

    // Cleanup
    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("MIDI trigger - a source's note range filters what restarts the shown modulator",
          "[sidechain][midi-trigger][3757]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    const TrackId sourceTrackId = tm.createTrack();
    const TrackId destTrackId = tm.createTrack();
    DeviceInfo device;
    device.name = "DestSynth";
    device.sidechain.type = SidechainConfig::Type::MIDI;
    device.sidechain.sourceTrackId = sourceTrackId;
    const DeviceId deviceId = tm.addDeviceToTrack(destTrackId, device);
    const auto devicePath = ChainNodePath::topLevelDevice(destTrackId, deviceId);
    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);
    tm.setSidechainNoteRange(deviceId, 36, 36);
    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];

    const auto tick = [&] { tm.updateAllMods(0.016, 120.0, false, false, false); };
    const auto engineNote = [&](int note) {
        bus.triggerNoteOn(sourceTrackId);
        tm.triggerMidiNotesStarted(sourceTrackId,
                                   std::bitset<128>{}.set(static_cast<std::size_t>(note)));
    };

    engineNote(38);
    tm.triggerMidiNoteOn(sourceTrackId, 40);
    tick();
    CHECK(mod.triggerCount == 0);

    engineNote(36);
    tick();
    CHECK(mod.triggerCount == 1);

    tm.triggerMidiNoteOn(sourceTrackId, 36);
    tick();
    CHECK(mod.triggerCount == 2);

    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("MIDI trigger - a note the engine reports restarts the track's own LFO",
          "[sidechain][midi-trigger][3305]") {
    // The path clip and Step Sequencer notes take: the host passes what the
    // engine fed its modifiers to the bus, and the model restarts its copy.
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    const TrackId trackId = tm.createTrack();
    DeviceInfo device;
    device.name = "Synth";
    const DeviceId deviceId = tm.addDeviceToTrack(trackId, device);
    ChainNodePath devicePath;
    devicePath.trackId = trackId;
    devicePath.topLevelDeviceId = deviceId;
    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);
    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];

    tm.updateAllMods(0.016, 120.0, false, false, false);
    REQUIRE_FALSE(mod.running);

    bus.triggerNoteOn(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    CHECK(mod.running);
    CHECK(mod.triggerCount == 1);

    // A second note restarts the cycle it is part-way through.
    for (int tick = 0; tick < 10; ++tick)
        tm.updateAllMods(0.016, 120.0, false, false, false);
    const auto phaseBefore = mod.phase;
    bus.triggerNoteOn(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    CHECK(mod.triggerCount == 2);
    CHECK(mod.phase < phaseBefore);

    // The engine's notes ending, as a transport stop ends a clip's, stops it.
    tm.triggerMidiNotesEnded(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    CHECK_FALSE(mod.running);
    CHECK(mod.value == 0.0f);

    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("MIDI trigger - looping device mod stops on all-notes-off", "[sidechain][midi-trigger]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();

    TrackId trackId = tm.createTrack();
    DeviceInfo device;
    device.name = "Synth";
    DeviceId deviceId = tm.addDeviceToTrack(trackId, device);

    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);
    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];
    mod.rate = 1.0f;

    tm.triggerMidiNoteOn(trackId, 60);
    tm.updateAllMods(0.1, 120.0, false, false, false);
    REQUIRE(mod.running);
    REQUIRE(mod.phase > 0.0f);

    tm.triggerMidiNoteOff(trackId);
    tm.updateAllMods(0.1, 120.0, false, false, false);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.value == Catch::Approx(0.0f));

    const float stoppedPhase = mod.phase;
    tm.updateAllMods(0.25, 120.0, false, false, false);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.phase == Catch::Approx(stoppedPhase));

    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();
}

// ============================================================================
// Rack-level Sidechain Tests
// ============================================================================

TEST_CASE("A rack and the devices in it each hear their own source",
          "[sidechain][midi-trigger][rack]") {
    // The engine reads each scope's own sidechain and nothing else (ModSources.cpp). The audio
    // triggers are the engine's own: tests/engine/test_modifier_readouts.cpp.
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    const bool sourceOnRack = GENERATE(true, false);
    const bool nested = GENERATE(true, false);
    CAPTURE(sourceOnRack, nested);

    const TrackId sourceTrackId = tm.createTrack();
    const TrackId destTrackId = tm.createTrack();
    const auto rackPath = ChainNodePath::rack(destTrackId, tm.addRackToTrack(destTrackId, "Outer"));
    auto* rack = tm.getRackByPath(rackPath);
    REQUIRE(rack != nullptr);
    REQUIRE_FALSE(rack->chains.empty());

    auto* inner = &rack->chains[0].elements;
    if (nested) {
        auto nestedRack = std::make_unique<RackInfo>();
        nestedRack->id = 9001;
        nestedRack->chains.emplace_back();
        nestedRack->chains[0].id = 9002;
        inner->push_back(std::move(nestedRack));
        inner = &getRack(inner->back()).chains[0].elements;
    }
    ModInfo mod(0);
    mod.triggerMode = LFOTriggerMode::MIDI;
    DeviceInfo device;
    device.name = "InnerSynth";
    device.mods.push_back(mod);
    inner->push_back(device);
    rack->mods.push_back(mod);

    auto& innerDevice = getDevice(inner->back());
    auto& withSource = sourceOnRack ? rack->sidechain : innerDevice.sidechain;
    withSource.type = SidechainConfig::Type::MIDI;
    withSource.sourceTrackId = sourceTrackId;

    const auto& rackMod = rack->mods[0];
    const auto& deviceMod = innerDevice.mods[0];
    const auto play = [&](TrackId track) {
        bus.triggerNoteOn(track);
        tm.updateAllMods(0.016, 120.0, false, false, false);
    };

    play(sourceTrackId);
    CHECK(rackMod.triggerCount == (sourceOnRack ? 1 : 0));
    CHECK(deviceMod.triggerCount == (sourceOnRack ? 0 : 1));

    play(destTrackId);
    CHECK(rackMod.triggerCount == 1);
    CHECK(deviceMod.triggerCount == 1);

    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("MIDI trigger - another track's notes ending leaves a looping modulator running",
          "[sidechain][midi-trigger][rack]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();

    const TrackId sourceTrackId = tm.createTrack();
    const TrackId destTrackId = tm.createTrack();
    const auto rackPath = ChainNodePath::rack(destTrackId, tm.addRackToTrack(destTrackId, "Rack"));
    const auto deviceId = tm.addDeviceToTrack(destTrackId, DeviceInfo{});

    ModInfo mod(0);
    mod.triggerMode = LFOTriggerMode::MIDI;
    auto* rack = tm.getRackByPath(rackPath);
    auto* device = tm.getDeviceInChainByPath(ChainNodePath::topLevelDevice(destTrackId, deviceId));
    REQUIRE(rack != nullptr);
    REQUIRE(device != nullptr);
    rack->mods.push_back(mod);
    device->mods.push_back(mod);
    for (auto* sidechain : {&rack->sidechain, &device->sidechain}) {
        sidechain->type = SidechainConfig::Type::MIDI;
        sidechain->sourceTrackId = sourceTrackId;
    }

    tm.triggerMidiNoteOn(sourceTrackId, 60);
    tm.updateAllMods(0.1, 120.0, false, false, false);
    CHECK(rack->mods[0].running);
    CHECK(device->mods[0].running);

    tm.triggerMidiNoteOff(sourceTrackId);
    tm.triggerMidiNotesEnded(sourceTrackId);
    tm.updateAllMods(0.1, 120.0, false, false, false);
    CHECK(rack->mods[0].running);
    CHECK(device->mods[0].running);

    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();
}

TEST_CASE("MIDI trigger - looping rack-level mod stops on all-notes-off",
          "[sidechain][midi-trigger][rack]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();

    TrackId trackId = tm.createTrack();
    RackId rackId = tm.addRackToTrack(trackId, "TestRack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);
    auto* rack = tm.getRackByPath(rackPath);
    REQUIRE(rack != nullptr);

    rack->mods.emplace_back(0);
    rack->mods[0].triggerMode = LFOTriggerMode::MIDI;
    rack->mods[0].rate = 1.0f;

    auto& mod = rack->mods[0];
    tm.triggerMidiNoteOn(trackId, 60);
    tm.updateAllMods(0.1, 120.0, false, false, false);
    REQUIRE(mod.running);
    REQUIRE(mod.phase > 0.0f);

    tm.triggerMidiNoteOff(trackId);
    tm.updateAllMods(0.1, 120.0, false, false, false);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.value == Catch::Approx(0.0f));

    const float stoppedPhase = mod.phase;
    tm.updateAllMods(0.25, 120.0, false, false, false);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.phase == Catch::Approx(stoppedPhase));

    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();
}

// ============================================================================
// One-Shot Mode Tests
// ============================================================================

TEST_CASE("MIDI trigger - one-shot plays through after note-off",
          "[sidechain][midi-trigger][one-shot]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    TrackId trackId = tm.createTrack();
    DeviceInfo device;
    device.name = "Synth";
    DeviceId deviceId = tm.addDeviceToTrack(trackId, device);

    ChainNodePath devicePath;
    devicePath.trackId = trackId;
    devicePath.topLevelDeviceId = deviceId;

    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];
    mod.oneShot = true;
    mod.rate = 2.0f;

    // Note-on triggers
    bus.triggerNoteOn(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);

    // Note-off - one-shot should keep running
    bus.triggerNoteOff(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    REQUIRE(mod.running);  // Still running through one-shot

    // Run to completion
    for (int i = 0; i < 40; ++i)
        tm.updateAllMods(0.016, 120.0, false, false, false);

    REQUIRE(mod.oneShotComplete);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.triggerCount == 1);

    // Cleanup
    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("MIDI trigger - one-shot re-arms and re-triggers on next note-on",
          "[sidechain][midi-trigger][one-shot]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    TrackId trackId = tm.createTrack();
    DeviceInfo device;
    device.name = "Synth";
    DeviceId deviceId = tm.addDeviceToTrack(trackId, device);

    ChainNodePath devicePath;
    devicePath.trackId = trackId;
    devicePath.topLevelDeviceId = deviceId;

    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];
    mod.oneShot = true;
    mod.rate = 10.0f;

    // First note: trigger + complete
    bus.triggerNoteOn(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    for (int i = 0; i < 20; ++i)
        tm.updateAllMods(0.016, 120.0, false, false, false);
    REQUIRE(mod.oneShotComplete);

    // Note-off mid-hold (cycle already done) - does NOT re-arm for MIDI
    bus.triggerNoteOff(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    REQUIRE(mod.oneShotComplete);  // Still complete - MIDI re-arms on next note-on

    // Second note-on: re-arms AND triggers in the same tick
    bus.triggerNoteOn(trackId);
    tm.updateAllMods(0.016, 120.0, false, false, false);
    REQUIRE_FALSE(mod.oneShotComplete);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 2);

    // Cleanup
    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("MIDI trigger - one-shot triggers every note even without note-off between",
          "[sidechain][midi-trigger][one-shot]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    TrackId trackId = tm.createTrack();
    DeviceInfo device;
    device.name = "Synth";
    DeviceId deviceId = tm.addDeviceToTrack(trackId, device);

    ChainNodePath devicePath;
    devicePath.trackId = trackId;
    devicePath.topLevelDeviceId = deviceId;

    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];
    mod.oneShot = true;
    mod.rate = 10.0f;

    // Simulate 3 rapid note-ons with cycle completing between each
    for (int note = 0; note < 3; ++note) {
        bus.triggerNoteOn(trackId);
        tm.updateAllMods(0.016, 120.0, false, false, false);
        REQUIRE(mod.running);

        // Run to completion
        for (int i = 0; i < 20; ++i)
            tm.updateAllMods(0.016, 120.0, false, false, false);
        REQUIRE(mod.oneShotComplete);
    }

    REQUIRE(mod.triggerCount == 3);

    // Cleanup
    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("MIDI trigger - an idle one-shot shows its held end value at the cycle's end",
          "[sidechain][midi-trigger][one-shot]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();

    TrackId trackId = tm.createTrack();
    DeviceInfo device;
    device.name = "Synth";
    DeviceId deviceId = tm.addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);
    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Custom);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];
    CurvePointData start;
    start.phase = 0.0f;
    start.value = 0.0f;
    CurvePointData end;
    end.phase = 1.0f;
    end.value = 1.0f;
    mod.curvePoints = {start, end};
    mod.oneShot = true;
    mod.rate = 1.0f;

    // Before any note the one-shot holds its end value with its phase still at 0 (#3758).
    tm.updateAllMods(0.1, 120.0, false, false, false);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.value == Catch::Approx(1.0f));
    REQUIRE(mod.phase == Catch::Approx(0.0f));
    CHECK(mod.indicatorPhase() == Catch::Approx(1.0f));

    tm.triggerMidiNoteOn(trackId, 60);
    tm.updateAllMods(0.25, 120.0, false, false, false);
    REQUIRE(mod.running);
    CHECK(mod.indicatorPhase() == Catch::Approx(mod.phase));
    CHECK(mod.value == Catch::Approx(mod.phase));

    for (int i = 0; i < 10; ++i)
        tm.updateAllMods(0.1, 120.0, false, false, false);
    REQUIRE_FALSE(mod.running);
    CHECK(mod.indicatorPhase() == Catch::Approx(1.0f));
    CHECK(mod.value == Catch::Approx(1.0f));

    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();
}

TEST_CASE("Audio trigger - the engine alone moves the shown modulator",
          "[sidechain][audio-trigger]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    SidechainTriggerBus::getInstance().clearAll();

    const auto type = GENERATE(ModType::LFO, ModType::Random);
    const auto trackId = tm.createTrack();
    const auto path = ChainNodePath::trackLevel(trackId);
    tm.addMod(path, 0, type, LFOWaveform::Sine);
    const auto& mod = tm.getTrack(trackId)->mods[0];

    // Free running, the model animates it and refuses the engine's reading.
    tm.setModLiveValue(path, 0, type, {.value = 0.25f});
    CHECK(mod.value != 0.25f);

    tm.setModTriggerMode(path, 0, LFOTriggerMode::Audio);
    tm.setModLiveValue(path, 0, type, {.value = 0.25f, .phase = 0.75f, .triggerCount = 3});
    tm.updateAllMods(0.1, 120.0, false, false, false);
    CHECK(mod.value == 0.25f);
    CHECK_FALSE(mod.running);
    if (type == ModType::LFO) {
        CHECK(mod.indicatorPhase() == 0.75f);
        CHECK(mod.triggerCount == 3);
    }

    tm.clearAllTracks();
}
