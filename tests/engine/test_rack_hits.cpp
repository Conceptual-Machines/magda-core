// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <memory>
#include <vector>

#include "core/RackInfo.hpp"
#include "core/StateSelectMessage.hpp"
#include "core/TrackInfo.hpp"
#include "exec/HitRouter.hpp"
#include "exec/PlanExecutor.hpp"
#include "exec/PlanValues.hpp"
#include "plan/PlanCompiler.hpp"
#include "plan/RenderPlan.hpp"
#include "tap/NoteOnTap.hpp"

// A rack whose chains have variations, of which each hit plays one (#3915, #3918).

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

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 64;
constexpr int kFade = 144;  // 3 ms
constexpr int kSoft = 30, kHard = 110;

class TimedSource final : public EngineMidiSource {
  public:
    void render(const BlockInfo&, juce::MidiBuffer& out) override {
        out.addEvents(next, 0, -1, 0);
        next.clear();
    }
    juce::MidiBuffer next;
};

/// Rings at a level from a note-on until all sound off, whatever its note-off says: a release
/// longer than the test.
class Ringer final : public EngineDevice {
  public:
    explicit Ringer(float level) : level_(level) {}
    void process(DeviceBlock& block) override {
        block.audio.clear();
        int from = 0;
        const auto fillTo = [&](int to) {
            if (ringing)
                for (std::size_t c = 0; c < block.audio.getNumChannels(); ++c)
                    for (int s = from; s < to; ++s)
                        block.audio.setSample(static_cast<int>(c), s, level_);
            from = to;
        };
        if (block.midiIn != nullptr)
            for (const auto metadata : *block.midiIn) {
                const auto message = metadata.getMessage();
                fillTo(metadata.samplePosition);
                if (message.isNoteOn()) {
                    ringing = true;
                    ++hits;
                } else if (message.isAllSoundOff()) {
                    ringing = false;
                    ++stops;
                } else if (message.isNoteOff()) {
                    ++noteOffs;
                }
            }
        fillTo(block.block.numSamples);
    }

    bool ringing = false;
    int hits = 0, stops = 0, noteOffs = 0;

  private:
    float level_;
};

ChainInfo layer(ChainId id, int variation, int velocityLow, int velocityHigh) {
    ChainInfo chain;
    chain.id = id;
    chain.variation = variation;
    chain.zones.velocityLow = velocityLow;
    chain.zones.velocityHigh = velocityHigh;
    DeviceInfo device;
    device.id = 100 + id;
    device.name = "Layer";
    device.pluginId = "magdasampler";
    device.isInstrument = true;
    device.deviceType = DeviceType::Instrument;
    device.format = PluginFormat::Internal;
    device.audioOutputChannels = 2;
    chain.elements.push_back(device);
    return chain;
}

/// A track whose one rack holds @p chains; chain n rings at the level 2^n.
struct HitHarness {
    std::vector<TrackInfo> tracks;
    TrackInfo master;
    std::map<DeviceId, std::unique_ptr<Ringer>> ringers;
    TimedSource source;
    PlanBindings bindings;
    PlanValues values;
    std::unique_ptr<RenderPlan> plan;
    std::unique_ptr<PlanExecutor> executor;
    engine::NoteOnTap tap;
    std::vector<float> heard;
    bool started = false;

    explicit HitHarness(std::vector<ChainInfo> chains,
                        VariationOrder order = VariationOrder::Forward, bool cut = false) {
        master.id = MASTER_TRACK_ID;
        master.type = TrackType::Master;
        master.name = "Master";

        TrackInfo track;
        track.id = 1;
        track.name = "Drums";
        track.audioOutputDevice = "master";
        track.recordArmed = true;
        track.midiInputDevice = "midi-hardware";
        auto rack = std::make_unique<RackInfo>();
        rack->id = 5;
        rack->variationOrder = order;
        rack->cutRepeats = cut;
        rack->chains = std::move(chains);
        track.chain.fxChainElements.push_back(std::move(rack));
        tracks.push_back(std::move(track));
        bindings.midiInputs[1] = &source;
        compile();
    }

    RackInfo& rack() {
        return getRack(tracks.front().chain.fxChainElements.front());
    }

    /// Takes the edited model over from the executor that is playing, as a session does.
    void compile() {
        auto next = std::make_unique<RenderPlan>(engine::compileRenderPlan(tracks, master));
        for (const auto& problem : engine::validatePlan(*next))
            FAIL_CHECK(problem);
        for (const auto& op : next->ops)
            if (op.kind == OpKind::Device) {
                auto& ringer = ringers[op.key.deviceId];
                if (ringer == nullptr)
                    ringer =
                        std::make_unique<Ringer>(static_cast<float>(1 << (op.key.deviceId - 100)));
                bindings.devices[op.key.deviceKey()] = ringer.get();
            } else if (op.key.role == engine::OpRole::RackChainSplit) {
                bindings.midiTaps[op.key] = &tap;
            }
        resolve(*next);
        auto taking = std::make_unique<PlanExecutor>();
        const auto messages = taking->prepare(
            *next, bindings, RenderContext{kSampleRate, kBlock, 2}, executor.get(), &values);
        for (const auto& message : messages)
            UNSCOPED_INFO("prepare: " << message);
        REQUIRE(taking->isPrepared());
        executor = std::move(taking);
        plan = std::move(next);
    }

