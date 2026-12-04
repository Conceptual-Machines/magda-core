// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "RemoteTestScopes.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/remote_api.hpp"
#include "magda/daw/api/remote_model_bridge.hpp"
#include "magda/daw/api/remote_proposals.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Timeline clip edits replayed through their clip-state forms (#3541).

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
    auto clips = ClipManager::getInstance().getClips();
    std::ranges::sort(clips, {}, &ClipInfo::id);
    juce::StringArray out;
    for (const auto& clip : clips) {
        // An inverse keeps event ids allocated (#3523), so the counter is not compared.
        auto json = ProjectSerializer::serializeClipInfo(clip);
        if (auto* midi = json["midi"].getDynamicObject()) {
            midi->removeProperty("nextEventId");
            if (midi->getProperties().isEmpty())
                json.getDynamicObject()->removeProperty("midi");
        }
        out.add(juce::JSON::toString(json));
    }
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

class EditStreamTimelineClipsTest final : public juce::UnitTest {
  public:
    EditStreamTimelineClipsTest() : juce::UnitTest("Edit Stream Timeline Clips", "magda") {}

    void runTest() override {
        beginTest("Timeline clip edits replay exactly on a copy (#3541)");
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

        beginTest("Undo and redo of timeline clip edits match what they published (#3541)");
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
        auto& clips = ClipManager::getInstance();
        const auto a = tm.createTrack("A", TrackType::Media);
        const auto b = tm.createTrack("B", TrackType::Media);
        const auto midiClip = [&](TrackId track, double start, double length) {
            const auto id = clips.createMidiClipBeats(track, start, length);
            for (double beat = 0.0; beat < length; beat += 1.0)
                clips.addMidiNote(id, MidiNote{60 + static_cast<int>(beat), 100, beat, 0.5});
            return id;
        };
        const auto a1 = midiClip(a, 0.0, 4.0);
        const auto ghost = clips.duplicateClipAsGhostAtBeats(a1, 8.0, a, 120.0);
        const auto b1 = midiClip(b, 0.0, 8.0);
        // Overlapping b1, which the create path would push clear.
        auto overlap = *clips.getClip(midiClip(b, 10.0, 4.0));
        clips.deleteClip(overlap.id);
        overlap.setPlacementBeats(2.0, 4.0);
        clips.restoreClip(overlap);
        clips.setClipLoopEnabled(ghost, true, 120.0);
        expect(ghost != INVALID_CLIP_ID && clips.getClip(ghost)->linkGroupId != 0);

        fixture.service.edits().settle();
        mark = static_cast<juce::int64>(fixture.service.currentRevision());
        std::vector<juce::String> states{snapshot()};
        const auto exec = [&](std::unique_ptr<UndoableCommand> command) {
            UndoManager::getInstance().executeCommand(std::move(command));
            fixture.service.edits().settle();
            states.push_back(snapshot());
        };

        exec(std::make_unique<MakeClipUniqueCommand>(ghost));
        exec(std::make_unique<FlattenClipStackCommand>(b1));
        auto split = std::make_unique<SplitClipsAtBeatCommand>(2.0, std::vector<TrackId>{}, 120.0);
        auto* splitCommand = split.get();
        exec(std::move(split));
        ClipId rightOfA1 = INVALID_CLIP_ID;
        for (const auto id : splitCommand->getCreatedClipIds())
            if (clips.getClip(id) != nullptr && clips.getClip(id)->trackId == a)
                rightOfA1 = id;
        expect(rightOfA1 != INVALID_CLIP_ID);
        exec(std::make_unique<JoinClipsCommand>(a1, rightOfA1, 120.0));
        exec(std::make_unique<InsertTimeCommand>(4.0, 2.0, std::vector{a}, 120.0));
        exec(std::make_unique<RippleDeleteRangeCommand>(1.0, 1.5, std::vector<TrackId>{}, 120.0));
        exec(std::make_unique<DeleteTimeSelectionCommand>(1.0, 2.5, std::vector<TrackId>{}, 120.0));
        exec(std::make_unique<FlattenMidiClipCommand>(ghost));
        clips.copyToClipboard({ghost});
        exec(std::make_unique<PasteClipCommand>(BeatPosition{16.0}, b, ClipView::Arrangement, -1,
                                                120.0));
        return states;
    }
};

EditStreamTimelineClipsTest editStreamTimelineClipsTest;

}  // namespace
