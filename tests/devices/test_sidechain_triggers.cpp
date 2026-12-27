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
// Audio Trigger Gate Logic Tests (unit-level, exercised via updateAllMods)
// ============================================================================

// Helper: create a track with a device that has an Audio-triggered mod
struct AudioTriggerFixture {
    TrackManager& tm;
    TrackId trackId;
    DeviceId deviceId;
    ChainNodePath devicePath;

    AudioTriggerFixture() : tm(TrackManager::getInstance()) {
        tm.clearAllTracks();
        SidechainTriggerBus::getInstance().clearAll();

        trackId = tm.createTrack();
        DeviceInfo device;
        device.name = "TestSynth";
        deviceId = tm.addDeviceToTrack(trackId, device);

        devicePath.trackId = trackId;
        devicePath.topLevelDeviceId = deviceId;

        // Add a mod and set it to Audio trigger mode
        tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
        tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::Audio);
    }

    ~AudioTriggerFixture() {
        tm.clearAllTracks();
        SidechainTriggerBus::getInstance().clearAll();
    }

    ModInfo& getMod() {
        auto* dev = tm.getDeviceInChainByPath(devicePath);
        return dev->mods[0];
    }

    void tick(double dt = 0.016) {
        tm.updateAllMods(dt, 120.0, false, false, false);
    }

    void setPeak(float peak) {
        SidechainTriggerBus::getInstance().setAudioPeakLevel(trackId, peak);
    }
};

TEST_CASE("Audio trigger - gate opens on peak above threshold", "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;

    // No audio - mod should not trigger
    f.setPeak(0.0f);
    f.tick();
    auto& mod = f.getMod();
    REQUIRE_FALSE(mod.audioGateOpen);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.triggerCount == 0);

    // Peak above threshold (0.1) - should trigger
    f.setPeak(0.5f);
    f.tick();
    REQUIRE(mod.audioGateOpen);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);
}

TEST_CASE("Audio trigger - gate closes when peak drops below threshold",
          "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;

    // Open the gate
    f.setPeak(0.5f);
    f.tick();
    REQUIRE(f.getMod().audioGateOpen);

    // Drop below threshold
    f.setPeak(0.05f);
    f.tick();
    REQUIRE_FALSE(f.getMod().audioGateOpen);
    REQUIRE_FALSE(f.getMod().running);
}

TEST_CASE("Audio trigger - re-triggers on next transient", "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;

    // First transient
    f.setPeak(0.8f);
    f.tick();
    REQUIRE(f.getMod().triggerCount == 1);

    // Silence between hits
    f.setPeak(0.02f);
    f.tick();
    REQUIRE_FALSE(f.getMod().audioGateOpen);

    // Second transient
    f.setPeak(0.6f);
    f.tick();
    REQUIRE(f.getMod().triggerCount == 2);
    REQUIRE(f.getMod().running);
}

TEST_CASE("Audio trigger - does not re-trigger while gate is still open",
          "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;

    // Open gate
    f.setPeak(0.5f);
    f.tick();
    REQUIRE(f.getMod().triggerCount == 1);

    // Still above threshold - should NOT re-trigger
    f.setPeak(0.3f);
    f.tick();
    REQUIRE(f.getMod().triggerCount == 1);
    REQUIRE(f.getMod().audioGateOpen);

    // Still above threshold
    f.setPeak(0.15f);
    f.tick();
    REQUIRE(f.getMod().triggerCount == 1);
}

TEST_CASE("Audio trigger - peak exactly at threshold does not trigger",
          "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;

    f.setPeak(0.1f);  // Exactly at threshold - not above
    f.tick();
    REQUIRE_FALSE(f.getMod().audioGateOpen);
    REQUIRE(f.getMod().triggerCount == 0);
}

TEST_CASE("Audio trigger - envelope follower tracks peak", "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;

    // Set fast attack so envelope rises quickly
    f.getMod().audioAttackMs = 1.0f;
    f.getMod().audioReleaseMs = 100.0f;

    f.setPeak(0.0f);
    f.tick();
    REQUIRE(f.getMod().audioEnvLevel == Catch::Approx(0.0f));

    // Sudden peak - envelope should rise toward it
    f.setPeak(0.8f);
    f.tick(0.016);
    REQUIRE(f.getMod().audioEnvLevel > 0.0f);

    // After several ticks with high peak, envelope should be close to peak
    for (int i = 0; i < 20; ++i)
        f.tick(0.016);
    REQUIRE(f.getMod().audioEnvLevel > 0.5f);

    // Drop to silence - envelope decays slowly
    f.setPeak(0.0f);
    f.tick(0.016);
    float afterOneTick = f.getMod().audioEnvLevel;
    REQUIRE(afterOneTick > 0.0f);  // Still elevated

    for (int i = 0; i < 100; ++i)
        f.tick(0.016);
    REQUIRE(f.getMod().audioEnvLevel < afterOneTick);  // Has decayed
}

