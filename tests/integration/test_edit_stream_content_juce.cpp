// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

#include "RemoteTestScopes.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/remote_api.hpp"
#include "magda/daw/api/remote_model_bridge.hpp"
#include "magda/daw/api/remote_proposals.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ChordAnnotationCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/DeviceStateCommands.hpp"
#include "magda/daw/core/GainStagingManager.hpp"
#include "magda/daw/core/PadCommands.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/StepPatternCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/core/WarpMarkerCommands.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Chord, warp, pattern, pad, device-state and session steps replayed through their forms (#3542).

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
    juce::StringArray out;
    for (const auto& track : TrackManager::getInstance().getTracks())
        out.add(juce::JSON::toString(ProjectSerializer::serializeTrackInfo(track)));
    auto clips = ClipManager::getInstance().getClips();
    std::ranges::sort(clips, {}, &ClipInfo::id);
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
    const auto& info = ProjectManager::getInstance().getCurrentProjectInfo();
    for (const auto& scene : info.scenes)
        out.add(juce::String(scene.id) + " " + scene.name + " " +
                juce::String(static_cast<juce::int64>(scene.colourArgb)));
    out.add("nextSceneId " + juce::String(info.nextSceneId));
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

DeviceInfo internalDevice(const juce::String& pluginId, bool instrument = false) {
    DeviceInfo device;
    device.name = pluginId;
    device.pluginId = pluginId;
    device.format = PluginFormat::Internal;
    device.isInstrument = instrument;
    device.deviceType = instrument ? DeviceType::Instrument : DeviceType::Effect;
    return device;
}

class EditStreamContentTest final : public juce::UnitTest {
  public:
    EditStreamContentTest() : juce::UnitTest("Edit Stream Content", "magda") {}

    void runTest() override {
        beginTest("Chord, warp, pattern, pad and session steps replay exactly on a copy (#3542)");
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

        beginTest("Undo and redo of content edits keep the states they published (#3542)");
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
        std::vector<ProjectScene> scenes;
        SceneId nextSceneId = 1;

        Fixture() {
            const auto& info = ProjectManager::getInstance().getCurrentProjectInfo();
            scenes = info.scenes;
            nextSceneId = info.nextSceneId;
            reset();
            bridge = std::make_unique<ModelChangeBridge>(service);
        }

        ~Fixture() {
            bridge.reset();
            reset();
        }

        Fixture(const Fixture&) = delete;
        Fixture& operator=(const Fixture&) = delete;

        void reset() {
            AutomationManager::getInstance().clearAll();
            ClipManager::getInstance().clearAllClips();
            TrackManager::getInstance().clearAllTracks();
            ProjectManager::getInstance().replaceSessionScenes(scenes, nextSceneId);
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
        const auto drums = tm.createTrack("Drums", TrackType::Media);

        const auto chords = clips.createMidiClipBeats(a, 0.0, 4.0);
        for (const auto pitch : {60, 64, 67}) {
            MidiNote note;
            note.noteNumber = pitch;
            note.lengthBeats = 4.0;
            clips.addMidiNote(chords, note);
        }
        const auto audio =
            clips.createAudioClipBeats(a, 24.0, 4.0,
                                       juce::File::getSpecialLocation(juce::File::tempDirectory)
                                           .getChildFile("edit-stream-content.wav")
                                           .getFullPathName());
        auto* event = clips.getClip(audio)->primaryEvent();
        event->warpEnabled = true;
        event->warpMarkers = {{0.0, 0.0}, {8.0, 8.0}};
        const auto launch = clips.createMidiClipBeats(a, 0.0, 8.0, ClipView::Session);
        clips.setClipSceneIndex(launch, 0);

        const auto device = [&](TrackId track, const juce::String& id, bool instrument) {
            return ChainNodePath::topLevelDevice(
                track, tm.addDeviceToTrack(track, internalDevice(id, instrument)));
        };
        const auto mono = device(a, "stepsequencer", false);
        const auto poly = device(a, "polystepsequencer", false);
        const auto convolution = device(a, "magda_convolution", false);
        const auto grid = device(drums, "drumgrid", true);

        fixture.service.edits().settle();
        mark = static_cast<juce::int64>(fixture.service.currentRevision());
        std::vector<juce::String> states{snapshot()};
        const auto step = [&](const std::function<void()>& edit) {
            edit();
            fixture.service.edits().settle();
            states.push_back(snapshot());
        };
        const auto exec = [&](std::unique_ptr<UndoableCommand> command) {
            step([&] { UndoManager::getInstance().executeCommand(std::move(command)); });
        };
        const auto run = [&](const char* name, const juce::var& input) {
            step([&] {
                const auto response = fixture.run(name, input);
                expect(response.ok, juce::String(name) + ": " + response.error.message);
            });
        };

        exec(std::make_unique<AddChordAnnotationCommand>(
            chords, ClipInfo::ChordAnnotation{0.0, 2.0, "C", 1}));
        exec(std::make_unique<AddChordAnnotationCommand>(
            chords, ClipInfo::ChordAnnotation{2.0, 2.0, "F", 2}));
        exec(std::make_unique<RemoveChordAnnotationCommand>(chords, 0));
        exec(std::make_unique<ClearChordAnnotationsCommand>(chords));

        exec(std::make_unique<AddWarpMarkerCommand>(audio, 3.0, 4.0));
        exec(std::make_unique<MoveWarpMarkerCommand>(audio, 1, 5.0));
        exec(std::make_unique<RemoveWarpMarkerCommand>(audio, 1));

        step([&] { expect(randomizeMonoStepPattern(mono)); });
        step([&] { expect(randomizePolyStepPattern(poly)); });
        juce::MemoryBlock ir;
        ir.append("notrealaudio", 12);
        exec(std::make_unique<LoadImpulseResponseCommand>(convolution, "Room", std::move(ir)));
        exec(makeSetOutputGainCommand(convolution, -4.5f));

        step([&] {
            editPads(grid, "Set Pad Instrument", [&] {
                const auto pad = tm.ensurePad(grid, 0);
                tm.addDeviceToPad(grid, pad, internalDevice("magdasampler", true));
            });
        });
        exec(std::make_unique<SetPadFaderCommand>(grid, 0, SetPadFaderCommand::Target::Volume,
                                                  -6.0f, 1));
        exec(std::make_unique<SetPadFaderCommand>(grid, 0, SetPadFaderCommand::Target::Pan, 0.25f,
                                                  2));

        run("session.createScene", object({{"name", "Verse"}}));
        const auto& info = ProjectManager::getInstance().getCurrentProjectInfo();
        run("session.updateScene",
            object({{"sceneId", info.scenes.back().id}, {"name", "Chorus"}}));
        run("session.updateClipSettings",
            object({{"clipId", launch}, {"launchMode", "toggle"}, {"followAction", "next"}}));

        juce::Array<juce::var> progression;
        progression.add(
            object({{"startBeat", 0.0}, {"lengthBeats", 4.0}, {"root", "A"}, {"quality", "min"}}));
        run("chordTrack.replaceProgression", object({{"chords", progression}}));
        run("chordTrack.extract", object({{"sourceClipId", chords},
                                          {"startBeat", 0.0},
                                          {"endBeat", 4.0},
                                          {"windowBeats", 4.0},
                                          {"destinationStartBeat", 8.0},
                                          {"populatedPolicy", "replace"},
                                          {"voicing", "root"},
                                          {"octave", 3}}));
        return states;
    }
};

EditStreamContentTest editStreamContentTest;

}  // namespace
