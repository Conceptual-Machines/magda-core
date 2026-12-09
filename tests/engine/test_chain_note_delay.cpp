// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <memory>
#include <vector>

#include "core/RackInfo.hpp"
#include "core/TrackInfo.hpp"
#include "exec/NoteDelayLine.hpp"
#include "exec/PlanExecutor.hpp"
#include "exec/PlanValues.hpp"
#include "param/ParamTableCompiler.hpp"
#include "plan/PlanCompiler.hpp"
#include "plan/RenderPlan.hpp"

// A rack chain's note delay (#3578).

using namespace magda;
using magda::engine::BlockInfo;
using magda::engine::DeviceBlock;
using magda::engine::DeviceKey;
using magda::engine::EngineDevice;
using magda::engine::EngineMidiSource;
using magda::engine::NoteDelayLine;
using magda::engine::NoteFractions;
using magda::engine::OpKind;
using magda::engine::OpRole;
using magda::engine::PlanBindings;
using magda::engine::PlanExecutor;
using magda::engine::PlanOp;
using magda::engine::PlanValues;
using magda::engine::PortRef;
using magda::engine::RenderContext;
using magda::engine::RenderPlan;
using magda::engine::SignalKind;

namespace {

constexpr int kBlock = 64;

struct Heard {
    int sample;  // from the start of the run
    juce::MidiMessage message;
};

/// Runs @p line over @p blocks blocks, feeding each block's events from @p feed.
std::vector<Heard> run(NoteDelayLine& line, int blocks, int delay,
                       const std::function<void(int, juce::MidiBuffer&)>& feed) {
    std::vector<Heard> heard;
    NoteFractions none;
    for (int b = 0; b < blocks; ++b) {
        juce::MidiBuffer in, out;
        NoteFractions fractions(64);
        feed(b, in);
        line.process(in, none, false, delay, out, fractions, kBlock);
        for (const auto metadata : out)
            heard.push_back({b * kBlock + metadata.samplePosition, metadata.getMessage()});
    }
    return heard;
}

juce::MidiMessage on(int note) {
    return juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(100));
}

juce::MidiMessage off(int note) {
    return juce::MidiMessage::noteOff(1, note);
}

}  // namespace

TEST_CASE("A note delay moves a note-on and its note-off by the same samples",
          "[engine][notedelay][3578]") {
    NoteDelayLine line;
    line.prepare(44100.0);
    const auto heard = run(line, 6, 100, [](int block, juce::MidiBuffer& in) {
        if (block == 0) {
            in.addEvent(on(60), 10);
            in.addEvent(off(60), 50);
        }
    });

    REQUIRE(heard.size() == 2);
    CHECK(heard[0].message.isNoteOn());
    CHECK(heard[0].sample == 110);
    CHECK(heard[1].message.isNoteOff());
    CHECK(heard[1].sample == 150);
}

TEST_CASE("A note delay of nothing passes events through in place", "[engine][notedelay][3578]") {
    NoteDelayLine line;
    line.prepare(44100.0);
    const auto heard = run(line, 1, 0, [](int, juce::MidiBuffer& in) {
        in.addEvent(on(60), 3);
        in.addEvent(juce::MidiMessage::pitchWheel(1, 9000), 20);
    });
    REQUIRE(heard.size() == 2);
    CHECK(heard[0].sample == 3);
    CHECK(heard[1].sample == 20);
}

TEST_CASE("A long delay over a dense note stream loses nothing", "[engine][notedelay][3578]") {
    NoteDelayLine line;
    line.prepare(44100.0);
    // Four bars at 20 BPM: 48 seconds, with a note every 4 samples.
    const int delay = 48 * 44100;
    const int blocks = delay / kBlock + 40;
    int sent = 0;
    const auto heard = run(line, blocks, delay, [&](int block, juce::MidiBuffer& in) {
        if (block >= 30)
            return;
        for (int s = 0; s < kBlock; s += 8) {
            in.addEvent(on(40 + (s / 8)), s);
            in.addEvent(off(40 + (s / 8)), s + 4);
            sent += 2;
        }
    });

    CHECK(line.dropped() == 0);
    REQUIRE(static_cast<int>(heard.size()) == sent);
    CHECK(heard.front().sample == delay);
    for (std::size_t i = 1; i < heard.size(); ++i)
        CHECK(heard[i].sample - heard[i - 1].sample == 4);
}

