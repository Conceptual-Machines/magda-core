// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "magda/daw/core/ArticulationModulator.hpp"
#include "magda/daw/core/ArticulationModulatorStates.hpp"
#include "magda/daw/core/NamedDeviceStates.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// An Articulations modulator in the model: linking, targets, its states and undo (#3922).

using namespace magda;
namespace am = magda::articulation_modulator;
using Catch::Approx;

namespace {

/// A device with a 0 to 10 parameter at 2, and an Articulations modulator linked to it.
struct Fixture {
    Fixture() {
        tm.clearAllTracks();
        UndoManager::getInstance().clearHistory();
        track = tm.createTrack();
        DeviceInfo device;
        device.name = "Synth";
        device.parameters.emplace_back(0, "Cutoff", "", 0.0f, 10.0f, 2.0f);
        device.parameters.back().currentValue = 2.0f;
        path = ChainNodePath::topLevelDevice(track, tm.addDeviceToTrack(track, device));
        target = ControlTarget::pluginParam(path, 0);
        tm.addMod(path, 0, ModType::Extension, LFOWaveform::Sine, am::kTypeId);
        tm.setModLinkAmount(path, 0, target, 0.2f);
    }
    ~Fixture() {
        UndoManager::getInstance().clearHistory();
        tm.clearAllTracks();
    }

    ModInfo& mod() {
        return tm.getDeviceInChainByPath(path)->mods[0];
    }
    ModLink& link() {
        return *mod().getLink(target);
    }
    float shown() {
        return tm.getDeviceInChainByPath(path)->findParameterByIndex(0)->currentValue;
    }
    void turn(float value) {
        tm.setDeviceParameterValue(path, 0, value);
    }

    TrackManager& tm = TrackManager::getInstance();
    TrackId track = INVALID_TRACK_ID;
    ChainNodePath path;
    ControlTarget target;
};

}  // namespace

TEST_CASE("A new Articulations link starts at the parameter's value for every key",
          "[mod][articulations][3922]") {
    Fixture f;
    f.tm.removeModLink(f.path, 0, f.target);
    f.tm.setModTarget(f.path, 0, f.target);
    REQUIRE(f.link().stateTargets.size() == 2);
    CHECK(f.link().stateTargets[0] == Approx(0.2f));
    CHECK(f.link().stateTargets[1] == Approx(0.2f));
    CHECK(f.shown() == Approx(2.0f));
}

TEST_CASE("Turning a linked knob sets the picked key's value only", "[mod][articulations][3922]") {
    Fixture f;
    f.tm.pickModArticulation(f.path, 0, 1);
    f.turn(7.0f);
    CHECK(f.link().stateTargets[0] == Approx(0.2f));
    CHECK(f.link().stateTargets[1] == Approx(0.7f));

    f.tm.pickModArticulation(f.path, 0, 0);
    CHECK(f.shown() == Approx(2.0f));
    f.tm.pickModArticulation(f.path, 0, 1);
    CHECK(f.shown() == Approx(7.0f));
}

TEST_CASE("The link's slider sets the picked key's value", "[mod][articulations][3922]") {
    Fixture f;
    f.tm.pickModArticulation(f.path, 0, 1);
    f.tm.setModLinkAmount(f.path, 0, f.target, 0.9f);
    CHECK(f.link().stateTargets[0] == Approx(0.2f));
    CHECK(f.link().stateTargets[1] == Approx(0.9f));
    CHECK(f.shown() == Approx(9.0f));
}

