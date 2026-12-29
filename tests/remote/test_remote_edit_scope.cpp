// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "MockMagdaApi.hpp"
#include "magda/daw/api/remote_edit_scope.hpp"
#include "magda/daw/api/remote_edit_stream.hpp"
#include "magda/daw/api/remote_handlers.hpp"
#include "magda/daw/api/remote_project_commands.hpp"
#include "magda/daw/core/AutomationCommands.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipPropertyCommands.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/TrackPropertyCommands.hpp"
#include "magda/daw/core/UndoManager.hpp"

namespace {

using namespace magda;
using magda::remote::EditScope;
using magda::remote::EditStep;
using magda::remote::EditStream;

void resetProject() {
    AutomationManager::getInstance().clearAll();
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
    UndoManager::getInstance().clearHistory();
}

/// Runs commands through the real UndoManager and keeps every step the stream publishes.
struct ScopeFixture {
    ScopeFixture() {
        resetProject();
        auto& undo = UndoManager::getInstance();
        undo.setStampSource([this] { return ++clock; });
        undo.setHistoryObserver(
            [this](const UndoManager::HistoryEvent& event) { stream.record(event); });
        stream.addListener([this](const EditStep& step) { steps.push_back(step); });
    }
    ~ScopeFixture() {
        auto& undo = UndoManager::getInstance();
        undo.setHistoryObserver({});
        undo.setStampSource({});
        resetProject();
    }

    const EditStep& run(std::unique_ptr<UndoableCommand> command) {
        UndoManager::getInstance().executeCommand(std::move(command));
        return settled();
    }

    const EditStep& settled() {
        const auto before = steps.size();
        stream.settle();
        REQUIRE(steps.size() == before + 1);
        REQUIRE(steps.back().reproducible);
        return steps.back();
    }

    std::uint64_t clock = 0;
    EditStream stream;
    std::vector<EditStep> steps;
};

TrackId addTrack(const char* name) {
    return TrackManager::getInstance().createTrack(name, TrackType::Media);
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    return editParams(fields);
}

juce::var pathOn(TrackId track) {
    return object({{"trackId", track}});
}

EditScope scopeOf(const juce::String& method, const juce::var& params) {
    return remote::editScope({{method, params}}, {});
}

using Tracks = std::vector<TrackId>;

}  // namespace

TEST_CASE("Each family of step lists the track that holds what it changed (#3561)",
          "[remote][edits]") {
    ScopeFixture fixture;
    const auto a = addTrack("A");
    const auto b = addTrack("B");
    auto& clips = ClipManager::getInstance();
    const auto clip = clips.createMidiClipBeats(b, 0.0, 4.0);
    const auto lane = AutomationManager::getInstance().createLane(
        {.kind = ControlTarget::Kind::TrackVolume, .devicePath = ChainNodePath::trackLevel(a)},
        AutomationLaneType::Absolute);
    fixture.stream.settle();
    fixture.steps.clear();

    SECTION("track") {
        const auto& step = fixture.run(std::make_unique<SetTrackVolumeCommand>(a, 0.5f));
        CHECK(step.scope.tracks == Tracks{a});
        CHECK_FALSE(step.scope.projectWide);
    }
    SECTION("clip") {
        const auto& step = fixture.run(std::make_unique<SetClipNameCommand>(clip, "Renamed"));
        CHECK(step.scope.tracks == Tracks{b});
        CHECK_FALSE(step.scope.projectWide);
    }
    SECTION("automation lane and point") {
        const auto& point = fixture.run(std::make_unique<AddAutomationPointCommand>(
            lane, INVALID_AUTOMATION_CLIP_ID, 1.0, 0.25));
        CHECK(point.scope.tracks == Tracks{a});
        CHECK_FALSE(point.scope.projectWide);
        const auto& removed = fixture.run(std::make_unique<DeleteAutomationLaneCommand>(lane));
        CHECK(removed.scope.tracks == Tracks{a});
    }
    SECTION("device, rack and chain paths") {
        for (const auto* key : {"devicePath", "rackPath", "chainPath", "ownerPath"}) {
            const auto scope = scopeOf("devices.setBypassState", object({{key, pathOn(b)}}));
            CHECK(scope.tracks == Tracks{b});
            CHECK_FALSE(scope.projectWide);
        }
        CHECK(scopeOf("racks.wrap",
                      object({{"elementPaths", juce::Array<juce::var>{pathOn(a), pathOn(b)}}}))
                  .tracks == Tracks{a, b});
    }
}

