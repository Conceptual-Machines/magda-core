// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <memory>
#include <vector>

#include "RemoteTestScopes.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/project_api.hpp"
#include "magda/daw/api/remote_api.hpp"
#include "magda/daw/api/remote_model_bridge.hpp"
#include "magda/daw/api/remote_proposals.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/AutomationCommands.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Automation, marker and tempo steps replayed through their published forms (#3526).

namespace {

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

juce::String snapshot(MagdaApi& api) {
    juce::StringArray out;
    for (const auto& track : TrackManager::getInstance().getTracks())
        out.add(juce::JSON::toString(ProjectSerializer::serializeTrackInfo(track)));
    for (const auto& lane : AutomationManager::getInstance().getLanes()) {
        const auto state = readAutomationLane(lane.id);
        out.add(juce::JSON::toString(ProjectSerializer::serializeAutomationLaneInfo(state->lane)));
        for (const auto& clip : state->clips)
            out.add(juce::JSON::toString(ProjectSerializer::serializeAutomationClipInfo(clip)));
    }
    for (const auto& marker : api.project().getMarkers())
        out.add(juce::String(marker.id) + " " + marker.name + " " +
                juce::String(marker.positionBeats));
    const auto& info = api.project().getCurrentProjectInfo();
    out.add(juce::String(info.tempo) + " " + juce::String(info.timeSignatureNumerator) + "/" +
            juce::String(info.timeSignatureDenominator));
    for (const auto& change : info.timeSignatureChanges)
        out.add(juce::String(change.bar) + " " + juce::String(change.numerator) + "/" +
                juce::String(change.denominator));
    return out.joinIntoString("\n");
}

juce::String firstDifference(const juce::String& expected, const juce::String& actual) {
    juce::StringArray a, b;
    a.addLines(expected);
    b.addLines(actual);
    for (int i = 0; i < std::max(a.size(), b.size()); ++i)
        if (a[i] != b[i])
            return "line " + juce::String(i + 1) + ": expected '" + a[i].trim() + "', got '" +
                   b[i].trim() + "'";
    return {};
}

class EditStreamAutomationTest final : public juce::UnitTest {
  public:
    EditStreamAutomationTest() : juce::UnitTest("Edit Stream Automation", "magda") {}

    void runTest() override {
        beginTest("Automation, marker and tempo steps replay exactly on a copy (#3526)");
        {
            Fixture fixture;
            juce::int64 mark = 0;
            const auto states = scenario(fixture, mark);
            const auto edits = fixture.run("history.edits", object({{"sinceRevision", mark}}));
            const auto* steps = edits.result["steps"].getArray();
            const auto count = static_cast<int>(states.size()) - 1;
            expect(steps != nullptr && steps->size() == count,
                   "steps: " + juce::String(steps == nullptr ? -1 : steps->size()));
            if (steps == nullptr || steps->size() != count)
                return;
            for (const auto& step : *steps)
                expect(static_cast<bool>(step["reproducible"]),
                       step["name"].toString() + " is not reproducible");

            const auto apply = [&](const juce::var& step, const char* list) {
                const auto response =
                    fixture.run("history.applyStep",
                                object({{"name", step["name"]}, {"operations", step[list]}}));
                auto why = response.error.message;
                for (const auto& issue : response.error.issues)
                    why << " [" << issue.path << " " << issue.message << "]";
                expect(response.ok, step["name"].toString() + " " + list + ": " + why);
            };
            for (int i = count - 1; i >= 0; --i) {
                const auto& step = steps->getReference(i);
                apply(step, "inverse");
                const auto diff =
                    firstDifference(states[static_cast<size_t>(i)], snapshot(fixture.api));
                expect(diff.isEmpty(), "undoing " + step["name"].toString() + ", " + diff);
            }
            for (int i = 0; i < count; ++i) {
                const auto& step = steps->getReference(i);
                apply(step, "operations");
                const auto diff =
                    firstDifference(states[static_cast<size_t>(i) + 1], snapshot(fixture.api));
                expect(diff.isEmpty(), "redoing " + step["name"].toString() + ", " + diff);
            }
        }

        beginTest("Undo and redo of automation edits keep the ids they published (#3526)");
        {
            Fixture fixture;
            juce::int64 mark = 0;
            const auto states = scenario(fixture, mark);
            auto& undo = UndoManager::getInstance();
            for (auto i = states.size() - 1; i > 0; --i) {
                expect(undo.undo());
                const auto diff = firstDifference(states[i - 1], snapshot(fixture.api));
                expect(diff.isEmpty(), "undo to state " + juce::String(i - 1) + ", " + diff);
            }
            for (size_t i = 1; i < states.size(); ++i) {
                expect(undo.redo());
                const auto diff = firstDifference(states[i], snapshot(fixture.api));
                expect(diff.isEmpty(), "redo to state " + juce::String(i) + ", " + diff);
            }
        }
    }

