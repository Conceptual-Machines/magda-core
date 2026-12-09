// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <vector>

#include "core/TrackInfo.hpp"
#include "param/ModRuntime.hpp"
#include "param/ParamResolve.hpp"
#include "param/ParamTableCompiler.hpp"
#include "plan/PlanCompiler.hpp"

/**
 * @file test_mod_note_timing.cpp
 * @brief Note-triggered modifiers take effect at the note's sample (#3530), or a start delay
 *        after it (#3531), scaled by its velocity (#3532).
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

Catch::Approx approx(float value) {
    return Catch::Approx(value).margin(1e-4);
}

constexpr double kSampleRate = 48000.0;

BlockInfo blockOf(int numSamples) {
    BlockInfo block;
    block.numSamples = numSamples;
    return block;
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

    ParameterInfo info(0, "Level", "", 0.0f, 1.0f, 0.0f);
    info.currentValue = 0.0f;
    device.parameters.push_back(info);
    return device;
}

/// A note-triggered modifier of @p type on track 1, linked at full depth to its device's level.
/// The envelope's stages are 480 samples each, linear, with a sustain of a half.
TrackInfo trackWith(ModType type, ChainNoteDelay startDelay = {}) {
    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(makeDeviceElement(makeDevice(7)));
    track.mods = createDefaultMods(1);
    track.mods[0].type = type;
    track.mods[0].triggerMode = LFOTriggerMode::MIDI;
    track.mods[0].running = false;
    track.mods[0].envAttackMs = 10.0f;
    track.mods[0].envDecayMs = 10.0f;
    track.mods[0].envSustain = 0.5f;
    track.mods[0].envReleaseMs = 10.0f;
    track.mods[0].startDelay = startDelay;
    track.mods[0].links.push_back(ModLink{
        ControlTarget::pluginParam(ChainNodePath::topLevelDevice(1, 7), 0), 1.0f, false, true});
    return track;
}

ParamKey deviceParam() {
    ParamKey key;
    key.kind = ParamKey::Kind::DeviceParam;
    key.scope = ParamKey::Scope::Device;
    key.trackId = 1;
    key.device = magda::engine::DeviceKey{ChainSegment::Fx, 7};
    key.index = 0;
    return key;
}

/// The table for @p track, with its device's level reading inside the block when @p segmented.
ParamTable tableFor(const TrackInfo& track, bool segmented) {
    auto master = makeTrack(MASTER_TRACK_ID);
    master.type = TrackType::Master;
    master.audioOutputDevice = {};

    const std::vector<TrackInfo> tracks{track};
    const auto plan = compileRenderPlan(tracks, master);
    auto table = compileParamTable(plan, tracks, master, {});

    const auto param = table.find(deviceParam());
    REQUIRE(param != magda::engine::INVALID_PARAM_ID);
    table.specs[static_cast<std::size_t>(param)].segmentAccurate = segmented;
    return table;
}

struct Harness {
    explicit Harness(const ParamTable& table, int maxBlock = 2048)
        : links(static_cast<std::size_t>(std::max(table.maxLinksPerParam, 1))),
          segments(static_cast<std::size_t>(ResolvedParams::kDefaultSegmentCapacity)) {
        values.prepare(table.size());
        mods.prepare(table, magda::engine::RenderContext{kSampleRate, maxBlock, 2});
        param = table.find(deviceParam());
    }

    void run(const ParamTable& table, int numSamples) {
        resolveParams(table, values, links, segments, blockOf(numSamples), &mods);
    }

    ResolvedParams values;
    ModRuntime mods;
    std::vector<ModContribution> links;
    std::vector<ParamSegment> segments;
    magda::engine::ParamId param = magda::engine::INVALID_PARAM_ID;
};

/// What the level reads at every sample of @p total, rendered @p blockSize at a time, with a
/// note held from sample @p on to sample @p off.
std::vector<float> render(const ParamTable& table, int blockSize, int total, int on, int off) {
    Harness harness(table);
    std::vector<float> out;
    out.reserve(static_cast<std::size_t>(total));

    for (int start = 0; start < total; start += blockSize) {
        const int numSamples = std::min(blockSize, total - start);
        if (on >= start && on < start + numSamples)
            harness.mods.queueNote(0, table, blockOf(512), on - start, ModNote::On);
        if (off >= start && off < start + numSamples)
            harness.mods.queueNote(0, table, blockOf(512), off - start, ModNote::Off);

        harness.run(table, numSamples);
        const auto values = harness.values[harness.param];
        for (int i = 0; i < numSamples; ++i)
            out.push_back(values.valueAt(i));
    }
    return out;
}

}  // namespace

TEST_CASE("A note-triggered envelope opens at its note's sample", "[engine][mod][3530]") {
    const auto table = tableFor(trackWith(ModType::Envelope), true);
    Harness harness(table);

    harness.mods.queueNote(0, table, blockOf(512), 300, ModNote::On);
    harness.run(table, 512);

    const auto values = harness.values[harness.param];
    const auto segments = values.segments();
    REQUIRE(segments.size() == 2);
    CHECK(segments[0].startSample == 0);
    CHECK(segments[1].startSample == 300);

    // Shut up to the note, then a quarter of the way up a 480-sample attack 120 samples on.
    CHECK(values.valueAt(299) == approx(0.0f));
    CHECK(values.valueAt(300) == approx(0.0f));
    CHECK(values.valueAt(420) == approx(0.25f));

    // What a parameter read once per block sees: where the envelope ended the block.
    CHECK(harness.mods.value(0) == approx(212.0f / 480.0f));
}

TEST_CASE("A parameter read once per block keeps one value for it", "[engine][mod][3530]") {
    const auto table = tableFor(trackWith(ModType::Envelope), false);
    Harness harness(table);

    harness.mods.queueNote(0, table, blockOf(512), 300, ModNote::On);
    harness.run(table, 512);

    const auto values = harness.values[harness.param];
    REQUIRE(values.numSegments() == 1);
    CHECK(values.isConstant());
    CHECK(values.value() == approx(212.0f / 480.0f));
}

TEST_CASE("A note-triggered envelope renders the same at any block size", "[engine][mod][3530]") {
    const auto table = tableFor(trackWith(ModType::Envelope), true);
    constexpr int kTotal = 8192;

    const auto reference = render(table, 64, kTotal, 1000, 5000);

    // Up through the attack's corner and down to the sustain, then the release after the note.
    CHECK(reference[1000 + 480] == approx(1.0f));
    CHECK(reference[1000 + 960] == approx(0.5f));
    CHECK(reference[5000 + 240] == approx(0.25f));
    CHECK(reference[5000 + 480] == approx(0.0f));

    const auto blockSize = GENERATE(512, 2048);
    CAPTURE(blockSize);
    const auto rendered = render(table, blockSize, kTotal, 1000, 5000);

    float worst = 0.0f;
    for (std::size_t i = 0; i < rendered.size(); ++i)
        worst = std::max(worst, std::abs(rendered[i] - reference[i]));
    CHECK(worst < 1e-4f);
}

TEST_CASE("A note-triggered LFO restarts at its note's sample", "[engine][mod][3530]") {
    const auto table = tableFor(trackWith(ModType::LFO), true);
    Harness noted(table);
    Harness quiet(table);

    // Into the cycle first, so a restart has somewhere to move it from.
    for (int i = 0; i < 20; ++i) {
        noted.run(table, 512);
        quiet.run(table, 512);
    }

    noted.mods.queueNote(0, table, blockOf(512), 300, ModNote::On);
    noted.run(table, 512);
    quiet.run(table, 512);

    const auto shape = noted.mods.shape(0);
    REQUIRE(shape.size() == 2);
    CHECK(shape[1].startSample == 300);

    const auto before = noted.values[noted.param];
    const auto after = quiet.values[quiet.param];
    CHECK(before.valueAt(299) == approx(after.valueAt(299)));
}

TEST_CASE("A burst of notes too dense to queue leaves no note held", "[engine][mod][3530]") {
    const auto table = tableFor(trackWith(ModType::Envelope), true);
    Harness harness(table);

    for (int i = 0; i < 40; ++i) {
        harness.mods.queueNote(0, table, blockOf(512), i * 10, ModNote::On);
        harness.mods.queueNote(0, table, blockOf(512), i * 10 + 5, ModNote::Off);
    }
    harness.run(table, 512);

    const auto* state = harness.mods.state(0);
    REQUIRE(state != nullptr);
    CHECK(state->adsr.heldNotes == 0);
    CHECK(state->adsr.gated);
}

namespace {

ChainNoteDelay delayMs(double ms) {
    ChainNoteDelay delay;
    delay.ms = ms;
    return delay;
}

constexpr int kKey = 60;

}  // namespace

TEST_CASE("A start delay opens the gate that long after the note, across blocks",
          "[engine][mod][3531]") {
    const auto table = tableFor(trackWith(ModType::Envelope, delayMs(5.0)), true);
    Harness harness(table);

    // 5 ms at 48 kHz is 240 samples: a note at 400 starts at 640, sample 128 of the next block.
    harness.mods.queueNote(0, table, blockOf(512), 400, ModNote::On, kKey);
    harness.run(table, 512);
    CHECK(harness.values[harness.param].valueAt(511) == approx(0.0f));

    harness.run(table, 512);
    const auto shape = harness.mods.shape(0);
    REQUIRE(shape.size() >= 2);
    CHECK(shape[1].startSample == 128);

    const auto values = harness.values[harness.param];
    CHECK(values.valueAt(127) == approx(0.0f));
    CHECK(values.valueAt(128 + 120) == approx(0.25f));
}

TEST_CASE("A note-off before the start delay ends cancels the start", "[engine][mod][3531]") {
    const auto table = tableFor(trackWith(ModType::Envelope, delayMs(5.0)), true);
    Harness harness(table);

    harness.mods.queueNote(0, table, blockOf(512), 100, ModNote::On, kKey);
    harness.mods.queueNote(0, table, blockOf(512), 200, ModNote::Off, kKey);
    for (int i = 0; i < 4; ++i) {
        harness.run(table, 512);
        CHECK(harness.values[harness.param].valueAt(511) == approx(0.0f));
    }
    CHECK(harness.mods.state(0)->adsr.heldNotes == 0);

    SECTION("but not another note's start") {
        harness.mods.queueNote(0, table, blockOf(512), 100, ModNote::On, kKey);
        harness.mods.queueNote(0, table, blockOf(512), 200, ModNote::Off, kKey + 1);
        harness.run(table, 512);
        CHECK(harness.mods.state(0)->adsr.heldNotes == 1);
    }
}

TEST_CASE("A note-off after the start releases the envelope", "[engine][mod][3531]") {
    const auto table = tableFor(trackWith(ModType::Envelope, delayMs(5.0)), true);
    Harness harness(table);

    harness.mods.queueNote(0, table, blockOf(512), 0, ModNote::On, kKey);
    harness.mods.queueNote(0, table, blockOf(512), 400, ModNote::Off, kKey);
    harness.run(table, 512);

    // Started at 240 and held until 400: a third of the way up, then releasing from there.
    const auto values = harness.values[harness.param];
    CHECK(values.valueAt(400) == approx(160.0f / 480.0f));
    CHECK(values.valueAt(511) < values.valueAt(400));
    CHECK(harness.mods.state(0)->adsr.heldNotes == 0);
}

TEST_CASE("A synced start delay is a note value at the tempo", "[engine][mod][3531]") {
    ChainNoteDelay delay;
    delay.mode = ChainNoteDelay::Mode::Synced;
    delay.noteValue = 6;  // 1/16
    REQUIRE(ChainNoteDelay::kNoteValues[6].beats == 0.25);

    const auto table = tableFor(trackWith(ModType::Envelope, delay), true);
    Harness harness(table);

    // A sixteenth at the default tempo: a quarter beat is 6000 samples at 120 BPM and 48 kHz,
    // so the start lands at sample 368 of the twelfth block.
    REQUIRE(DEFAULT_BPM == 120.0);
    harness.mods.queueNote(0, table, blockOf(512), 0, ModNote::On, kKey);
    for (int i = 0; i < 11; ++i)
        harness.run(table, 512);
    CHECK(harness.values[harness.param].valueAt(511) == approx(0.0f));

    harness.run(table, 512);
    const auto shape = harness.mods.shape(0);
    REQUIRE(shape.size() >= 2);
    CHECK(shape[1].startSample == 368);
}

namespace {

TrackInfo velocityTrack(float depth, float curve = 0.0f) {
    auto track = trackWith(ModType::Envelope);
    track.mods[0].velocityDepth = depth;
    track.mods[0].velocityCurve = curve;
    return track;
}

/// The sustain level of an envelope opened at sample 0 by velocity @p v, at sample 1023.
float sustainAt(const ParamTable& table, float v) {
    Harness harness(table);
    harness.mods.queueNote(0, table, blockOf(512), 0, ModNote::On, kKey, v);
    harness.run(table, 512);
    harness.run(table, 512);
    return harness.values[harness.param].valueAt(511);
}

}  // namespace

TEST_CASE("Velocity scales a note-triggered envelope by its depth", "[engine][mod][3532]") {
    const auto table = tableFor(velocityTrack(1.0f), true);

    const float loud = sustainAt(table, 1.0f);
    const float soft = sustainAt(table, 32.0f / 127.0f);
    CHECK(loud == approx(0.5f));
    CHECK(soft == approx(loud * 32.0f / 127.0f));

    SECTION("half the depth goes half the way") {
        const auto half = tableFor(velocityTrack(0.5f), true);
        CHECK(sustainAt(half, 0.0f) == approx(0.25f));
    }
}

TEST_CASE("A velocity depth of 0 gives every note the full output", "[engine][mod][3532]") {
    const auto table = tableFor(velocityTrack(0.0f), true);
    CHECK(sustainAt(table, 1.0f) == approx(0.5f));
    CHECK(sustainAt(table, 0.1f) == approx(0.5f));
}

TEST_CASE("The velocity curve bends the response between its ends", "[engine][mod][3532]") {
    magda::engine::ParamModifier modifier;
    modifier.velocityDepth = 1.0f;

    for (const float curve : {-0.5f, 0.5f}) {
        modifier.velocityCurve = curve;
        CAPTURE(curve);
        CHECK(ModRuntime::velocityScaleFor(modifier, 0.0f) == approx(0.0f));
        CHECK(ModRuntime::velocityScaleFor(modifier, 1.0f) == approx(1.0f));
    }

    modifier.velocityCurve = -0.5f;
    const float low = ModRuntime::velocityScaleFor(modifier, 0.5f);
    modifier.velocityCurve = 0.5f;
    const float high = ModRuntime::velocityScaleFor(modifier, 0.5f);
    CHECK(low != approx(0.5f));
    CHECK(high != approx(0.5f));
    CHECK((low < 0.5f) != (high < 0.5f));
}

TEST_CASE("Each note's velocity holds until the next note", "[engine][mod][3532]") {
    const auto table = tableFor(velocityTrack(1.0f), true);
    Harness harness(table);

    harness.mods.queueNote(0, table, blockOf(512), 0, ModNote::On, kKey, 1.0f);
    harness.run(table, 512);
    harness.run(table, 512);
    CHECK(harness.values[harness.param].valueAt(511) == approx(0.5f));

    // A softer note while the first is held retriggers from where the envelope is, scaled.
    harness.mods.queueNote(0, table, blockOf(512), 0, ModNote::On, kKey + 1, 0.5f);
    harness.run(table, 512);
    harness.run(table, 512);
    harness.run(table, 512);
    CHECK(harness.values[harness.param].valueAt(511) == approx(0.25f));
}
