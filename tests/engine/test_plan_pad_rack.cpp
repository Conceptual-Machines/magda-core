// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "core/ControlTarget.hpp"
#include "core/DrumGridPads.hpp"
#include "core/RackInfo.hpp"
#include "core/TrackInfo.hpp"
#include "exec/PlanValues.hpp"
#include "exec/RuntimeStateStore.hpp"
#include "param/ModSources.hpp"
#include "param/ParamKey.hpp"
#include "param/ParamTableCompiler.hpp"
#include "plan/PlanCompiler.hpp"
#include "plan/PlanDump.hpp"
#include "plan/RenderPlan.hpp"

// Compiling a pad-per-chain device (#2200). The device never becomes an op:
// its pads are instrument chains, each gated to the notes its range claims.

using namespace magda;
using magda::engine::OpKind;
using magda::engine::OpRole;
using magda::engine::RenderPlan;

namespace {

TrackInfo makeTrack(TrackId id) {
    TrackInfo track;
    track.id = id;
    track.name = "Track " + juce::String(id);
    track.audioOutputDevice = "master";
    return track;
}

TrackInfo makeMaster() {
    auto master = makeTrack(MASTER_TRACK_ID);
    master.type = TrackType::Master;
    master.audioOutputDevice = {};
    return master;
}

DeviceInfo makePadInstrument(DeviceId id) {
    DeviceInfo device;
    device.id = id;
    device.name = "Sampler " + juce::String(id);
    device.pluginId = "magdasampler";
    device.isInstrument = true;
    device.deviceType = DeviceType::Instrument;
    device.format = PluginFormat::Internal;
    device.audioOutputChannels = 2;
    // What the device's own processor puts there. The model owns which pads
    // exist and what sits on them, but a parameter's name and range are the
    // plugin's to report, so a pad device reaches the compiler with parameters
    // only once its plugin has been built. Without them the table allocates no
    // window and the device runs at its defaults.
    device.parameters.push_back(ParameterInfo(0, "Level", "", 0.0f, 1.0f, 0.5f));
    return device;
}

ChainInfo makePad(ChainId id, int lowNote, int highNote, int rootNote, DeviceId deviceId) {
    ChainInfo pad;
    pad.id = id;
    pad.name = "Pad " + juce::String(id);
    pad.lowNote = lowNote;
    pad.highNote = highNote;
    pad.rootNote = rootNote;
    pad.elements.push_back(makePadInstrument(deviceId));
    return pad;
}

/// A Drum Grid with two pads, as the projection produces one.
DeviceInfo makeDrumGrid(DeviceId id, std::vector<ChainInfo> pads) {
    DeviceInfo drumGrid;
    drumGrid.id = id;
    drumGrid.name = "Drum Grid";
    drumGrid.pluginId = "drumgrid";
    drumGrid.isInstrument = true;
    drumGrid.deviceType = DeviceType::Instrument;
    drumGrid.format = PluginFormat::Internal;

    auto rack = std::make_unique<RackInfo>();
    rack->id = padRackIdFor(id);
    rack->chains = std::move(pads);
    drumGrid.pads.reset(std::move(rack));

    return drumGrid;
}

RenderPlan compileWith(DeviceInfo drumGrid) {
    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(std::move(drumGrid));
    return magda::engine::compileRenderPlan({track}, makeMaster(), {});
}

std::vector<const magda::engine::PlanOp*> opsOfKind(const RenderPlan& plan, OpKind kind) {
    std::vector<const magda::engine::PlanOp*> found;
    for (const auto& op : plan.ops)
        if (op.kind == kind)
            found.push_back(&op);
    return found;
}

/** @brief Taps every pad's gate, as a host drawing a Drum Grid does. */
class PadTapFactory final : public magda::engine::RuntimeStateFactory {
  public:
    std::unique_ptr<magda::engine::NoteOnTap> createNoteOnTap(
        const magda::engine::OpKey& key) override {
        return key.role == OpRole::PadNoteGate ? std::make_unique<magda::engine::NoteOnTap>()
                                               : nullptr;
    }
};

std::set<ChainId> tappedPads(const magda::engine::RuntimeStateStore& store) {
    std::set<ChainId> pads;
    store.forEachNoteOnTap([&pads](const magda::engine::OpKey& key, magda::engine::NoteOnTap&) {
        pads.insert(key.chainId);
    });
    return pads;
}

}  // namespace

