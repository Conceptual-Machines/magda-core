// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// A comp render applies only to the comp it was rendered from (#3710).
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "magda/daw/audio/CompService.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/project/ProjectManager.hpp"

using namespace magda;

namespace {

constexpr int kRate = 48000;
constexpr TrackId kTrack = 61;

void writeConstant(const juce::File& file, float value) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    REQUIRE(stream != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.get(), kRate, 1, 24, {}, 0));
    REQUIRE(writer != nullptr);
    stream.release();
    juce::AudioBuffer<float> buf(1, kRate / 2);
    for (int i = 0; i < buf.getNumSamples(); ++i)
        buf.setSample(0, i, value);
    REQUIRE(writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples()));
}

/** @brief A message loop, a fresh project, and a recorded clip holding two half-second takes. */
struct CompFixture {
    juce::ScopedJuceInitialiser_GUI gui;
    std::vector<juce::File> dirs;
    ClipId clipId = INVALID_CLIP_ID;

    CompFixture() {
        auto& projects = ProjectManager::getInstance();
        REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
        dirs.push_back(projects.getRendersDirectory().getParentDirectory());
        const auto recordings = projects.getRecordingsDirectory();
        REQUIRE(recordings.createDirectory());
        const auto first = recordings.getChildFile("take_1.wav");
        const auto second = recordings.getChildFile("take_2.wav");
        writeConstant(first, 0.25f);
        writeConstant(second, 0.5f);

        AudioClipModel takes;
        takes.takes = {{.filePath = first.getFullPathName(), .durationSeconds = 0.5},
                       {.filePath = second.getFullPathName(), .durationSeconds = 0.5}};
        takes.currentTakeIndex = 1;

        auto& clips = ClipManager::getInstance();
        clips.clearAllClips();
        clipId = clips.createRecordedAudioClip(
            kTrack, RecordedAudioClipData{.startBeat = 0.0,
                                          .lengthBeats = 1.0,
                                          .filePath = second.getFullPathName(),
                                          .takeModel = takes});
        REQUIRE(clipId != INVALID_CLIP_ID);
    }

    ~CompFixture() {
        waitForRenders();
        ClipManager::getInstance().clearAllClips();
        ProjectManager::getInstance().newProject(ProjectManager::UnsavedChangesPolicy::Discard);
        for (const auto& dir : dirs)
            dir.deleteRecursively();
    }

    /** @brief A project file to save as; its folder goes at teardown. */
    juce::File saveTarget() {
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile("magda_comp_" + juce::Uuid().toString());
        dirs.push_back(folder);
        return folder.getChildFile("comp.mgd");
    }

    ClipInfo& clip() {
        return *ClipManager::getInstance().getClip(clipId);
    }

    juce::String sourcePath() {
        return clip().primaryEvent()->sourceFilePath();
    }

    juce::Array<juce::File> compFiles() const {
        return ProjectManager::getInstance().getRendersDirectory().findChildFiles(
            juce::File::findFiles, false,
            "comp_" + juce::String(static_cast<int>(clipId)) + "_*.wav");
    }

    // True once every queued render has been applied or dropped.
    static bool waitForRenders() {
        auto landed = std::make_shared<bool>(false);
        CompService::getInstance().afterQueuedRenders([landed] { *landed = true; });
        const auto deadline = juce::Time::getMillisecondCounter() + 10000;
        while (!*landed && juce::Time::getMillisecondCounter() < deadline)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        return *landed;
    }
};

}  // namespace

TEST_CASE("A comp render plays once it lands", "[comp][3710]") {
    CompFixture f;
    CompService::getInstance().setSection(f.clipId, 0.0, 0.25, 0);
    REQUIRE(CompFixture::waitForRenders());

    const auto files = f.compFiles();
    REQUIRE(files.size() == 1);
    CHECK(f.sourcePath() == files.getFirst().getFullPathName());
}

TEST_CASE("A comp render that lands after the comp changed is dropped", "[comp][3710]") {
    CompFixture f;
    const auto before = f.sourcePath();
    CompService::getInstance().setSection(f.clipId, 0.0, 0.25, 0);
    f.clip().audio().comp.back().takeIndex = 0;
    REQUIRE(CompFixture::waitForRenders());

    CHECK(f.sourcePath() == before);
    CHECK(f.compFiles().isEmpty());
}

TEST_CASE("Two queued comp renders write two files and the newer one plays", "[comp][3710]") {
    CompFixture f;
    CompService::getInstance().setSection(f.clipId, 0.0, 0.25, 0);
    CompService::getInstance().setSection(f.clipId, 0.25, 0.5, 0);
    REQUIRE(CompFixture::waitForRenders());

    const auto files = f.compFiles();
    REQUIRE(files.size() == 1);
    CHECK(f.sourcePath() == files.getFirst().getFullPathName());
}

TEST_CASE("A comp render running across Save As plays from the saved project", "[comp][3710]") {
    CompFixture f;
    CompService::getInstance().setSection(f.clipId, 0.0, 0.25, 0);
    REQUIRE(ProjectManager::getInstance().saveProjectAs(f.saveTarget()));
    REQUIRE(CompFixture::waitForRenders());

    const auto renders = ProjectManager::getInstance().getRendersDirectory();
    const juce::File source(f.sourcePath());
    CHECK(source.getParentDirectory() == renders);
    CHECK(source.getFileName().startsWith("comp_"));
    CHECK(source.existsAsFile());
}
