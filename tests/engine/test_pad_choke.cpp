// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <memory>
#include <vector>

#include "core/DrumGridPads.hpp"
#include "core/RackInfo.hpp"
#include "core/TrackInfo.hpp"
#include "exec/ChokeGate.hpp"
#include "exec/PlanExecutor.hpp"
#include "exec/PlanValues.hpp"
#include "plan/PlanCompiler.hpp"
#include "plan/RenderPlan.hpp"

// A Drum Grid pad's choke group (#3534).

using namespace magda;
using magda::engine::BlockInfo;
using magda::engine::DeviceBlock;
using magda::engine::EngineDevice;
using magda::engine::EngineMidiSource;
using magda::engine::OpKind;
using magda::engine::OpRole;
using magda::engine::PlanBindings;
using magda::engine::PlanExecutor;
using magda::engine::PlanValues;
using magda::engine::RenderContext;
using magda::engine::RenderPlan;

namespace {

constexpr double kSampleRate = 44100.0;
constexpr int kBlock = 64;
constexpr int kNoteA = 36, kNoteB = 38, kNoteC = 40;

class TimedSource final : public EngineMidiSource {
  public:
    void render(const BlockInfo&, juce::MidiBuffer& out) override {
        out.addEvents(next, 0, -1, 0);
        next.clear();
    }
    juce::MidiBuffer next;
};

/// Sounds a constant level from its first note-on, as a long sample rings.
class Ringer final : public EngineDevice {
  public:
    explicit Ringer(float level) : level_(level) {}
    void process(DeviceBlock& block) override {
        int from = block.block.numSamples;
        if (sounding_)
            from = 0;
        else if (block.midiIn != nullptr)
            for (const auto metadata : *block.midiIn)
                if (metadata.getMessage().isNoteOn()) {
                    from = std::min(from, metadata.samplePosition);
                    sounding_ = true;
                }
        block.audio.clear();
        for (std::size_t c = 0; c < block.audio.getNumChannels(); ++c)
            for (int s = from; s < block.block.numSamples; ++s)
                block.audio.setSample(static_cast<int>(c), s, level_);
    }

  private:
    float level_;
    bool sounding_ = false;
};

ChainInfo pad(ChainId id, int note, int chokeGroup, DeviceId deviceId) {
    ChainInfo pad;
    pad.id = id;
    pad.lowNote = pad.highNote = note;
    pad.rootNote = 60;
    pad.chokeGroup = chokeGroup;
    DeviceInfo device;
    device.id = deviceId;
    device.name = "Pad device";
    device.pluginId = "magdasampler";
    device.isInstrument = true;
    device.deviceType = DeviceType::Instrument;
    device.format = PluginFormat::Internal;
    device.audioOutputChannels = 2;
    pad.elements.push_back(device);
    return pad;
}

TrackInfo gridTrack(std::vector<ChainInfo> pads) {
    TrackInfo track;
    track.id = 1;
    track.name = "Drums";
    track.audioOutputDevice = "master";
    track.recordArmed = true;
    track.midiInputDevice = "midi-hardware";

    DeviceInfo grid;
    grid.id = 10;
    grid.name = "Drum Grid";
    grid.pluginId = "drumgrid";
    grid.isInstrument = true;
    grid.deviceType = DeviceType::Instrument;
    grid.format = PluginFormat::Internal;
    auto rack = std::make_unique<RackInfo>();
    rack->id = padRackIdFor(grid.id);
    rack->chains = std::move(pads);
    grid.pads.reset(std::move(rack));
    track.chain.fxChainElements.push_back(std::move(grid));
    return track;
}

TrackInfo master() {
    TrackInfo master;
    master.id = MASTER_TRACK_ID;
    master.type = TrackType::Master;
    master.name = "Master";
    return master;
}

/// Pads A and B in group 1 and C in group 2, ringing at 1, 10 and 100, so the output says
/// which are sounding.
struct ChokeHarness {
    std::vector<TrackInfo> tracks{
        gridTrack({pad(0, kNoteA, 1, 101), pad(1, kNoteB, 1, 102), pad(2, kNoteC, 2, 103)})};
    TrackInfo masterTrack = master();
    RenderPlan plan = magda::engine::compileRenderPlan(tracks, masterTrack);
    std::map<DeviceId, std::unique_ptr<Ringer>> ringers;
    TimedSource source;
    PlanBindings bindings;
    PlanValues values;
    PlanExecutor executor;
    std::vector<float> heard;