TEST_CASE("A pad rack compiles to a well formed plan", "[engine][plan][padrack]") {
    const auto plan =
        compileWith(makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 40, 60, 102)}));

    const auto problems = magda::engine::validatePlan(plan);
    for (const auto& problem : problems)
        UNSCOPED_INFO("validate: " << problem);
    CHECK(problems.empty());

    for (const auto& diagnostic : plan.diagnostics)
        UNSCOPED_INFO("diagnostic: " << diagnostic);
}

TEST_CASE("Each pad gets its own note gate", "[engine][plan][padrack]") {
    const auto plan =
        compileWith(makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 40, 60, 102)}));

    const auto gates = opsOfKind(plan, OpKind::MidiNoteGate);
    REQUIRE(gates.size() == 2);

    CHECK(gates[0]->noteGateLow == 36);
    CHECK(gates[0]->noteGateHigh == 36);
    CHECK(gates[0]->noteGateTranspose == 24);

    CHECK(gates[1]->noteGateLow == 38);
    CHECK(gates[1]->noteGateHigh == 40);
    CHECK(gates[1]->noteGateTranspose == 22);

    // Keyed apart, or the differ carries one pad into the other.
    CHECK_FALSE(gates[0]->key == gates[1]->key);
}

TEST_CASE("A Drum Grid itself is never a device op", "[engine][plan][padrack]") {
    const auto plan =
        compileWith(makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 40, 60, 102)}));

    for (const auto* op : opsOfKind(plan, OpKind::Device))
        CHECK(op->key.deviceId != 10);

    // The pads' own devices are what run.
    std::vector<DeviceId> deviceIds;
    for (const auto* op : opsOfKind(plan, OpKind::Device))
        deviceIds.push_back(op->key.deviceId);
    CHECK(std::find(deviceIds.begin(), deviceIds.end(), 101) != deviceIds.end());
    CHECK(std::find(deviceIds.begin(), deviceIds.end(), 102) != deviceIds.end());
}

TEST_CASE("A pad that answers to every note needs no gate", "[engine][plan][padrack]") {
    auto pad = makePad(0, 0, -1, 0, 101);
    REQUIRE(pad.answersToEveryNote());

    const auto plan = compileWith(makeDrumGrid(10, {std::move(pad)}));
    CHECK(opsOfKind(plan, OpKind::MidiNoteGate).empty());
}

TEST_CASE("A bypassed Drum Grid passes the chain through", "[engine][plan][padrack]") {
    auto drumGrid = makeDrumGrid(10, {makePad(0, 36, 36, 60, 101)});
    drumGrid.bypassed = true;

    const auto plan = compileWith(std::move(drumGrid));
    CHECK(opsOfKind(plan, OpKind::MidiNoteGate).empty());
    for (const auto* op : opsOfKind(plan, OpKind::Device))
        CHECK(op->key.deviceId != 101);
}

TEST_CASE("A bypassed pad is left out of the mix", "[engine][plan][padrack]") {
    auto quiet = makePad(1, 38, 40, 60, 102);
    quiet.bypassed = true;

    const auto plan =
        compileWith(makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), std::move(quiet)}));

    REQUIRE(opsOfKind(plan, OpKind::MidiNoteGate).size() == 1);
    for (const auto* op : opsOfKind(plan, OpKind::Device))
        CHECK(op->key.deviceId != 102);
}