TEST_CASE("Audio trigger - mod value is zero when not running", "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;

    f.setPeak(0.0f);
    f.tick();
    REQUIRE(f.getMod().value == Catch::Approx(0.0f));
}

TEST_CASE("Audio trigger - mod advances phase when running", "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;
    f.getMod().rate = 1.0f;  // 1 Hz

    f.setPeak(0.5f);
    f.tick(0.016);  // Trigger
    REQUIRE(f.getMod().running);

    // Keep gate open and tick - phase should advance
    f.tick(0.1);
    REQUIRE(f.getMod().phase > 0.0f);
}

// ============================================================================
// Cross-track Audio Sidechain Tests
// ============================================================================

TEST_CASE("Audio trigger - cross-track sidechain routes source track peak",
          "[sidechain][audio-trigger][cross-track]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    // Track A (source) - has audio, no mods
    TrackId sourceTrackId = tm.createTrack();

    // Track B (destination) - has device with mod, sidechained from Track A
    TrackId destTrackId = tm.createTrack();
    DeviceInfo device;
    device.name = "DestSynth";
    device.sidechain.type = SidechainConfig::Type::Audio;
    device.sidechain.sourceTrackId = sourceTrackId;
    DeviceId deviceId = tm.addDeviceToTrack(destTrackId, device);

    ChainNodePath devicePath;
    devicePath.trackId = destTrackId;
    devicePath.topLevelDeviceId = deviceId;

    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::Audio);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];

    // Source track has loud audio, dest track has silence
    bus.setAudioPeakLevel(sourceTrackId, 0.8f);
    bus.setAudioPeakLevel(destTrackId, 0.0f);

    tm.updateAllMods(0.016, 120.0, false, false, false);

    // Mod on dest track should trigger from source track's peak
    REQUIRE(mod.audioGateOpen);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);

    // Cleanup
    tm.clearAllTracks();
    bus.clearAll();
}

TEST_CASE("Audio trigger - cross-track sidechain does not trigger on dest track's own audio",
          "[sidechain][audio-trigger][cross-track]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    TrackId sourceTrackId = tm.createTrack();
    TrackId destTrackId = tm.createTrack();

    DeviceInfo device;
    device.name = "DestSynth";
    device.sidechain.type = SidechainConfig::Type::Audio;
    device.sidechain.sourceTrackId = sourceTrackId;
    DeviceId deviceId = tm.addDeviceToTrack(destTrackId, device);

    ChainNodePath devicePath;
    devicePath.trackId = destTrackId;
    devicePath.topLevelDeviceId = deviceId;

    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::Audio);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];

    // Source track is silent, dest track is loud
    bus.setAudioPeakLevel(sourceTrackId, 0.0f);
    bus.setAudioPeakLevel(destTrackId, 0.9f);

    tm.updateAllMods(0.016, 120.0, false, false, false);

    // Should NOT trigger - source is silent
    REQUIRE_FALSE(mod.audioGateOpen);
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.triggerCount == 0);

    // Cleanup
    tm.clearAllTracks();
    bus.clearAll();
}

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
          "[sidechain][midi-trigger][audio-trigger][rack]") {
    // The engine reads each scope's own sidechain and nothing else (ModSources.cpp).
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    const auto mode = GENERATE(LFOTriggerMode::MIDI, LFOTriggerMode::Audio);
    const bool sourceOnRack = GENERATE(true, false);
    const bool nested = GENERATE(true, false);
    const bool audio = mode == LFOTriggerMode::Audio;
    CAPTURE(audio, sourceOnRack, nested);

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
    mod.triggerMode = mode;
    DeviceInfo device;
    device.name = "InnerSynth";
    device.mods.push_back(mod);
    inner->push_back(device);
    rack->mods.push_back(mod);

    auto& innerDevice = getDevice(inner->back());
    auto& withSource = sourceOnRack ? rack->sidechain : innerDevice.sidechain;
    withSource.type = audio ? SidechainConfig::Type::Audio : SidechainConfig::Type::MIDI;
    withSource.sourceTrackId = sourceTrackId;

    const auto& rackMod = rack->mods[0];
    const auto& deviceMod = innerDevice.mods[0];
    const auto play = [&](TrackId track) {
        bus.setAudioPeakLevel(sourceTrackId, audio && track == sourceTrackId ? 0.7f : 0.0f);
        bus.setAudioPeakLevel(destTrackId, audio && track == destTrackId ? 0.7f : 0.0f);
        if (!audio)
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
// Self-track Audio Trigger Tests
// ============================================================================

TEST_CASE("Audio trigger - self-track trigger uses own peak", "[sidechain][audio-trigger]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    auto& bus = SidechainTriggerBus::getInstance();
    bus.clearAll();

    TrackId trackId = tm.createTrack();
    DeviceInfo device;
    device.name = "Synth";
    // No sidechain config - uses own track audio
    DeviceId deviceId = tm.addDeviceToTrack(trackId, device);

    ChainNodePath devicePath;
    devicePath.trackId = trackId;
    devicePath.topLevelDeviceId = deviceId;

    tm.addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);
    tm.setModTriggerMode(devicePath, 0, LFOTriggerMode::Audio);

    auto& mod = tm.getDeviceInChainByPath(devicePath)->mods[0];

    bus.setAudioPeakLevel(trackId, 0.6f);
    tm.updateAllMods(0.016, 120.0, false, false, false);

    REQUIRE(mod.audioGateOpen);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);

    // Cleanup
    tm.clearAllTracks();
    bus.clearAll();
}

