// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "core/ModulatorType.hpp"
#include "core/TrackInfo.hpp"
#include "param/ModRuntime.hpp"
#include "param/ParamResolve.hpp"
#include "param/ParamTableCompiler.hpp"
#include "plan/PlanCompiler.hpp"
#include "project/serialization/ProjectSerializer.hpp"

/**
 * @file test_mod_extension.cpp
 * @brief Modulator types an extension registers run beside the built-in kinds (#3638).
 */

using namespace magda;
using magda::engine::BlockInfo;
using magda::engine::compileParamTable;
using magda::engine::compileRenderPlan;
using magda::engine::ModContribution;
using magda::engine::ModNote;
using magda::engine::ModRuntime;
using magda::engine::ParamKey;
using magda::engine::ParamSegment;
using magda::engine::ParamTable;
using magda::engine::ResolvedParams;
using magda::engine::resolveParams;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kFirstKey = 60;

Catch::Approx approx(float value) {
    return Catch::Approx(value).margin(1e-4);
}

/// Per state, one value per link; a note from kFirstKey up picks the state.
class KeySwitchProgram final : public ModulatorProgram {
  public:
    explicit KeySwitchProgram(std::vector<std::vector<float>> states) : states(std::move(states)) {}

    std::unique_ptr<ModulatorVoice> createVoice(double) const override;

    std::vector<std::vector<float>> states;
};

class KeySwitchVoice final : public ModulatorVoice {
  public:
    void process(const ModulatorProgram& program, const ModulatorBlock& block,
                 std::span<float> outputs) override {
        const auto& states = static_cast<const KeySwitchProgram&>(program).states;
        for (const auto& note : block.notes) {
            kinds.push_back(note.kind);
            if (note.kind == ModulatorNote::Kind::AllOff)
                continue;
            heard.push_back(note.note);
            const int state = note.note - kFirstKey;
            if (note.kind == ModulatorNote::Kind::On && state >= 0 &&
                state < static_cast<int>(states.size()))
                current = state;
        }
        for (std::size_t i = 0; i < outputs.size(); ++i)
            outputs[i] = current < static_cast<int>(states.size()) &&
                                 i < states[static_cast<std::size_t>(current)].size()
                             ? states[static_cast<std::size_t>(current)][i]
                             : 0.0f;
    }

    int current = 0;
    std::vector<int> heard;
    std::vector<ModulatorNote::Kind> kinds;
};

std::unique_ptr<ModulatorVoice> KeySwitchProgram::createVoice(double) const {
    return std::make_unique<KeySwitchVoice>();
}

std::shared_ptr<const ModulatorProgram> compileKeySwitch(const ModInfo& mod) {
    std::vector<std::vector<float>> states;
    if (const auto* list = mod.extensionState["states"].getArray())
        for (const auto& state : *list) {
            auto& values = states.emplace_back();
            if (const auto* items = state.getArray())
                for (const auto& value : *items)
                    values.push_back(static_cast<float>(static_cast<double>(value)));
        }
    return std::make_shared<KeySwitchProgram>(std::move(states));
}

const bool registered = [] {
    registerModulatorType(
        {"test.keyswitch", "Key Switch", ModulatorOutput::Hold, {}, compileKeySwitch});
    registerModulatorType({"test.offset", "Offset", ModulatorOutput::Offset, {}, compileKeySwitch});
    return true;
}();