TEST_CASE("A clip move lists both tracks, and so does its undo (#3561)", "[remote][edits]") {
    ScopeFixture fixture;
    const auto a = addTrack("A");
    const auto b = addTrack("B");
    const auto clip = ClipManager::getInstance().createMidiClipBeats(a, 0.0, 4.0);
    fixture.stream.settle();

    const auto& moved = fixture.run(std::make_unique<MoveClipToTrackCommand>(clip, b));
    CHECK(moved.scope.tracks == Tracks{a, b});
    CHECK_FALSE(moved.scope.projectWide);

    REQUIRE(UndoManager::getInstance().undo());
    const auto& undone = fixture.settled();
    CHECK(undone.kind == EditStep::Kind::Undo);
    CHECK(undone.scope.tracks == Tracks{a, b});
}

TEST_CASE("A track delete lists the deleted track (#3561)", "[remote][edits]") {
    ScopeFixture fixture;
    const auto a = addTrack("A");
    const auto doomed = addTrack("Doomed");
    ClipManager::getInstance().createMidiClipBeats(doomed, 0.0, 4.0);
    fixture.stream.settle();

    const auto& deleted = fixture.run(std::make_unique<DeleteTrackCommand>(doomed));
    REQUIRE(TrackManager::getInstance().getTrack(doomed) == nullptr);
    CHECK(deleted.scope.tracks == Tracks{doomed});
    CHECK_FALSE(deleted.scope.projectWide);
    (void)a;
}

TEST_CASE("A tempo change is project-wide with no tracks (#3561)", "[remote][edits]") {
    ScopeFixture fixture;
    test::MockMagdaApi api;
    auto& project = api.project();
    auto meter = remote::SetProjectMeterCommand::read(project);
    meter.tempo += 20.0;

    const auto& step =
        fixture.run(std::make_unique<remote::SetProjectMeterCommand>(project, meter));
    CHECK(step.scope.tracks.empty());
    CHECK(step.scope.projectWide);
}

TEST_CASE("A tempo drag is one step that undo reverts (#3845)", "[remote][edits]") {
    ScopeFixture fixture;
    test::MockMagdaApi api;
    auto& project = api.project();
    auto& undo = UndoManager::getInstance();
    const auto start = remote::SetProjectMeterCommand::read(project);
    const auto setMeter = [&](auto change) {
        auto meter = remote::SetProjectMeterCommand::read(project);
        change(meter);
        undo.executeCommand(std::make_unique<remote::SetProjectMeterCommand>(project, meter));
    };

    setMeter([&](auto& meter) { meter.tempo = start.tempo + 5.0; });
    setMeter([&](auto& meter) { meter.tempo = start.tempo + 20.0; });
    const auto& drag = fixture.settled();
    REQUIRE(drag.operations.size() == 1);
    CHECK(drag.operations[0].method == "project.setTempo");
    CHECK(static_cast<double>(drag.operations[0].params["tempo"]) == start.tempo + 20.0);
    CHECK(static_cast<double>(drag.inverse[0].params["tempo"]) == start.tempo);

    setMeter([&](auto& meter) { meter.numerator = start.numerator + 1; });
    const auto& signature = fixture.settled();
    REQUIRE(signature.operations.size() == 1);
    CHECK(signature.operations[0].method == "project.setTimeSignature");

    REQUIRE(undo.undo());
    CHECK(remote::SetProjectMeterCommand::read(project).numerator == start.numerator);
    CHECK(remote::SetProjectMeterCommand::read(project).tempo == start.tempo + 20.0);
    REQUIRE(undo.undo());
    CHECK(remote::SetProjectMeterCommand::read(project) == start);
}