// ============================================================================
// Simulated Drum Pattern Tests
// ============================================================================

// ============================================================================
// One-Shot Mode Tests
// ============================================================================

TEST_CASE("Audio trigger - one-shot plays through once and stops",
          "[sidechain][audio-trigger][one-shot]") {
    AudioTriggerFixture f;
    auto& mod = f.getMod();
    mod.oneShot = true;
    mod.rate = 2.0f;  // 2 Hz - completes in 0.5s

    // Trigger with audio
    f.setPeak(0.5f);
    f.tick(0.016);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);

    // Advance until phase completes (0.5s at 2Hz)
    for (int i = 0; i < 40; ++i)
        f.tick(0.016);  // ~640ms total

    REQUIRE(mod.phase == Catch::Approx(1.0f));
    REQUIRE_FALSE(mod.running);
    REQUIRE(mod.oneShotComplete);
}

TEST_CASE("Audio trigger - one-shot does not retrigger while gate is still open",
          "[sidechain][audio-trigger][one-shot]") {
    AudioTriggerFixture f;
    auto& mod = f.getMod();
    mod.oneShot = true;
    mod.rate = 10.0f;  // Fast - completes in 0.1s

    // Trigger
    f.setPeak(0.5f);
    f.tick(0.016);
    REQUIRE(mod.triggerCount == 1);

    // Run to completion while gate stays open
    for (int i = 0; i < 20; ++i)
        f.tick(0.016);

    REQUIRE(mod.oneShotComplete);
    REQUIRE(mod.triggerCount == 1);  // No re-trigger

    // Even more ticks with gate still open - still no re-trigger
    f.setPeak(0.8f);
    f.tick(0.016);
    REQUIRE(mod.triggerCount == 1);
    REQUIRE_FALSE(mod.running);
}

TEST_CASE("Audio trigger - one-shot re-arms after gate closes and re-opens",
          "[sidechain][audio-trigger][one-shot]") {
    AudioTriggerFixture f;
    auto& mod = f.getMod();
    mod.oneShot = true;
    mod.rate = 10.0f;

    // First trigger + complete
    f.setPeak(0.5f);
    f.tick(0.016);
    for (int i = 0; i < 20; ++i)
        f.tick(0.016);
    REQUIRE(mod.oneShotComplete);
    REQUIRE(mod.triggerCount == 1);

    // Gate closes (silence) - re-arms
    f.setPeak(0.02f);
    f.tick(0.016);
    REQUIRE_FALSE(mod.audioGateOpen);
    REQUIRE_FALSE(mod.oneShotComplete);

    // Second transient - should trigger again
    f.setPeak(0.6f);
    f.tick(0.016);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 2);
    REQUIRE(mod.phase < 0.5f);
}