TEST_CASE("A Drum Grid inside a rack compiles", "[engine][plan][padrack]") {
    // 1.0.0-drumgrid-rack.mgd's shape: the pad rack is nested in a user rack, so
    // the pad ops carry the pad rack's id while the chain around them carries
    // the outer rack's.
    auto chain = ChainInfo{};
    chain.id = 1;
    chain.elements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 40, 60, 102)}));

    auto rack = std::make_unique<RackInfo>();
    rack->id = 1;
    rack->chains.push_back(std::move(chain));

    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(std::move(rack));

    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), {});

    const auto problems = magda::engine::validatePlan(plan);
    for (const auto& problem : problems)
        UNSCOPED_INFO("validate: " << problem);
    CHECK(problems.empty());

    CHECK(opsOfKind(plan, OpKind::MidiNoteGate).size() == 2);
}

TEST_CASE("A pad device with no id is reported, not compiled to a broken plan",
          "[engine][plan][padrack]") {
    // Both corpus projects are old enough that their pad plugins carry no
    // DeviceId: a Drum Grid allocates one when it restores a plugin, so they
    // arrive on capture and not at load. Two such devices in one pad would key
    // the same op, and a malformed plan costs the whole project rather than the
    // pad.
    auto pad = makePad(0, 36, 36, 60, INVALID_DEVICE_ID);
    auto effect = makePadInstrument(INVALID_DEVICE_ID);
    effect.isInstrument = false;
    effect.deviceType = DeviceType::Effect;
    pad.elements.push_back(std::move(effect));

    const auto plan = compileWith(makeDrumGrid(10, {std::move(pad)}));

    const auto problems = magda::engine::validatePlan(plan);
    for (const auto& problem : problems)
        UNSCOPED_INFO("validate: " << problem);
    CHECK(problems.empty());

    const auto said = std::ranges::any_of(plan.diagnostics, [](const std::string& diagnostic) {
        return diagnostic.find("no device id") != std::string::npos;
    });
    CHECK(said);
}

TEST_CASE("A pad's mix keeps the Drum Grid's slot gain and meter", "[engine][plan][padrack]") {
    // An expanded Drum Grid is still a device in the chain: what it made has to
    // pass its slot's gain and meter before it reaches the bus, the way every
    // other instrument's output does.
    const auto plan = compileWith(makeDrumGrid(10, {makePad(0, 36, 36, 60, 101)}));

    const auto gains = opsOfKind(plan, OpKind::Gain);
    const auto slotGain = std::ranges::find_if(gains, [](const magda::engine::PlanOp* op) {
        return op->key.role == OpRole::DeviceGain && op->key.deviceId == 10;
    });
    REQUIRE(slotGain != gains.end());

    const auto meters = opsOfKind(plan, OpKind::Meter);
    CHECK(std::ranges::any_of(meters, [](const magda::engine::PlanOp* op) {
        return op->key.role == OpRole::DeviceMeter && op->key.deviceId == 10;
    }));
}

namespace {

/// Pad @p padId's channel on grid @p gridId, a child of @p gridTrackId (#3010).
TrackInfo makePadChannel(TrackId id, TrackId gridTrackId, DeviceId gridId, ChainId padId) {
    auto channel = makeTrack(id);
    channel.type = TrackType::Pad;
    channel.parentId = gridTrackId;
    channel.padLink = PadChannelLink{gridId, padId};
    channel.audioOutputDevice = "track:" + juce::String(gridTrackId);
    return channel;
}

const magda::engine::PlanOp* findOp(const RenderPlan& plan, OpRole role, TrackId trackId) {
    const auto found = std::ranges::find_if(plan.ops, [&](const magda::engine::PlanOp& op) {
        return op.key.role == role && op.key.trackId == trackId;
    });
    return found == plan.ops.end() ? nullptr : &*found;
}

std::size_t mainMixInputs(const RenderPlan& plan) {
    const auto mixes = opsOfKind(plan, OpKind::MixAudio);
    const auto mainMix = std::ranges::find_if(mixes, [](const magda::engine::PlanOp* op) {
        return op->key.role == OpRole::RackMix && op->key.index == 0 &&
               op->key.chainId == INVALID_CHAIN_ID;
    });
    return mainMix == mixes.end() ? 0 : (*mainMix)->inputs.size();
}

}  // namespace