TEST_CASE("Undoing a time signature keeps a tempo followed since (#3845)", "[remote][edits]") {
    ScopeFixture fixture;
    test::MockMagdaApi api;
    auto& project = api.project();
    auto& undo = UndoManager::getInstance();
    const auto start = remote::SetProjectMeterCommand::read(project);
    auto meter = start;
    meter.numerator = start.numerator + 1;
    undo.executeCommand(std::make_unique<remote::SetProjectMeterCommand>(project, meter));

    const double followed = start.tempo + 7.0;
    project.setTempo(followed);
    const auto checkMeter = [&](int numerator) {
        CHECK(remote::SetProjectMeterCommand::read(project).numerator == numerator);
        CHECK(remote::SetProjectMeterCommand::read(project).tempo == followed);
    };
    REQUIRE(undo.undo());
    checkMeter(start.numerator);
    REQUIRE(undo.redo());
    checkMeter(start.numerator + 1);
    REQUIRE(undo.undo());
    checkMeter(start.numerator);
}

TEST_CASE("Time signature changes are one step that undo reverts (#3858)", "[remote][edits]") {
    using Changes = std::vector<ProjectTimeSignatureChange>;
    ScopeFixture fixture;
    test::MockMagdaApi api;
    auto& project = api.project();
    const auto current = [&] { return project.getCurrentProjectInfo().timeSignatureChanges; };
    const Changes before{{5, 3, 4}}, after{{5, 6, 8}, {9, 4, 4}};
    project.setTimeSignatureChanges(before);

    // Given out of order, kept in bar order.
    const auto& step = fixture.run(std::make_unique<remote::SetTimeSignatureChangesCommand>(
        project, Changes{after[1], after[0]}));
    CHECK(current() == after);
    CHECK(step.scope.projectWide);
    REQUIRE(step.operations.size() == 1);
    CHECK(step.operations[0].method == "project.setTimeSignatureChanges");

    // Each published form does on another copy what the step did here.
    test::MockMagdaApi copy;
    const auto apply = [&](const juce::var& params) {
        return remote::handlers::projectSetTimeSignatureChanges(copy, params, {});
    };
    REQUIRE_FALSE(apply(step.operations[0].params).failed());
    CHECK(copy.project().getCurrentProjectInfo().timeSignatureChanges == after);
    REQUIRE_FALSE(apply(step.inverse[0].params).failed());
    CHECK(copy.project().getCurrentProjectInfo().timeSignatureChanges == before);

    auto twice = juce::JSON::parse(R"({"changes":[{"bar":3,"numerator":3,"denominator":4},
                                                  {"bar":3,"numerator":4,"denominator":4}]})");
    CHECK(apply(twice).failed());
    CHECK(copy.project().getCurrentProjectInfo().timeSignatureChanges == before);

    auto& undo = UndoManager::getInstance();
    REQUIRE(undo.undo());
    CHECK(current() == before);
    REQUIRE(undo.redo());
    CHECK(current() == after);
}

TEST_CASE("Master, routing and unattributable operations are project-wide (#3561)",
          "[remote][edits]") {
    const auto master = scopeOf("devices.setParameter", object({{"devicePath", pathOn(-2)}}));
    CHECK(master.tracks.empty());
    CHECK(master.projectWide);

    for (const auto* method : {"master.update", "markers.setAll", "routing.setStates",
                               "sends.setAll", "tracks.setLayout", "session.setScenes"}) {
        const auto scope = scopeOf(method, object({{"trackId", 3}}));
        CHECK(scope.tracks.empty());
        CHECK(scope.projectWide);
    }

    CHECK(scopeOf("values.set", object({{"value", 1}})).projectWide);
    const auto pooled = scopeOf("sources.restore", object({{"sources", juce::Array<juce::var>()}}));
    CHECK(pooled.tracks.empty());
    CHECK_FALSE(pooled.projectWide);

    const auto mixed = remote::editScope(
        {{"tracks.update", object({{"trackId", 4}})}, {"project.setTempo", object({})}}, {});
    CHECK(mixed.tracks == Tracks{4});
    CHECK(mixed.projectWide);
}

TEST_CASE("The wire form of a step carries its tracks and projectWide (#3561)", "[remote][edits]") {
    EditStep step;
    step.scope = {{2, 5}, true};
    const auto json = remote::toJson(step, {});
    REQUIRE(json["tracks"].isArray());
    CHECK(json["tracks"].size() == 2);
    CHECK(static_cast<int>(json["tracks"][1]) == 5);
    CHECK(static_cast<bool>(json["projectWide"]));
}