TEST_CASE("Audio trigger - one-shot does not retrigger when gate bounces mid-cycle",
          "[sidechain][audio-trigger][one-shot]") {
    AudioTriggerFixture f;
    auto& mod = f.getMod();
    mod.oneShot = true;
    mod.rate = 1.0f;  // Slow - 1s cycle

    // Initial trigger
    f.setPeak(0.5f);
    f.tick(0.016);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);
    float phaseAfterTrigger = mod.phase;

    // Advance a bit
    f.tick(0.016);
    f.tick(0.016);
    float phaseMidCycle = mod.phase;
    REQUIRE(phaseMidCycle > phaseAfterTrigger);

    // Gate bounces: audio drops below threshold then comes back
    f.setPeak(0.02f);
    f.tick(0.016);  // Gate closes
    REQUIRE_FALSE(mod.audioGateOpen);
    REQUIRE(mod.running);  // Still running (one-shot)

    f.setPeak(0.6f);
    f.tick(0.016);  // Gate re-opens - should NOT retrigger
    REQUIRE(mod.audioGateOpen);
    REQUIRE(mod.running);
    REQUIRE(mod.triggerCount == 1);      // No retrigger!
    REQUIRE(mod.phase > phaseMidCycle);  // Phase kept advancing, not reset
}

TEST_CASE("Audio trigger - one-shot continues running after gate closes mid-cycle",
          "[sidechain][audio-trigger][one-shot]") {
    AudioTriggerFixture f;
    auto& mod = f.getMod();
    mod.oneShot = true;
    mod.rate = 2.0f;  // Slow - 0.5s cycle

    // Trigger
    f.setPeak(0.5f);
    f.tick(0.016);
    REQUIRE(mod.running);

    // Gate closes mid-cycle - one-shot should keep running
    f.setPeak(0.02f);
    f.tick(0.016);
    REQUIRE_FALSE(mod.audioGateOpen);
    REQUIRE(mod.running);       // Still running! One-shot plays through
    REQUIRE(mod.phase < 1.0f);  // Not finished yet
}

TEST_CASE("Audio trigger - one-shot drum pattern triggers once per hit",
          "[sidechain][audio-trigger][one-shot][pattern]") {
    AudioTriggerFixture f;
    auto& mod = f.getMod();
    mod.oneShot = true;
    mod.rate = 4.0f;  // Fast enough to complete between hits

    // Simulate 4 kicks at 120 BPM (500ms apart)
    constexpr int ticksPerBeat = 31;
    constexpr int numBeats = 4;

    for (int beat = 0; beat < numBeats; ++beat) {
        // Kick transient
        f.setPeak(0.8f);
        f.tick(0.016);

        // Tail and silence
        for (int t = 1; t < ticksPerBeat; ++t) {
            float level = (t < 3) ? 0.15f : 0.02f;
            f.setPeak(level);
            f.tick(0.016);
        }
    }

    // Each kick triggers one cycle (gate closes between hits, re-arming)
    REQUIRE(mod.triggerCount == 4);
}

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

TEST_CASE("Audio trigger - looping mode still re-triggers normally (no one-shot flag)",
          "[sidechain][audio-trigger]") {
    AudioTriggerFixture f;
    auto& mod = f.getMod();
    mod.oneShot = false;  // Explicitly looping
    mod.rate = 10.0f;

    // Trigger
    f.setPeak(0.5f);
    f.tick(0.016);
    REQUIRE(mod.running);

    // Run past one full cycle - phase should wrap, not clamp
    for (int i = 0; i < 20; ++i)
        f.tick(0.016);
    REQUIRE(mod.phase < 1.0f);  // Wrapped around
    REQUIRE(mod.running);       // Still running
    REQUIRE_FALSE(mod.oneShotComplete);
}

// ============================================================================
// Simulated Drum Pattern Tests
// ============================================================================

TEST_CASE("Audio trigger - simulated 4/4 kick pattern triggers on every beat",
          "[sidechain][audio-trigger][pattern]") {
    AudioTriggerFixture f;
    f.getMod().rate = 1.0f;

    // Simulate 4 kicks at 120 BPM (500ms apart)
    // Each tick is ~16ms, so ~31 ticks per beat
    int triggers = 0;
    constexpr int ticksPerBeat = 31;
    constexpr int numBeats = 4;

    for (int beat = 0; beat < numBeats; ++beat) {
        // Kick transient (1 tick of high level)
        f.setPeak(0.8f);
        f.tick(0.016);

        // Count trigger
        if (f.getMod().triggered)
            triggers++;

        // Tail and silence (~30 ticks)
        for (int t = 1; t < ticksPerBeat; ++t) {
            // Kick tail decays, then silence
            float level = (t < 3) ? 0.15f : 0.02f;
            f.setPeak(level);
            f.tick(0.016);
        }
    }

    REQUIRE(triggers == 4);
    REQUIRE(f.getMod().triggerCount == 4);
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