TEST_CASE("A key the engine heard moves the panel and the knobs", "[mod][articulations][3922]") {
    Fixture f;
    f.tm.pickModArticulation(f.path, 0, 1);
    f.turn(7.0f);
    f.tm.pickModArticulation(f.path, 0, 0);

    const auto* type = findModulatorType(am::kTypeId);
    REQUIRE(type != nullptr);
    const auto program = type->compile(f.mod());
    const auto voice = program->createVoice(48000.0);
    const std::vector<ModulatorNote> notes{{.kind = ModulatorNote::Kind::On, .note = 1}};
    ModulatorBlock block;
    block.notes = notes;
    std::vector<float> outputs(1);
    voice->process(*program, block, outputs);
    CHECK(outputs[0] == Approx(0.7f));

    ModLiveValue live;
    live.reading = voice->reading();
    f.tm.setModLiveValue(f.path, f.mod().id, ModType::Extension, live);
    CHECK(am::pickedState(f.mod()) == 1);
    CHECK(f.shown() == Approx(7.0f));
}

TEST_CASE("Removing a state takes its values, and undo brings them back",
          "[mod][articulations][3922]") {
    Fixture f;
    f.tm.pickModArticulation(f.path, 0, 1);
    f.turn(7.0f);

    auto taken = std::make_shared<am::Taken>();
    UndoManager::getInstance().executeCommand(std::make_unique<EditModArticulationsCommand>(
        f.path, 0, [taken](ModInfo& mod) { *taken = am::removeState(mod, 1); },
        [taken](ModInfo& mod) { am::insertState(mod, 1, *taken); }, "Remove State"));
    CHECK(am::statesOf(f.mod()).size() == 1);
    CHECK(f.link().stateTargets.size() == 1);

    f.turn(4.0f);
    UndoManager::getInstance().undo();
    REQUIRE(f.link().stateTargets.size() == 2);
    CHECK(f.link().stateTargets[0] == Approx(0.4f));
    CHECK(f.link().stateTargets[1] == Approx(0.7f));
}

TEST_CASE("The last state stays, and keys stop at the top", "[mod][articulations][3922]") {
    Fixture f;
    am::removeState(f.mod(), 1);
    am::removeState(f.mod(), 0);
    CHECK(am::statesOf(f.mod()).size() == 1);

    am::setStates(f.mod(), {.firstKey = 200, .names = {"A", "B"}});
    CHECK(am::statesOf(f.mod()).firstKey == 126);
    CHECK_FALSE(am::canAdd(am::statesOf(f.mod())));
}

TEST_CASE("An Articulations modulator saves its keys, names and values",
          "[project][mod][articulations][3922]") {
    Fixture f;
    am::setStates(f.mod(), {.firstKey = 24, .names = {"Legato", "Staccato"}});
    f.tm.pickModArticulation(f.path, 0, 1);
    f.turn(7.0f);

    ModInfo loaded;
    REQUIRE(ProjectSerializer::deserializeModInfo(ProjectSerializer::serializeModInfo(f.mod()),
                                                  loaded));
    CHECK(am::isArticulations(loaded));
    CHECK(am::statesOf(loaded) == am::statesOf(f.mod()));
    REQUIRE(loaded.links.size() == 1);
    CHECK(loaded.links[0].stateTargets == f.link().stateTargets);

    // It opens on the first state, which the knobs follow as soon as the engine plays it.
    CHECK(am::pickedState(loaded) == 0);
    f.mod() = loaded;
    f.tm.setModLiveValue(f.path, f.mod().id, ModType::Extension, ModLiveValue{});
    CHECK(f.shown() == Approx(2.0f));
}

TEST_CASE("The Articulation lane offers the states of a device's modulator",
          "[mod][articulations][3922]") {
    am::publishStates();
    Fixture f;
    const auto offered = [&f] {
        return NamedDeviceStates::getInstance().statesOf(*f.tm.getDeviceInChainByPath(f.path));
    };
    CHECK(offered() == std::vector<NamedDeviceState>{{"State 1", 0}, {"State 2", 1}});

    f.tm.setModExtensionState(f.path, 0, am::States{24, {"Soft", "Soft"}}.toVar());
    CHECK(offered() == std::vector<NamedDeviceState>{{"Soft", 0}, {"Soft 2", 1}});

    f.tm.setModEnabled(f.path, 0, false);
    CHECK(offered().empty());
}
