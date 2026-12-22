// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "EngineSessionScaffold.hpp"
#include "core/TrackManager.hpp"
#include "exec/EngineSession.hpp"
#include "magda/daw/engine/host/ModifierReadouts.hpp"
#include "param/ModBridge.hpp"

// The envelope and follower displays follow the engine, wherever the modifier lives.

using namespace magda;
using magda::daw::engine_host::ModifierReadouts;
using magda::engine::AdsrStage;
using magda::test::ScriptedMidi;
using magda::test::ScriptedMidiSource;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 480;  // 10 ms

/// Plays a steady level, so a follower listening to its track has something to read.
class SteadyDevice final : public magda::engine::EngineDevice {
  public:
    void process(magda::engine::DeviceBlock& block) override {
        block.audio.fill(0.5f);
    }
};

class Factory final : public magda::engine::RuntimeStateFactory {
  public:
    std::unique_ptr<magda::engine::EngineDevice> createDevice(magda::engine::DeviceKey) override {
        return std::make_unique<SteadyDevice>();
    }
    std::unique_ptr<magda::engine::EngineMidiSource> createMidiInput(TrackId) override {
        return std::make_unique<ScriptedMidiSource>(&midi);
    }
    std::vector<magda::engine::ParamKey> valuesToTap() override {
        const auto& model = TrackManager::getInstance();
        readouts.collect(model.getTracks(), *model.getTrack(MASTER_TRACK_ID));
        return readouts.keys();
    }

    ScriptedMidi midi;
    ModifierReadouts readouts;
};

DeviceInfo device(const juce::String& pluginId, DeviceType type) {
    DeviceInfo info;
    info.name = pluginId;
    info.pluginId = pluginId;
    info.format = PluginFormat::Internal;
    info.deviceType = type;
    info.isInstrument = type == DeviceType::Instrument;
    return info;
}

/// One track with a device, a rack holding a device, and a drum grid holding one on a pad.
struct Project {
    Project() {
        model.clearAllTracks();
        trackId = model.createTrack("Track");
        auto* track = model.getTrack(trackId);
        track->recordArmed = true;
        track->inputMonitor = InputMonitorMode::In;
        track->midiInputDevice = "test";

        const auto gridId =
            model.addDeviceToTrack(trackId, device("drumgrid", DeviceType::Instrument));
        const auto gridPath = ChainNodePath::topLevelDevice(trackId, gridId);
        const auto pad = model.ensurePad(gridPath, 0);
        const auto onPad = model.addDeviceToPad(gridPath, pad, device("delay", DeviceType::Effect));

        const auto top = model.addDeviceToTrack(trackId, device("delay", DeviceType::Effect));

        const auto rackId = model.addRackToTrack(trackId);
        const auto rackPath = ChainNodePath::rack(trackId, rackId);
        const auto chainId = model.getRackByPath(rackPath)->chains.front().id;
        const auto inRack = model.addDeviceToChainByPath(
            ChainNodePath::chain(trackId, rackId, chainId), device("delay", DeviceType::Effect));

        scopes = {
            {"track", ChainNodePath::trackLevel(trackId)},
            {"device", ChainNodePath::topLevelDevice(trackId, top)},
            {"rack", rackPath},
            {"device in a rack", ChainNodePath::chainDevice(trackId, rackId, chainId, inRack)},
            {"device on a pad", ChainNodePath::padChain(trackId, gridId, pad).withDevice(onPad)},
        };
    }
    ~Project() {
        model.clearAllTracks();
    }

    void publish() {
        REQUIRE(magda::test::publishProject(session, model.getTracks(),
                                            *model.getTrack(MASTER_TRACK_ID),
                                            {kSampleRate, kBlock, 2})
                    .published);
    }

    /// Render, then copy into the model as the host's metering tick does.
    void render(int blocks = 1) {
        juce::AudioBuffer<float> output(2, kBlock);
        for (int i = 0; i < blocks; ++i)
            session.process(kBlock, output);
        factory.readouts.publish(session, model);
    }

    const ModInfo& mod(const ChainNodePath& path, std::size_t index) const {
        const auto node = std::as_const(model).resolveChainNode(path);
        REQUIRE(node.mods != nullptr);
        REQUIRE(index < node.mods->size());
        return (*node.mods)[index];
    }

    TrackManager& model = TrackManager::getInstance();
    TrackId trackId = INVALID_TRACK_ID;
    std::vector<std::pair<std::string, ChainNodePath>> scopes;
    Factory factory;
    magda::engine::EngineSession session{factory};
};