    void resolve(const RenderPlan& current) {
        engine::resolvePlanValues(current, tracks, master, values);
    }

    void render(int blocks = 1) {
        for (int b = 0; b < blocks; ++b) {
            juce::AudioBuffer<float> output(2, kBlock);
            output.clear();
            BlockInfo block;
            block.numSamples = kBlock;
            block.continuous = true;
            block.started = std::exchange(started, false);
            executor->process(values, block, output);
            for (int s = 0; s < kBlock; ++s)
                heard.push_back(output.getSample(0, s));
        }
    }

    void send(const juce::MidiMessage& message, int at = 0) {
        source.next.addEvent(message, at);
    }

    /// The chains a hit at @p velocity played.
    std::vector<ChainId> hit(int velocity, int note = 60) {
        std::map<DeviceId, int> before;
        for (const auto& [id, ringer] : ringers)
            before[id] = ringer->hits;
        send(juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(velocity)));
        render();
        std::vector<ChainId> played;
        for (const auto& [id, ringer] : ringers)
            for (int n = before[id]; n < ringer->hits; ++n)
                played.push_back(id - 100);
        return played;
    }

    std::vector<ChainId> hits(int count, int velocity = 100) {
        std::vector<ChainId> played;
        for (int i = 0; i < count; ++i)
            for (const auto chain : hit(velocity))
                played.push_back(chain);
        return played;
    }
};

using Chains = std::vector<ChainId>;

/// Variations 1 to 3, each a soft chain under a hard one: 0, 1, 2 soft and 3, 4, 5 hard.
std::vector<ChainInfo> softAndHard() {
    return {layer(0, 1, 1, 64),   layer(1, 2, 1, 64),   layer(2, 3, 1, 64),
            layer(3, 1, 65, 127), layer(4, 2, 65, 127), layer(5, 3, 65, 127)};
}

std::vector<ChainInfo> fullRange(int count) {
    std::vector<ChainInfo> chains;
    for (int i = 0; i < count; ++i)
        chains.push_back(layer(i, i + 1, 1, 127));
    return chains;
}

}  // namespace

TEST_CASE("Soft and hard hits step through their own variations", "[engine][rack][hits][3915]") {
    HitHarness harness(softAndHard());
    CHECK(harness.hit(kSoft) == Chains{0});
    CHECK(harness.hit(kHard) == Chains{3});
    CHECK(harness.hit(kHard) == Chains{4});
    CHECK(harness.hit(kSoft) == Chains{1});
    CHECK(harness.hit(kHard) == Chains{5});
    CHECK(harness.hit(kSoft) == Chains{2});
    CHECK(harness.hit(kSoft) == Chains{0});
    CHECK(harness.hit(kHard) == Chains{3});
}

TEST_CASE("A rack plays its variations forward or backward", "[engine][rack][hits][3915]") {
    CHECK(HitHarness(fullRange(3)).hits(5) == Chains{0, 1, 2, 0, 1});
    CHECK(HitHarness(fullRange(3), VariationOrder::Backward).hits(5) == Chains{2, 1, 0, 2, 1});
}

TEST_CASE("Turns follow the variation numbers, not the order of the chains",
          "[engine][rack][hits][3915]") {
    HitHarness harness({layer(0, 3, 1, 127), layer(1, 1, 1, 127), layer(2, 2, 1, 127)});
    CHECK(harness.hits(4) == Chains{1, 2, 0, 1});
}

TEST_CASE("Random plays no chain twice in a row, and the same sequence every render",
          "[engine][rack][hits][3915]") {
    const auto sequence = HitHarness(fullRange(4), VariationOrder::Random).hits(64);
    REQUIRE(sequence.size() == 64);
    CHECK(std::ranges::adjacent_find(sequence) == sequence.end());
    for (ChainId chain = 0; chain < 4; ++chain)
        CHECK(std::ranges::count(sequence, chain) > 4);
    CHECK(HitHarness(fullRange(4), VariationOrder::Random).hits(64) == sequence);
}

TEST_CASE("The chains of one variation play together, and All on every hit",
          "[engine][rack][hits][3915]") {
    HitHarness harness(
        {layer(0, 1, 1, 127), layer(1, 1, 1, 127), layer(2, 2, 1, 127), layer(3, 0, 1, 127)});
    CHECK(harness.hit(100) == Chains{0, 1, 3});
    CHECK(harness.hit(100) == Chains{2, 3});
    CHECK(harness.hit(100) == Chains{0, 1, 3});
}