  private:
    struct Fixture {
        MagdaApiLive api;
        RemoteApiService service{api};
        std::unique_ptr<ModelChangeBridge> bridge;

        Fixture() {
            reset();
            api.project().setMarkers({});
            bridge = std::make_unique<ModelChangeBridge>(service);
        }

        ~Fixture() {
            bridge.reset();
            reset();
            api.project().setMarkers({});
        }

        Fixture(const Fixture&) = delete;
        Fixture& operator=(const Fixture&) = delete;

        static void reset() {
            AutomationManager::getInstance().clearAll();
            ClipManager::getInstance().clearAllClips();
            TrackManager::getInstance().clearAllTracks();
            UndoManager::getInstance().clearHistory();
            SelectionManager::getInstance().clearSelection();
            ProposalBoard::getInstance().clear();
        }

        Response run(const juce::String& name, const juce::var& input) {
            Response captured;
            service.dispatch(name, input, fullyGrantedContext(),
                             [&captured](Response response) { captured = std::move(response); });
            return captured;
        }
    };

    /// The project after setup and after each undo step the scenario takes.
    std::vector<juce::String> scenario(Fixture& fixture, juce::int64& mark) {
        auto& tm = TrackManager::getInstance();
        auto& automation = AutomationManager::getInstance();
        const auto a = tm.createTrack("A", TrackType::Media);
        const auto b = tm.createTrack("B", TrackType::Media);
        expect(
            fixture.run("devices.add", object({{"trackId", a}, {"catalogId", "magda_compressor"}}))
                .ok);
        const auto comp = ChainNodePath::topLevelDevice(
            a, getDevice(tm.getTrack(a)->chain.fxChainElements.back()).id);
        const auto compPath = toJson(makeDevicePathDto(comp));
        expect(fixture.run("mods.create", object({{"devicePath", compPath}, {"type", "lfo"}})).ok);
        const auto modId = tm.getDeviceInChainByPath(comp)->mods[0].id;
        expect(fixture
                   .run("mods.link", object({{"devicePath", compPath},
                                             {"modId", modId},
                                             {"parameterIndex", 0},
                                             {"amount", 0.5}}))
                   .ok);
        fixture.run("project.setTempo", object({{"tempo", 120.0}}));
        fixture.run("project.setTimeSignature", object({{"numerator", 4}, {"denominator", 4}}));
        fixture.run("project.setTimeSignatureChanges",
                    object({{"changes", juce::Array<juce::var>{}}}));

        fixture.service.edits().settle();
        mark = static_cast<juce::int64>(fixture.service.currentRevision());
        std::vector<juce::String> states{snapshot(fixture.api)};
        const auto record = [&] {
            fixture.service.edits().settle();
            states.push_back(snapshot(fixture.api));
        };
        const auto exec = [&](std::unique_ptr<UndoableCommand> command) {
            UndoManager::getInstance().executeCommand(std::move(command));
            record();
        };
        const auto run = [&](const juce::String& name, const juce::var& input) {
            const auto response = fixture.run(name, input);
            expect(response.ok, name + ": " + response.error.message);
            record();
        };

        AutomationTarget volumeA;
        volumeA.kind = ControlTarget::Kind::TrackVolume;
        volumeA.devicePath = ChainNodePath::trackLevel(a);
        auto createCurve =
            std::make_unique<CreateAutomationLaneCommand>(volumeA, AutomationLaneType::Absolute);
        auto* curveCommand = createCurve.get();
        exec(std::move(createCurve));
        const auto curve = curveCommand->getCreatedLaneId();
        expect(curve != INVALID_AUTOMATION_LANE_ID);

        const auto addPoint = [&](AutomationLaneId lane, AutomationClipId clip, double beat,
                                  double value) {
            auto command = std::make_unique<AddAutomationPointCommand>(lane, clip, beat, value);
            auto* raw = command.get();
            exec(std::move(command));
            return raw->getAddedPointId();
        };
        const auto p1 = addPoint(curve, INVALID_AUTOMATION_CLIP_ID, 0.0, 0.2);
        const auto p2 = addPoint(curve, INVALID_AUTOMATION_CLIP_ID, 4.0, 0.8);
        addPoint(curve, INVALID_AUTOMATION_CLIP_ID, 8.0, 0.4);
        exec(std::make_unique<MoveAutomationPointCommand>(curve, INVALID_AUTOMATION_CLIP_ID, p2,
                                                          5.0, 0.7));
        exec(std::make_unique<SetAutomationPointCurveTypeCommand>(curve, INVALID_AUTOMATION_CLIP_ID,
                                                                  p1, AutomationCurveType::Step));
        exec(std::make_unique<DeleteAutomationPointCommand>(curve, INVALID_AUTOMATION_CLIP_ID, p2));
        exec(std::make_unique<InsertTimeAutomationCommand>(2.0, 2.0));

        AutomationTarget panB;
        panB.kind = ControlTarget::Kind::TrackPan;
        panB.devicePath = ChainNodePath::trackLevel(b);
        auto createClips =
            std::make_unique<CreateAutomationLaneCommand>(panB, AutomationLaneType::ClipBased);
        auto* clipsCommand = createClips.get();
        exec(std::move(createClips));
        const auto clipLane = clipsCommand->getCreatedLaneId();
        auto createClip = std::make_unique<CreateAutomationClipCommand>(clipLane, 0.0, 4.0);
        auto* clipCommand = createClip.get();
        exec(std::move(createClip));
        const auto clip = clipCommand->getCreatedClipId();
        expect(clip != INVALID_AUTOMATION_CLIP_ID);
        addPoint(clipLane, clip, 1.0, 0.9);
        exec(std::make_unique<RenameAutomationClipCommand>(clip, "Swell"));
        exec(std::make_unique<MoveAutomationClipCommand>(clip, 2.0));
        auto duplicate = std::make_unique<DuplicateAutomationClipCommand>(clip);
        auto* duplicateCommand = duplicate.get();
        exec(std::move(duplicate));
        expect(duplicateCommand->getCreatedClipId() != INVALID_AUTOMATION_CLIP_ID);
        exec(std::make_unique<ResizeAutomationClipCommand>(clip, 3.0, false));
        exec(std::make_unique<DeleteAutomationClipCommand>(clip));
        exec(std::make_unique<ConvertAutomationLaneTypeCommand>(curve));

        AutomationTarget linkTarget;
        linkTarget.kind = ControlTarget::Kind::PluginParam;
        linkTarget.devicePath = comp;
        linkTarget.paramIndex = 0;
        exec(std::make_unique<SetModLinksEnabledCommand>(
            std::vector<SetModLinksEnabledCommand::ModLinkRef>{{comp, 0, linkTarget}}, false));

        run("markers.create", object({{"beat", 4.0}, {"name", "Verse"}}));
        run("markers.create", object({{"beat", 12.0}, {"name", "Chorus"}}));
        run("markers.delete", object({{"id", fixture.api.project().getMarkers().front().id}}));
        run("project.setTempo", object({{"tempo", 96.0}}));
        run("project.setTimeSignature", object({{"numerator", 3}, {"denominator", 4}}));
        const auto change = object({{"bar", 5}, {"numerator", 6}, {"denominator", 8}});
        run("project.setTimeSignatureChanges",
            object({{"changes", juce::Array<juce::var>{change}}}));

        exec(std::make_unique<DeleteAutomationLaneCommand>(clipLane));
        expect(automation.getLane(clipLane) == nullptr);
        return states;
    }
};

EditStreamAutomationTest editStreamAutomationTest;

}  // namespace