juce::var statesVar(const std::vector<std::vector<float>>& states) {
    juce::Array<juce::var> list;
    for (const auto& state : states) {
        juce::Array<juce::var> values;
        for (const auto value : state)
            values.add(value);
        list.add(values);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("states", list);
    return juce::var(object);
}

TrackInfo makeTrack(TrackId id) {
    TrackInfo track;
    track.id = id;
    track.name = "Track " + juce::String(id);
    track.audioOutputDevice = "master";
    track.mods = createDefaultMods(0);
    return track;
}

DeviceInfo makeDevice(DeviceId id) {
    DeviceInfo device;
    device.id = id;
    device.name = "Effect " + juce::String(id);
    device.deviceType = DeviceType::Effect;
    device.mods = createDefaultMods(0);
    for (int i = 0; i < 2; ++i) {
        ParameterInfo info(i, "Param " + juce::String(i), "", 0.0f, 1.0f, 0.0f);
        info.currentValue = 0.0f;
        device.parameters.push_back(info);
    }
    return device;
}

ControlTarget param(int index) {
    return ControlTarget::pluginParam(ChainNodePath::topLevelDevice(1, 7), index);
}

ModInfo extensionMod(int slot, const juce::String& type,
                     const std::vector<std::vector<float>>& states) {
    ModInfo mod(slot);
    mod.setType(ModType::Extension);
    mod.extensionType = type;
    mod.extensionState = statesVar(states);
    return mod;
}

/// Track 1 with a two-parameter device and @p mods on the track.
TrackInfo trackWith(std::vector<ModInfo> mods) {
    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(makeDeviceElement(makeDevice(7)));
    track.mods = std::move(mods);
    return track;
}

ParamKey deviceParam(int index) {
    ParamKey key;
    key.kind = ParamKey::Kind::DeviceParam;
    key.scope = ParamKey::Scope::Device;
    key.trackId = 1;
    key.device = magda::engine::DeviceKey{ChainSegment::Fx, 7};
    key.index = index;
    return key;
}

ParamTable tableFor(const TrackInfo& track) {
    auto master = makeTrack(MASTER_TRACK_ID);
    master.type = TrackType::Master;
    master.audioOutputDevice = {};
    const std::vector<TrackInfo> tracks{track};
    const auto plan = compileRenderPlan(tracks, master);
    return compileParamTable(plan, tracks, master, {});
}

BlockInfo blockOf(int numSamples) {
    BlockInfo block;
    block.numSamples = numSamples;
    return block;
}

struct Harness {
    explicit Harness(const ParamTable& table, const ModRuntime* previous = nullptr)
        : links(static_cast<std::size_t>(std::max(table.maxLinksPerParam, 1))),
          segments(static_cast<std::size_t>(ResolvedParams::kDefaultSegmentCapacity)) {
        values.prepare(table.size());
        mods.prepare(table, magda::engine::RenderContext{kSampleRate, 512, 2}, previous);
    }

    void run(const ParamTable& table) {
        resolveParams(table, values, links, segments, blockOf(512), &mods);
    }

    float read(const ParamTable& table, int index) {
        return values[table.find(deviceParam(index))].value();
    }

    void noteOn(const ParamTable& table, int modifier, int note, int sample = 0) {
        mods.queueNote(modifier, table, blockOf(512), sample, ModNote::On, note, 1.0f);
    }

    const KeySwitchVoice& voice(int modifier) const {
        const auto* found = dynamic_cast<const KeySwitchVoice*>(mods.state(modifier)->voice.get());
        REQUIRE(found != nullptr);
        return *found;
    }

    ResolvedParams values;
    ModRuntime mods;
    std::vector<ModContribution> links;
    std::vector<ParamSegment> segments;
};

}  // namespace

TEST_CASE("An extension modulator is registered once per id", "[engine][mod][3638]") {
    REQUIRE(registered);
    CHECK(findModulatorType("test.keyswitch") != nullptr);
    CHECK(findModulatorType("test.keyswitch")->displayName == "Key Switch");
    CHECK_FALSE(registerModulatorType(
        {"test.keyswitch", "Again", ModulatorOutput::Offset, {}, compileKeySwitch}));
    CHECK_FALSE(registerModulatorType({"test.nocompile", "None", ModulatorOutput::Offset, {}, {}}));
    CHECK(findModulatorType("test.unknown") == nullptr);
}

TEST_CASE("A key switch holds each linked parameter at its state's value", "[engine][mod][3638]") {
    auto mod = extensionMod(0, "test.keyswitch", {{0.2f, 0.9f}, {0.7f, 0.1f}});
    mod.links.push_back(ModLink{param(0), 1.0f, false, true});
    mod.links.push_back(ModLink{param(1), 1.0f, false, true});
    const auto table = tableFor(trackWith({mod}));
    Harness harness(table);

    harness.run(table);
    CHECK(harness.read(table, 0) == approx(0.2f));
    CHECK(harness.read(table, 1) == approx(0.9f));

    harness.noteOn(table, 0, kFirstKey + 1);
    harness.run(table);
    CHECK(harness.read(table, 0) == approx(0.7f));
    CHECK(harness.read(table, 1) == approx(0.1f));
}

TEST_CASE("A held parameter still takes other modulation on top", "[engine][mod][3638]") {
    auto hold = extensionMod(0, "test.keyswitch", {{0.2f}});
    hold.links.push_back(ModLink{param(0), 1.0f, false, true});
    auto offset = extensionMod(1, "test.offset", {{0.25f}});
    offset.links.push_back(ModLink{param(0), 0.4f, false, true});
    const auto table = tableFor(trackWith({hold, offset}));
    Harness harness(table);

    harness.run(table);
    CHECK(harness.read(table, 0) == approx(0.2f + 0.25f * 0.4f));
}