TEST_CASE("A pad's channel strip compiles inside its grid", "[engine][plan][padrack][3010]") {
    // The channel feeds back into the grid's own mix, so it cannot wait for its
    // turn in the track order: the grid's track would already be compiled.
    auto grid = makeTrack(1);
    grid.chain.fxChainElements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 38, 60, 102)}));
    grid.childIds = {2};
    const auto channel = makePadChannel(2, 1, 10, 0);

    const auto plan = magda::engine::compileRenderPlan({grid, channel}, makeMaster(), {});

    CHECK(plan.diagnostics.empty());
    CHECK(magda::engine::validatePlan(plan).empty());
    CHECK(findOp(plan, OpRole::TrackFader, 2) != nullptr);
    CHECK(findOp(plan, OpRole::TrackMute, 2) != nullptr);
    // Both pads reach the grid's mix: one through its channel, one directly.
    CHECK(mainMixInputs(plan) == 2);
}

TEST_CASE("A pad channel routed elsewhere leaves the grid's mix", "[engine][plan][padrack][3010]") {
    auto grid = makeTrack(1);
    grid.chain.fxChainElements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 38, 60, 102)}));
    grid.childIds = {2};
    auto channel = makePadChannel(2, 1, 10, 0);
    auto bus = makeTrack(3);
    bus.type = TrackType::Group;
    channel.audioOutputDevice = "track:3";

    // The bus stands before the grid's track, so the order has to come from the
    // channel's route, taken as the grid's.
    const auto plan = magda::engine::compileRenderPlan({bus, grid, channel}, makeMaster(), {});

    CHECK(plan.diagnostics.empty());
    CHECK(magda::engine::validatePlan(plan).empty());
    CHECK(mainMixInputs(plan) == 1);
    const auto* busInput = findOp(plan, OpRole::TrackAudioInput, 3);
    REQUIRE(busInput != nullptr);
    CHECK(busInput->inputs.size() == 1);
}

TEST_CASE("A soloed pad channel keeps its grid's track audible", "[engine][plan][padrack][3010]") {
    auto grid = makeTrack(1);
    grid.chain.fxChainElements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 38, 60, 102)}));
    grid.childIds = {2, 3};
    auto soloed = makePadChannel(2, 1, 10, 0);
    soloed.soloed = true;
    const auto other = makePadChannel(3, 1, 10, 1);
    const auto elsewhere = makeTrack(4);
    const std::vector<TrackInfo> tracks{grid, soloed, other, elsewhere};

    const auto plan = magda::engine::compileRenderPlan(tracks, makeMaster(), {});
    magda::engine::PlanValues values;
    magda::engine::resolvePlanValues(plan, tracks, makeMaster(), values);

    const auto muteGain = [&](TrackId trackId) {
        const auto* op = findOp(plan, OpRole::TrackMute, trackId);
        REQUIRE(op != nullptr);
        return values.ops[static_cast<std::size_t>(op - plan.ops.data())].gainLeft;
    };
    CHECK(muteGain(2) == 1.0f);
    CHECK(muteGain(1) == 1.0f);
    CHECK(muteGain(3) == 0.0f);
    CHECK(muteGain(4) == 0.0f);
}

TEST_CASE("A pad's devices reach the parameter table", "[engine][plan][padrack]") {
    // Without the pad-rack walk, a pad device's parameters, macros and mods have
    // no address and nothing consumes them.
    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 40, 60, 102)}));

    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), {});
    const auto table = magda::engine::compileParamTable(plan, {track}, makeMaster());

    const auto addressed = [&](DeviceId deviceId) {
        return std::ranges::any_of(table.keys, [deviceId](const magda::engine::ParamKey& key) {
            return key.device.deviceId == deviceId;
        });
    };
    CHECK(addressed(101));
    CHECK(addressed(102));
}

TEST_CASE("A bypassed Drum Grid keeps its pad devices' runtimes", "[engine][plan][padrack]") {
    // Bypass takes the pad Device ops out of the plan. If the model id set does
    // not name the pad devices either, their runtimes are released and
    // re-enabling rebuilds the plugins, losing their tails and state.
    auto drumGrid = makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 40, 60, 102)});
    drumGrid.bypassed = true;

    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(std::move(drumGrid));

    const auto ids = magda::engine::collectRuntimeStateIds({track}, makeMaster());

    const auto named = [&](DeviceId deviceId) {
        return ids.devices.contains(magda::engine::DeviceKey{ChainSegment::Fx, deviceId});
    };
    CHECK(named(10));
    CHECK(named(101));
    CHECK(named(102));
}

