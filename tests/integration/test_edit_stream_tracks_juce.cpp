// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <memory>
#include <vector>

#include "RemoteTestScopes.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/remote_api.hpp"
#include "magda/daw/api/remote_model_bridge.hpp"
#include "magda/daw/api/remote_proposals.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/TrackPropertyCommands.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Track-tree, track-switch, mixer-strip and master steps replayed through their forms (#3540).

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

juce::String snapshot() {
    auto& tracks = TrackManager::getInstance();
    juce::StringArray out;
    for (const auto& track : tracks.getTracks())
        out.add(juce::JSON::toString(ProjectSerializer::serializeTrackInfo(track)));
    for (const auto& clip : ClipManager::getInstance().getClips())
        out.add(juce::JSON::toString(ProjectSerializer::serializeClipInfo(clip)));
    const auto& master = tracks.getMasterChannel();
    out.add(juce::String(master.volume) + " " + juce::String(master.pan) + " " +
            juce::String(static_cast<int>(master.muted)));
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

class EditStreamTracksTest final : public juce::UnitTest {
  public:
    EditStreamTracksTest() : juce::UnitTest("Edit Stream Tracks", "magda") {}

    void runTest() override {
        beginTest("Track tree and master steps replay exactly on a copy (#3540)");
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
                const auto diff = firstDifference(states[static_cast<size_t>(i)], snapshot());
                expect(diff.isEmpty(), "undoing " + step["name"].toString() + ", " + diff);
            }
            for (int i = 0; i < count; ++i) {
                const auto& step = steps->getReference(i);
                apply(step, "operations");
                const auto diff = firstDifference(states[static_cast<size_t>(i) + 1], snapshot());
                expect(diff.isEmpty(), "redoing " + step["name"].toString() + ", " + diff);
            }
        }

        beginTest("Undo and redo of track tree edits keep the ids they published (#3540)");
        {
            Fixture fixture;
            juce::int64 mark = 0;
            const auto states = scenario(fixture, mark);
            auto& undo = UndoManager::getInstance();
            for (auto i = states.size() - 1; i > 0; --i) {
                expect(undo.undo());
                const auto diff = firstDifference(states[i - 1], snapshot());
                expect(diff.isEmpty(), "undo to state " + juce::String(i - 1) + ", " + diff);
            }
            for (size_t i = 1; i < states.size(); ++i) {
                expect(undo.redo());
                const auto diff = firstDifference(states[i], snapshot());
                expect(diff.isEmpty(), "redo to state " + juce::String(i) + ", " + diff);
            }
        }

        beginTest("tracks.setLayout refuses a tree that does not hold together (#3540)");
        {
            Fixture fixture;
            auto& tm = TrackManager::getInstance();
            const auto a = tm.createTrack("A", TrackType::Media);
            const auto b = tm.createTrack("B", TrackType::Media);
            const auto layout = [&](TrackId parentOfB) {
                juce::Array<juce::var> tracks;
                tracks.add(object({{"trackId", a},
                                   {"parentId", INVALID_TRACK_ID},
                                   {"childIds", juce::Array<juce::var>()},
                                   {"audioOutput", "master"}}));
                tracks.add(object({{"trackId", b},
                                   {"parentId", parentOfB},
                                   {"childIds", juce::Array<juce::var>()},
                                   {"audioOutput", "master"}}));
                return object({{"tracks", tracks}});
            };
            expect(!fixture.run("tracks.setLayout", layout(a)).ok, "A is not a group");
            juce::Array<juce::var> onlyA;
            onlyA.add(layout(INVALID_TRACK_ID)["tracks"][0]);
            const auto partial = object({{"tracks", onlyA}});
            expect(!fixture.run("tracks.setLayout", partial).ok, "B is missing");
            expect(fixture.run("tracks.setLayout", layout(INVALID_TRACK_ID)).ok);
        }

        beginTest("A step applied without undo leaves the history alone and returns its inverse "
                  "(#3559)");
        {
            Fixture fixture;
            auto& tm = TrackManager::getInstance();
            auto& undo = UndoManager::getInstance();
            expect(fixture.run("master.update", object({{"pan", -0.25}})).ok);
            fixture.service.edits().settle();
            const auto mark = static_cast<juce::int64>(fixture.service.currentRevision());
            const auto undoCount = undo.undoSteps().size();

            const auto response = fixture.service.applyEditStepUnrecorded(
                "Master Volume", {{"master.update", object({{"volume", 0.5}})}}, "peer");
            expect(response.ok, response.error.message);
            expectEquals(tm.getMasterChannel().volume, 0.5f);
            expectEquals(undo.undoSteps().size(), undoCount);
            expect(ProjectManager::getInstance().isDirty());
            fixture.service.edits().settle();
            const auto edits = fixture.run("history.edits", object({{"sinceRevision", mark}}));
            expectEquals(edits.result["steps"].size(), 0);
            expect(edits.result["open"].isVoid());

            // Undo reaches the user's own step only.
            expect(undo.undo());
            expectEquals(tm.getMasterChannel().pan, 0.0f);
            expectEquals(tm.getMasterChannel().volume, 0.5f);

            std::vector<EditOperation> inverse;
            if (const auto* list = response.result["inverse"].getArray())
                for (const auto& operation : *list)
                    inverse.push_back({operation["method"].toString(), operation["params"]});
            expect(!inverse.empty());
            expect(fixture.service.applyEditStepUnrecorded("Master Volume", inverse, "peer").ok);
            expectEquals(tm.getMasterChannel().volume, 1.0f);
            expect(undo.redoSteps().size() == 1);
        }

        beginTest("A track made with the master selected replays on a copy (#3667)");
        {
            Fixture fixture;
            auto& undo = UndoManager::getInstance();
            fixture.service.edits().settle();
            const auto mark = fixture.service.currentRevision();
            undo.executeCommand(std::make_unique<CreateTrackCommand>(
                TrackType::Media, "After master", MASTER_TRACK_ID));
            fixture.service.edits().settle();
            const auto steps = fixture.service.edits().stepsSince(mark);
            expect(steps.size() == 1 && steps.front().reproducible);
            if (steps.size() == 1) {
                const auto& create = steps.front().operations.front();
                expect(!create.params.hasProperty("afterTrackId"));
                expect(undo.undo());
                const auto replayed = fixture.service.applyEditStepUnrecorded(
                    "Create Track", steps.front().operations, "peer");
                expect(replayed.ok, replayed.error.message);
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
            bridge = std::make_unique<ModelChangeBridge>(service);
        }

        ~Fixture() {
            bridge.reset();
            reset();
        }

        Fixture(const Fixture&) = delete;
        Fixture& operator=(const Fixture&) = delete;

        static void reset() {
            AutomationManager::getInstance().clearAll();
            ClipManager::getInstance().clearAllClips();
            TrackManager::getInstance().clearAllTracks();
            auto& tm = TrackManager::getInstance();
            tm.setMasterVolume(1.0f);
            tm.setMasterPan(0.0f);
            tm.setMasterMuted(false);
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
        const auto a = tm.createTrack("A", TrackType::Media);
        const auto b = tm.createTrack("B", TrackType::Media);
        const auto c = tm.createTrack("C", TrackType::Media);
        const auto d = tm.createTrack("D", TrackType::Media);
        expect(
            fixture.run("devices.add", object({{"trackId", a}, {"catalogId", "magda_compressor"}}))
                .ok);
        auto synth = getDevice(tm.getTrack(a)->chain.fxChainElements.back());

        fixture.service.edits().settle();
        mark = static_cast<juce::int64>(fixture.service.currentRevision());
        std::vector<juce::String> states{snapshot()};
        const auto exec = [&](std::unique_ptr<UndoableCommand> command) {
            UndoManager::getInstance().executeCommand(std::move(command));
            fixture.service.edits().settle();
            states.push_back(snapshot());
        };

        exec(std::make_unique<MoveTrackToIndexCommand>(c, 0));
        exec(std::make_unique<MoveTrackCommand>(a, 3));
        auto group = std::make_unique<GroupTracksCommand>(std::vector{a, b}, "Bus");
        auto* groupCommand = group.get();
        exec(std::move(group));
        const auto bus = groupCommand->getCreatedGroupId();
        expect(bus != INVALID_TRACK_ID);
        exec(std::make_unique<MoveChildWithinGroupCommand>(a, b));
        exec(std::make_unique<AddTrackToGroupCommand>(d, bus));
        exec(std::make_unique<RemoveTrackFromGroupCommand>(a));
        exec(std::make_unique<UngroupTrackCommand>(bus));
        expect(tm.getTrack(bus) == nullptr);
        exec(std::make_unique<GroupTracksCommand>(std::vector{c, d}, "Drums"));

        exec(std::make_unique<SetTrackEnabledCommand>(b, false));
        exec(std::make_unique<SetTrackMixerChannelWidthCommand>(b, 120));
        exec(std::make_unique<SetTrackMixerFaderTopInsetCommand>(b, 30));
        exec(std::make_unique<SetMasterVolumeCommand>(0.5f));
        exec(std::make_unique<SetMasterPanCommand>(-0.25f));
        exec(std::make_unique<SetMasterMuteCommand>(true));

        exec(std::make_unique<DuplicateTrackCommand>(a));
        exec(std::make_unique<CreateTrackWithDeviceCommand>("Synth", TrackType::Media, synth));
        exec(std::make_unique<EnsureChordTrackCommand>());
        expect(tm.hasChordTrack());
        return states;
    }
};

EditStreamTracksTest editStreamTracksTest;

}  // namespace