ModInfo envelopeShape() {
    ModInfo shape;
    shape.envAttackMs = 100.0f;
    shape.envDecayMs = 100.0f;
    shape.envSustain = 0.5f;
    shape.envReleaseMs = 100.0f;
    return shape;
}

constexpr int stageOf(AdsrStage stage) {
    return static_cast<int>(stage);
}

}  // namespace

TEST_CASE("An envelope's display follows the engine in every scope", "[engine][tap][readout]") {
    Project project;
    for (const auto& [name, path] : project.scopes) {
        project.model.addMod(path, 0, ModType::Envelope, LFOWaveform::Sine);
        project.model.setModEnvelope(path, 0, envelopeShape());
    }
    project.publish();

    const auto check = [&project](AdsrStage stage, float value) {
        for (const auto& [name, path] : project.scopes) {
            INFO(name);
            CHECK(project.mod(path, 0).envStage == stageOf(stage));
            CHECK(project.mod(path, 0).value == Catch::Approx(value).margin(0.02));
        }
    };

    project.render();
    check(AdsrStage::Idle, 0.0f);

    project.factory.midi.pending.addEvent(juce::MidiMessage::noteOn(1, 36, 1.0f), 0);
    project.render(5);
    check(AdsrStage::Attack, 0.5f);

    project.render(10);
    check(AdsrStage::Decay, 0.75f);

    project.render(10);
    check(AdsrStage::Sustain, 0.5f);

    project.factory.midi.pending.addEvent(juce::MidiMessage::noteOff(1, 36), 0);
    project.render(5);
    check(AdsrStage::Release, 0.25f);

    project.render(10);
    check(AdsrStage::Idle, 0.0f);
}

TEST_CASE("A follower's display follows the engine in every scope", "[engine][tap][readout]") {
    Project project;
    ModInfo fast;
    fast.followerAttackMs = 1.0f;
    for (const auto& [name, path] : project.scopes) {
        project.model.addMod(path, 0, ModType::Follower, LFOWaveform::Sine);
        project.model.setModFollower(path, 0, fast);
    }
    project.publish();
    project.render(20);

    for (const auto& [name, path] : project.scopes) {
        INFO(name);
        CHECK(project.mod(path, 0).value > 0.1f);
        CHECK(project.mod(path, 0).envStage == 0);
    }
}

TEST_CASE("A modifier the engine no longer runs reads zero", "[engine][tap][readout]") {
    Project project;
    const auto path = project.scopes[1].second;
    project.model.addMod(path, 0, ModType::Envelope, LFOWaveform::Sine);
    project.model.setModEnvelope(path, 0, envelopeShape());
    project.publish();

    project.factory.midi.pending.addEvent(juce::MidiMessage::noteOn(1, 36, 1.0f), 0);
    project.render(5);
    REQUIRE(project.mod(path, 0).envStage == stageOf(AdsrStage::Attack));

    SECTION("switched off") {
        project.model.setModEnabled(path, 0, false);
        project.publish();
        project.render();
        CHECK(project.mod(path, 0).envStage == 0);
        CHECK(project.mod(path, 0).value == 0.0f);
    }

    SECTION("turned into an LFO, whose value is the model's") {
        project.model.setModType(path, 0, ModType::LFO);
        project.model.updateAllMods(0.0);
        const auto value = project.mod(path, 0).value;

        // Before the engine has heard of the change as well as after.
        project.render();
        CHECK(project.mod(path, 0).value == value);
        project.publish();
        project.render();
        CHECK(project.mod(path, 0).value == value);
    }
}

TEST_CASE("A soft note leaves the envelope's display on the shape as drawn",
          "[engine][tap][readout]") {
    Project project;
    const auto path = project.scopes[0].second;
    project.model.addMod(path, 0, ModType::Envelope, LFOWaveform::Sine);
    project.model.setModEnvelope(path, 0, envelopeShape());
    project.model.getTrack(project.trackId)->mods[0].velocityDepth = 1.0f;
    project.publish();

    project.factory.midi.pending.addEvent(juce::MidiMessage::noteOn(1, 36, 0.5f), 0);
    project.render(25);
    CHECK(project.mod(path, 0).envStage == stageOf(AdsrStage::Sustain));
    CHECK(project.mod(path, 0).value == Catch::Approx(0.5f).margin(0.01));
}