TEST_CASE("A pad fader binds by the pad's slot, not by its chain id", "[engine][plan][padrack]") {
    // A Drum Grid reaches padLevelN and padPanN by the pad's bottom note, not by
    // the order its chains were made, so the two differ whenever pads were not
    // added in note order. Binding by chain id would have this pad, which sits
    // at slot 13, reading slot 0's level.
    //
    // Pad 0 here is chain id 0 at note 24, which is slot 0 -- the case where the
    // two agree, and the one that hid this.
    auto drumGrid = makeDrumGrid(10, {makePad(0, 24, 24, 60, 101), makePad(1, 37, 37, 60, 102)});

    const auto padParam = [](int index, const char* stableId, float min, float max) {
        ParameterInfo param(index, stableId, "", min, max, 0.0f);
        param.stableId = stableId;
        return param;
    };
    // The device declares a fixed pair per pad, in slot order.
    for (int slot = 0; slot < 20; ++slot) {
        drumGrid.parameters.push_back(
            padParam(slot * 2, ("padLevel" + std::to_string(slot)).c_str(), -60.0f, 12.0f));
        drumGrid.parameters.push_back(
            padParam(slot * 2 + 1, ("padPan" + std::to_string(slot)).c_str(), -1.0f, 1.0f));
    }

    const auto plan = compileWith(std::move(drumGrid));

    std::vector<const magda::engine::PlanOp*> padFaders;
    for (const auto* op : opsOfKind(plan, OpKind::Fader))
        if (op->key.role == OpRole::RackChainFader)
            padFaders.push_back(op);

    REQUIRE(padFaders.size() == 2);
    CHECK(padFaders[0]->key.deviceId == 10);

    // Note 24 is slot 0: parameters 0 and 1.
    CHECK(padFaders[0]->padLevelParam == 0);
    CHECK(padFaders[0]->padPanParam == 1);

    // Note 37 is slot 13, whatever its chain id: parameters 26 and 27. Chain id
    // 1 would have read 2 and 3.
    CHECK(padFaders[1]->padLevelParam == 26);
    CHECK(padFaders[1]->padPanParam == 27);
}

TEST_CASE("A pad whose range starts below the grid binds nothing", "[engine][plan][padrack]") {
    // No slot to read, so the fader keeps the published value rather than
    // reading whichever parameter a negative index landed on.
    auto drumGrid = makeDrumGrid(10, {makePad(0, 12, 12, 60, 101)});
    ParameterInfo level(0, "padLevel0", "", -60.0f, 12.0f, 0.0f);
    level.stableId = "padLevel0";
    drumGrid.parameters.push_back(level);

    const auto plan = compileWith(std::move(drumGrid));

    for (const auto* op : opsOfKind(plan, OpKind::Fader))
        if (op->key.role == OpRole::RackChainFader)
            CHECK(op->padLevelParam == -1);
}

TEST_CASE("A pad fader on a device with no pad parameters binds nothing",
          "[engine][plan][padrack]") {
    // Resolved by stable id, so a device that declares none simply keeps the
    // published value rather than reading whatever sits at that index.
    const auto plan = compileWith(makeDrumGrid(10, {makePad(0, 36, 36, 60, 101)}));

    for (const auto* op : opsOfKind(plan, OpKind::Fader))
        if (op->key.role == OpRole::RackChainFader) {
            CHECK(op->padLevelParam == -1);
            CHECK(op->padPanParam == -1);
        }
}

