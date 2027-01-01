// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <map>
#include <memory>
#include <vector>

#include "EngineSessionScaffold.hpp"
#include "core/ArticulationModulator.hpp"
#include "core/RackInfo.hpp"
#include "core/StateSelectMessage.hpp"
#include "exec/EngineSession.hpp"

// An Articulations modulator played through a session: its keys set its links' values, and
// nothing on the track hears them (#3922).

using namespace magda;
namespace am = magda::articulation_modulator;
using magda::test::makeMaster;
using magda::test::makeTrack;
using magda::test::ScriptedMidi;
using magda::test::ScriptedMidiSource;

namespace {

Catch::Approx approx(float value) {
    return Catch::Approx(value).margin(1e-4);
}

constexpr int kBlock = 512;
constexpr int kFirstKey = 24;
constexpr int kNote = 60;

/// Keeps the notes each device was given and the value of its parameter.
struct Heard {
    std::vector<int> notes;
    float level = 0.0f;
};

class ListeningDevice final : public magda::engine::EngineDevice {
  public:
    explicit ListeningDevice(Heard& heard) : heard_(heard) {}

    void process(magda::engine::DeviceBlock& block) override {
        block.audio.clear();
        if (block.params.size() > 0)
            heard_.level = block.params[0].value();
        if (block.midiIn == nullptr)
            return;
        for (const auto metadata : *block.midiIn)
            if (metadata.getMessage().isNoteOn())
                heard_.notes.push_back(metadata.getMessage().getNoteNumber());
    }

  private:
    Heard& heard_;
};

class Factory final : public magda::engine::RuntimeStateFactory {
  public:
    std::unique_ptr<magda::engine::EngineDevice> createDevice(
        magda::engine::DeviceKey key) override {
        return std::make_unique<ListeningDevice>(heard[key.deviceId]);
    }
    std::unique_ptr<magda::engine::EngineMidiSource> createClipMidiSource(TrackId) override {
        return std::make_unique<ScriptedMidiSource>(&midi);
    }

    ScriptedMidi midi;
    std::map<DeviceId, Heard> heard;
};

DeviceInfo makeInstrument(DeviceId id) {
    DeviceInfo device;
    device.id = id;
    device.name = "Instrument " + juce::String(id);
    device.deviceType = DeviceType::Instrument;
    device.isInstrument = true;
    device.canReceiveMidi = true;
    device.mods = createDefaultMods(0);
    device.parameters.emplace_back(0, "Level", "", 0.0f, 1.0f, 0.0f);
    device.parameters.back().currentValue = 0.0f;
    return device;
}

/// An Articulations modulator with one state per value of @p targets, linked to @p target.
ModInfo articulationsMod(const ControlTarget& target, std::vector<float> targets,
                         int firstKey = kFirstKey) {
    ModInfo mod(0);
    mod.setType(ModType::Extension);
    mod.extensionType = am::kTypeId;
    am::States states{.firstKey = firstKey, .names = {}};
    for (int state = 0; state < static_cast<int>(targets.size()); ++state)
        states.names.push_back(am::defaultName(state));
    mod.extensionState = states.toVar();
    ModLink link{target, targets.front(), false, true};
    link.stateTargets = std::move(targets);
    mod.links.push_back(link);
    return mod;
}

struct Session {
    explicit Session(TrackInfo track) : session(factory) {
        publish(std::move(track));
    }

    void publish(TrackInfo track, std::span<const AutomationLaneInfo> lanes = {}) {
        const magda::engine::RenderContext context{48000.0, kBlock, 2};
        REQUIRE(magda::test::publishProject(session, {track}, master, context, lanes).published);
    }

    void render() {
        juce::AudioBuffer<float> output(2, kBlock);
        session.process(kBlock, output);
    }

    void noteOn(int note, int sample = 0) {
        factory.midi.pending.addEvent(juce::MidiMessage::noteOn(1, note, 1.0f), sample);
    }

    Heard& device(DeviceId id) {
        return factory.heard[id];
    }

    TrackInfo master = makeMaster();
    Factory factory;
    magda::engine::EngineSession session;
};

const ControlTarget kTopLevel = ControlTarget::pluginParam(ChainNodePath::topLevelDevice(1, 7), 0);

TrackInfo deviceTrack(const ModInfo& mod) {
    auto track = makeTrack(1);
    auto device = makeInstrument(7);
    device.mods = {mod};
    track.chain.fxChainElements.push_back(makeDeviceElement(device));
    return track;
}

}  // namespace

TEST_CASE("The last key pressed keeps its values", "[engine][mod][articulations][3922]") {
    Session session(deviceTrack(articulationsMod(kTopLevel, {0.2f, 0.7f, 0.4f})));

    session.render();
    CHECK(session.device(7).level == approx(0.2f));

    session.noteOn(kFirstKey + 1);
    session.render();
    CHECK(session.device(7).level == approx(0.7f));

    session.factory.midi.pending.addEvent(juce::MidiMessage::noteOff(1, kFirstKey + 1), 0);
    session.factory.midi.pending.addEvent(juce::MidiMessage::allNotesOff(1), 1);
    session.noteOn(kNote, 2);
    session.render();
    CHECK(session.device(7).level == approx(0.7f));
}

TEST_CASE("A note right after a switch key is played with its values",
          "[engine][mod][articulations][3922]") {
    Session session(deviceTrack(articulationsMod(kTopLevel, {0.2f, 0.7f})));
    session.render();

    session.noteOn(kFirstKey + 1, 100);
    session.noteOn(kNote, 101);
    session.render();
    CHECK(session.device(7).level == approx(0.7f));
    CHECK(session.device(7).notes == std::vector<int>{kNote});
}