TEST_CASE("A full note delay drops whole notes and counts them", "[engine][notedelay][3578]") {
    NoteDelayLine line;
    line.prepare(44100.0);
    // Far more note-ons than the line holds, every one released later.
    const int delay = 1 << 22;
    const int perBlock = 400;
    const int fill = NoteDelayLine::kCapacity / perBlock + 20;
    std::vector<Heard> heard;
    NoteFractions none;
    for (int b = 0; b < fill * 2 + delay / kBlock + 10; ++b) {
        juce::MidiBuffer in, out;
        NoteFractions fractions(64);
        if (b < fill)
            for (int k = 0; k < perBlock; ++k)
                in.addEvent(
                    juce::MidiMessage::noteOn(1 + (k % 16), k % 128, static_cast<juce::uint8>(100)),
                    0);
        else if (b < fill * 2)
            for (int k = 0; k < perBlock; ++k)
                in.addEvent(juce::MidiMessage::noteOff(1 + (k % 16), k % 128), 0);
        line.process(in, none, false, delay, out, fractions, kBlock);
        for (const auto metadata : out)
            heard.push_back({b * kBlock + metadata.samplePosition, metadata.getMessage()});
    }

    CHECK(line.dropped() > 0);
    const auto ons =
        std::ranges::count_if(heard, [](const Heard& h) { return h.message.isNoteOn(); });
    const auto offs =
        std::ranges::count_if(heard, [](const Heard& h) { return h.message.isNoteOff(); });
    CHECK(ons > 0);
    CHECK(ons == offs);
    CHECK(line.pending() == 0);
}

TEST_CASE("A shortened note delay keeps events in order", "[engine][notedelay][3578]") {
    NoteDelayLine line;
    line.prepare(44100.0);
    NoteFractions none;
    std::vector<Heard> heard;
    for (int b = 0; b < 20; ++b) {
        juce::MidiBuffer in, out;
        NoteFractions fractions(64);
        if (b == 0)
            in.addEvent(on(60), 0);
        if (b == 1)
            in.addEvent(off(60), 0);
        line.process(in, none, false, b == 0 ? 640 : 0, out, fractions, kBlock);
        for (const auto metadata : out)
            heard.push_back({b * kBlock + metadata.samplePosition, metadata.getMessage()});
    }
    REQUIRE(heard.size() == 2);
    CHECK(heard[0].message.isNoteOn());
    CHECK(heard[1].message.isNoteOff());
    CHECK(heard[1].sample >= heard[0].sample);
}

TEST_CASE("A panic empties the note delay", "[engine][notedelay][3578]") {
    NoteDelayLine line;
    line.prepare(44100.0);
    NoteFractions none;
    juce::MidiBuffer in, out;
    NoteFractions fractions(64);
    in.addEvent(on(60), 0);
    line.process(in, none, false, 1000, out, fractions, kBlock);
    CHECK(line.pending() == 1);
    juce::MidiBuffer nothing;
    line.process(nothing, none, true, 1000, out, fractions, kBlock);
    CHECK(line.pending() == 0);
}

namespace {

/// Hands over one block's events at their own samples.
class TimedSource final : public EngineMidiSource {
  public:
    void render(const BlockInfo&, juce::MidiBuffer& out) override {
        out.addEvents(next, 0, -1, 0);
        next.clear();
    }
    juce::MidiBuffer next;
};

/// Records what reaches it, by sample from the start of the run.
class Capture final : public EngineDevice {
  public:
    void process(DeviceBlock& block) override {
        block.audio.clear();
        if (block.midiIn != nullptr)
            for (const auto metadata : *block.midiIn)
                heard.push_back({blocks * kBlock + metadata.samplePosition, metadata.getMessage()});
        ++blocks;
    }
    std::vector<Heard> heard;
    int blocks = 0;
};

/// MidiInput -> NoteDelay -> Device, the shape a delayed rack chain has.
struct DelayHarness {
    RenderPlan plan;
    PlanExecutor executor;
    PlanBindings bindings;
    TimedSource source;
    Capture capture;
    PlanValues values;