TEST_CASE("An empty soloed pad does not silence the populated ones", "[engine][plan][padrack]") {
    // Removing a pad's last plugin leaves the chain behind. The Drum Grid counts
    // solo only on pads that have something to run, so an empty soloed pad plays
    // every populated pad beside it; treating it as a solo would silence them.
    auto empty = makePad(1, 38, 40, 60, 102);
    empty.elements.clear();
    empty.solo = true;

    auto drumGrid = makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), std::move(empty)});

    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(std::move(drumGrid));

    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), {});

    magda::engine::PlanValues values;
    magda::engine::resolvePlanValues(plan, {track}, makeMaster(), values);

    bool sawPopulatedPad = false;
    for (std::size_t i = 0; i < plan.ops.size(); ++i) {
        const auto& op = plan.ops[i];
        if (op.kind != OpKind::Fader || op.key.role != OpRole::RackChainFader)
            continue;
        if (op.key.chainId != 0)
            continue;

        sawPopulatedPad = true;
        CHECK_FALSE(values.ops[i].silent);
    }

    CHECK(sawPopulatedPad);
}

TEST_CASE("A populated soloed pad still silences its siblings", "[engine][plan][padrack]") {
    auto soloed = makePad(1, 38, 40, 60, 102);
    soloed.solo = true;

    auto drumGrid = makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), std::move(soloed)});

    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(std::move(drumGrid));

    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), {});

    magda::engine::PlanValues values;
    magda::engine::resolvePlanValues(plan, {track}, makeMaster(), values);

    for (std::size_t i = 0; i < plan.ops.size(); ++i) {
        const auto& op = plan.ops[i];
        if (op.kind != OpKind::Fader || op.key.role != OpRole::RackChainFader)
            continue;

        if (op.key.chainId == 0)
            CHECK(values.ops[i].silent);
        else if (op.key.chainId == 1)
            CHECK_FALSE(values.ops[i].silent);
    }
}

TEST_CASE("A macro on a pad device's parameter resolves", "[engine][plan][padrack]") {
    // A stored link to a pad device names the Drum Grid in the rack slot of its
    // path (the chainDevice path syncDrumGridPadPlugins and the ADSR macro links
    // are built with). ParamKey carries the rack id, so addressing pad devices
    // under the pad rack's own synthetic id would put them where no link can
    // find them, and every macro, mod and lane on a pad would silently do
    // nothing.
    constexpr DeviceId kDrumGrid = 10;
    constexpr DeviceId kPadDevice = 101;
    constexpr ChainId kPad = 0;

    auto drumGrid = makeDrumGrid(kDrumGrid, {makePad(kPad, 36, 36, 60, kPadDevice)});

    magda::MacroLink link;
    link.target = magda::ControlTarget::pluginParam(
        magda::ChainNodePath::chainDevice(1, kDrumGrid, kPad, kPadDevice), 0);
    link.amount = 1.0f;
    drumGrid.macros[0].links.push_back(link);

    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(std::move(drumGrid));

    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), {});
    const auto table = magda::engine::compileParamTable(plan, {track}, makeMaster());

    for (const auto& diagnostic : table.diagnostics)
        UNSCOPED_INFO("param table: " << diagnostic);

    const auto unresolved =
        std::ranges::any_of(table.diagnostics, [](const std::string& diagnostic) {
            return diagnostic.find("which the project does not have") != std::string::npos;
        });
    CHECK_FALSE(unresolved);

    // And the address the link names is one the table actually carries.
    const auto key = magda::engine::paramKeyFor(link.target);
    REQUIRE(key.has_value());
    CHECK(table.find(*key) != magda::engine::INVALID_PARAM_ID);
}

TEST_CASE("A modifier on a pad device is collected as a modulation source",
          "[engine][plan][padrack]") {
    // A pad device is an ordinary DeviceInfo since #2207, so it can own a
    // modifier. Before #2211 the collection walk stopped at the Drum Grid, so
    // the plan carried no edge for one and the tap it reads was never emitted
    // (#2204: the same question answered by a dozen separate walks).
    constexpr DeviceId kDrumGrid = 10;
    constexpr DeviceId kPadDevice = 101;

    auto drumGrid = makeDrumGrid(kDrumGrid, {makePad(0, 36, 36, 60, kPadDevice)});

    magda::ModInfo follower;
    follower.id = 1;
    follower.name = "Follower";
    follower.type = magda::ModType::Follower;
    follower.enabled = true;
    follower.tapPoint = magda::ModTapPoint::PostFader;
    getDevice(drumGrid.pads->chains[0].elements[0]).mods.push_back(follower);

    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(std::move(drumGrid));

    std::set<magda::engine::ModTap> taps;
    std::set<TrackId> notes;
    magda::engine::collectModulationTaps(track, taps, notes);

    CHECK(taps.contains(magda::engine::ModTap{track.id, magda::ModTapPoint::PostFader}));
}

