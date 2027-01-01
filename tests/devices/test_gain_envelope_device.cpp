// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../magda/daw/audio/plugins/GainEnvelopePlugin.hpp"
#include "../../magda/daw/audio/plugins/InternalPluginRegistry.hpp"
#include "../../magda/daw/core/TrackManager.hpp"
#include "../../magda/daw/project/serialization/ProjectSerializer.hpp"

using namespace magda;

// ============================================================================
// Gain Envelope (#1591, #3720) - registration + creation-time mod seeding
// ============================================================================

TEST_CASE("Gain Envelope - classification and registry", "[gain-envelope][device]") {
    SECTION("the saved name resolves to the Gain Envelope") {
        REQUIRE(daw::audio::internalPluginHasTag("sidechain", "sidechain"));
        REQUIRE(daw::audio::internalPluginHasTag("SIDECHAIN", "sidechain"));
    }

    SECTION("does not collide with monitor infrastructure registrations") {
        REQUIRE_FALSE(daw::audio::internalPluginHasTag("midisidechainmonitor", "sidechain"));
        REQUIRE_FALSE(daw::audio::internalPluginHasTag("audiosidechainmonitor", "sidechain"));
    }

    SECTION("metadata present") {
        const auto* metadata = daw::audio::findInternalPluginSpec("sidechain");
        REQUIRE(metadata != nullptr);
        REQUIRE(juce::String(metadata->displayName) == "Gain Envelope");
        REQUIRE(juce::String(metadata->browserCategory) == "Dynamics");
    }

    SECTION("registry spec is browsable, effect, with a native device factory") {
        const daw::audio::InternalPluginSpec* spec = nullptr;
        for (const auto* s : daw::audio::getAllInternalPluginSpecs()) {
            if (juce::String(s->pluginId).equalsIgnoreCase("sidechain")) {
                spec = s;
                break;
            }
        }
        REQUIRE(spec != nullptr);
        REQUIRE(daw::audio::internalPluginHasTag(*spec, "sidechain"));
        REQUIRE(spec->showInBrowser);
        REQUIRE_FALSE(spec->isInstrument);
        REQUIRE(spec->createDevice != nullptr);
    }

    SECTION("not an analysis device (keeps macros and mods)") {
        REQUIRE_FALSE(daw::audio::isInternalAnalysisPlugin("sidechain"));
        REQUIRE_FALSE(daw::audio::internalPluginHasTag("sidechain", "midi-generator"));
    }
}

TEST_CASE("Gain Envelope - creation-time mod seeding", "[gain-envelope][device]") {
    const auto path = ChainNodePath::topLevelDevice(3, 42);

    DeviceInfo device;
    device.id = 42;
    device.pluginId = "sidechain";
    device.format = PluginFormat::Internal;

    SECTION("seeds the curve with a full-depth link to gain") {
        TrackManager::seedGainEnvelopeModIfMissing(device, path);

        REQUIRE(device.mods.size() == 1);
        const auto& mod = device.mods[0];
        REQUIRE(mod.type == ModType::LFO);
        REQUIRE(mod.enabled);
        REQUIRE(mod.waveform == LFOWaveform::Custom);
        REQUIRE(mod.curvePreset == CurvePreset::Custom);
        REQUIRE(mod.triggerMode == LFOTriggerMode::MIDI);
        REQUIRE(mod.tempoSync);
        REQUIRE(mod.syncDivision == SyncDivision::Quarter);
        REQUIRE(mod.oneShot);

        REQUIRE(mod.invertOutput);
        REQUIRE(mod.curvePoints.size() == 2);
        REQUIRE(mod.curvePoints.front().phase == Catch::Approx(0.0f));
        REQUIRE(mod.curvePoints.front().value == Catch::Approx(0.0f));
        REQUIRE(mod.curvePoints.back().phase == Catch::Approx(1.0f));
        REQUIRE(mod.curvePoints.back().value == Catch::Approx(1.0f));
        REQUIRE(mod.sampleAccurate);
        REQUIRE(mod.playsThrough);

        REQUIRE(mod.links.size() == 1);
        const auto& link = mod.links[0];
        REQUIRE(link.enabled);
        REQUIRE_FALSE(link.bipolar);
        REQUIRE(link.amount == Catch::Approx(-1.0f));
        const auto expected =
            ControlTarget::pluginParam(path, daw::audio::GainEnvelopePlugin::kGainParamIndex);
        REQUIRE(link.target == expected);
    }

    SECTION("does not reseed when mods already exist (duplication keeps the curve)") {
        TrackManager::seedGainEnvelopeModIfMissing(device, path);
        device.mods[0].curvePoints[0].value = 0.5f;

        TrackManager::seedGainEnvelopeModIfMissing(device, path);
        REQUIRE(device.mods.size() == 1);
        REQUIRE(device.mods[0].curvePoints[0].value == Catch::Approx(0.5f));
    }

    SECTION("ignores other devices") {
        DeviceInfo other;
        other.id = 7;
        other.pluginId = "reverb";
        TrackManager::seedGainEnvelopeModIfMissing(other, ChainNodePath::topLevelDevice(3, 7));
        REQUIRE(other.mods.empty());
    }
}