    DelayHarness() {
        PlanOp input;
        input.kind = OpKind::MidiInput;
        input.key.trackId = 1;
        input.key.role = OpRole::LiveMidiInput;
        input.outputs = {SignalKind::Midi};
        plan.ops.push_back(input);

        PlanOp delay;
        delay.kind = OpKind::NoteDelay;
        delay.key.trackId = 1;
        delay.key.rackId = 4;
        delay.key.chainId = 10;
        delay.key.role = OpRole::RackChainNoteDelay;
        delay.inputs = {PortRef{0, 0}};
        delay.outputs = {SignalKind::Midi};
        plan.ops.push_back(delay);

        PlanOp device;
        device.kind = OpKind::Device;
        device.key.trackId = 1;
        device.key.rackId = 4;
        device.key.chainId = 10;
        device.key.deviceId = 20;
        device.key.role = OpRole::DeviceProcess;
        device.inputs = {PortRef{}, PortRef{1, 0}, PortRef{}};
        device.outputs = {SignalKind::Audio};
        plan.ops.push_back(device);

        PlanOp out;
        out.kind = OpKind::Output;
        out.key.trackId = 1;
        out.key.role = OpRole::HardwareOutput;
        out.inputs = {PortRef{2, 0}};
        plan.ops.push_back(out);
        plan.outputOps = {3};
        magda::engine::bakeScheduling(plan);

        bindings.devices[DeviceKey{20}] = &capture;
        bindings.midiInputs[1] = &source;
        REQUIRE(magda::engine::validatePlan(plan).empty());
        REQUIRE(executor.prepare(plan, bindings, RenderContext{44100.0, kBlock, 2}).empty());

        values.planFingerprint = magda::engine::planFingerprint(plan);
        values.ops.resize(plan.ops.size());
    }

    void render(int blocks) {
        for (int b = 0; b < blocks; ++b) {
            juce::AudioBuffer<float> output(2, kBlock);
            BlockInfo block;
            block.numSamples = kBlock;
            block.continuous = true;
            executor.process(values, block, output);
        }
    }
};

}  // namespace

TEST_CASE("A delayed chain hears its notes later and reports no latency",
          "[engine][notedelay][exec][3578]") {
    DelayHarness harness;
    harness.values.ops[1].noteDelay = 10.0f;  // 441 samples
    harness.source.next.addEvent(on(60), 5);
    harness.render(12);

    REQUIRE(harness.capture.heard.size() == 1);
    CHECK(harness.capture.heard[0].sample == 446);
    CHECK(harness.executor.noteDelayDrops() == 0);
}

TEST_CASE("A synced note delay is a note value at the tempo", "[engine][notedelay][exec][3578]") {
    DelayHarness harness;
    harness.values.ops[1].noteDelaySynced = true;
    harness.values.ops[1].noteDelay = 0.25f;  // a sixteenth: 0.125 s at 120 BPM
    harness.source.next.addEvent(on(60), 0);
    harness.render(100);

    REQUIRE(harness.capture.heard.size() == 1);
    CHECK(harness.capture.heard[0].sample == 5513);
}

namespace {

TrackInfo makeTrack(TrackId id) {
    TrackInfo track;
    track.id = id;
    track.audioOutputDevice = "master";
    return track;
}

TrackInfo makeMaster() {
    auto master = makeTrack(MASTER_TRACK_ID);
    master.type = TrackType::Master;
    master.audioOutputDevice = {};
    return master;
}

DeviceInfo makeInstrument(DeviceId id) {
    DeviceInfo device;
    device.id = id;
    device.deviceType = DeviceType::Instrument;
    device.isInstrument = true;
    device.format = PluginFormat::Internal;
    return device;
}

/// An instrument rack on track 1 with chains 10 and 11, chain 10 delayed by @p delay.
TrackInfo rackTrack(ChainNoteDelay delay, DeviceInfo first = makeInstrument(100)) {
    RackInfo rack;
    rack.id = 4;
    ChainInfo a;
    a.id = 10;
    a.noteDelay = delay;
    a.elements.push_back(makeDeviceElement(std::move(first)));
    ChainInfo b;
    b.id = 11;
    b.elements.push_back(makeDeviceElement(makeInstrument(101)));
    rack.chains = {a, b};
    auto track = makeTrack(1);
    track.recordArmed = true;
    track.chain.fxChainElements.push_back(makeRackElement(std::move(rack)));
    return track;
}

std::vector<const PlanOp*> opsOfKind(const RenderPlan& plan, OpKind kind) {
    std::vector<const PlanOp*> found;
    for (const auto& op : plan.ops)
        if (op.kind == kind)
            found.push_back(&op);
    return found;
}

ChainNoteDelay ms(double value) {
    ChainNoteDelay delay;
    delay.ms = value;
    return delay;
}

magda::engine::CompileOptions options() {
    magda::engine::CompileOptions options;
    options.deviceMeters = false;
    options.auditionMidi = true;
    return options;
}

}  // namespace