TEST_CASE("Each pad's gate is tapped, and the tap goes with the pad",
          "[engine][plan][padrack][2669]") {
    PadTapFactory factory;
    magda::engine::RuntimeStateStore store(factory);
    const magda::engine::RenderContext context{44100.0, 64, 2};

    auto track = makeTrack(1);
    track.chain.fxChainElements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 40, 60, 102)}));
    const auto plan = magda::engine::compileRenderPlan({track}, makeMaster(), {});
    const auto bindings = store.realise(plan, context);

    for (const auto* gate : opsOfKind(plan, OpKind::MidiNoteGate))
        CHECK(bindings.midiTaps.contains(gate->key));
    CHECK(tappedPads(store) == std::set<ChainId>{0, 1});

    auto fewer = makeTrack(1);
    fewer.chain.fxChainElements.push_back(makeDrumGrid(10, {makePad(0, 36, 36, 60, 101)}));
    const auto smaller = magda::engine::compileRenderPlan({fewer}, makeMaster(), {});
    store.realise(smaller, context);
    store.releaseDeleted(smaller, magda::engine::collectRuntimeStateIds({fewer}, makeMaster()),
                         nullptr);

    CHECK(tappedPads(store) == std::set<ChainId>{0});
}

TEST_CASE("A rack in a pad's chain compiles as the pad's layers", "[engine][plan][padrack][3144]") {
    // Layering a pad is an ordinary rack in its chain: its chains split the
    // pad's notes by their zones and sum behind the rack fader.
    RackInfo layers;
    layers.id = 7;
    for (const auto& [chainId, deviceId, velocityLow] :
         {std::tuple{70, 201, 1}, std::tuple{71, 202, 100}}) {
        ChainInfo chain;
        chain.id = chainId;
        chain.zones.velocityLow = velocityLow;
        chain.elements.push_back(makePadInstrument(deviceId));
        layers.chains.push_back(std::move(chain));
    }

    ChainInfo pad;
    pad.id = 0;
    pad.lowNote = pad.highNote = pad.rootNote = 36;
    pad.elements.push_back(makeRackElement(std::move(layers)));

    std::vector<ChainInfo> pads;
    pads.push_back(std::move(pad));
    const auto plan = compileWith(makeDrumGrid(10, std::move(pads)));

    CHECK(magda::engine::validatePlan(plan).empty());
    const auto splits = opsOfKind(plan, OpKind::MidiZoneSplit);
    REQUIRE(splits.size() == 1);
    CHECK(splits.front()->key.role == OpRole::RackChainSplit);
    CHECK(splits.front()->key.rackId == 7);
    CHECK(opsOfKind(plan, OpKind::Device).size() == 2);
}

TEST_CASE("A disabled pad channel takes its pad out of the grid's mix",
          "[engine][plan][padrack][3101]") {
    auto grid = makeTrack(1);
    grid.chain.fxChainElements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 38, 60, 102)}));
    grid.childIds = {2};
    auto channel = makePadChannel(2, 1, 10, 0);
    channel.enabled = false;

    const auto plan = magda::engine::compileRenderPlan({grid, channel}, makeMaster(), {});

    CHECK(plan.diagnostics.empty());
    CHECK(magda::engine::validatePlan(plan).empty());
    CHECK(findOp(plan, OpRole::TrackFader, 2) == nullptr);
    CHECK(mainMixInputs(plan) == 1);

    // The pad renders nothing, not just nothing that is heard.
    const auto devices = opsOfKind(plan, OpKind::Device);
    CHECK(std::ranges::none_of(devices, [](const auto* op) { return op->key.deviceId == 101; }));
    CHECK(std::ranges::any_of(devices, [](const auto* op) { return op->key.deviceId == 102; }));
}