    ChokeHarness() {
        REQUIRE(magda::engine::validatePlan(plan).empty());
        const std::map<DeviceId, float> levels{{101, 1.0f}, {102, 10.0f}, {103, 100.0f}};
        for (const auto& op : plan.ops)
            if (op.kind == OpKind::Device) {
                auto& ringer = ringers[op.key.deviceId];
                ringer = std::make_unique<Ringer>(levels.at(op.key.deviceId));
                bindings.devices[op.key.deviceKey()] = ringer.get();
            }
        bindings.midiInputs[1] = &source;
        magda::engine::resolvePlanValues(plan, tracks, masterTrack, values);
        const auto messages =
            executor.prepare(plan, bindings, RenderContext{kSampleRate, kBlock, 2});
        for (const auto& message : messages)
            UNSCOPED_INFO("prepare: " << message);
        REQUIRE(executor.isPrepared());
    }

    void play(int note) {
        source.next.addEvent(juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(100)), 0);
    }

    void render(int blocks) {
        for (int b = 0; b < blocks; ++b) {
            juce::AudioBuffer<float> output(2, kBlock);
            output.clear();
            BlockInfo block;
            block.numSamples = kBlock;
            block.continuous = true;
            executor.process(values, block, output);
            for (int s = 0; s < kBlock; ++s)
                heard.push_back(output.getSample(0, s));
        }
    }
};

}  // namespace

TEST_CASE("A pad in a choke group silences the others in it within the fade",
          "[engine][drumgrid][choke][3534]") {
    ChokeHarness harness;
    harness.play(kNoteA);
    harness.play(kNoteC);
    harness.render(10);
    REQUIRE(harness.heard.back() == Catch::Approx(101.0f));

    const auto chokedAt = harness.heard.size();
    harness.play(kNoteB);
    harness.render(10);

    const auto fade =
        static_cast<std::size_t>(magda::engine::ChokeGate::kFadeSeconds * kSampleRate);
    // A fades under B and C, then is gone; C, in another group, never moves.
    CHECK(harness.heard[chokedAt + fade / 2] > 110.0f);
    CHECK(harness.heard[chokedAt + fade / 2] < 111.0f);
    for (auto s = chokedAt + fade + 1; s < harness.heard.size(); ++s)
        REQUIRE(harness.heard[s] == Catch::Approx(110.0f));
}

TEST_CASE("A choked pad sounds again on its own next note, choking the one that choked it",
          "[engine][drumgrid][choke][3534]") {
    ChokeHarness harness;
    harness.play(kNoteA);
    harness.render(4);
    harness.play(kNoteB);
    harness.render(10);
    REQUIRE(harness.heard.back() == Catch::Approx(10.0f));

    harness.play(kNoteA);
    harness.render(10);
    CHECK(harness.heard.back() == Catch::Approx(1.0f));
}

TEST_CASE("Only a pad in a group with another pad reads the grid's notes at its fader",
          "[engine][plan][drumgrid][choke][3534]") {
    const auto plan =
        magda::engine::compileRenderPlan({gridTrack({pad(0, kNoteA, 1, 101), pad(1, kNoteB, 1, 102),
                                                     pad(2, kNoteC, 2, 103), pad(3, 42, 0, 104)})},
                                         master());
    REQUIRE(magda::engine::validatePlan(plan).empty());

    std::map<ChainId, const magda::engine::PlanOp*> faders;
    for (const auto& op : plan.ops)
        if (op.kind == OpKind::Fader && op.key.role == OpRole::RackChainFader)
            faders[op.key.chainId] = &op;
    REQUIRE(faders.size() == 4);

    CHECK(faders[0]->chokedBy.test(kNoteB));
    CHECK_FALSE(faders[0]->chokedBy.test(kNoteA));
    CHECK(faders[0]->chokeOwn.test(kNoteA));
    CHECK(faders[0]->inputs[1].valid());
    CHECK(faders[1]->chokedBy.test(kNoteA));
    // Alone in group 2, and in none: nothing chokes them.
    CHECK(faders[2]->chokedBy.none());
    CHECK_FALSE(faders[2]->inputs[1].valid());
    CHECK(faders[3]->chokedBy.none());
    CHECK_FALSE(faders[3]->inputs[1].valid());
}