TEST_CASE("Only a chain with a note delay gets the delay op", "[engine][notedelay][plan][3578]") {
    const auto plan =
        magda::engine::compileRenderPlan({rackTrack(ms(30.0))}, makeMaster(), options());
    REQUIRE(magda::engine::validatePlan(plan).empty());
    const auto delays = opsOfKind(plan, OpKind::NoteDelay);
    REQUIRE(delays.size() == 1);
    CHECK(delays[0]->key.chainId == 10);
    CHECK(delays[0]->key.role == OpRole::RackChainNoteDelay);

    const auto none =
        magda::engine::compileRenderPlan({rackTrack(ms(0.0))}, makeMaster(), options());
    CHECK(opsOfKind(none, OpKind::NoteDelay).empty());

    PlanValues values;
    magda::engine::resolvePlanValues(plan, {rackTrack(ms(30.0))}, makeMaster(), values);
    for (std::size_t i = 0; i < plan.ops.size(); ++i)
        if (plan.ops[i].kind == OpKind::NoteDelay)
            CHECK(values.ops[i].noteDelay == 30.0f);
}

TEST_CASE("A chain whose note delay a macro reaches gets the op at no delay",
          "[engine][notedelay][plan][3578]") {
    auto track = rackTrack(ms(0.0));
    track.macros[0].links.push_back(
        MacroLink{ControlTarget::rackChainNoteDelay(ChainNodePath::chain(1, 4, 10)), 0.5f, false});
    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), options());
    REQUIRE(opsOfKind(plan, OpKind::NoteDelay).size() == 1);

    PlanValues values;
    magda::engine::resolvePlanValues(plan, {track}, makeMaster(), values);
    REQUIRE(values.params != nullptr);
    magda::engine::ParamKey key;
    key.kind = magda::engine::ParamKey::Kind::ChainNoteDelay;
    key.scope = magda::engine::ParamKey::Scope::Rack;
    key.trackId = 1;
    key.rackId = 4;
    key.index = 10;
    CHECK(values.params->find(key) != magda::engine::INVALID_PARAM_ID);
}

TEST_CASE("Nested note delays add up", "[engine][notedelay][plan][3578]") {
    RackInfo inner;
    inner.id = 5;
    ChainInfo innerChain;
    innerChain.id = 20;
    innerChain.noteDelay = ms(15.0);
    innerChain.elements.push_back(makeDeviceElement(makeInstrument(200)));
    inner.chains = {innerChain};

    RackInfo outer;
    outer.id = 4;
    ChainInfo outerChain;
    outerChain.id = 10;
    outerChain.noteDelay = ms(30.0);
    outerChain.elements.push_back(makeRackElement(std::move(inner)));
    outer.chains = {outerChain};

    auto track = makeTrack(1);
    track.recordArmed = true;
    track.chain.fxChainElements.push_back(makeRackElement(std::move(outer)));
    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), options());
    REQUIRE(magda::engine::validatePlan(plan).empty());

    const auto delays = opsOfKind(plan, OpKind::NoteDelay);
    REQUIRE(delays.size() == 2);
    const auto* outerDelay = delays[0]->key.chainId == 10 ? delays[0] : delays[1];
    const auto* innerDelay = delays[0]->key.chainId == 20 ? delays[0] : delays[1];
    // The inner chain's delay reads the outer one's output.
    const auto outerIndex = static_cast<int>(outerDelay - plan.ops.data());
    CHECK(innerDelay->inputs[0].op == outerIndex);
}

TEST_CASE("A note-triggered modifier in a delayed chain hears the chain's delayed notes",
          "[engine][notedelay][plan][3578]") {
    auto instrument = makeInstrument(100);
    instrument.mods = createDefaultMods(1);
    instrument.mods[0].type = ModType::Envelope;
    instrument.mods[0].triggerMode = LFOTriggerMode::MIDI;
    instrument.mods[0].links.push_back(
        ModLink{ControlTarget::pluginParam(ChainNodePath::chainDevice(1, 4, 11, 101), 0), 1.0f,
                false, true});
    auto track = rackTrack(ms(30.0), instrument);

    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), options());
    REQUIRE(magda::engine::validatePlan(plan).empty());

    const PlanOp* chainTap = nullptr;
    const PlanOp* delay = opsOfKind(plan, OpKind::NoteDelay).front();
    for (const auto* op : opsOfKind(plan, OpKind::ModSource))
        if (op->key.chainId == 10)
            chainTap = op;
    REQUIRE(chainTap != nullptr);
    CHECK(chainTap->inputs[1].op == static_cast<int>(delay - plan.ops.data()));

    const auto table = magda::engine::compileParamTable(plan, {track}, makeMaster());
    REQUIRE(table.modifiers.size() >= 1);
    const auto mod = std::ranges::find_if(table.modifiers, [](const auto& m) {
        return m.key.scope == magda::engine::ParamKey::Scope::Device;
    });
    REQUIRE(mod != table.modifiers.end());
    CHECK(mod->noteDelayRack == 4);
    CHECK(mod->noteDelayChain == 10);
    CHECK(magda::engine::hearsNotesAt(*mod, chainTap->key));
}