TEST_CASE("No device on the track hears a switch key, wherever the modulator is",
          "[engine][mod][articulations][3922]") {
    const auto owner = GENERATE(0, 1, 2);
    CAPTURE(owner);

    const auto inRack = ControlTarget::pluginParam(
        ChainNodePath::trackLevel(1).withRack(2).withChain(3).withDevice(7), 0);
    const auto mod = articulationsMod(inRack, {0.2f, 0.7f});

    auto nested = makeInstrument(7);
    if (owner == 0)
        nested.mods = {mod};
    ChainInfo chain;
    chain.id = 3;
    chain.elements.push_back(makeDeviceElement(nested));
    RackInfo rack;
    rack.id = 2;
    rack.mods = createDefaultMods(0);
    if (owner == 1)
        rack.mods = {mod};
    rack.chains.push_back(std::move(chain));

    auto track = makeTrack(1);
    if (owner == 2)
        track.mods = {mod};
    // An arpeggiator's place, ahead of the rack.
    track.chain.fxChainElements.push_back(makeDeviceElement(makeInstrument(6)));
    track.chain.fxChainElements.push_back(makeRackElement(std::move(rack)));
    Session session(std::move(track));
    session.render();

    session.noteOn(kFirstKey + 1);
    session.noteOn(kNote, 1);
    session.noteOn(kFirstKey + 2, 2);  // above the last state
    session.render();

    const std::vector<int> played{kNote, kFirstKey + 2};
    CHECK(session.device(6).notes == played);
    CHECK(session.device(7).notes == played);
    CHECK(session.device(7).level == approx(0.7f));
}

TEST_CASE("Modulators that share keys switch together", "[engine][mod][articulations][3922]") {
    auto track = deviceTrack(articulationsMod(kTopLevel, {0.2f, 0.7f}));
    auto second = makeInstrument(8);
    second.mods = {articulationsMod(
        ControlTarget::pluginParam(ChainNodePath::topLevelDevice(1, 8), 0), {0.9f, 0.1f})};
    track.chain.fxChainElements.push_back(makeDeviceElement(second));
    Session session(std::move(track));

    session.noteOn(kFirstKey + 1);
    session.render();
    CHECK(session.device(7).level == approx(0.7f));
    CHECK(session.device(8).level == approx(0.1f));
}

TEST_CASE("A switched-off Articulations modulator gives its keys back",
          "[engine][mod][articulations][3922]") {
    auto mod = articulationsMod(kTopLevel, {0.2f, 0.7f});
    mod.enabled = false;
    Session session(deviceTrack(mod));
    session.noteOn(kFirstKey + 1);
    session.render();
    CHECK(session.device(7).notes == std::vector<int>{kFirstKey + 1});
    CHECK(session.device(7).level == approx(0.0f));
}

TEST_CASE("An edit keeps the picked state, and the panel's pick moves it",
          "[engine][mod][articulations][3922]") {
    auto mod = articulationsMod(kTopLevel, {0.2f, 0.7f});
    Session session(deviceTrack(mod));
    session.noteOn(kFirstKey + 1);
    session.render();

    mod.links.front().stateTargets[1] = 0.5f;
    session.publish(deviceTrack(mod));
    session.render();
    CHECK(session.device(7).level == approx(0.5f));

    am::pick(mod, 0);
    session.publish(deviceTrack(mod));
    session.render();
    CHECK(session.device(7).level == approx(0.2f));
}

TEST_CASE("A link whose value is not known yet leaves its parameter alone",
          "[engine][mod][articulations][3922]") {
    auto mod = articulationsMod(kTopLevel, {0.2f, 0.7f});
    mod.links.front().stateTargets.clear();
    auto track = deviceTrack(mod);
    getDevice(track.chain.fxChainElements.front()).parameters.front().currentValue = 0.35f;
    Session session(std::move(track));
    session.noteOn(kFirstKey + 1);
    session.render();
    CHECK(session.device(7).level == approx(0.35f));
}

TEST_CASE("The Articulation lane's state reaches the modulators it names, wherever they are",
          "[engine][mod][articulations][3922]") {
    const auto mod = articulationsMod(kTopLevel, {0.2f, 0.7f});
    const auto inRack = ControlTarget::pluginParam(
        ChainNodePath::trackLevel(1).withRack(2).withChain(3).withDevice(7), 0);

    auto track = makeTrack(1);
    DeviceId address = INVALID_DEVICE_ID;
    SECTION("a device's") {
        track = deviceTrack(mod);
        address = 7;
    }
    SECTION("a rack's") {
        ChainInfo chain;
        chain.id = 3;
        chain.elements.push_back(makeDeviceElement(makeInstrument(7)));
        RackInfo rack;
        rack.id = 2;
        rack.mods = {articulationsMod(inRack, {0.2f, 0.7f})};
        rack.chains.push_back(std::move(chain));
        track.chain.fxChainElements.push_back(makeRackElement(std::move(rack)));
        address = StateSelectMessage::rackModulators(2);
    }
    SECTION("the track's") {
        track.chain.fxChainElements.push_back(makeDeviceElement(makeInstrument(7)));
        track.mods = {mod};
        address = StateSelectMessage::trackModulators(1);
    }

    Session session(std::move(track));
    const auto select = [&session](DeviceId to, int state) {
        const auto bytes = StateSelectMessage{to, state}.bytes();
        session.factory.midi.pending.addEvent(bytes.data(), StateSelectMessage::kSize, 0);
        session.render();
    };
    select(address + 1, 1);
    CHECK(session.device(7).level == approx(0.2f));
    select(address, 1);
    CHECK(session.device(7).level == approx(0.7f));
}