TEST_CASE("Muted chains take no turns, and a solo leaves only the soloed ones",
          "[engine][rack][hits][3915]") {
    HitHarness harness(fullRange(4));
    harness.rack().chains[1].muted = true;
    harness.resolve(*harness.plan);
    CHECK(harness.hits(4) == Chains{0, 2, 3, 0});

    harness.rack().chains[1].muted = false;
    harness.rack().chains[1].solo = harness.rack().chains[3].solo = true;
    harness.resolve(*harness.plan);
    CHECK(harness.hits(3) == Chains{1, 3, 1});
}

TEST_CASE("The sequence restarts with the transport", "[engine][rack][hits][3915]") {
    HitHarness harness(fullRange(3));
    CHECK(harness.hits(2) == Chains{0, 1});
    harness.started = true;
    CHECK(harness.hits(2) == Chains{0, 1});
}

TEST_CASE("An edit during playback leaves the sequence where it was",
          "[engine][rack][hits][3915]") {
    HitHarness harness(fullRange(3));
    CHECK(harness.hits(2) == Chains{0, 1});

    SECTION("a chain added") {
        harness.rack().chains.insert(harness.rack().chains.begin(), layer(3, 4, 1, 127));
        harness.compile();
        CHECK(harness.hits(3) == Chains{2, 3, 0});
    }
    SECTION("a chain removed") {
        harness.rack().chains.erase(harness.rack().chains.begin());
        harness.compile();
        CHECK(harness.hits(2) == Chains{2, 1});
    }
    SECTION("a velocity range changed") {
        harness.rack().chains[2].zones.velocityHigh = 50;
        harness.compile();
        CHECK(harness.hits(2) == Chains{0, 1});
        CHECK(harness.hit(kSoft) == Chains{2});
    }
}

TEST_CASE("A repeated note fades out the one before it in 3 ms when repeats are cut",
          "[engine][rack][hits][3915]") {
    HitHarness harness(fullRange(2), VariationOrder::Forward, true);
    harness.hit(100);
    harness.send(juce::MidiMessage::noteOff(1, 60));  // in release from here
    harness.render(4);
    REQUIRE(harness.heard.back() == Catch::Approx(1.0f));

    const auto at = harness.heard.size();
    harness.hit(100);
    harness.render(6);
    CHECK(harness.heard[at + kFade / 2] > 2.1f);
    CHECK(harness.heard[at + kFade / 2] < 2.9f);
    for (auto s = at + kFade + 1; s < harness.heard.size(); ++s)
        REQUIRE(harness.heard[s] == Catch::Approx(2.0f));
    CHECK(harness.ringers[100]->noteOffs == 1);
    CHECK_FALSE(harness.ringers[100]->ringing);

    // Hit again it sounds its new note alone, not what was faded out.
    harness.hit(100);
    harness.render(6);
    CHECK(harness.heard.back() == Catch::Approx(1.0f));
}

TEST_CASE("A chain cut and hit again within the fade keeps the new note",
          "[engine][rack][hits][3915]") {
    HitHarness harness(fullRange(2), VariationOrder::Forward, true);
    for (const int at : {0, 20, 40})
        harness.send(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)), at);
    harness.render(6);
    CHECK(harness.ringers[100]->hits == 2);
    CHECK(harness.ringers[100]->ringing);
    CHECK_FALSE(harness.ringers[101]->ringing);
    CHECK(harness.heard.back() == Catch::Approx(1.0f));
}

TEST_CASE("Only a repeat of the same note cuts, and only when asked to",
          "[engine][rack][hits][3915]") {
    SECTION("off") {
        HitHarness harness(fullRange(2));
        harness.hits(2);
        harness.render(6);
        CHECK(harness.heard.back() == Catch::Approx(3.0f));
    }
    SECTION("another note") {
        HitHarness harness(fullRange(2), VariationOrder::Forward, true);
        harness.hit(100, 60);
        harness.hit(100, 62);
        harness.render(6);
        CHECK(harness.heard.back() == Catch::Approx(3.0f));
    }
    SECTION("a chain that plays on every hit") {
        HitHarness harness({layer(0, 1, 1, 127), layer(1, 2, 1, 127), layer(2, 0, 1, 127)},
                           VariationOrder::Forward, true);
        harness.hits(2);
        harness.render(6);
        CHECK(harness.ringers[102]->stops == 0);
        CHECK(harness.heard.back() == Catch::Approx(6.0f));
    }
}