TEST_CASE("An extension modulator hears its notes by number, in sample order",
          "[engine][mod][3638]") {
    auto mod = extensionMod(0, "test.keyswitch", {{0.0f}, {0.5f}, {1.0f}});
    mod.links.push_back(ModLink{param(0), 1.0f, false, true});
    const auto table = tableFor(trackWith({mod}));
    Harness harness(table);

    harness.noteOn(table, 0, kFirstKey + 1, 300);
    harness.noteOn(table, 0, 128 + kFirstKey + 2, 100);
    harness.mods.queueNote(0, table, blockOf(512), 200, ModNote::AllOff);
    harness.run(table);

    using Kind = ModulatorNote::Kind;
    CHECK(harness.voice(0).heard == std::vector<int>{kFirstKey + 2, kFirstKey + 1});
    CHECK(harness.voice(0).kinds == std::vector<Kind>{Kind::On, Kind::AllOff, Kind::On});
    CHECK(harness.read(table, 0) == approx(0.5f));
}

TEST_CASE("A burst past the note queue ends in an all-notes-off", "[engine][mod][3638]") {
    auto mod = extensionMod(0, "test.keyswitch", {{0.0f}});
    mod.links.push_back(ModLink{param(0), 1.0f, false, true});
    const auto table = tableFor(trackWith({mod}));
    Harness harness(table);

    for (int i = 0; i < 100; ++i)
        harness.noteOn(table, 0, i % 128, i);
    harness.run(table);

    const auto& kinds = harness.voice(0).kinds;
    REQUIRE(kinds.size() == magda::engine::ModulatorNoteQueue::kCapacity);
    CHECK(kinds.back() == ModulatorNote::Kind::AllOff);
}

TEST_CASE("Editing an extension modulator's state keeps its voice", "[engine][mod][3638]") {
    auto mod = extensionMod(0, "test.keyswitch", {{0.2f}, {0.7f}});
    mod.links.push_back(ModLink{param(0), 1.0f, false, true});
    const auto before = tableFor(trackWith({mod}));
    Harness first(before);
    first.noteOn(before, 0, kFirstKey + 1);
    first.run(before);

    mod.extensionState = statesVar({{0.2f}, {0.4f}});
    const auto after = tableFor(trackWith({mod}));
    Harness second(after, &first.mods);
    second.run(after);

    CHECK(second.mods.carried() == 1);
    CHECK(second.read(after, 0) == approx(0.4f));
}

TEST_CASE("A modulator type no extension provides leaves its links inert", "[engine][mod][3638]") {
    auto mod = extensionMod(0, "test.unknown", {{0.8f}});
    mod.links.push_back(ModLink{param(0), 1.0f, false, true});
    const auto table = tableFor(trackWith({mod}));
    Harness harness(table);

    harness.run(table);
    CHECK(harness.read(table, 0) == approx(0.0f));
    CHECK(harness.mods.value(0) == approx(0.0f));
}

TEST_CASE("An extension modulator saves its type and state", "[project][mod][3638]") {
    auto mod = extensionMod(2, "test.unknown", {{0.25f, 0.5f}});
    mod.links.push_back(ModLink{param(1), 0.5f, false, true});

    ModInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeModInfo(ProjectSerializer::serializeModInfo(mod), loaded));
    CHECK(loaded.type == ModType::Extension);
    CHECK(loaded.extensionType == "test.unknown");
    CHECK(juce::JSON::toString(loaded.extensionState) == juce::JSON::toString(mod.extensionState));
    REQUIRE(loaded.links.size() == 1);
    CHECK(loaded.links[0].target == param(1));
}

TEST_CASE("Only an extension modulator hears a state select", "[engine][mod][3885]") {
    auto extension = extensionMod(0, "test.keyswitch", {{0.0f}});
    extension.links.push_back(ModLink{param(0), 1.0f, false, true});
    ModInfo envelope(1);
    envelope.setType(ModType::Envelope);
    envelope.triggerMode = LFOTriggerMode::MIDI;
    envelope.running = false;
    envelope.links.push_back(ModLink{param(1), 1.0f, false, true});
    const auto table = tableFor(trackWith({extension, envelope}));
    Harness harness(table);

    harness.run(table);
    const float resting = harness.read(table, 1);
    for (int modifier : {0, 1})
        harness.mods.queueNote(modifier, table, blockOf(512), 64, ModNote::State, 5);
    harness.run(table);

    CHECK(harness.voice(0).kinds == std::vector{ModulatorNote::Kind::State});
    CHECK(harness.voice(0).heard == std::vector<int>{5});
    CHECK(harness.read(table, 1) == approx(resting));
}

TEST_CASE("Switching a listening modifier on re-routes its notes", "[engine][mod][3638]") {
    auto mod = extensionMod(0, "test.keyswitch", {{0.5f}});
    mod.links.push_back(ModLink{param(0), 1.0f, false, true});
    mod.enabled = false;
    const auto off = tableFor(trackWith({mod}));
    mod.enabled = true;
    const auto on = tableFor(trackWith({mod}));

    // The routing is built at prepare, so only a new fingerprint gets the notes to it.
    CHECK(off.modifierFingerprint != on.modifierFingerprint);
}
