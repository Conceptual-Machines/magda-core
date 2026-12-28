// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "EngineSessionScaffold.hpp"
#include "core/ModulatorEngine.hpp"
#include "core/TrackManager.hpp"
#include "exec/EngineSession.hpp"
#include "magda/daw/engine/host/ModifierReadouts.hpp"
#include "param/ModBridge.hpp"

// The displays of the modifiers only the engine can place follow it, wherever the modifier lives.

using namespace magda;
using magda::daw::engine_host::ModifierReadouts;
using magda::engine::AdsrStage;
using magda::test::ScriptedMidi;
using magda::test::ScriptedMidiSource;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 480;  // 10 ms

/// Plays the test's level, so a modifier listening to its track has something to read.
class SteadyDevice final : public magda::engine::EngineDevice {
  public:
    explicit SteadyDevice(const float& level) : level_(level) {}

    void process(magda::engine::DeviceBlock& block) override {
        block.audio.fill(level_);
    }

  private:
    const float& level_;
};

class Factory final : public magda::engine::RuntimeStateFactory {
  public:
    std::unique_ptr<magda::engine::EngineDevice> createDevice(
        magda::engine::DeviceKey key) override {
        return std::make_unique<SteadyDevice>(key.deviceId == otherDevice ? otherLevel : level);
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
    float level = 0.5f;
    /// A device that plays a level of its own.
    DeviceId otherDevice = INVALID_DEVICE_ID;
    float otherLevel = 0.0f;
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

    /// One block at a time with the model's own tick between, as the app interleaves them.
    void renderWithModelTicks(int blocks) {
        for (int i = 0; i < blocks; ++i) {
            render();
            model.updateAllMods(0.01);
        }
    }

    /// The scopes above, and the master track with a device on it.
    std::vector<std::pair<std::string, ChainNodePath>> scopesAndMaster() {
        auto all = scopes;
        const auto id =
            model.addDeviceToTrack(MASTER_TRACK_ID, device("delay", DeviceType::Effect));
        all.emplace_back("master", ChainNodePath::trackLevel(MASTER_TRACK_ID));
        all.emplace_back("device on the master",
                         ChainNodePath::topLevelDevice(MASTER_TRACK_ID, id));
        return all;
    }

    void addAudioTriggered(const ChainNodePath& path, ModType type) {
        model.addMod(path, 0, type, LFOWaveform::Saw);
        model.setModTriggerMode(path, 0, LFOTriggerMode::Audio);
        model.setModTapPoint(path, 0, ModTapPoint::PostFader);
        model.setModRate(path, 0, 1.0f);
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

TEST_CASE("An audio-triggered LFO's display follows the engine in every scope",
          "[engine][tap][readout][sidechain]") {
    Project project;
    const auto scopes = project.scopesAndMaster();
    for (const auto& [name, path] : scopes)
        project.addAudioTriggered(path, ModType::LFO);
    project.publish();

    project.factory.level = 0.0f;
    project.renderWithModelTicks(5);
    std::vector<std::uint32_t> before;
    for (const auto& [name, path] : scopes) {
        INFO(name);
        CHECK(project.mod(path, 0).value == 0.0f);
        before.push_back(project.mod(path, 0).triggerCount);
    }

    // 10 ms blocks at 1 Hz: the trigger lands a block late, and one block of zero follows it.
    project.factory.level = 0.5f;
    project.renderWithModelTicks(30);
    for (std::size_t i = 0; i < scopes.size(); ++i) {
        INFO(scopes[i].first);
        const auto& mod = project.mod(scopes[i].second, 0);
        CHECK(mod.triggerCount == before[i] + 1);
        CHECK(mod.indicatorPhase() == Catch::Approx(0.28f).margin(0.021));
        CHECK(mod.value ==
              Catch::Approx(ModulatorEngine::generateWaveformForMod(mod, mod.indicatorPhase()))
                  .margin(0.001));
    }

    // The level under the threshold shuts the gate.
    project.factory.level = 0.0f;
    project.renderWithModelTicks(30);
    for (const auto& [name, path] : scopes) {
        INFO(name);
        CHECK(project.mod(path, 0).value == 0.0f);
    }

    project.factory.level = 0.5f;
    project.renderWithModelTicks(5);
    for (std::size_t i = 0; i < scopes.size(); ++i) {
        INFO(scopes[i].first);
        CHECK(project.mod(scopes[i].second, 0).triggerCount == before[i] + 2);
    }
}

TEST_CASE("An audio-triggered random modulator's display follows the engine in every scope",
          "[engine][tap][readout][sidechain]") {
    Project project;
    const auto scopes = project.scopesAndMaster();
    for (const auto& [name, path] : scopes)
        project.addAudioTriggered(path, ModType::Random);
    project.publish();
    project.renderWithModelTicks(20);

    for (const auto& [name, path] : scopes) {
        INFO(name);
        const auto key = magda::engine::modifierKeyFor(ControlTarget::modParam(path, 0, 0));
        REQUIRE(key.has_value());
        const auto* tap = project.session.valueTap(*key);
        REQUIRE(tap != nullptr);
        CHECK(project.mod(path, 0).value > 0.0f);
        CHECK(project.mod(path, 0).value == tap->value());
    }
}

TEST_CASE("A rack and the devices in it each show their own audio source",
          "[engine][tap][readout][sidechain][rack]") {
    const bool sourceOnRack = GENERATE(true, false);
    const bool nested = GENERATE(true, false);
    CAPTURE(sourceOnRack, nested);

    Project project;
    auto& model = project.model;
    const auto listener = model.createTrack("Listener");
    const auto rackPath = ChainNodePath::rack(listener, model.addRackToTrack(listener));
    auto innerRack = rackPath;
    if (nested) {
        const auto chain = rackPath.withChain(model.getRackByPath(rackPath)->chains.front().id);
        innerRack = chain.withRack(model.addRackToChainByPath(chain));
    }
    const auto chain = innerRack.withChain(model.getRackByPath(innerRack)->chains.front().id);
    const auto devicePath =
        chain.withDevice(model.addDeviceToChainByPath(chain, device("delay", DeviceType::Effect)));

    // Last on the track, so its level is the one the track's own triggers hear.
    project.factory.otherDevice =
        model.addDeviceToTrack(listener, device("delay", DeviceType::Effect));

    REQUIRE(model.setSidechainConfigByPath(
        sourceOnRack ? rackPath : devicePath,
        {.type = SidechainConfig::Type::Audio, .sourceTrackId = project.trackId}));
    project.addAudioTriggered(rackPath, ModType::LFO);
    project.addAudioTriggered(devicePath, ModType::LFO);
    project.factory.level = 0.0f;
    project.publish();
    project.renderWithModelTicks(5);

    const auto& rackMod = project.mod(rackPath, 0);
    const auto& deviceMod = project.mod(devicePath, 0);
    const auto rackBefore = rackMod.triggerCount;
    const auto deviceBefore = deviceMod.triggerCount;

    project.factory.level = 0.5f;
    project.renderWithModelTicks(20);
    CHECK(rackMod.triggerCount == rackBefore + (sourceOnRack ? 1 : 0));
    CHECK(deviceMod.triggerCount == deviceBefore + (sourceOnRack ? 0 : 1));
    CHECK((rackMod.value > 0.0f) == sourceOnRack);
    CHECK((deviceMod.value > 0.0f) == !sourceOnRack);

    project.factory.otherLevel = 0.5f;
    project.renderWithModelTicks(20);
    CHECK(rackMod.triggerCount == rackBefore + 1);
    CHECK(deviceMod.triggerCount == deviceBefore + 1);
}

TEST_CASE("An audio-triggered one-shot shows the level it was drawn at",
          "[engine][tap][readout][sidechain]") {
    Project project;
    const auto path = project.scopes[1].second;
    project.addAudioTriggered(path, ModType::LFO);
    project.model.setModRate(path, 0, 10.0f);
    auto& mod = project.model.getDeviceInChainByPath(path)->mods[0];
    mod.oneShot = true;

    SECTION("held at the end of its cycle") {
        project.publish();
        project.renderWithModelTicks(30);
        CHECK(mod.indicatorPhase() == 1.0f);
        CHECK(mod.value == Catch::Approx(ModulatorEngine::generateOneShotEndValue(mod)));
    }

    SECTION("as a level, which is full while nothing triggers it") {
        mod.invertOutput = true;
        mod.velocityDepth = 1.0f;
        project.factory.level = 0.0f;
        project.publish();
        project.renderWithModelTicks(5);
        CHECK(mod.value == 1.0f);

        project.factory.level = 0.5f;
        project.renderWithModelTicks(6);
        CHECK(mod.indicatorPhase() < 1.0f);
        CHECK(mod.value ==
              Catch::Approx(ModulatorEngine::generateWaveformForMod(mod, mod.indicatorPhase()))
                  .margin(0.001));
    }
}

TEST_CASE("A modulator switched to the Audio trigger shows the engine without a new plan",
          "[engine][tap][readout][sidechain]") {
    Project project;
    const auto path = project.scopes[1].second;
    project.addAudioTriggered(path, ModType::LFO);
    project.model.setModTriggerMode(path, 0, LFOTriggerMode::Free);
    project.publish();

    // Free is the model's: a tick of nothing moves it and a render leaves it.
    project.model.updateAllMods(0.25);
    const auto value = project.mod(path, 0).value;
    project.render(3);
    CHECK(project.mod(path, 0).value == value);

    const auto keys = project.factory.readouts.keys();
    project.model.setModTriggerMode(path, 0, LFOTriggerMode::Audio);
    project.factory.valuesToTap();
    CHECK_FALSE(keys.empty());
    CHECK(project.factory.readouts.keys() == keys);
}