TEST_CASE("Cut repeats follow an edit during playback", "[engine][rack][hits][3915]") {
    HitHarness harness(fullRange(2), VariationOrder::Forward, true);
    harness.hit(100);
    harness.rack().chains.insert(harness.rack().chains.begin(), layer(2, 3, 1, 127));
    harness.compile();
    harness.hit(100);
    harness.render(6);
    CHECK(harness.heard.back() == Catch::Approx(2.0f));
}

TEST_CASE("Keys pick the variation until the next one, and sound nothing",
          "[engine][rack][hits][3918]") {
    HitHarness harness(
        {layer(0, 1, 1, 127), layer(1, 2, 1, 127), layer(2, 3, 1, 127), layer(3, 0, 1, 127)});
    harness.rack().variationKeys = true;
    harness.compile();

    // No turns: variation 1 until a key is pressed.
    CHECK(harness.hit(100) == Chains{0, 3});
    CHECK(harness.hit(100) == Chains{0, 3});
    CHECK(harness.tap.variation() == 1);
    CHECK(harness.hit(100, 1).empty());
    CHECK(harness.tap.variation() == 2);
    CHECK(harness.hit(100) == Chains{1, 3});
    CHECK(harness.hit(100, 2).empty());
    CHECK(harness.hit(100) == Chains{2, 3});

    // The last key played stays when it is let go, and over a transport start.
    for (const int key : {2, 1})
        harness.send(juce::MidiMessage::noteOff(1, key));
    CHECK(harness.hit(100) == Chains{2, 3});
    harness.started = true;
    CHECK(harness.hit(100) == Chains{2, 3});
    for (const auto& [id, ringer] : harness.ringers)
        CHECK(ringer->noteOffs == 0);

    // The key past the last variation is an ordinary note.
    CHECK(harness.hit(100, 3) == Chains{2, 3});
    CHECK(harness.hit(100, 0).empty());

    SECTION("off again, the turns are back") {
        harness.rack().variationKeys = false;
        harness.compile();
        CHECK(harness.hit(100, 1) == Chains{0, 3});
        CHECK(harness.tap.variation() == 0);
        CHECK(harness.hit(100, 1) == Chains{1, 3});
    }
    SECTION("a hit without the picked variation plays the lowest it has") {
        harness.rack().chains[0].zones.velocityLow = 90;
        harness.compile();
        CHECK(harness.hit(kSoft) == Chains{1, 3});
    }
}

TEST_CASE("The articulation lane picks the variation until the transport starts",
          "[engine][rack][hits][3921]") {
    HitHarness harness(fullRange(3));
    const auto select = [&](RackId rack, int variation) {
        const auto bytes =
            StateSelectMessage{StateSelectMessage::rackTarget(rack), variation - 1}.bytes();
        harness.source.next.addEvent(bytes.data(), StateSelectMessage::kSize, 0);
    };

    SECTION("in place of the turns") {
        CHECK(harness.hits(2) == Chains{0, 1});
        select(5, 1);
        CHECK(harness.hits(3) == Chains{0, 0, 0});
        CHECK(harness.tap.variation() == 1);
        // Another rack's, and a device's that has this rack's id.
        select(6, 2);
        const auto device = StateSelectMessage{5, 1}.bytes();
        harness.source.next.addEvent(device.data(), StateSelectMessage::kSize, 0);
        CHECK(harness.hits(2) == Chains{0, 0});
        harness.started = true;
        CHECK(harness.hits(4) == Chains{0, 1, 2, 0});
    }
    SECTION("over the keys, until one is played") {
        harness.rack().variationKeys = true;
        harness.compile();
        select(5, 3);
        CHECK(harness.hits(2) == Chains{2, 2});
        CHECK(harness.hit(100, 1).empty());
        CHECK(harness.hits(2) == Chains{1, 1});
    }
    SECTION("while it has one, over an edit") {
        select(5, 3);
        CHECK(harness.hits(1) == Chains{2});
        harness.rack().chains.pop_back();
        harness.compile();
        CHECK(harness.hits(2) == Chains{0, 1});
    }
}

TEST_CASE("A rack without variations compiles without the turns' ops",
          "[engine][rack][hits][3915]") {
    const auto compile = [](auto&& edit) {
        HitHarness harness(softAndHard());
        for (auto& chain : harness.rack().chains)
            chain.variation = 0;
        edit(harness.rack());
        return engine::compileRenderPlan(harness.tracks, harness.master);
    };
    const auto plain = compile([](RackInfo&) {});
    const auto configured = compile([](RackInfo& rack) {
        rack.variationOrder = VariationOrder::Random;
        rack.cutRepeats = true;
        rack.variationKeys = true;
    });
    CHECK(std::ranges::none_of(plain.ops, [](const auto& op) {
        return op.key.role == OpRole::RackChainCut || !op.hitRoutes.empty();
    }));
    CHECK(engine::planFingerprint(plain) == engine::planFingerprint(configured));
}