namespace {

/// A grid on track 1 whose pad 0 (note 36) has channel 2, and track 3 keyed off that channel.
RenderPlan compileKeyedOffPadChannel(SidechainConfig::Type type, ModTapPoint tap) {
    auto grid = makeTrack(1);
    grid.chain.fxChainElements.push_back(
        makeDrumGrid(10, {makePad(0, 36, 36, 60, 101), makePad(1, 38, 38, 60, 102)}));
    grid.childIds = {2};
    const auto channel = makePadChannel(2, 1, 10, 0);

    DeviceInfo keyed;
    keyed.id = 30;
    keyed.name = "Keyed";
    keyed.deviceType = DeviceType::Effect;
    keyed.format = PluginFormat::Internal;
    keyed.canReceiveMidi = type == SidechainConfig::Type::MIDI;
    keyed.sidechainPort = monoAudioSidechain;
    keyed.sidechain.type = type;
    keyed.sidechain.sourceTrackId = 2;
    keyed.sidechain.tapPoint = tap;
    auto target = makeTrack(3);
    target.chain.fxChainElements.push_back(keyed);

    // The keyed track comes first, so only the sidechain edge can order it after the grid.
    return magda::engine::compileRenderPlan({target, grid, channel}, makeMaster(), {});
}

const magda::engine::PlanOp& producerOf(const RenderPlan& plan, const magda::engine::PlanOp& op,
                                        std::size_t slot) {
    auto source = op.inputs[slot].op;
    while (plan.ops[static_cast<std::size_t>(source)].key.role == OpRole::DeviceSidechainGain ||
           plan.ops[static_cast<std::size_t>(source)].kind == OpKind::Delay)
        source = plan.ops[static_cast<std::size_t>(source)].inputs.front().op;
    return plan.ops[static_cast<std::size_t>(source)];
}

}  // namespace

TEST_CASE("A pad channel is an audio sidechain source at every tap point",
          "[engine][plan][padrack][sidechain]") {
    for (const auto tap : {ModTapPoint::PreFx, ModTapPoint::PostFx, ModTapPoint::PostFader}) {
        const auto plan = compileKeyedOffPadChannel(SidechainConfig::Type::Audio, tap);
        CHECK(plan.diagnostics.empty());
        CHECK(magda::engine::validatePlan(plan).empty());

        const auto* device = findOp(plan, OpRole::DeviceProcess, 3);
        REQUIRE(device != nullptr);
        const auto& key = producerOf(plan, *device, 2);
        CHECK(key.key.trackId == 2);
        if (tap == ModTapPoint::PreFx)
            CHECK(key.key.role == OpRole::TrackAudioInput);
    }
}

TEST_CASE("A pad channel is a MIDI sidechain source with its pad's notes as played",
          "[engine][plan][padrack][sidechain]") {
    const auto plan = compileKeyedOffPadChannel(SidechainConfig::Type::MIDI, ModTapPoint::PostFx);
    CHECK(plan.diagnostics.empty());
    CHECK(magda::engine::validatePlan(plan).empty());

    const auto* device = findOp(plan, OpRole::DeviceProcess, 3);
    REQUIRE(device != nullptr);
    const auto& notes = producerOf(plan, *device, 1);
    CHECK(notes.kind == OpKind::MidiNoteGate);
    CHECK(notes.key.role == OpRole::PadNoteGate);
    CHECK(notes.key.chainId == 0);
    CHECK(notes.noteGateLow == 36);
    CHECK(notes.noteGateHigh == 36);
    CHECK(notes.noteGateTranspose == 0);
}

TEST_CASE("A pad channel nothing reads as MIDI adds no gate",
          "[engine][plan][padrack][sidechain]") {
    const auto plan = compileKeyedOffPadChannel(SidechainConfig::Type::Audio, ModTapPoint::PostFx);
    CHECK(opsOfKind(plan, OpKind::MidiNoteGate).size() == 2);
}