TEST_CASE("Gain Envelope - supported locations", "[gain-envelope][device]") {
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();

    DeviceInfo device;
    device.pluginId = "sidechain";
    device.name = "Sidechain";
    device.format = PluginFormat::Internal;

    SECTION("master track seeds modifiers and retains its sidechain source") {
        const auto sourceTrack = tm.createTrack("SC source");
        REQUIRE(sourceTrack != INVALID_TRACK_ID);

        const auto appendedId = tm.addDeviceToTrack(MASTER_TRACK_ID, device);
        const auto insertedId = tm.addDeviceToTrack(MASTER_TRACK_ID, device, 0);
        REQUIRE(appendedId != INVALID_DEVICE_ID);
        REQUIRE(insertedId != INVALID_DEVICE_ID);

        const auto appendedPath = ChainNodePath::topLevelDevice(MASTER_TRACK_ID, appendedId);
        const auto insertedPath = ChainNodePath::topLevelDevice(MASTER_TRACK_ID, insertedId);
        const auto* appended = tm.getDeviceInChainByPath(appendedPath);
        const auto* inserted = tm.getDeviceInChainByPath(insertedPath);
        REQUIRE(appended != nullptr);
        REQUIRE(inserted != nullptr);
        REQUIRE(appended->mods.size() == 1);
        REQUIRE(inserted->mods.size() == 1);
        REQUIRE(appended->mods.front().links.front().target ==
                ControlTarget::pluginParam(appendedPath,
                                           daw::audio::GainEnvelopePlugin::kGainParamIndex));

        tm.setSidechainSource(appendedId, sourceTrack, SidechainConfig::Type::MIDI);
        appended = tm.getDeviceInChainByPath(appendedPath);
        REQUIRE(appended->sidechain.sourceTrackId == sourceTrack);
        REQUIRE(appended->sidechain.type == SidechainConfig::Type::MIDI);

        tm.clearAllTracks();
    }

    SECTION("post-fader FX: device mods only sync for main-chain devices") {
        const auto trackId = tm.createTrack("SC Guard Test");
        REQUIRE(trackId != INVALID_TRACK_ID);
        REQUIRE(tm.addDeviceToPostFx(trackId, device) == INVALID_DEVICE_ID);

        // Sanity: the main chain still accepts and seeds it.
        const auto deviceId = tm.addDeviceToTrack(trackId, device);
        REQUIRE(deviceId != INVALID_DEVICE_ID);
        const auto* added =
            tm.getDeviceInChainByPath(ChainNodePath::topLevelDevice(trackId, deviceId));
        REQUIRE(added != nullptr);
        REQUIRE(added->mods.size() == 1);

        tm.deleteTrack(trackId);
    }
}

TEST_CASE("Gain Envelope - state survives a serialization round-trip",
          "[gain-envelope][device][serialization]") {
    const auto path = ChainNodePath::topLevelDevice(3, 42);

    DeviceInfo device;
    device.id = 42;
    device.pluginId = "sidechain";
    device.format = PluginFormat::Internal;
    TrackManager::seedGainEnvelopeModIfMissing(device, path);
    device.sidechain.type = SidechainConfig::Type::MIDI;
    device.sidechain.sourceTrackId = 7;

    auto json = ProjectSerializer::serializeDeviceInfo(device);
    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));

    // The MIDI source routing must come back so the header sidechain button
    // re-engages and the monitor is re-inserted on the source track.
    REQUIRE(loaded.sidechain.isActive());
    REQUIRE(loaded.sidechain.type == SidechainConfig::Type::MIDI);
    REQUIRE(loaded.sidechain.sourceTrackId == 7);

    REQUIRE(loaded.mods.size() == 1);
    const auto& mod = loaded.mods[0];
    REQUIRE(mod.invertOutput);
    REQUIRE(mod.oneShot);
    REQUIRE(mod.triggerMode == LFOTriggerMode::MIDI);
    REQUIRE(mod.tempoSync);
    REQUIRE(mod.curvePoints.size() == 2);
    REQUIRE(mod.sampleAccurate);
    REQUIRE(mod.links.size() == 1);
    REQUIRE(mod.links[0].amount == Catch::Approx(-1.0f));
    REQUIRE(mod.links[0].target ==
            ControlTarget::pluginParam(path, daw::audio::GainEnvelopePlugin::kGainParamIndex));
}

TEST_CASE("Gain Envelope - an old Sidechain loads with its own curve",
          "[gain-envelope][device][serialization]") {
    const auto path = ChainNodePath::topLevelDevice(3, 42);
    DeviceInfo old;
    old.id = 42;
    old.pluginId = "sidechain";
    old.name = "Sidechain";
    old.format = PluginFormat::Internal;
    ModInfo mod(0);
    mod.waveform = LFOWaveform::Custom;
    mod.invertOutput = true;
    mod.oneShot = true;
    mod.triggerMode = LFOTriggerMode::MIDI;
    mod.curvePoints = {{0.0f, 0.1f, 1.0f}, {0.4f, 0.8f}, {1.0f, 1.0f}};
    mod.addLink(ControlTarget::pluginParam(path, 0), -0.7f);
    old.mods = {mod};

    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(old),
                                                     loaded));
    CHECK(loaded.name == "Gain Envelope");
    REQUIRE(loaded.mods.size() == 1);
    const auto& now = loaded.mods[0];
    CHECK(now.curvePoints == mod.curvePoints);
    REQUIRE(now.links.size() == 1);
    CHECK(now.links[0].amount == Catch::Approx(-0.7f));
    // Its triggers keep the timing they had.
    CHECK_FALSE(now.sampleAccurate);
    CHECK_FALSE(now.playsThrough);
}
