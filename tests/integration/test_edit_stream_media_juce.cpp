// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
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
#include "magda/daw/core/SourcePool.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Recorded takes and rendered clips replayed through their forms, with their sources (#3543).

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
    for (const auto& clip : clips)
        out.add(juce::JSON::toString(ProjectSerializer::serializeClipInfo(clip)));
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

/// One second of silence in the temp folder, so the pool resolves the file.
juce::File writeWav(const juce::String& name) {
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("magda-edit-stream-media")
                          .getChildFile(name + ".wav");
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::AudioBuffer<float> buffer(1, 48000);
    buffer.clear();
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(1));
    if (writer != nullptr)
        writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
    return file;
}

class EditStreamMediaTest final : public juce::UnitTest {
  public:
    EditStreamMediaTest() : juce::UnitTest("Edit Stream Media", "magda") {}

    void runTest() override {
        beginTest("Recorded and rendered clips replay exactly on a copy (#3543)");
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
            for (const auto& step : *steps) {
                expect(static_cast<bool>(step["reproducible"]),
                       step["name"].toString() + " is not reproducible");
                expectEquals(step["operations"][0]["method"].toString(),
                             juce::String("sources.restore"));
            }

            const auto apply = [&](const juce::var& step, const char* list) {
                const auto response =
                    fixture.run("history.applyStep",
                                object({{"name", step["name"]}, {"operations", step[list]}}));
                expect(response.ok,
                       step["name"].toString() + " " + list + ": " + response.error.message);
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

        beginTest("Undo and redo of recorded and rendered clips keep their ids and files (#3543)");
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
            expect(rendered_.existsAsFile(), "undo kept the rendered file");
            for (size_t i = 1; i < states.size(); ++i) {
                expect(undo.redo());
                const auto diff = firstDifference(states[i], snapshot());
                expect(diff.isEmpty(), "redo to state " + juce::String(i) + ", " + diff);
            }
        }

        beginTest("sources.restore pools a file under its id and refuses a clash (#3543)");
        {
            Fixture fixture;
            auto& pool = SourcePool::getInstance();
            const auto file = writeWav("pooled");
            const auto id = pool.getNextId() + 10;
            const auto source = [&](int sourceId, const juce::File& path) {
                juce::Array<juce::var> sources;
                sources.add(object({{"id", sourceId},
                                    {"filePath", path.getFullPathName()},
                                    {"durationSeconds", 1.0},
                                    {"sampleRate", 48000.0},
                                    {"detectedBpm", 0.0},
                                    {"detectedKeyRoot", ""},
                                    {"detectedKeyScale", ""}}));
                return object({{"sources", sources}});
            };
            expect(fixture.run("sources.restore", source(id, file)).ok);
            expect(pool.findByPath(file.getFullPathName()) == id);
            expect(fixture.run("sources.restore", source(id, file)).ok, "the same entry again");
            expect(!fixture.run("sources.restore", source(id + 1, file)).ok, "the file is pooled");
            expect(!fixture.run("sources.restore", source(id, writeWav("other"))).ok,
                   "the id is taken");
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
        const auto c = tm.createTrack("C", TrackType::Media);
        const auto source = writeWav("source").getFullPathName();
        const auto left = clips.createAudioClipBeats(c, 0.0, 2.0, source);
        const auto right = clips.createAudioClipBeats(c, 2.0, 2.0, source);
        rendered_ = writeWav("rendered");

        fixture.service.edits().settle();
        mark = static_cast<juce::int64>(fixture.service.currentRevision());
        std::vector<juce::String> states{snapshot()};
        const auto exec = [&](std::unique_ptr<UndoableCommand> command) {
            UndoManager::getInstance().executeCommand(std::move(command));
            fixture.service.edits().settle();
            states.push_back(snapshot());
        };

        auto before = RecordTakeCommand::snapshot(a, ClipView::Arrangement);
        clips.createAudioClipBeats(a, 0.0, 2.0, writeWav("take").getFullPathName());
        exec(std::make_unique<RecordTakeCommand>(a, ClipView::Arrangement, std::move(before)));

        const auto arrangement = clips.getArrangementClips();
        clips.createAudioClipBeats(b, 4.0, 2.0, writeWav("pass").getFullPathName());
        exec(std::make_unique<RecordSessionToArrangementCommand>(arrangement));

        exec(std::make_unique<ReplaceWithRenderedClipCommand>(std::vector{left, right}, rendered_));
        return states;
    }

    juce::File rendered_;
};

EditStreamMediaTest editStreamMediaTest;

}  // namespace
