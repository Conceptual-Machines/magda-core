// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>

#include "core/AutomationInfo.hpp"
#include "core/DrumGridPads.hpp"
#include "core/TrackManager.hpp"
#include "modulation/ModulationOwnerPath.hpp"
#include "param/ParamTableCompiler.hpp"
#include "params/ParamLinkResolver.hpp"
#include "plan/PlanCompiler.hpp"

// A Drum Grid's own modifiers and macros reach the devices on its pads.

using namespace magda;
using magda::daw::ui::enclosingModulationOwner;
using magda::daw::ui::isInScopeOf;
using magda::engine::ParamSourceRef;

namespace {

DeviceInfo device(const juce::String& pluginId, DeviceType type) {
    DeviceInfo info;
    info.name = pluginId;
    info.pluginId = pluginId;
    info.format = PluginFormat::Internal;
    info.deviceType = type;
    info.isInstrument = type == DeviceType::Instrument;

    ParameterInfo parameter;
    parameter.paramIndex = 0;
    parameter.name = "Amount";
    parameter.minValue = 0.0f;
    parameter.maxValue = 1.0f;
    info.parameters.push_back(parameter);
    return info;
}

DeviceInfo effect() {
    return device("delay", DeviceType::Effect);
}

/// One grid at the top of a track and one in a rack, each with an effect on a pad.
struct Project {
    struct Grid {
        ChainNodePath path;
        ChainNodePath padChain;
        ChainNodePath onPad;
    };

    Project() {
        model.clearAllTracks();
        trackId = model.createTrack("Track");
        const auto topId =
            model.addDeviceToTrack(trackId, device("drumgrid", DeviceType::Instrument));
        top = withPad(ChainNodePath::topLevelDevice(trackId, topId));

        const auto rackId = model.addRackToTrack(trackId);
        rack = ChainNodePath::rack(trackId, rackId);
        const auto chainId = model.getRackByPath(rack)->chains.front().id;
        const auto innerId = model.addDeviceToChainByPath(
            rack.withChain(chainId), device("drumgrid", DeviceType::Instrument));
        nested = withPad(rack.withChain(chainId).withDevice(innerId));
    }
    ~Project() {
        model.clearAllTracks();
    }

    Grid withPad(const ChainNodePath& path) {
        const auto pad = model.ensurePad(path, 0);
        const auto id = model.addDeviceToPad(path, pad, effect());
        const auto chain = TrackManager::padChainPath(path, pad);
        return {path, chain, chain.withDevice(id)};
    }

    TrackManager& model = TrackManager::getInstance();
    TrackId trackId = INVALID_TRACK_ID;
    ChainNodePath rack;
    Grid top;
    Grid nested;
};

}  // namespace

TEST_CASE("A drum grid's modulators are in scope for its pads", "[engine][pads][modulation]") {
    Project project;

    for (const auto* grid : {&project.top, &project.nested}) {
        CHECK(isInScopeOf(grid->onPad, grid->path));
        CHECK(isInScopeOf(grid->onPad, grid->onPad));
        CHECK_FALSE(isInScopeOf(grid->path, grid->onPad));
    }
    CHECK_FALSE(isInScopeOf(project.top.onPad, project.nested.path));
    CHECK_FALSE(isInScopeOf(project.nested.onPad, project.top.path));

    // The same number on another kind of node is not the grid.
    const auto gridId = project.top.path.getDeviceId();
    CHECK_FALSE(isInScopeOf(project.top.onPad, ChainNodePath::rack(project.trackId, gridId)));
    CHECK_FALSE(
        isInScopeOf(project.top.onPad, ChainNodePath::postFxDevice(project.trackId, gridId)));
}

TEST_CASE("What encloses a pad's device is the grid, not its synthesized rack",
          "[engine][pads][modulation]") {
    Project project;
    const auto gridOf = [&project](const ChainNodePath& path) {
        return std::as_const(project.model).resolveChainNode(path).mods;
    };

    for (const auto* grid : {&project.top, &project.nested}) {
        const auto owner = enclosingModulationOwner(grid->onPad);
        REQUIRE(gridOf(owner) != nullptr);
        CHECK(gridOf(owner) == gridOf(grid->path));
    }

    // A rack on the pad is nearer to its own devices than the grid is.
    const auto padRack = project.model.addRackToChainByPath(project.top.padChain);
    const auto rackPath = project.top.padChain.withRack(padRack);
    CHECK(enclosingModulationOwner(rackPath.withChain(1).withDevice(1)) == rackPath);

    CHECK(enclosingModulationOwner(project.nested.path) == project.rack);
    CHECK_FALSE(enclosingModulationOwner(project.top.path).isValid());
}

TEST_CASE("A drum grid's modifier and macro drive a pad device's parameter",
          "[engine][pads][modulation]") {
    Project project;
    for (const auto* grid : {&project.top, &project.nested}) {
        const auto target = ControlTarget::pluginParam(grid->onPad, 0);
        project.model.addMod(grid->path, 0, ModType::LFO, LFOWaveform::Sine);
        project.model.setModLinkAmount(grid->path, 0, target, 0.5f);
        project.model.setMacroTarget(grid->path, 0, target);
    }

    const auto& tracks = project.model.getTracks();
    const auto& master = *project.model.getTrack(MASTER_TRACK_ID);
    const auto plan = magda::engine::compileRenderPlan(tracks, master);
    const auto table = magda::engine::compileParamTable(plan, tracks, master);
    CHECK(table.diagnostics.empty());

    for (const auto* grid : {&project.top, &project.nested}) {
        const auto key = magda::engine::paramKeyFor(ControlTarget::pluginParam(grid->onPad, 0));
        REQUIRE(key.has_value());
        const auto links = table.linksFor(table.find(*key));
        REQUIRE(links.size() == 2);
        const auto from = [&links](ParamSourceRef::Kind kind) {
            return std::ranges::count_if(
                links, [kind](const auto& link) { return link.source.kind == kind; });
        };
        CHECK(from(ParamSourceRef::Kind::Modifier) == 1);
        CHECK(from(ParamSourceRef::Kind::Parameter) == 1);
    }
}

TEST_CASE("A link to a pad device is named by its parameter", "[engine][pads][modulation]") {
    Project project;
    for (const auto* grid : {&project.top, &project.nested})
        CHECK(getDisplayNameForTarget(ControlTarget::pluginParam(grid->onPad, 0)) == "Amount");
}

TEST_CASE("A selected modulator is read from its owner, not the nearest rack",
          "[engine][pads][modulation]") {
    Project project;
    auto& model = project.model;
    const auto padRack =
        project.top.padChain.withRack(model.addRackToChainByPath(project.top.padChain));
    model.addMod(project.top.path, 0, ModType::LFO, LFOWaveform::Sine);
    model.addMod(padRack, 0, ModType::LFO, LFOWaveform::Sine);

    for (const auto& owner : {project.top.path, padRack}) {
        const auto node = std::as_const(model).resolveChainNode(owner);
        REQUIRE(node.valid());

        ModSelection mod;
        mod.parentPath = owner;
        mod.modIndex = 0;
        CHECK(magda::daw::ui::resolveModPtr(mod) == &node.mods->front());
        mod.modIndex = static_cast<int>(node.mods->size());
        CHECK(magda::daw::ui::resolveModPtr(mod) == nullptr);

        MacroSelection macro;
        macro.parentPath = owner;
        macro.macroIndex = 0;
        CHECK(magda::daw::ui::resolveMacroPtr(macro) == &node.macros->front());
    }
}
