// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// A comp render applies only to the comp it was rendered from (#3710).
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <memory>
#include <vector>

#include "magda/daw/audio/CompService.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/project/ProjectManager.hpp"

using namespace magda;

namespace {

constexpr int kRate = 48000;
constexpr TrackId kTrack = 61;

void writeConstant(const juce::File& file, float value, int samples = kRate / 2) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    REQUIRE(stream != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.get(), kRate, 1, 24, {}, 0));
    REQUIRE(writer != nullptr);
    stream.release();
    juce::AudioBuffer<float> buf(1, samples);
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

    // Queue a render and return once its file is on disk. No messages run, so it has not landed.
    bool startRender() const {
        CompService::getInstance().setSection(clipId, 0.0, 0.25, 0);
        const auto deadline = juce::Time::getMillisecondCounter() + 10000;
        while (compFiles().isEmpty() && juce::Time::getMillisecondCounter() < deadline)
            juce::Thread::yield();
        return !compFiles().isEmpty();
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

TEST_CASE("Save As leaves no file behind from a comp render that had not landed", "[comp]") {
    CompFixture f;
    REQUIRE(f.startRender());
    REQUIRE(ProjectManager::getInstance().saveProjectAs(f.saveTarget()));
    REQUIRE(CompFixture::waitForRenders());

    const auto files = f.compFiles();
    REQUIRE(files.size() == 1);
    CHECK(f.sourcePath() == files.getFirst().getFullPathName());
}

TEST_CASE("A comp render running across a failed Save As plays from the old folder", "[comp]") {
    CompFixture f;
    const auto renders = ProjectManager::getInstance().getRendersDirectory();
    const auto target = f.saveTarget();
    // A folder where the project file goes: the media moves, then the write fails.
    REQUIRE(ProjectManager::saveTargetFor(target).getChildFile("blocker").createDirectory());
    REQUIRE(f.startRender());
    REQUIRE_FALSE(ProjectManager::getInstance().saveProjectAs(target));
    REQUIRE(CompFixture::waitForRenders());

    CHECK(ProjectManager::getInstance().getRendersDirectory() == renders);
    const auto files = f.compFiles();
    REQUIRE(files.size() == 1);
    CHECK(f.sourcePath() == files.getFirst().getFullPathName());
    CHECK(files.getFirst().getSize() > 0);
}

TEST_CASE("A comp longer than one render block plays each take in its own section", "[comp]") {
    CompFixture f;
    const auto recordings = ProjectManager::getInstance().getRecordingsDirectory();
    auto& audio = f.clip().audio();
    for (size_t i = 0; i < 2; ++i) {
        const auto take =
            recordings.getChildFile("long_" + juce::String(static_cast<int>(i)) + ".wav");
        writeConstant(take, i == 0 ? 0.25f : 0.5f, 4 * kRate);
        audio.takes[i].filePath = take.getFullPathName();
        audio.takes[i].durationSeconds = 4.0;
    }
    CompService::getInstance().setSection(f.clipId, 1.0, 3.0, 0);
    REQUIRE(CompFixture::waitForRenders());

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader(
        formats.createReaderFor(juce::File(f.sourcePath())));
    REQUIRE(reader != nullptr);
    REQUIRE(reader->lengthInSamples == 4 * kRate);
    juce::AudioBuffer<float> out(1, 4 * kRate);
    REQUIRE(reader->read(&out, 0, 4 * kRate, 0, true, true));

    int wrong = 0;
    const int fade = kRate / 100;
    for (int i = 0; i < out.getNumSamples(); ++i) {
        if (std::abs(i - kRate) <= fade || std::abs(i - 3 * kRate) <= fade)
            continue;
        const float expected = i > kRate && i < 3 * kRate ? 0.25f : 0.5f;
        wrong += std::abs(out.getSample(0, i) - expected) > 1.0e-5f ? 1 : 0;
    }
    CHECK(wrong == 0);
}
