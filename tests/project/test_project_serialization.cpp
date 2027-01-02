// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "../MidiClipTestAccess.hpp"
#include "AudioClipTestHelpers.hpp"
#include "magda/daw/audio/DeviceMeters.hpp"
#include "magda/daw/audio/TrackMeters.hpp"
#include "magda/daw/audio/sampling/SamplerMedia.hpp"
#include "magda/daw/core/AppPaths.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ChainWalk.hpp"
#include "magda/daw/core/ClipDisplayInfo.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/DeviceState.hpp"
#include "magda/daw/core/DrumGridPads.hpp"
#include "magda/daw/core/InsertCcKnobs.hpp"
#include "magda/daw/core/MidiFileWriter.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/TrackPropertyCommands.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/engine/AudioEngine.hpp"
#include "magda/daw/media_db/MediaDbContext.hpp"
#include "magda/daw/media_db/MediaDbMetadata.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

using namespace magda;
using Catch::Approx;

namespace {

juce::File testTempRoot() {
    auto envTmp = juce::SystemStats::getEnvironmentVariable("TMPDIR", {});
    auto root = envTmp.isNotEmpty() ? juce::File(envTmp)
                                    : juce::File::getSpecialLocation(juce::File::tempDirectory);
    root.createDirectory();
    return root;
}

juce::File createTestTempFile(const juce::String& suffix) {
    return testTempRoot().getNonexistentChildFile("temp", suffix);
}

void setEnvVar(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void unsetEnvVar(const char* name) {
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

juce::String getEnvVar(const char* name) {
    if (const char* value = std::getenv(name)) {
        return juce::String::fromUTF8(value);
    }
    return {};
}

class ProjectBoundaryResetEngine : public AudioEngine {
  public:
    bool initialize() override {
        return true;
    }

    void shutdown() override {}

    bool hasActiveEdit() const override {
        return true;
    }

    BeatDuration getEditLengthBeats() const override {
        return {};
    }

    juce::File getEditFile() const override {
        return {};
    }

    void play() override {
        playing = true;
    }

    void stop() override {
        ++stopCalls;
        playing = false;
        recording = false;
    }

    void pause() override {
        stop();
    }

    void record() override {
        recording = true;
    }

    void locate(double positionSeconds) override {
        ++locateCalls;
        position = positionSeconds;
    }

    double getCurrentPosition() const override {
        return position;
    }

    bool isPlaying() const override {
        return playing;
    }

    bool isRecording() const override {
        return recording;
    }

    double getSessionPlayheadBeats() const override {
        return -1.0;
    }

    ClipId getSessionPlayheadClipId() const override {
        return INVALID_CLIP_ID;
    }

    std::unordered_map<ClipId, double> getActiveClipPlayheadBeats() const override {
        return {};
    }

    SessionClipPlayState getSessionClipPlayState(ClipId) const override {
        return SessionClipPlayState::Stopped;
    }

    void stopSessionTrack(TrackId) override {}

    bool isSessionTrackStopPending(TrackId) const override {
        return false;
    }

    double getAudioThreadTransportSeconds() const override {
        return -1.0;
    }

    void deactivateAllSessionClips() override {
        ++deactivateCalls;
    }

    void launchSessionScene(const std::vector<TrackId>&, int) override {}

    void setTempo(double bpm) override {
        tempo = bpm;
    }

    double getTempo() const override {
        return tempo;
    }

    const TempoMap* tempoMap() const override {
        return nullptr;
    }

    void setTimeSignature(int numerator, int denominator) override {
        timeSigNumerator = numerator;
        timeSigDenominator = denominator;
    }

    void getTimeSignature(int& numerator, int& denominator) const override {
        numerator = timeSigNumerator;
        denominator = timeSigDenominator;
    }

    void setLooping(bool enabled) override {
        ++setLoopingCalls;
        looping = enabled;
    }

    void setLoopRegionBeats(BeatRange range) override {
        loopStart = range.start.value;
        loopEnd = range.end.value;
    }

    bool isLooping() const override {
        return looping;
    }

    BeatRange getLoopRegionBeats() const override {
        return {{loopStart}, {loopEnd}};
    }

    void setMetronomeEnabled(bool enabled) override {
        metronome = enabled;
    }

    bool isMetronomeEnabled() const override {
        return metronome;
    }

    void setCountInMode(int mode) override {
        countInMode = mode;
    }

    int getCountInMode() const override {
        return countInMode;
    }

    void updateTriggerState() override {}
    void processSessionStateEvents() override {}

    AudioIOControl* getAudioIO() override {
        return nullptr;
    }

    void setMidiDevicesReadyCallback(std::function<void()>) override {}

    TrackMeters& meters() override {
        return meters_;
    }

    const TrackMeters& meters() const override {
        return meters_;
    }

    DeviceMeters& deviceMeters() override {
        return deviceMeters_;
    }

    const DeviceMeters& deviceMeters() const override {
        return deviceMeters_;
    }

    bool showDeviceEditor(const ChainNodePath&) override {
        return false;
    }

    bool hideDeviceEditor(const ChainNodePath&) override {
        return false;
    }

    bool toggleDeviceEditor(const ChainNodePath&) override {
        return false;
    }

    bool isDeviceEditorOpen(const ChainNodePath&) const override {
        return false;
    }

    MagdaApi& getMagdaApi() override {
        std::abort();
    }

    InsertRenderCapture* getInsertRenderCapture() override {
        return nullptr;
    }

    std::unique_ptr<OfflineRenderSession> createOfflineRenderSession(bool) override {
        return nullptr;
    }
    void setTrackFrozen(TrackId, bool) override {}

    void previewNoteOnTrack(const std::string&, int, int, bool, int) override {}

    // The listener speaks timeline beats; this engine keeps seconds at its own tempo.
    double secondsAt(double beat) const {
        return beat * 60.0 / getTempo();
    }

    void onTransportPlay(double positionBeat) override {
        locate(secondsAt(positionBeat));
        play();
    }

    void onTransportStop(double returnBeat) override {
        stop();
        locate(secondsAt(returnBeat));
    }

    void onTransportPause() override {
        pause();
    }

    void onTransportRecord(double positionBeat) override {
        locate(secondsAt(positionBeat));
        record();
    }

    void onTransportStopRecording() override {
        recording = false;
    }

    void onEditPositionChanged(double positionBeat) override {
        locate(secondsAt(positionBeat));
    }

    void onTempoChanged(double bpm) override {
        setTempo(bpm);
    }

    void onTimeSignatureChanged(int numerator, int denominator) override {
        setTimeSignature(numerator, denominator);
    }

    void onLoopRegionChanged(double startBeat, double endBeat, bool enabled) override {
        loopStart = secondsAt(startBeat);
        loopEnd = secondsAt(endBeat);
        setLooping(enabled);
    }

    void onLoopEnabledChanged(bool enabled) override {
        setLooping(enabled);
    }

    int stopCalls = 0;
    int deactivateCalls = 0;
    int setLoopingCalls = 0;
    int locateCalls = 0;
    bool playing = true;
    bool recording = true;
    bool looping = true;
    bool metronome = false;
    int countInMode = 0;
    int timeSigNumerator = 4;
    int timeSigDenominator = 4;
    double tempo = 120.0;
    double position = 12.0;
    double loopStart = 0.0;
    double loopEnd = 0.0;
    TrackMeters meters_;
    DeviceMeters deviceMeters_;
};

class ScopedProjectAudioEngine {
  public:
    explicit ScopedProjectAudioEngine(AudioEngine* engine)
        : previousEngine(TrackManager::getInstance().getAudioEngine()) {
        TrackManager::getInstance().setAudioEngine(engine);
    }

    ~ScopedProjectAudioEngine() {
        TrackManager::getInstance().setAudioEngine(previousEngine);
    }

  private:
    AudioEngine* previousEngine = nullptr;
};

class ScopedSamplerMediaProvider {
  public:
    explicit ScopedSamplerMediaProvider(juce::File& path) : path_(path) {
        SamplerMedia::getInstance().setProvider([this] {
            if (path_ == juce::File{})
                return std::vector<SamplerMediaReference>{};
            return std::vector<SamplerMediaReference>{
                {path_, [this](const juce::File& replacement) { path_ = replacement; }}};
        });
    }

    ~ScopedSamplerMediaProvider() {
        SamplerMedia::getInstance().forgetProvider();
    }

  private:
    juce::File& path_;
};

}  // namespace

// Test fixture to ensure clean state and temp file cleanup between tests
struct ProjectTestFixture {
    std::vector<juce::File> tempFiles;
    std::vector<juce::File> tempDirs;
    bool previousPersistMixerAnalysis = false;

    ProjectTestFixture()
        : previousPersistMixerAnalysis(Config::getInstance().getPersistMixerAnalysis()) {
        // Clear all singleton state before each test
        TrackManager::getInstance().clearAllTracks();
        ClipManager::getInstance().clearAllClips();
        AutomationManager::getInstance().clearAll();
        UndoManager::getInstance().clearHistory();
    }

    ~ProjectTestFixture() {
        // Clean up temp directories (wrapper dirs created by saveProjectAs)
        for (auto& dir : tempDirs) {
            if (dir.isDirectory()) {
                dir.deleteRecursively();
            }
        }

        // Clean up temp files (even if test fails)
        for (auto& file : tempFiles) {
            if (file.existsAsFile()) {
                file.deleteFile();
            }
        }

        // Clean up singleton state after test
        TrackManager::getInstance().clearAllTracks();
        ClipManager::getInstance().clearAllClips();
        AutomationManager::getInstance().clearAll();
        UndoManager::getInstance().clearHistory();
        Config::getInstance().setPersistMixerAnalysis(previousPersistMixerAnalysis);
    }

    // Helper to create unique temp file with automatic cleanup
    // suffix: The file extension/suffix to append (e.g., ".mgd")
    juce::File createTempFile(const juce::String& suffix) {
        auto file = createTestTempFile(suffix);
        tempFiles.push_back(file);
        return file;
    }

    // Returns the actual file path after saveProjectAs wraps it in a project directory.
    // e.g., /tmp/foo.mgd -> /tmp/foo/foo.mgd
    static juce::File wrappedPath(const juce::File& file) {
        auto projectName = file.getFileNameWithoutExtension();
        auto parentDir = file.getParentDirectory();
        if (parentDir.getFileName() != projectName) {
            auto wrapperDir = parentDir.getChildFile(projectName);
            return wrapperDir.getChildFile(file.getFileName());
        }
        return file;
    }

    // Create a temp file and register its wrapper directory for cleanup
    juce::File createTempProjectFile(const juce::String& suffix) {
        auto file = createTestTempFile(suffix);
        tempFiles.push_back(file);
        // Register the wrapper directory for cleanup
        auto wrapperDir =
            file.getParentDirectory().getChildFile(file.getFileNameWithoutExtension());
        tempDirs.push_back(wrapperDir);
        return file;
    }
};

struct ScopedTestDataDir {
    juce::String previousDataDir;
    juce::String previousConfigDataDir;
    juce::String previousMediaDbDir;
    juce::File dir;

    explicit ScopedTestDataDir(const juce::String& name)
        : previousDataDir(getEnvVar("MAGDA_DATA_DIR")),
          previousConfigDataDir(magda::Config::getInstance().getDataDir()),
          previousMediaDbDir(magda::Config::getInstance().getMediaDbDir()),
          dir(testTempRoot().getNonexistentChildFile(name, "")) {
        magda::media::MediaDbContext::getInstance().shutdown();
        dir.createDirectory();
        setEnvVar("MAGDA_DATA_DIR", dir.getFullPathName().toRawUTF8());
        magda::Config::getInstance().setDataDir({});
        magda::Config::getInstance().setMediaDbDir({});
        magda::paths::resolve();
    }

    ~ScopedTestDataDir() {
        magda::media::MediaDbContext::getInstance().shutdown();
        if (previousDataDir.isEmpty()) {
            unsetEnvVar("MAGDA_DATA_DIR");
        } else {
            setEnvVar("MAGDA_DATA_DIR", previousDataDir.toRawUTF8());
        }
        magda::Config::getInstance().setDataDir(previousConfigDataDir.toStdString());
        magda::Config::getInstance().setMediaDbDir(previousMediaDbDir.toStdString());
        magda::paths::resolve();
        dir.deleteRecursively();
    }
};

TEST_CASE("Never-saved projects autosave and recover with their temp media",
          "[project][autosave][1771]") {
    ScopedTestDataDir dataDir("magda-untitled-autosave-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();

    if (projects.isDirty())
        REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(137.0);

    const auto crashedMediaDirectory = projects.getMediaDirectory();
    const auto recording = projects.getRecordingsDirectory().getChildFile("recovered.wav");
    REQUIRE(recording.replaceWithText("recorded audio"));

    REQUIRE(projects.performAutosave());
    const auto autosave = projects.getAutosaveFile();
    REQUIRE(autosave.isAChildOf(dataDir.dir.getChildFile("autosave/sessions")));
    REQUIRE(autosave.existsAsFile());

    StagedProjectData autosaved;
    REQUIRE(ProjectSerializer::loadAndStage(autosave, autosaved));
    REQUIRE(autosaved.info.tempo == Approx(137.0));
    REQUIRE(autosaved.info.autosaveMediaDirectory == crashedMediaDirectory.getFullPathName());

    const auto legacy = dataDir.dir.getChildFile("autosave/Untitled.autosave");
    REQUIRE(autosave.copyFileTo(legacy));
    const auto entries = projects.getRecoveryEntries();
    REQUIRE(entries.size() == 1);
    projects.setTempo(91.0);
    REQUIRE(projects.recoverProject(entries.front(), nullptr,
                                    ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE_FALSE(legacy.existsAsFile());
    REQUIRE(projects.getCurrentProjectFile() == juce::File());
    REQUIRE(projects.getCurrentProjectInfo().tempo == Approx(137.0));
    REQUIRE(projects.getCurrentProjectInfo().lastModified == autosaved.info.lastModified);
    REQUIRE(projects.getCurrentProjectInfo().autosaveMediaDirectory.isEmpty());
    REQUIRE(projects.getMediaDirectory() == crashedMediaDirectory);
    REQUIRE(projects.isDirty());
    REQUIRE(projects.getAutosaveFile().existsAsFile());
    const auto recoveredSlot = projects.getAutosaveFile();

    const auto destination = fixture.createTempProjectFile(".mgd");
    const auto savedProject = ProjectTestFixture::wrappedPath(destination);
    REQUIRE(projects.saveProjectAs(destination));
    REQUIRE_FALSE(autosave.existsAsFile());
    REQUIRE_FALSE(recoveredSlot.existsAsFile());

    const auto migratedRecording =
        savedProject.getParentDirectory()
            .getChildFile(savedProject.getFileNameWithoutExtension() + "_Media")
            .getChildFile("recordings")
            .getChildFile(recording.getFileName());
    REQUIRE(migratedRecording.existsAsFile());
    REQUIRE(migratedRecording.loadFileAsString() == "recorded audio");

    StagedProjectData saved;
    REQUIRE(ProjectSerializer::loadAndStage(savedProject, saved));
    REQUIRE(saved.info.autosaveMediaDirectory.isEmpty());
}

TEST_CASE("Save As leaves the project it was saved from with its audio", "[project][save][media]") {
    ScopedTestDataDir dataDir("magda-save-as-media-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

    const auto untitledMedia = projects.getMediaDirectory();
    const auto recorded = projects.getRecordingsDirectory().getChildFile("take.wav");
    REQUIRE(recorded.replaceWithText("recorded audio"));
    const auto trackId = TrackManager::getInstance().createTrack("Takes", TrackType::Media);
    const auto clipId = ClipManager::getInstance().createAudioClipBeats(trackId, 0.0, 4.0,
                                                                        recorded.getFullPathName());
    REQUIRE(clipId != INVALID_CLIP_ID);
    const auto clipFile = [clipId] {
        return juce::File(
            magda::audioEventRef(*ClipManager::getInstance().getClip(clipId)).sourceFilePath());
    };

    // An untitled project takes its temp media with it.
    REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));
    const auto original = projects.getCurrentProjectFile();
    const auto originalTake = projects.getRecordingsDirectory().getChildFile("take.wav");
    CHECK_FALSE(untitledMedia.exists());
    CHECK(clipFile() == originalTake);

    REQUIRE(projects.saveProjectAs(dataDir.dir.getChildFile("Copy.mgd")));
    const auto copiedTake = projects.getRecordingsDirectory().getChildFile("take.wav");
    REQUIRE(copiedTake != originalTake);
    CHECK(clipFile() == copiedTake);
    CHECK(copiedTake.loadFileAsString() == "recorded audio");
    CHECK(originalTake.loadFileAsString() == "recorded audio");

    REQUIRE(projects.loadProject(original));
    const auto& clips = ClipManager::getInstance().getClips();
    REQUIRE(clips.size() == 1);
    CHECK(juce::File(magda::audioEventRef(clips.front()).sourceFilePath()) == originalTake);
}

TEST_CASE("Save As reports the project it would replace inside the wrapper folder",
          "[project][save][3775]") {
    ScopedTestDataDir dataDir("magda-save-as-replace-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

    const auto typed = fixture.createTempProjectFile(".mgd");
    const auto existing = ProjectTestFixture::wrappedPath(typed);
    REQUIRE(projects.projectReplacedUnasked(typed, typed) == juce::File());

    REQUIRE(projects.saveProjectAs(typed));
    REQUIRE(existing.existsAsFile());
    // Its own file is not another project.
    REQUIRE(projects.projectReplacedUnasked(typed, typed) == juce::File());

    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE(projects.projectReplacedUnasked(typed, typed) == existing);
    REQUIRE(projects.projectReplacedUnasked(typed, typed.withFileExtension(".wav")) == existing);
    // Picked inside its folder, where the dialog asked itself.
    REQUIRE(projects.projectReplacedUnasked(existing, existing) == juce::File());
    // There, but typed without the extension: the dialog checked another name.
    REQUIRE(projects.projectReplacedUnasked(existing, existing.withFileExtension("")) == existing);
}

TEST_CASE("An autosave written off the message thread is the session's once committed",
          "[project][autosave][3675]") {
    ScopedTestDataDir dataDir("magda-background-autosave-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(133.0);

    auto pending = projects.prepareAutosave();
    REQUIRE(pending.has_value());
    // The edit after the document was taken is not in it.
    projects.setTempo(90.0);

    bool written = false;
    std::thread writer([&] { written = ProjectManager::writeAutosave(*pending); });
    writer.join();
    REQUIRE(written);

    REQUIRE(projects.commitAutosave(*pending, written));
    REQUIRE(projects.getAutosaveFile() == pending->target);
    StagedProjectData autosaved;
    REQUIRE(ProjectSerializer::loadAndStage(pending->target, autosaved));
    CHECK(autosaved.info.tempo == Approx(133.0));
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("An autosave a save overtakes while it is written is dropped",
          "[project][autosave][3675]") {
    ScopedTestDataDir dataDir("magda-stale-autosave-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(133.0);

    auto pending = projects.prepareAutosave();
    REQUIRE(pending.has_value());
    REQUIRE(ProjectManager::writeAutosave(*pending));
    REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));

    CHECK_FALSE(projects.commitAutosave(*pending, true));
    CHECK_FALSE(pending->target.existsAsFile());
    CHECK(projects.getAutosaveFile() == juce::File());
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("An autosave a recovery overtakes does not replace the recovered snapshot",
          "[project][autosave][3675]") {
    ScopedTestDataDir dataDir("magda-recovery-overtakes-autosave-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(137.0);
    REQUIRE(projects.performAutosave());
    const auto legacy = dataDir.dir.getChildFile("autosave/Untitled.autosave");
    REQUIRE(projects.getAutosaveFile().copyFileTo(legacy));

    projects.setTempo(91.0);
    auto pending = projects.prepareAutosave();
    REQUIRE(pending.has_value());
    REQUIRE(ProjectManager::writeAutosave(*pending));

    const auto entries = projects.getRecoveryEntries();
    REQUIRE(entries.size() == 1);
    REQUIRE(projects.recoverProject(entries.front(), nullptr,
                                    ProjectManager::UnsavedChangesPolicy::Discard));
    const auto recovered = projects.getAutosaveFile();
    REQUIRE(recovered.existsAsFile());

    CHECK_FALSE(projects.commitAutosave(*pending, true));
    CHECK_FALSE(pending->target.existsAsFile());
    CHECK(projects.getAutosaveFile() == recovered);
    CHECK(recovered.existsAsFile());
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("Autosave skips a tick with no edit since its last snapshot",
          "[project][autosave][3739]") {
    ScopedTestDataDir dataDir("magda-autosave-unchanged-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(133.0);
    REQUIRE(projects.performAutosave());
    REQUIRE(projects.isDirty());

    CHECK_FALSE(projects.prepareAutosave().has_value());
    projects.setTempo(97.0);
    CHECK(projects.prepareAutosave().has_value());
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

namespace {

/// The app's autosave hooks, counted, and put back afterwards.
struct AutosaveHooks {
    // The reads and the commit come back as messages, which need a loop.
    juce::ScopedJuceInitialiser_GUI gui;
    std::function<void()> onBeforeSave, onBeforeAutosave;
    std::function<std::vector<std::function<void()>>()> pluginStateCaptures;
    std::function<bool()> isTransportRunning;
    int fullCaptures = 0, sessionCaptures = 0, pluginReads = 0;
    bool transportRunning = false;

    explicit AutosaveHooks(int plugins) {
        auto& projects = ProjectManager::getInstance();
        onBeforeSave = projects.onBeforeSave;
        onBeforeAutosave = projects.onBeforeAutosave;
        pluginStateCaptures = projects.pluginStateCaptures;
        isTransportRunning = projects.isTransportRunning;
        projects.onBeforeSave = [this] { ++fullCaptures; };
        projects.onBeforeAutosave = [this] { ++sessionCaptures; };
        projects.pluginStateCaptures = [this, plugins] {
            std::vector<std::function<void()>> steps;
            for (int i = 0; i < plugins; ++i)
                steps.emplace_back([this] { ++pluginReads; });
            return steps;
        };
        projects.isTransportRunning = [this] { return transportRunning; };
    }

    ~AutosaveHooks() {
        auto& projects = ProjectManager::getInstance();
        projects.onBeforeSave = onBeforeSave;
        projects.onBeforeAutosave = onBeforeAutosave;
        projects.pluginStateCaptures = pluginStateCaptures;
        projects.isTransportRunning = isTransportRunning;
    }
};

bool pumpUntil(const std::function<bool()>& done) {
    const auto deadline = juce::Time::getMillisecondCounter() + 10000;
    while (!done() && juce::Time::getMillisecondCounter() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    return done();
}

}  // namespace

TEST_CASE("The timer's autosave reads one plugin per message-loop turn", "[project][autosave]") {
    ScopedTestDataDir dataDir("magda-stepped-autosave-test");
    ProjectTestFixture fixture;
    AutosaveHooks hooks(3);
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(133.0);

    projects.autosaveInBackground();
    CHECK(hooks.pluginReads == 1);

    REQUIRE(pumpUntil([&] { return projects.getAutosaveFile().existsAsFile(); }));
    CHECK(hooks.pluginReads == 3);
    CHECK(hooks.sessionCaptures == 1);
    CHECK(hooks.fullCaptures == 0);
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("While the transport runs, the timer's autosave reads no plugin", "[project][autosave]") {
    ScopedTestDataDir dataDir("magda-playing-autosave-test");
    ProjectTestFixture fixture;
    AutosaveHooks hooks(3);
    hooks.transportRunning = true;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(133.0);

    projects.autosaveInBackground();
    REQUIRE(pumpUntil([&] { return projects.getAutosaveFile().existsAsFile(); }));
    CHECK(hooks.pluginReads == 0);
    CHECK(hooks.sessionCaptures == 1);
    CHECK(hooks.fullCaptures == 0);
    const auto playingSnapshot = projects.getAutosaveFile();

    // Still playing, with no edit since: nothing to do.
    projects.autosaveInBackground();
    CHECK(hooks.sessionCaptures == 1);

    // Stopped, the plugins the snapshot skipped are read, with no edit to prompt it.
    hooks.transportRunning = false;
    projects.autosaveInBackground();
    REQUIRE(pumpUntil([&] { return projects.getAutosaveFile() != playingSnapshot; }));
    CHECK(hooks.pluginReads == 3);

    // Then the snapshot is current, and an unchanged project is left alone.
    projects.autosaveInBackground();
    CHECK(hooks.pluginReads == 3);
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("An edit made between the autosave's plugin reads has them read again",
          "[project][autosave]") {
    ScopedTestDataDir dataDir("magda-edit-during-reads-test");
    ProjectTestFixture fixture;
    AutosaveHooks hooks(3);
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(133.0);

    projects.autosaveInBackground();
    REQUIRE(hooks.pluginReads == 1);
    // A plugin moved now would leave the path a queued step reads.
    projects.setTempo(97.0);
    REQUIRE(pumpUntil([&] { return projects.getAutosaveFile().existsAsFile(); }));
    REQUIRE(hooks.pluginReads == 3);

    projects.autosaveInBackground();
    CHECK(hooks.pluginReads == 4);
    REQUIRE(pumpUntil([&] { return hooks.pluginReads == 6; }));
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("A save made between the autosave's plugin reads ends them", "[project][autosave]") {
    ScopedTestDataDir dataDir("magda-save-overtakes-reads-test");
    ProjectTestFixture fixture;
    AutosaveHooks hooks(3);
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(133.0);

    projects.autosaveInBackground();
    REQUIRE(hooks.pluginReads == 1);
    REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));

    // The next read is already queued; it finds the project saved and stops.
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(hooks.pluginReads == 1);
    CHECK(projects.getAutosaveFile() == juce::File());

    // The capture is over, so the next tick may start one.
    projects.setTempo(97.0);
    projects.autosaveInBackground();
    CHECK(hooks.pluginReads == 2);
    REQUIRE(pumpUntil([&] { return projects.getAutosaveFile().existsAsFile(); }));
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("A save written off the thread leaves the project dirty after an edit made meanwhile",
          "[project][save][3738]") {
    ScopedTestDataDir dataDir("magda-background-save-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    const auto target = fixture.createTempProjectFile(".mgd");

    projects.setTempo(121.0);
    auto quiet = projects.prepareSave(target, ProjectManager::MediaTransfer::Move);
    REQUIRE(quiet.has_value());
    juce::String error;
    REQUIRE(ProjectManager::writeSave(*quiet, error));
    REQUIRE(projects.commitSave(std::move(*quiet), true, error));
    CHECK_FALSE(projects.isDirty());
    CHECK(projects.getCurrentProjectFile().existsAsFile());

    projects.setTempo(122.0);
    auto edited =
        projects.prepareSave(projects.getCurrentProjectFile(), ProjectManager::MediaTransfer::Move);
    REQUIRE(edited.has_value());
    projects.setTempo(123.0);
    REQUIRE(ProjectManager::writeSave(*edited, error));
    REQUIRE(projects.commitSave(std::move(*edited), true, error));
    CHECK(projects.isDirty());
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("First save preserves recordings when the target blocks a move",
          "[project][save][3853]") {
    ScopedTestDataDir dataDir("magda-audit-move");
    ProjectTestFixture fixture;
    auto& p = ProjectManager::getInstance();
    REQUIRE(p.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    const auto source = p.getRecordingsDirectory().getChildFile("take.wav");
    REQUIRE(source.getParentDirectory().createDirectory().wasOk());
    REQUIRE(source.replaceWithText("audio"));
    const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    REQUIRE(
        ClipManager::getInstance().createAudioClipBeats(track, 0.0, 4.0, source.getFullPathName(),
                                                        ClipView::Arrangement) != INVALID_CLIP_ID);
    const auto file = dataDir.dir.getChildFile("Audit/Audit.mgd");
    const auto render = p.getRendersDirectory().getChildFile("mix.wav");
    REQUIRE(render.replaceWithText("mix"));
    juce::File blocked;
    SECTION("The first directory cannot be created") {
        blocked = file.getSiblingFile("Audit_Media/recordings");
    }
    SECTION("The recording moves before the render fails") {
        blocked = file.getSiblingFile("Audit_Media/renders");
    }
    REQUIRE(blocked.getParentDirectory().createDirectory().wasOk());
    REQUIRE(blocked.replaceWithText("blocker"));
    CHECK_FALSE(p.saveProjectAs(file));
    CHECK_FALSE(file.existsAsFile());
    CHECK(source.loadFileAsString() == "audio");
    CHECK(render.loadFileAsString() == "mix");
    CHECK(blocked.loadFileAsString() == "blocker");
    REQUIRE(blocked.deleteFile());
    REQUIRE(p.saveProjectAs(file));
    CHECK(p.getRecordingsDirectory().getChildFile("take.wav").loadFileAsString() == "audio");
    CHECK(p.getRendersDirectory().getChildFile("mix.wav").loadFileAsString() == "mix");
    p.prepareForCleanShutdown();
}

TEST_CASE("Undo during a save leaves the live project dirty", "[project][save][3854]") {
    ScopedTestDataDir dataDir("magda-audit-undo");
    ProjectTestFixture fixture;
    auto& p = ProjectManager::getInstance();
    REQUIRE(p.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    p.setTempo(120);
    REQUIRE(p.saveProjectAs(dataDir.dir.getChildFile("Audit/Audit.mgd")));
    struct Tempo : UndoableCommand {
        void execute() override {
            ProjectManager::getInstance().setTempo(142);
        }
        void undo() override {
            ProjectManager::getInstance().setTempo(120);
        }
        juce::String getDescription() const override {
            return "Tempo";
        }
    };
    auto& history = UndoManager::getInstance();
    REQUIRE(history.executeCommand(std::make_unique<Tempo>()));
    auto save = p.prepareSave(p.getCurrentProjectFile(), ProjectManager::MediaTransfer::Copy);
    REQUIRE(save.has_value());
    REQUIRE(history.undo());
    juce::String error;
    REQUIRE(ProjectManager::writeSave(*save, error));
    REQUIRE(p.commitSave(std::move(*save), true, error));
    StagedProjectData disk;
    REQUIRE(ProjectSerializer::loadAndStage(p.getCurrentProjectFile(), disk));
    CHECK(disk.info.tempo == 142);
    CHECK(p.getCurrentProjectInfo().tempo == 120);
    CHECK(p.isDirty());
    REQUIRE(history.redo());
    CHECK_FALSE(p.isDirty());
    p.prepareForCleanShutdown();
}

TEST_CASE("Failed Save As keeps future recordings beside the active project",
          "[project][save][3855]") {
    ScopedTestDataDir dataDir("magda-audit-failed-save");
    ProjectTestFixture fixture;
    auto& p = ProjectManager::getInstance();
    REQUIRE(p.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    const auto original = dataDir.dir.getChildFile("First/First.mgd");
    REQUIRE(p.saveProjectAs(original));
    const auto recordings = p.getRecordingsDirectory();
    const auto take = recordings.getChildFile("take.wav");
    REQUIRE(take.replaceWithText("audio"));
    auto& clips = ClipManager::getInstance();
    const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    const auto id =
        clips.createAudioClipBeats(track, 0.0, 4.0, take.getFullPathName(), ClipView::Arrangement);
    REQUIRE(id != INVALID_CLIP_ID);
    const auto other = dataDir.dir.getChildFile("Other/Other.mgd");
    auto save = p.prepareSave(other, ProjectManager::MediaTransfer::Copy);
    REQUIRE(save.has_value());
    const auto during = p.getRecordingsDirectory().getChildFile("during.wav");
    REQUIRE(during.replaceWithText("new audio"));
    REQUIRE_FALSE(p.commitSave(std::move(*save), false, "Simulated write failure"));
    CHECK(p.getCurrentProjectFile() == original);
    CHECK(p.getRecordingsDirectory() == recordings);
    CHECK(during.loadFileAsString() == "new audio");
    REQUIRE(clips.getClip(id) != nullptr);
    CHECK(audioEventRef(*clips.getClip(id)).sourceFilePath() == take.getFullPathName());
    p.prepareForCleanShutdown();
}

TEST_CASE("A save prepared earlier never commits over a later one", "[project][save][3738]") {
    ScopedTestDataDir dataDir("magda-save-order-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    // Saved once first: the first save opens the project, which alone would drop the older commit.
    REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));
    const auto first = testTempRoot().getNonexistentChildFile("SaveOrderFirst", ".mgd");
    const auto second = testTempRoot().getNonexistentChildFile("SaveOrderSecond", ".mgd");
    const juce::ScopeGuard removeSaves{[&] {
        first.getSiblingFile(first.getFileNameWithoutExtension()).deleteRecursively();
        second.getSiblingFile(second.getFileNameWithoutExtension()).deleteRecursively();
    }};

    auto older = projects.prepareSave(first, ProjectManager::MediaTransfer::Move);
    REQUIRE(older.has_value());
    // Media recorded while the file is written goes where the saved project expects it.
    CHECK(projects.getMediaDirectory().getParentDirectory() == older->file.getParentDirectory());

    auto newer = projects.prepareSave(second, ProjectManager::MediaTransfer::Move);
    REQUIRE(newer.has_value());
    const auto newerFile = newer->file;
    juce::String error;
    REQUIRE(ProjectManager::writeSave(*older, error));
    REQUIRE(ProjectManager::writeSave(*newer, error));
    REQUIRE(projects.commitSave(std::move(*newer), true, error));
    SECTION("Earlier write succeeded") {
        REQUIRE(projects.commitSave(std::move(*older), true, error));
    }
    SECTION("Earlier write failed") {
        REQUIRE_FALSE(projects.commitSave(std::move(*older), false, "Simulated write failure"));
    }
    CHECK(projects.getCurrentProjectFile() == newerFile);
    CHECK(projects.getMediaDirectory().getParentDirectory() == newerFile.getParentDirectory());
    projects.prepareForCleanShutdown();
    projects.setAutoSaveEnabled(true, 60);
}

TEST_CASE("Clean shutdown removes the never-saved recovery slot", "[project][autosave][1771]") {
    ScopedTestDataDir dataDir("magda-untitled-autosave-shutdown-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    if (projects.isDirty())
        REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    projects.setTempo(129.0);

    const auto mediaDirectory = projects.getMediaDirectory();
    REQUIRE(projects.performAutosave());
    const auto autosave = projects.getAutosaveFile();

    projects.prepareForCleanShutdown();
    const bool removed = !autosave.existsAsFile();
    const bool removedMedia = !mediaDirectory.exists();
    projects.setAutoSaveEnabled(true, 60);
    REQUIRE(removed);
    REQUIRE(removedMedia);
}

TEST_CASE("Failed recovery keeps the snapshot and its media", "[project][autosave][2785]") {
    ScopedTestDataDir dataDir("magda-failed-recovery-test");
    auto& projects = ProjectManager::getInstance();
    const auto media =
        testTempRoot().getChildFile("MAGDA/UnsavedProject_" + juce::Uuid().toString());
    REQUIRE(media.createDirectory());
    const auto recording = media.getChildFile("take.wav");
    REQUIRE(recording.replaceWithText("recording"));
    {
        RecoverySession crashed(dataDir.dir.getChildFile("autosave/sessions"), "old build");
        RecoveryEntry entry;
        entry.name = "Damaged snapshot";
        entry.saved = juce::Time::getCurrentTime();
        entry.mediaDirectory = media.getFullPathName();
        REQUIRE(crashed.write(
            entry, [](const juce::File& file) { return file.replaceWithText("not a project"); }));
    }
    const auto entries = projects.getRecoveryEntries();
    REQUIRE(entries.size() == 1);
    REQUIRE_FALSE(projects.recoverProject(entries.front()));
    REQUIRE(entries.front().snapshot.existsAsFile());
    REQUIRE(recording.existsAsFile());
    REQUIRE(projects.discardRecovery(entries.front()));
    REQUIRE_FALSE(media.exists());
}

TEST_CASE("Recovery retention protects media until its snapshot expires",
          "[project][autosave][2785]") {
    ScopedTestDataDir dataDir("magda-recovery-retention-test");
    auto& projects = ProjectManager::getInstance();
    std::vector<juce::File> mediaDirectories;
    for (const int age : {10, 31}) {
        const auto media =
            testTempRoot().getChildFile("MAGDA/UnsavedProject_" + juce::Uuid().toString());
        REQUIRE(media.createDirectory());
        REQUIRE(media.getChildFile("take.wav").replaceWithText("recording"));
        const auto old =
            std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * age);
        std::filesystem::last_write_time(media.getFullPathName().toStdString(), old);
        mediaDirectories.push_back(media);
        RecoverySession crashed(dataDir.dir.getChildFile("autosave/sessions"), "old build");
        RecoveryEntry entry;
        entry.name = "Retained recording";
        entry.saved = juce::Time::getCurrentTime() - juce::RelativeTime::days(age);
        entry.mediaDirectory = media.getFullPathName();
        REQUIRE(crashed.write(
            entry, [](const juce::File& file) { return file.replaceWithText("snapshot"); }));
    }
    projects.cleanupRecovery();
    ProjectManager::cleanupStaleTempDirectories({}, testTempRoot());
    REQUIRE(mediaDirectories[0].getChildFile("take.wav").existsAsFile());
    REQUIRE_FALSE(mediaDirectories[1].exists());
    const auto retained = projects.getRecoveryEntries();
    REQUIRE(retained.size() == 1);
    REQUIRE(projects.discardRecovery(retained.front()));
    REQUIRE_FALSE(mediaDirectories[0].exists());
}

TEST_CASE("Saved project autosave belongs to its session and is removed on clean quit",
          "[project][autosave][2785]") {
    ScopedTestDataDir dataDir("magda-saved-session-test");
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));
    const auto saved = projects.getCurrentProjectFile();
    projects.setTempo(127.0);
    const auto edited = projects.getCurrentProjectInfo().lastModified;
    const auto created = projects.getCurrentProjectInfo().createdAt;
    REQUIRE(projects.performAutosave());
    const auto snapshot = projects.getAutosaveFile();
    REQUIRE(snapshot.isAChildOf(dataDir.dir));
    REQUIRE_FALSE(saved.getSiblingFile(saved.getFileName() + ".autosave").existsAsFile());
    StagedProjectData staged;
    REQUIRE(ProjectSerializer::loadAndStage(snapshot, staged));
    REQUIRE(staged.info.lastModified == edited);
    REQUIRE(staged.info.createdAt == created);
    REQUIRE(staged.info.version == MAGDA_VERSION);
    projects.prepareForCleanShutdown();
    REQUIRE_FALSE(snapshot.existsAsFile());
    projects.setAutoSaveEnabled(true);
    projects.startRecoverySession();
    REQUIRE_FALSE(projects.getStartupRecovery().snapshot.existsAsFile());
    REQUIRE(projects.getRecoveryEntries().empty());
}

TEST_CASE("Temp media cleanup uses the writable temp root", "[project][autosave][1771]") {
    const auto mediaRoot = testTempRoot().getChildFile("MAGDA");
    const auto stale = mediaRoot.getChildFile("UnsavedProject_stale_1771");
    const auto protectedDirectory = mediaRoot.getChildFile("UnsavedProject_protected_1771");
    REQUIRE(stale.createDirectory());
    REQUIRE(protectedDirectory.createDirectory());

    const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * 8);
    std::error_code staleTimeError;
    std::error_code protectedTimeError;
    std::filesystem::last_write_time(stale.getFullPathName().toStdString(), old, staleTimeError);
    std::filesystem::last_write_time(protectedDirectory.getFullPathName().toStdString(), old,
                                     protectedTimeError);
    REQUIRE_FALSE(staleTimeError);
    REQUIRE_FALSE(protectedTimeError);

    ProjectManager::cleanupStaleTempDirectories(protectedDirectory, testTempRoot());
    REQUIRE_FALSE(stale.exists());
    REQUIRE(protectedDirectory.isDirectory());

    protectedDirectory.deleteRecursively();
}

TEST_CASE("Missing project media is discovered, searched and relinked",
          "[project][missing-media][71]") {
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();

    const auto scratch = testTempRoot().getNonexistentChildFile("missing_media_recovery", "");
    REQUIRE(scratch.createDirectory());
    fixture.tempDirs.push_back(scratch);

    const auto oldPath =
        scratch.getChildFile("gone").getChildFile("drums").getChildFile("kick.wav");
    const auto oldSamplerPath =
        scratch.getChildFile("gone").getChildFile("pads").getChildFile("snare.wav");
    const auto existingPath = scratch.getChildFile("still_here.wav");
    REQUIRE(existingPath.replaceWithText("existing audio"));

    ProjectBoundaryResetEngine engine;
    ScopedProjectAudioEngine scopedEngine(&engine);
    auto samplerMediaPath = oldSamplerPath;
    ScopedSamplerMediaProvider scopedSamplerMedia(samplerMediaPath);

    const auto trackId = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    const auto missingClip = ClipManager::getInstance().createAudioClipBeats(
        trackId, 0.0, 4.0, oldPath.getFullPathName(), ClipView::Arrangement);
    REQUIRE(missingClip != INVALID_CLIP_ID);
    auto* clip = ClipManager::getInstance().getClip(missingClip);
    REQUIRE(clip != nullptr);
    clip->audio().takes.push_back({oldPath.getFullPathName(), 1.0});

    REQUIRE(ClipManager::getInstance().createAudioClipBeats(
                trackId, 8.0, 4.0, existingPath.getFullPathName(), ClipView::Arrangement) !=
            INVALID_CLIP_ID);

    auto missing = projects.getMissingMediaFiles();
    const std::vector<ProjectManager::MissingMediaFile> expectedMissing{
        {oldPath.getFullPathName(), 2}, {oldSamplerPath.getFullPathName(), 1}};
    REQUIRE(missing == expectedMissing);

    const auto searchRoot = scratch.getChildFile("moved_library");
    const auto replacement = searchRoot.getChildFile("drums").getChildFile("kick.wav");
    const auto samplerReplacement = searchRoot.getChildFile("pads").getChildFile("snare.wav");
    REQUIRE(replacement.getParentDirectory().createDirectory());
    REQUIRE(samplerReplacement.getParentDirectory().createDirectory());
    REQUIRE(replacement.replaceWithText("moved audio"));
    REQUIRE(samplerReplacement.replaceWithText("moved sample"));

    const auto matches = ProjectManager::searchForMissingMedia(missing, searchRoot);
    const std::vector<ProjectManager::MissingMediaReplacement> expectedMatches{
        {oldPath.getFullPathName(), replacement},
        {oldSamplerPath.getFullPathName(), samplerReplacement}};
    REQUIRE(matches == expectedMatches);

    const auto projectFile = fixture.createTempProjectFile(".mgd");
    REQUIRE(projects.saveProjectAs(projectFile));
    REQUIRE_FALSE(projects.isDirty());

    auto matchesWithUnusedPath = matches;
    matchesWithUnusedPath.push_back(
        {scratch.getChildFile("gone").getChildFile("unused.wav").getFullPathName(), replacement});
    REQUIRE(projects.relinkMissingMediaFiles(matchesWithUnusedPath) == 2);
    REQUIRE(projects.isDirty());
    REQUIRE(projects.getMissingMediaFiles().empty());

    clip = ClipManager::getInstance().getClip(missingClip);
    REQUIRE(clip != nullptr);
    REQUIRE(audioEventRef(*clip).sourceFilePath() == replacement.getFullPathName());
    REQUIRE(clip->audio().takes[0].filePath == replacement.getFullPathName());
    REQUIRE(samplerMediaPath == samplerReplacement);
}

TEST_CASE("Media inside the project folder moves with it", "[project][serialization][2784]") {
    ProjectTestFixture fixture;
    const auto scratch = testTempRoot().getNonexistentChildFile("relative_media", "");
    REQUIRE(scratch.createDirectory());
    fixture.tempDirs.push_back(scratch);

    const auto projectDir = scratch.getChildFile("song");
    const auto projectFile = projectDir.getChildFile("song.mgd");
    const auto inside =
        projectDir.getChildFile("song_Media").getChildFile("imported").getChildFile("loop.wav");
    const auto outside = scratch.getChildFile("library").getChildFile("kick.wav");
    REQUIRE(inside.getParentDirectory().createDirectory());
    REQUIRE(outside.getParentDirectory().createDirectory());
    REQUIRE(inside.replaceWithText("inside"));
    REQUIRE(outside.replaceWithText("outside"));

    const auto trackId = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    auto& clips = ClipManager::getInstance();
    const auto insideClip = clips.createAudioClipBeats(trackId, 0.0, 4.0, inside.getFullPathName());
    REQUIRE(insideClip != INVALID_CLIP_ID);
    const auto take =
        projectDir.getChildFile("song_Media").getChildFile("recordings").getChildFile("take-1.wav");
    clips.getClip(insideClip)->audio().takes.push_back({take.getFullPathName(), 1.0});
    const auto samplerTrack = TrackManager::getInstance().createTrack("Sampler");
    TrackManager::getInstance().addDeviceToTrack(samplerTrack,
                                                 padSamplerDevice(inside.getFullPathName(), 60));
    REQUIRE(clips.createAudioClipBeats(trackId, 8.0, 4.0, outside.getFullPathName()) !=
            INVALID_CLIP_ID);
    REQUIRE(ProjectSerializer::saveToFile(projectFile,
                                          ProjectManager::getInstance().getCurrentProjectInfo()));

    const auto moved = scratch.getChildFile("moved").getChildFile("song");
    REQUIRE(projectDir.copyDirectoryTo(moved));
    REQUIRE(projectDir.deleteRecursively());

    StagedProjectData staged;
    REQUIRE(ProjectSerializer::loadAndStage(moved.getChildFile("song.mgd"), staged));
    std::vector<juce::String> paths;
    for (const auto& source : staged.sources)
        paths.push_back(source.filePath);
    std::ranges::sort(paths);
    const auto movedInside =
        moved.getChildFile("song_Media").getChildFile("imported").getChildFile("loop.wav");
    std::vector<juce::String> expected{movedInside.getFullPathName(), outside.getFullPathName()};
    std::ranges::sort(expected);
    CHECK(paths == expected);

    const auto movedTake =
        moved.getChildFile("song_Media").getChildFile("recordings").getChildFile("take-1.wav");
    const auto withTake = std::ranges::find_if(staged.clips, [](const ClipInfo& clip) {
        return clip.isAudio() && !clip.audio().takes.empty();
    });
    REQUIRE(withTake != staged.clips.end());
    CHECK(withTake->audio().takes[0].filePath == movedTake.getFullPathName());

    std::optional<juce::String> samplerSource;
    for (const auto& track : staged.tracks)
        for (const auto& element : track.chain.fxChainElements)
            if (isDevice(element) && getDevice(element).pluginId == "magdasampler")
                if (const auto doc = device_state::decode(getDevice(element).pluginState))
                    samplerSource = doc->root.props["source"].toString();
    REQUIRE(samplerSource.has_value());
    CHECK(*samplerSource == movedInside.getFullPathName());
}

TEST_CASE("Another platform's absolute media paths are not taken for relative ones",
          "[project][serialization][2784]") {
    const auto projectFile = testTempRoot().getChildFile("song").getChildFile("song.mgd");
    juce::Array<juce::var> sources;
    for (const auto* path : {"/Volumes/Samples/kick.wav", "C:\\Samples\\snare.wav",
                             "\\\\server\\share\\hat.wav", "song_Media/imported/loop.wav"}) {
        auto* source = new juce::DynamicObject();
        source->setProperty("id", sources.size() + 1);
        source->setProperty("filePath", juce::String(path));
        sources.add(juce::var(source));
    }

    std::vector<Source> staged;
    ProjectSerializer::deserializeSourcesToStaging(sources, staged, projectFile);
    REQUIRE(staged.size() == 4);
    CHECK(staged[0].filePath == "/Volumes/Samples/kick.wav");
    CHECK(staged[1].filePath == "C:\\Samples\\snare.wav");
    CHECK(staged[2].filePath == "\\\\server\\share\\hat.wav");
    CHECK(staged[3].filePath == projectFile.getParentDirectory()
                                    .getChildFile("song_Media/imported/loop.wav")
                                    .getFullPathName());
}

TEST_CASE("Missing media search leaves ambiguous filenames for the user",
          "[project][missing-media][71]") {
    ProjectTestFixture fixture;
    const auto scratch = testTempRoot().getNonexistentChildFile("missing_media_ambiguity", "");
    REQUIRE(scratch.createDirectory());
    fixture.tempDirs.push_back(scratch);

    const auto drums = scratch.getChildFile("drums").getChildFile("kick.wav");
    const auto percussion = scratch.getChildFile("percussion").getChildFile("kick.wav");
    REQUIRE(drums.getParentDirectory().createDirectory());
    REQUIRE(percussion.getParentDirectory().createDirectory());
    REQUIRE(drums.replaceWithText("drums"));
    REQUIRE(percussion.replaceWithText("percussion"));

    SECTION("A filename-only tie is not guessed") {
        const std::vector<ProjectManager::MissingMediaFile> missing{{"/old/kick.wav", 1}};
        REQUIRE(ProjectManager::searchForMissingMedia(missing, scratch).empty());
    }

    SECTION("A unique trailing directory match disambiguates each file") {
        const std::vector<ProjectManager::MissingMediaFile> missing{
            {"/old/drums/kick.wav", 1}, {"/old/percussion/kick.wav", 1}};
        const auto matches = ProjectManager::searchForMissingMedia(missing, scratch);
        REQUIRE(matches.size() == 2);
        const ProjectManager::MissingMediaReplacement expectedDrums{"/old/drums/kick.wav", drums};
        const ProjectManager::MissingMediaReplacement expectedPercussion{"/old/percussion/kick.wav",
                                                                         percussion};
        REQUIRE(matches[0] == expectedDrums);
        REQUIRE(matches[1] == expectedPercussion);
    }

    SECTION("A filename-only candidate is not returned as an empty file") {
        const auto singleRoot = scratch.getChildFile("single");
        const auto singleDrums = singleRoot.getChildFile("drums").getChildFile("kick.wav");
        REQUIRE(singleDrums.getParentDirectory().createDirectory());
        REQUIRE(singleDrums.replaceWithText("single drums"));

        const std::vector<ProjectManager::MissingMediaFile> missing{
            {"/old/drums/kick.wav", 1}, {"/old/percussion/kick.wav", 1}};
        const auto matches = ProjectManager::searchForMissingMedia(missing, singleRoot);
        const std::vector<ProjectManager::MissingMediaReplacement> expected{
            {"/old/drums/kick.wav", singleDrums}};
        REQUIRE(matches == expected);
    }
}

TEST_CASE("Stored missing-media paths are handled without host-platform assertions",
          "[project][missing-media][71]") {
#if JUCE_WINDOWS
    const juce::String foreignPath = "/Volumes/Samples/kick.wav";
#else
    const juce::String foreignPath = "C:\\Samples\\kick.wav";
#endif
    const std::vector<ProjectManager::MissingMediaFile> referenced{{foreignPath, 1}};
    REQUIRE(ProjectManager::missingMediaFileName(foreignPath) == "kick.wav");
    REQUIRE(ProjectManager::localFileForStoredMediaPath(foreignPath) == juce::File{});
    REQUIRE(ProjectManager::findMissingMediaFiles(referenced) == referenced);
}

TEST_CASE("Project Serialization Basics", "[project][serialization]") {
    ProjectTestFixture fixture;

    SECTION("Save and load empty project") {
        auto& projectManager = ProjectManager::getInstance();

        // Create unique temp file for testing
        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);

        // Save empty project
        bool saved = projectManager.saveProjectAs(tempFile);
        INFO("saveProjectAs error: " << projectManager.getLastError());
        INFO("tempFile: " << tempFile.getFullPathName());
        REQUIRE(saved == true);
        REQUIRE(actualFile.existsAsFile() == true);

        // Load it back
        bool loaded = projectManager.loadProject(actualFile);
        REQUIRE(loaded == true);

        // Cleanup
    }

    SECTION("Save As serializes migrated media paths") {
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto trackId = TrackManager::getInstance().createTrack("Audio Track", TrackType::Media);

        auto sourceFile =
            projectManager.getRecordingsDirectory().getChildFile("unsaved_recording.wav");
        auto sourceDir = sourceFile.getParentDirectory();
        sourceDir.createDirectory();
        REQUIRE(sourceDir.isDirectory());
        REQUIRE(sourceFile.replaceWithText("placeholder audio"));

        auto clipId = ClipManager::getInstance().createAudioClipBeats(
            trackId, 0.0, 4.0, sourceFile.getFullPathName(), ClipView::Arrangement);
        REQUIRE(clipId != INVALID_CLIP_ID);

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        REQUIRE(projectManager.saveProjectAs(tempFile));

        auto expectedFile = actualFile.getParentDirectory()
                                .getChildFile(actualFile.getFileNameWithoutExtension() + "_Media")
                                .getChildFile("recordings")
                                .getChildFile(sourceFile.getFileName());

        StagedProjectData staged;
        REQUIRE(ProjectSerializer::loadAndStage(actualFile, staged));
        REQUIRE(staged.clips.size() == 1);
        REQUIRE(staged.clips[0].isAudio());
        REQUIRE(magda::audioEventRef(staged.clips[0]).sourceFilePath() ==
                expectedFile.getFullPathName());
        REQUIRE(expectedFile.existsAsFile());
    }

    SECTION("Save As moves nested media content and relinks it") {
        // Stem splits nest one level below their root, and the pre-#2170
        // migration iterator was non-recursive, so they were left behind.
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto trackId = TrackManager::getInstance().createTrack("Audio Track", TrackType::Media);

        auto splitDir = projectManager.getRendersDirectory().getChildFile("Vocals - htdemucs");
        REQUIRE(splitDir.createDirectory());
        auto stemFile = splitDir.getChildFile("vocals.wav");
        REQUIRE(stemFile.replaceWithText("placeholder audio"));

        auto clipId = ClipManager::getInstance().createAudioClipBeats(
            trackId, 0.0, 4.0, stemFile.getFullPathName(), ClipView::Arrangement);
        REQUIRE(clipId != INVALID_CLIP_ID);

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        REQUIRE(projectManager.saveProjectAs(tempFile));

        auto expectedFile = projectManager.getRendersDirectory()
                                .getChildFile("Vocals - htdemucs")
                                .getChildFile("vocals.wav");
        REQUIRE(expectedFile.existsAsFile());
        REQUIRE_FALSE(stemFile.existsAsFile());

        StagedProjectData staged;
        REQUIRE(ProjectSerializer::loadAndStage(actualFile, staged));
        REQUIRE(staged.clips.size() == 1);
        REQUIRE(magda::audioEventRef(staged.clips[0]).sourceFilePath() ==
                expectedFile.getFullPathName());
    }

    SECTION("A saved project declares exactly the three media roots") {
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto tempFile = fixture.createTempProjectFile(".mgd");
        REQUIRE(projectManager.saveProjectAs(tempFile));

        auto mediaDir = projectManager.getMediaDirectory();
        REQUIRE(mediaDir.getChildFile("recordings").isDirectory());
        REQUIRE(mediaDir.getChildFile("renders").isDirectory());
        REQUIRE(mediaDir.getChildFile("imported").isDirectory());
        REQUIRE_FALSE(mediaDir.getChildFile("bounces").exists());
        REQUIRE_FALSE(mediaDir.getChildFile("external-edits").exists());
        REQUIRE_FALSE(mediaDir.getChildFile("stems").exists());
    }

    SECTION("Loading folds the retired media roots and relinks the clips") {
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto trackId = TrackManager::getInstance().createTrack("Audio Track", TrackType::Media);

        // Build a project laid out the pre-#2170 way: the clips point straight
        // at the retired roots inside the media tree the save is about to
        // create, so nothing folds them until the load does.
        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        auto mediaDir = actualFile.getParentDirectory().getChildFile(
            actualFile.getFileNameWithoutExtension() + "_Media");

        auto bounceFile = mediaDir.getChildFile("bounces").getChildFile("kick.wav");
        auto editFile = mediaDir.getChildFile("external-edits").getChildFile("vox.wav");
        auto stemFile = mediaDir.getChildFile("stems")
                            .getChildFile("Vocals - htdemucs")
                            .getChildFile("vocals.wav");
        for (const auto& legacyFile : {bounceFile, editFile, stemFile}) {
            REQUIRE(legacyFile.getParentDirectory().createDirectory());
            REQUIRE(legacyFile.replaceWithText("placeholder audio"));
        }

        for (const auto& legacyFile : {bounceFile, editFile, stemFile}) {
            REQUIRE(ClipManager::getInstance().createAudioClipBeats(
                        trackId, 0.0, 4.0, legacyFile.getFullPathName(), ClipView::Arrangement) !=
                    INVALID_CLIP_ID);
        }

        REQUIRE(projectManager.saveProjectAs(tempFile));
        REQUIRE(bounceFile.existsAsFile());

        REQUIRE(projectManager.loadProject(actualFile));

        // Retired roots are gone, their content folded into the survivors.
        REQUIRE_FALSE(mediaDir.getChildFile("bounces").exists());
        REQUIRE_FALSE(mediaDir.getChildFile("external-edits").exists());
        REQUIRE_FALSE(mediaDir.getChildFile("stems").exists());

        auto foldedBounce = mediaDir.getChildFile("renders").getChildFile("kick.wav");
        auto foldedEdit = mediaDir.getChildFile("imported").getChildFile("vox.wav");
        auto foldedStem = mediaDir.getChildFile("renders")
                              .getChildFile("Vocals - htdemucs")
                              .getChildFile("vocals.wav");
        REQUIRE(foldedBounce.existsAsFile());
        REQUIRE(foldedEdit.existsAsFile());
        REQUIRE(foldedStem.existsAsFile());

        juce::StringArray clipPaths;
        for (const auto& clip : ClipManager::getInstance().getClips())
            if (clip.isAudio())
                clipPaths.add(magda::audioEventRef(clip).sourceFilePath());
        REQUIRE(clipPaths.size() == 3);
        REQUIRE(clipPaths.contains(foldedBounce.getFullPathName()));
        REQUIRE(clipPaths.contains(foldedEdit.getFullPathName()));
        REQUIRE(clipPaths.contains(foldedStem.getFullPathName()));

        // The .mgd on disk still names the folders that just went away.
        REQUIRE(projectManager.isDirty());

        // Saving is what makes the fold durable, and it leaves the project
        // clean again. Left dirty, the next test's newProject() would block on
        // the unsaved-changes dialog, since ProjectManager is a singleton and
        // Catch2 sections share it.
        REQUIRE(projectManager.saveProject());
        REQUIRE_FALSE(projectManager.isDirty());

        StagedProjectData staged;
        REQUIRE(ProjectSerializer::loadAndStage(actualFile, staged));
        juce::StringArray savedPaths;
        for (const auto& clip : staged.clips)
            if (clip.isAudio())
                savedPaths.add(magda::audioEventRef(clip).sourceFilePath());
        REQUIRE(savedPaths.contains(foldedBounce.getFullPathName()));
        REQUIRE(savedPaths.contains(foldedEdit.getFullPathName()));
        REQUIRE(savedPaths.contains(foldedStem.getFullPathName()));
    }

    SECTION("Plugin state is captured after the media migration") {
        // onBeforeSave snapshots sampler and drum-pad sample paths. Capturing
        // it before the migration would freeze the pre-move paths into the
        // .mgd, leaving those samples missing when the project is reopened.
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto sourceFile = projectManager.getImportedDirectory().getChildFile("sample.wav");
        REQUIRE(sourceFile.getParentDirectory().createDirectory());
        REQUIRE(sourceFile.replaceWithText("placeholder audio"));

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        auto expectedFile = actualFile.getParentDirectory()
                                .getChildFile(actualFile.getFileNameWithoutExtension() + "_Media")
                                .getChildFile("imported")
                                .getChildFile("sample.wav");

        bool sawMigratedMedia = false;
        projectManager.onBeforeSave = [&sawMigratedMedia, expectedFile]() {
            sawMigratedMedia = expectedFile.existsAsFile();
        };
        const bool saved = projectManager.saveProjectAs(tempFile);
        projectManager.onBeforeSave = nullptr;

        REQUIRE(saved);
        REQUIRE(sawMigratedMedia);
    }

    SECTION("Folding leaves a colliding legacy file where it is") {
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto trackId = TrackManager::getInstance().createTrack("Audio Track", TrackType::Media);

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        auto mediaDir = actualFile.getParentDirectory().getChildFile(
            actualFile.getFileNameWithoutExtension() + "_Media");

        auto renderFile = mediaDir.getChildFile("renders").getChildFile("kick.wav");
        auto bounceFile = mediaDir.getChildFile("bounces").getChildFile("kick.wav");
        REQUIRE(renderFile.getParentDirectory().createDirectory());
        REQUIRE(bounceFile.getParentDirectory().createDirectory());
        REQUIRE(renderFile.replaceWithText("the render"));
        REQUIRE(bounceFile.replaceWithText("the bounce"));

        REQUIRE(ClipManager::getInstance().createAudioClipBeats(
                    trackId, 0.0, 4.0, bounceFile.getFullPathName(), ClipView::Arrangement) !=
                INVALID_CLIP_ID);

        REQUIRE(projectManager.saveProjectAs(tempFile));
        REQUIRE(projectManager.loadProject(actualFile));

        // Nothing overwritten, nothing renamed, nothing substituted: the clip
        // keeps pointing at the path its .mgd already names, so a later load
        // that finds the folder gone cannot mistake the render for the bounce.
        REQUIRE(bounceFile.existsAsFile());
        REQUIRE(bounceFile.loadFileAsString() == "the bounce");
        REQUIRE(renderFile.loadFileAsString() == "the render");
        REQUIRE_FALSE(mediaDir.getChildFile("renders").getChildFile("kick_2.wav").exists());

        auto clips = ClipManager::getInstance().getClips();
        REQUIRE(clips.size() == 1);
        REQUIRE(magda::audioEventRef(clips[0]).sourceFilePath() == bounceFile.getFullPathName());

        // Nothing moved, so there is nothing the .mgd is out of date about.
        REQUIRE_FALSE(projectManager.isDirty());
    }

    SECTION("A folded path resolves on reload from the recorded move") {
        // The fold's new paths only reach the .mgd when the user saves. Until
        // then the next load has to learn where the file went from the record
        // the fold left behind.
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto trackId = TrackManager::getInstance().createTrack("Audio Track", TrackType::Media);

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        auto mediaDir = actualFile.getParentDirectory().getChildFile(
            actualFile.getFileNameWithoutExtension() + "_Media");

        auto bounceFile = mediaDir.getChildFile("bounces").getChildFile("kick.wav");
        REQUIRE(bounceFile.getParentDirectory().createDirectory());
        REQUIRE(bounceFile.replaceWithText("the bounce"));

        REQUIRE(ClipManager::getInstance().createAudioClipBeats(
                    trackId, 0.0, 4.0, bounceFile.getFullPathName(), ClipView::Arrangement) !=
                INVALID_CLIP_ID);
        REQUIRE(projectManager.saveProjectAs(tempFile));

        // Stand in for a previous load that folded and was never saved: the
        // file has moved and the record says so, but the .mgd still names the
        // old location.
        auto foldedFile = mediaDir.getChildFile("renders").getChildFile("kick.wav");
        REQUIRE(foldedFile.getParentDirectory().createDirectory());
        REQUIRE(bounceFile.moveFileTo(foldedFile));
        mediaDir.getChildFile("bounces").deleteRecursively();
        REQUIRE(mediaDir.getChildFile(".magda-media-moves.json")
                    .replaceWithText(R"({"bounces/kick.wav": "renders/kick.wav"})"));

        REQUIRE(projectManager.loadProject(actualFile));

        auto clips = ClipManager::getInstance().getClips();
        REQUIRE(clips.size() == 1);
        REQUIRE(magda::audioEventRef(clips[0]).sourceFilePath() == foldedFile.getFullPathName());

        REQUIRE(projectManager.saveProject());
    }

    SECTION("A legacy path missing before any fold is left alone") {
        // Nothing moved it, so nothing knows where it went. A file in the
        // replacement root that happens to share its name is a different file,
        // and relinking to it would silently play unrelated audio.
        auto& projectManager = ProjectManager::getInstance();
        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

        auto trackId = TrackManager::getInstance().createTrack("Audio Track", TrackType::Media);

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        auto mediaDir = actualFile.getParentDirectory().getChildFile(
            actualFile.getFileNameWithoutExtension() + "_Media");

        auto bounceFile = mediaDir.getChildFile("bounces").getChildFile("ghost.wav");
        REQUIRE(bounceFile.getParentDirectory().createDirectory());
        REQUIRE(bounceFile.replaceWithText("the bounce"));

        REQUIRE(ClipManager::getInstance().createAudioClipBeats(
                    trackId, 0.0, 4.0, bounceFile.getFullPathName(), ClipView::Arrangement) !=
                INVALID_CLIP_ID);
        REQUIRE(projectManager.saveProjectAs(tempFile));

        // The referenced bounce is gone - deleted outside MAGDA, say - and an
        // unrelated render happens to carry the same name.
        REQUIRE(bounceFile.deleteFile());
        mediaDir.getChildFile("bounces").deleteRecursively();
        auto unrelated = mediaDir.getChildFile("renders").getChildFile("ghost.wav");
        REQUIRE(unrelated.getParentDirectory().createDirectory());
        REQUIRE(unrelated.replaceWithText("a different render"));

        REQUIRE(projectManager.loadProject(actualFile));

        auto clips = ClipManager::getInstance().getClips();
        REQUIRE(clips.size() == 1);
        REQUIRE(magda::audioEventRef(clips[0]).sourceFilePath() == bounceFile.getFullPathName());
        REQUIRE(unrelated.loadFileAsString() == "a different render");
        REQUIRE_FALSE(projectManager.isDirty());
    }

    SECTION("Project info serialization roundtrip") {
        ProjectInfo info;
        info.name = "Test Project";
        info.tempo = 128.0;
        info.timeSignatureNumerator = 3;
        info.timeSignatureDenominator = 4;
        info.loopEnabled = true;
        info.loopStartBeats = 4.0;
        info.loopEndBeats = 16.0;

        // Serialize to JSON
        auto json = ProjectSerializer::serializeProject(info);
        REQUIRE(json.isObject() == true);

        // Deserialize back
        ProjectInfo loaded;
        bool success = ProjectSerializer::deserializeProject(json, loaded);
        REQUIRE(success == true);

        // Verify fields
        REQUIRE(loaded.name == info.name);
        REQUIRE(loaded.tempo == info.tempo);
        REQUIRE(loaded.timeSignatureNumerator == info.timeSignatureNumerator);
        REQUIRE(loaded.timeSignatureDenominator == info.timeSignatureDenominator);
        REQUIRE(loaded.loopEnabled == info.loopEnabled);
        REQUIRE(loaded.loopStartBeats == info.loopStartBeats);
        REQUIRE(loaded.loopEndBeats == info.loopEndBeats);
    }

    SECTION("Time signature changes are saved, and a file's bad ones are left out (#3858)") {
        ProjectInfo info;
        auto json = ProjectSerializer::serializeProject(info);
        CHECK_FALSE(json["project"].hasProperty("timeSignatureChanges"));

        info.timeSignatureChanges = {{5, 6, 8}, {9, 4, 4}};
        json = ProjectSerializer::serializeProject(info);
        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        CHECK(loaded.timeSignatureChanges == info.timeSignatureChanges);

        // Out of order, before bar 2 and twice on one bar.
        info.timeSignatureChanges = {{9, 4, 4}, {1, 3, 4}, {5, 6, 8}, {5, 7, 8}};
        json = ProjectSerializer::serializeProject(info);
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        CHECK(loaded.timeSignatureChanges ==
              std::vector<ProjectTimeSignatureChange>{{5, 6, 8}, {9, 4, 4}});
    }
}

TEST_CASE("Project creation defaults roundtrip and support legacy files",
          "[project][serialization][defaults]") {
    SECTION("Every project default roundtrips") {
        ProjectInfo info;
        info.defaults.zoomViewBars = 17;
        info.defaults.autoCrossfade = false;
        info.defaults.overlapPlaysBoth = true;
        info.defaults.chordPreview = true;
        info.defaults.postFxPostFader = false;
        info.defaults.clipColourMode = 1;
        info.defaults.colourPalette = {
            {0xFF010203, "Ink"},
            {0xFF111213, "Slate"},
            {0xFF212223, "Smoke"},
        };

        const auto json = ProjectSerializer::serializeProject(info);
        const auto* projectObj = json.getDynamicObject()->getProperty("project").getDynamicObject();
        REQUIRE(projectObj != nullptr);
        REQUIRE(projectObj->getProperty("defaults").isObject());

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        CHECK(loaded.defaults.zoomViewBars == 17);
        CHECK_FALSE(loaded.defaults.autoCrossfade);
        CHECK(loaded.defaults.overlapPlaysBoth);
        CHECK(loaded.defaults.chordPreview);
        CHECK_FALSE(loaded.defaults.postFxPostFader);
        CHECK(loaded.defaults.clipColourMode == 1);
        CHECK(loaded.defaults.colourPalette == info.defaults.colourPalette);
    }

    SECTION("A missing defaults block falls back to current Config defaults") {
        auto& config = Config::getInstance();
        const auto oldTimelineBars = config.getDefaultTimelineLengthBars();
        const auto oldZoomBars = config.getDefaultZoomViewBars();
        const auto oldAutoCrossfade = config.getAutoCrossfadeByDefault();
        const auto oldOverlap = config.getClipOverlapPlaysBoth();
        const auto oldChordPreview = config.getChordPreviewOnByDefault();
        const auto oldPostFx = config.getPostFxPostFaderByDefault();
        const auto oldColourMode = config.getClipColourMode();
        const auto oldPalette = config.getTrackColourPalette();
        const juce::ScopeGuard restore{[&config, oldTimelineBars, oldZoomBars, oldAutoCrossfade,
                                        oldOverlap, oldChordPreview, oldPostFx, oldColourMode,
                                        oldPalette] {
            config.setDefaultTimelineLengthBars(oldTimelineBars);
            config.setDefaultZoomViewBars(oldZoomBars);
            config.setAutoCrossfadeByDefault(oldAutoCrossfade);
            config.setClipOverlapPlaysBoth(oldOverlap);
            config.setChordPreviewOnByDefault(oldChordPreview);
            config.setPostFxPostFaderByDefault(oldPostFx);
            config.setClipColourMode(oldColourMode);
            config.setTrackColourPalette(oldPalette);
        }};

        config.setDefaultTimelineLengthBars(713);
        config.setDefaultZoomViewBars(23);
        config.setAutoCrossfadeByDefault(false);
        config.setClipOverlapPlaysBoth(true);
        config.setChordPreviewOnByDefault(true);
        config.setPostFxPostFaderByDefault(false);
        config.setClipColourMode(1);
        config.setTrackColourPalette({{0xFF123456, "Legacy fallback sentinel"}});

        auto json = ProjectSerializer::serializeProject(ProjectInfo{});
        auto* projectObj = json.getDynamicObject()->getProperty("project").getDynamicObject();
        REQUIRE(projectObj != nullptr);
        projectObj->removeProperty("defaults");
        projectObj->removeProperty("timelineLengthBars");

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));

        CHECK(loaded.timelineLengthBars == 713);
        CHECK(loaded.defaults.zoomViewBars == 23);
        CHECK_FALSE(loaded.defaults.autoCrossfade);
        CHECK(loaded.defaults.overlapPlaysBoth);
        CHECK(loaded.defaults.chordPreview);
        CHECK_FALSE(loaded.defaults.postFxPostFader);
        CHECK(loaded.defaults.clipColourMode == 1);
        REQUIRE(loaded.defaults.colourPalette.size() == Config::defaultColourPalette.size() + 1);
        CHECK(loaded.defaults.colourPalette.back().colour == 0xFF123456);
        CHECK(loaded.defaults.colourPalette.back().name == "Legacy fallback sentinel");
    }

    SECTION("Individual missing keys fall back without replacing saved keys") {
        auto& config = Config::getInstance();
        const auto oldAutoCrossfade = config.getAutoCrossfadeByDefault();
        const juce::ScopeGuard restore{
            [&config, oldAutoCrossfade] { config.setAutoCrossfadeByDefault(oldAutoCrossfade); }};
        config.setAutoCrossfadeByDefault(false);

        ProjectInfo info;
        info.defaults.zoomViewBars = 19;
        info.defaults.autoCrossfade = true;

        auto json = ProjectSerializer::serializeProject(info);
        auto* projectObj = json.getDynamicObject()->getProperty("project").getDynamicObject();
        REQUIRE(projectObj != nullptr);
        auto* defaultsObj = projectObj->getProperty("defaults").getDynamicObject();
        REQUIRE(defaultsObj != nullptr);
        defaultsObj->removeProperty("autoCrossfade");

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        CHECK(loaded.defaults.zoomViewBars == 19);
        CHECK_FALSE(loaded.defaults.autoCrossfade);
    }

    SECTION("A saved empty palette stays empty across machines") {
        ProjectInfo info;
        info.defaults.colourPalette.clear();

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(ProjectSerializer::serializeProject(info),
                                                      loaded));
        CHECK(loaded.defaults.colourPalette.empty());
        CHECK(loaded.defaults.colourForIndex(0) == kDefaultColourPalette.front().colour);
    }

    SECTION("A malformed palette entry keeps its position") {
        auto json = ProjectSerializer::serializeProject(ProjectInfo{});
        auto* projectObj = json.getDynamicObject()->getProperty("project").getDynamicObject();
        REQUIRE(projectObj != nullptr);
        auto* defaultsObj = projectObj->getProperty("defaults").getDynamicObject();
        REQUIRE(defaultsObj != nullptr);
        defaultsObj->setProperty(
            "colourPalette",
            juce::JSON::parse(
                R"([{"colour":"ff010203","name":"First"},{"name":"Missing"},{"colour":"not-a-colour","name":"Invalid"},{"colour":"ff040506","name":"Fourth"}])"));

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        REQUIRE(loaded.defaults.colourPalette.size() == 4);
        CHECK(loaded.defaults.colourPalette[0].colour == 0xFF010203);
        CHECK(loaded.defaults.colourPalette[1].colour == kDefaultColourPalette.front().colour);
        CHECK(loaded.defaults.colourPalette[1].name == "Missing");
        CHECK(loaded.defaults.colourPalette[2].colour == kDefaultColourPalette.front().colour);
        CHECK(loaded.defaults.colourPalette[2].name == "Invalid");
        CHECK(loaded.defaults.colourPalette[3].colour == 0xFF040506);
    }
}

TEST_CASE("A device's parameter selections are saved as slots", "[project][serialization]") {
    using magda::DeviceInfo;
    using magda::ParameterInfo;
    using magda::ProjectSerializer;

    // A hosted plugin's own parameters start at slot 2, past the wrapper pair.
    DeviceInfo device;
    device.id = 1;
    device.name = "Plugin";
    device.pluginId = "com.example.plugin";
    device.format = magda::PluginFormat::VST3;
    for (int slot = 2; slot < 6; ++slot)
        device.parameters.emplace_back(slot, "P" + juce::String(slot), "", 0.0f, 1.0f, 0.0f);

    device.visibleParameters = {3, 5};
    device.miniMixerParameters = {2};
    device.aiSoundDesignerParameters = {5};

    DeviceInfo restored;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(device),
                                                     restored));

    CHECK(restored.visibleParameters == std::vector<int>{3, 5});
    CHECK(restored.miniMixerParameters == std::vector<int>{2});
    CHECK(restored.aiSoundDesignerParameters == std::vector<int>{5});
}

TEST_CASE("A Drum Grid keeps the page and pad it showed (#3482)", "[project][serialization]") {
    using magda::DeviceInfo;
    using magda::ProjectSerializer;

    DeviceInfo device;
    device.id = 1;
    device.name = "Drum Grid";
    device.pluginId = "drumgrid";

    SECTION("A page never turned stays unset, so the grid opens on its default") {
        DeviceInfo restored;
        REQUIRE(ProjectSerializer::deserializeDeviceInfo(
            ProjectSerializer::serializeDeviceInfo(device), restored));
        CHECK_FALSE(restored.padPage.has_value());
        CHECK_FALSE(restored.selectedPad.has_value());
    }

    SECTION("A turned page and a selected pad come back") {
        device.padPage = 1;
        device.selectedPad = 14;
        DeviceInfo restored;
        REQUIRE(ProjectSerializer::deserializeDeviceInfo(
            ProjectSerializer::serializeDeviceInfo(device), restored));
        CHECK(restored.padPage == 1);
        CHECK(restored.selectedPad == 14);
    }
}

TEST_CASE("An older project's parameter selections are read as positions",
          "[project][serialization]") {
    using magda::DeviceInfo;
    using magda::ProjectSerializer;

    // Written before #2638: the lists hold positions in the parameter array,
    // which still carries every slot at load.
    DeviceInfo saved;
    saved.name = "Plugin";
    saved.pluginId = "com.example.plugin";
    saved.format = magda::PluginFormat::VST3;
    for (int slot = 2; slot < 6; ++slot) {
        magda::ParameterInfo param;
        param.paramIndex = slot;
        param.name = "P" + juce::String(slot);
        saved.parameters.push_back(param);
    }
    auto savedJson = ProjectSerializer::serializeDeviceInfo(saved);
    auto* json = savedJson.getDynamicObject();
    for (const char* key :
         {"shownParameterSlots", "miniMixerParameterSlots", "aiSoundDesignerParameterSlots"})
        json->removeProperty(key);
    json->setProperty("visibleParameters", juce::var(juce::Array<juce::var>{1, 3}));
    json->setProperty("miniMixerParameters", juce::var(juce::Array<juce::var>{0}));

    DeviceInfo restored;
    const bool decoded = ProjectSerializer::deserializeDeviceInfo(savedJson, restored);
    INFO(ProjectSerializer::getLastError());
    REQUIRE(decoded);

    CHECK(restored.visibleParameters == std::vector<int>{3, 5});
    CHECK(restored.miniMixerParameters == std::vector<int>{2});
    CHECK(restored.aiSoundDesignerParameters.empty());
}

TEST_CASE("An older project's hosted plugin with no selection shows every parameter",
          "[project][serialization][3218]") {
    using magda::DeviceInfo;
    using magda::ProjectSerializer;

    // An empty selection showed every parameter until it came to show none.
    const auto legacy = [](magda::PluginFormat format, juce::Array<juce::var> slots) {
        DeviceInfo saved;
        saved.name = "Plugin";
        saved.pluginId = "com.example.plugin";
        saved.format = format;
        auto json = ProjectSerializer::serializeDeviceInfo(saved);
        auto* object = json.getDynamicObject();
        object->removeProperty("shownParameterSlots");
        object->setProperty("visibleParameterSlots", juce::var(slots));
        DeviceInfo restored;
        REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, restored));
        return restored;
    };

    const auto empty = legacy(magda::PluginFormat::VST3, {});
    CHECK(empty.showEveryParameterOnLoad);
    CHECK(empty.visibleParameters.empty());

    const auto chosen = legacy(magda::PluginFormat::VST3, {3, 5});
    CHECK_FALSE(chosen.showEveryParameterOnLoad);
    CHECK(chosen.visibleParameters == std::vector<int>{3, 5});

    CHECK_FALSE(legacy(magda::PluginFormat::Internal, {}).showEveryParameterOnLoad);

    // Saved again before the plugin loaded, it still owes the plugin every parameter.
    DeviceInfo again;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(empty),
                                                     again));
    CHECK(again.showEveryParameterOnLoad);
}

TEST_CASE("A hosted plugin saved with no knobs loads with none", "[project][serialization][3218]") {
    using magda::DeviceInfo;
    using magda::ProjectSerializer;

    DeviceInfo device;
    device.name = "Plugin";
    device.pluginId = "com.example.plugin";
    device.format = magda::PluginFormat::VST3;

    DeviceInfo restored;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(device),
                                                     restored));
    CHECK_FALSE(restored.showEveryParameterOnLoad);
    CHECK(restored.visibleParameters.empty());
}

TEST_CASE("Audio clip serialization separates source facts from interpretation",
          "[project][serialization][audio]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("Audio", TrackType::Media);

    ClipInfo clip;
    clip.id = 42;
    clip.trackId = trackId;
    clip.name = "Loop";
    clip.setAudioContent();
    clip.setPlacementBeats(4.0, 16.0);
    magda::test::giveAudioEvent(clip, "/tmp/loop.wav");
    magda::test::setSourceDuration(clip, 2.7907);
    magda::test::audioEvent(clip).interpBpm = 172.0;
    magda::test::audioEvent(clip).interpTotalBeats = 8.0;
    magda::test::audioEvent(clip).beatsFrom = Provenance::User;
    magda::test::audioEvent(clip).autoTempo = true;
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopStartBeats(0.0);
    magda::test::audioEvent(clip).setLoopLengthBeats(8.0);
    magda::test::audioEvent(clip).setLoopLengthSeconds(8.0 * 60.0 / 172.0);
    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.name = "Audio Source Model";
    info.tempo = 120.0;

    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);

    auto* clips = rootObj->getProperty("clips").getArray();
    REQUIRE(clips != nullptr);
    REQUIRE(clips->size() == 1);

    auto* clipObj = clips->getReference(0).getDynamicObject();
    REQUIRE(clipObj != nullptr);
    REQUIRE(clipObj->getProperty("audioSource").isVoid());

    // Schema v2 (#1901): the clip holds events, the sources live once per
    // project, and the clip no longer carries source/interpretation/playback.
    REQUIRE(static_cast<int>(rootObj->getProperty("schemaVersion")) == kProjectSchemaVersion);

    auto* sources = rootObj->getProperty("sources").getArray();
    REQUIRE(sources != nullptr);
    REQUIRE(sources->size() == 1);
    auto* sourceObj = sources->getReference(0).getDynamicObject();
    REQUIRE(sourceObj != nullptr);
    REQUIRE(sourceObj->getProperty("filePath").toString() == "/tmp/loop.wav");
    REQUIRE(static_cast<double>(sourceObj->getProperty("durationSeconds")) == Approx(2.7907));

    auto* audioObj = clipObj->getProperty("audio").getDynamicObject();
    REQUIRE(audioObj != nullptr);
    REQUIRE(audioObj->getProperty("source").isVoid());
    REQUIRE(audioObj->getProperty("interpretation").isVoid());
    REQUIRE(audioObj->getProperty("playback").isVoid());

    auto* events = audioObj->getProperty("events").getArray();
    REQUIRE(events != nullptr);
    REQUIRE(events->size() == 1);
    auto* eventObj = events->getReference(0).getDynamicObject();
    REQUIRE(eventObj != nullptr);
    REQUIRE(static_cast<int>(eventObj->getProperty("sourceId")) ==
            static_cast<int>(sourceObj->getProperty("id")));
    REQUIRE(static_cast<double>(eventObj->getProperty("interpTotalBeats")) == Approx(8.0));
    REQUIRE(eventObj->getProperty("beatsFrom").toString() == "user");
    // The loop toggle is a clip property and did not move onto the event.
    REQUIRE(static_cast<bool>(clipObj->getProperty("loopEnabled")));

    // The event spans its clip: container and content are the same extent.
    REQUIRE(static_cast<double>(eventObj->getProperty("startBeat")) == Approx(0.0));
    REQUIRE(static_cast<double>(eventObj->getProperty("lengthBeats")) == Approx(16.0));

    auto* placementObj = clipObj->getProperty("placement").getDynamicObject();
    REQUIRE(placementObj != nullptr);
    REQUIRE(static_cast<double>(placementObj->getProperty("lengthBeats")) == Approx(16.0));

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    auto* restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->isAudio());
    REQUIRE(restored->placement.lengthBeats == Approx(16.0));
    REQUIRE(primaryEventOf(restored)->sourceDurationSeconds() == Approx(2.7907));
    REQUIRE(primaryEventOf(restored)->interpTotalBeats == Approx(8.0));
    REQUIRE(primaryEventOf(restored)->beatsFrom == Provenance::User);
    REQUIRE(primaryEventOf(restored)->loopLengthBeats() == Approx(8.0));
}

TEST_CASE("Session clip follow action settings roundtrip", "[project][serialization][session]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("MIDI", TrackType::Media);

    ClipInfo clip;
    clip.id = 91;
    clip.trackId = trackId;
    clip.name = "Follow";
    clip.setMidiContent();
    clip.view = ClipView::Session;
    clip.sceneIndex = 2;
    clip.loopEnabled = true;
    clip.setPlacementBeats(0.0, 4.0);
    magda::test::setMidiLoopLength(clip, 4.0);
    clip.launchQuantize = LaunchQuantize::QuarterBar;
    clip.followAction = FollowAction::PlayNext;
    clip.followActionDelayBeats = 0.5;
    clip.followActionLoopCount = 3;
    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.name = "Follow Actions";
    info.tempo = 120.0;

    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* clips = rootObj->getProperty("clips").getArray();
    REQUIRE(clips != nullptr);
    REQUIRE(clips->size() == 1);

    auto* clipObj = clips->getReference(0).getDynamicObject();
    REQUIRE(clipObj != nullptr);
    REQUIRE(static_cast<int>(clipObj->getProperty("followAction")) ==
            static_cast<int>(FollowAction::PlayNext));
    REQUIRE(static_cast<double>(clipObj->getProperty("followActionDelayBeats")) == Approx(0.5));
    REQUIRE(static_cast<int>(clipObj->getProperty("followActionLoopCount")) == 3);

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    auto* restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->followAction == FollowAction::PlayNext);
    REQUIRE(restored->followActionDelayBeats == Approx(0.5));
    REQUIRE(restored->followActionLoopCount == 3);
}

TEST_CASE("Clip enabled state roundtrips and missing property defaults to enabled",
          "[project][serialization][clip]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("MIDI", TrackType::Media);

    ClipInfo clip;
    clip.id = 93;
    clip.trackId = trackId;
    clip.name = "Disabled";
    clip.setMidiContent();
    clip.view = ClipView::Arrangement;
    clip.setPlacementBeats(0.0, 4.0);
    clip.enabled = false;
    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.name = "Enabled Toggle";
    info.tempo = 120.0;

    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* clips = rootObj->getProperty("clips").getArray();
    REQUIRE(clips != nullptr);
    REQUIRE(clips->size() == 1);
    auto* clipObj = clips->getReference(0).getDynamicObject();
    REQUIRE(clipObj != nullptr);
    REQUIRE(static_cast<bool>(clipObj->getProperty("enabled")) == false);

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    auto* restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    REQUIRE_FALSE(restored->enabled);

    // Projects saved before the flag existed have no "enabled" property -
    // they must load with the clip enabled.
    clipObj->removeProperty("enabled");
    ProjectInfo legacy;
    REQUIRE(ProjectSerializer::deserializeProject(json, legacy));
    restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->enabled);
}

TEST_CASE("A separator roundtrips with its name, or without one",
          "[project][serialization][separator][3228]") {
    ProjectTestFixture fixture;
    auto& tracks = TrackManager::getInstance();
    const auto unnamed = tracks.createTrack("", TrackType::Separator);
    const auto named = tracks.createTrack("", TrackType::Separator);
    tracks.setTrackName(named, "Drums");
    const auto after = tracks.createTrack("After", TrackType::Media);

    ProjectInfo info;
    info.name = "Separator persistence";
    const auto json = ProjectSerializer::serializeProject(info);
    tracks.clearAllTracks();

    ProjectInfo restored;
    REQUIRE(ProjectSerializer::deserializeProject(json, restored));

    const auto& list = tracks.getTracks();
    REQUIRE(list.size() == 3);
    CHECK(list[0].id == unnamed);
    CHECK(list[1].id == named);
    CHECK(list[2].id == after);

    CHECK(list[0].isSeparator());
    CHECK(list[0].name.isEmpty());
    CHECK(list[0].viewSettings.getHeight(ViewMode::Arrange) == kSeparatorRowHeight);
    CHECK(list[1].isSeparator());
    CHECK(list[1].name == "Drums");
    CHECK(list[2].type == TrackType::Media);
}

TEST_CASE("The master's output pair roundtrips, and clearing the project resets it",
          "[project][serialization][3424]") {
    ProjectTestFixture fixture;
    auto& tracks = TrackManager::getInstance();
    tracks.setTrackAudioOutput(MASTER_TRACK_ID, "stereo:Out 63");

    ProjectInfo info;
    info.name = "Master output";
    const auto json = ProjectSerializer::serializeProject(info);
    tracks.clearAllTracks();
    CHECK(tracks.getTrack(MASTER_TRACK_ID)->audioOutputDevice.isEmpty());

    ProjectInfo restored;
    REQUIRE(ProjectSerializer::deserializeProject(json, restored));
    CHECK(tracks.getTrack(MASTER_TRACK_ID)->audioOutputDevice == "stereo:Out 63");
    tracks.clearAllTracks();
}

TEST_CASE("Send identity and enabled state roundtrip with legacy defaults",
          "[project][serialization][sends][2837]") {
    ProjectTestFixture fixture;
    auto& tracks = TrackManager::getInstance();
    const auto sourceId = tracks.createTrack("Source", TrackType::Media);
    const auto destinationId = tracks.createTrack("Destination", TrackType::Aux);

    SendInfo send;
    send.busIndex = 4;
    send.level = 0.35f;
    send.preFader = true;
    send.destTrackId = destinationId;
    send.enabled = false;
    send.id = "send:stable-native-id";
    tracks.getTrack(sourceId)->sends.push_back(send);

    ProjectInfo info;
    info.name = "Send persistence";
    auto json = ProjectSerializer::serializeProject(info);
    auto* trackArray = json["tracks"].getArray();
    REQUIRE(trackArray != nullptr);
    auto source = std::ranges::find_if(*trackArray, [&](const auto& candidate) {
        return static_cast<TrackId>(static_cast<int>(candidate["id"])) == sourceId;
    });
    REQUIRE(source != trackArray->end());
    auto* sends = (*source)["sends"].getArray();
    REQUIRE(sends != nullptr);
    REQUIRE(sends->size() == 1);
    auto* sendObject = sends->getReference(0).getDynamicObject();
    REQUIRE(sendObject != nullptr);

    ProjectInfo restoredInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, restoredInfo));
    const auto* restoredSource = tracks.getTrack(sourceId);
    REQUIRE(restoredSource != nullptr);
    REQUIRE(restoredSource->sends.size() == 1);
    CHECK(restoredSource->sends.front() == send);

    sendObject->removeProperty("enabled");
    sendObject->removeProperty("id");
    ProjectInfo legacyInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, legacyInfo));
    const auto* legacySource = tracks.getTrack(sourceId);
    REQUIRE(legacySource != nullptr);
    REQUIRE(legacySource->sends.size() == 1);
    CHECK(legacySource->sends.front().enabled);
    CHECK(legacySource->sends.front().id.isEmpty());
}

TEST_CASE("Looped MIDI clip serialization preserves loop region separate from placement",
          "[project][serialization][midi][loop]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("MIDI", TrackType::Media);

    ClipInfo clip;
    clip.id = 92;
    clip.trackId = trackId;
    clip.name = "Two Bar Loop";
    clip.setMidiContent();
    clip.view = ClipView::Arrangement;
    clip.midi().sourceFilePath = "/tmp/imported-loop.mid";
    clip.loopEnabled = true;
    clip.setPlacementBeats(0.0, 68.0);          // 17 bars at 4/4
    magda::test::setMidiLoopLength(clip, 8.0);  // 2 bars at 4/4
    magda::test::setMidiStart(clip, 1.0);

    MidiNote note;
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;
    note.noteNumber = 60;
    clip.midiNotes.push_back(note);

    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.name = "Looped MIDI";
    info.tempo = 120.0;

    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* clips = rootObj->getProperty("clips").getArray();
    REQUIRE(clips != nullptr);
    REQUIRE(clips->size() == 1);

    auto* clipObj = clips->getReference(0).getDynamicObject();
    REQUIRE(clipObj != nullptr);
    auto* placementObj = clipObj->getProperty("placement").getDynamicObject();
    REQUIRE(placementObj != nullptr);
    REQUIRE(static_cast<double>(placementObj->getProperty("lengthBeats")) == Approx(68.0));
    REQUIRE(static_cast<double>(clipObj->getProperty("loopLengthBeats")) == Approx(8.0));
    auto* midiObj = clipObj->getProperty("midi").getDynamicObject();
    REQUIRE(midiObj != nullptr);
    REQUIRE(midiObj->getProperty("sourceFilePath").toString() == "/tmp/imported-loop.mid");

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    auto* restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->isMidi());
    REQUIRE(restored->loopEnabled);
    REQUIRE(restored->placement.lengthBeats == Approx(68.0));
    REQUIRE(restored->midiFold().loopLengthBeats == Approx(8.0));
    REQUIRE(restored->midiFold().anchorBeats == Approx(1.0));
    REQUIRE(restored->midi().sourceFilePath == "/tmp/imported-loop.mid");
}

TEST_CASE("A MIDI clip saved with a phase and a trim loads reading the same content",
          "[project][serialization][midi]") {
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
    const auto trackId = TrackManager::getInstance().createTrack("MIDI");

    // Before the anchor, a looped clip read loop start + phase, an unlooped one trim + phase.
    struct Saved {
        bool looped;
        double phase;
        double trim;
        double anchor;
    };
    for (const auto& saved : {Saved{true, 9.0, 3.0, 2.0 + 1.0}, Saved{false, 0.5, 3.0, 3.5},
                              Saved{false, 0.5, -1.0, 0.5}}) {
        ClipManager::getInstance().clearAllClips();
        ClipInfo clip;
        clip.id = 93;
        clip.trackId = trackId;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 16.0);
        clip.loopEnabled = saved.looped;
        magda::test::setMidiLoopStart(clip, 2.0);
        magda::test::setMidiLoopLength(clip, 8.0);
        ClipManager::getInstance().restoreClip(clip);

        ProjectInfo info;
        info.tempo = 120.0;
        auto json = ProjectSerializer::serializeProject(info);
        auto* clipObj = json.getDynamicObject()
                            ->getProperty("clips")
                            .getArray()
                            ->getReference(0)
                            .getDynamicObject();
        clipObj->removeProperty("midiAnchorBeats");
        clipObj->setProperty("midiOffset", saved.phase);
        clipObj->setProperty("midiTrimOffset", saved.trim);

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        const auto* restored = ClipManager::getInstance().getClip(clip.id);
        REQUIRE(restored != nullptr);
        CHECK(restored->midiFold().anchorBeats == Approx(saved.anchor));
    }
}

TEST_CASE("A looped MIDI clip reading content beat zero keeps it through a save",
          "[project][serialization][midi]") {
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
    const auto trackId = TrackManager::getInstance().createTrack("MIDI");

    ClipInfo clip;
    clip.id = 94;
    clip.trackId = trackId;
    clip.setMidiContent();
    clip.setPlacementBeats(0.0, 16.0);
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 2.0);
    magda::test::setMidiLoopLength(clip, 8.0);
    magda::test::setMidiStart(clip, 0.0);
    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.tempo = 120.0;
    auto json = ProjectSerializer::serializeProject(info);
    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    const auto* restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    CHECK(restored->midiFold().anchorBeats == Approx(0.0));
}

TEST_CASE("A bent pitch glide roundtrips, and a straight one writes nothing extra",
          "[project][serialization][midi]") {
    // #2198 gave each glide segment a shape. The shape has to survive a save,
    // and a project full of straight glides has to come back byte-identical to
    // what it was before the field existed -- which is what the write-only-when-
    // bent rule buys and what a reader of old projects depends on.
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("MIDI", TrackType::Media);

    ClipInfo clip;
    clip.id = 93;
    clip.trackId = trackId;
    clip.setMidiContent();
    clip.view = ClipView::Arrangement;
    clip.setPlacementBeats(0.0, 4.0);

    MidiNote note;
    note.noteNumber = 60;
    note.startBeat = 0.0;
    note.lengthBeats = 4.0;
    note.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0, 1.75},
                            MidiPitchExpressionPoint{2.0, 5.0, 0.0},
                            MidiPitchExpressionPoint{4.0, -3.0, -2.5}};
    clip.midiNotes.push_back(note);

    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.name = "Bent Glide";
    info.tempo = 120.0;

    auto json = ProjectSerializer::serializeProject(info);

    // The straight middle segment carries no tension property at all.
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* clips = rootObj->getProperty("clips").getArray();
    REQUIRE(clips != nullptr);
    REQUIRE(clips->size() == 1);
    auto* clipObj = clips->getReference(0).getDynamicObject();
    REQUIRE(clipObj != nullptr);
    auto* notes = clipObj->getProperty("midiNotes").getArray();
    REQUIRE(notes != nullptr);
    REQUIRE(notes->size() == 1);
    auto* noteObj = notes->getReference(0).getDynamicObject();
    REQUIRE(noteObj != nullptr);
    auto* pointArray = noteObj->getProperty("pitchExpression").getArray();
    REQUIRE(pointArray != nullptr);
    REQUIRE(pointArray->size() == 3);
    CHECK(pointArray->getReference(0).getDynamicObject()->hasProperty("tension"));
    CHECK_FALSE(pointArray->getReference(1).getDynamicObject()->hasProperty("tension"));
    CHECK(pointArray->getReference(2).getDynamicObject()->hasProperty("tension"));

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    const auto* restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->midiNotes.size() == 1);

    const auto& points = restored->midiNotes.front().pitchExpression;
    REQUIRE(points.size() == 3);
    CHECK(points[0].tension == Approx(1.75));
    CHECK(points[1].tension == Approx(0.0));
    CHECK(points[2].tension == Approx(-2.5));
    CHECK(points[1].semitones == Approx(5.0));
}

TEST_CASE("A note's timbre and pressure survive a save and load",
          "[project][serialization][midi][1571]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("MIDI", TrackType::Media);

    ClipInfo clip;
    clip.id = 94;
    clip.trackId = trackId;
    clip.setMidiContent();
    clip.view = ClipView::Arrangement;
    clip.setPlacementBeats(0.0, 4.0);

    MidiNote note;
    note.lengthBeats = 4.0;
    note.timbreExpression = {MidiNoteExpressionPoint{0.0, 0.25, 1.5},
                             MidiNoteExpressionPoint{2.0, 0.75, 0.0}};
    note.pressureExpression = {MidiNoteExpressionPoint{1.0, 0.5, 0.0}};
    clip.midiNotes.push_back(note);
    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    const auto* restored = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->midiNotes.size() == 1);
    CHECK(restored->midiNotes.front().timbreExpression == note.timbreExpression);
    CHECK(restored->midiNotes.front().pressureExpression == note.pressureExpression);
    CHECK(restored->midiNotes.front().pitchExpression.empty());
}

TEST_CASE("Saving a MIDI clip to the media library writes and indexes a generated source file",
          "[project][serialization][midi][media_db]") {
    ProjectTestFixture fixture;
    ScopedTestDataDir dataDir("magda-midi-library-test");

    auto trackId = TrackManager::getInstance().createTrack("MIDI Track", TrackType::Media);
    auto clipId =
        ClipManager::getInstance().createMidiClipBeats(trackId, 0.0, 4.0, ClipView::Arrangement);
    REQUIRE(clipId != INVALID_CLIP_ID);

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    clip->name = "Hook MIDI";

    MidiNote note;
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;
    note.noteNumber = 60;
    note.velocity = 100;
    clip->midiNotes.push_back(note);

    MidiCCData cc;
    cc.controller = 1;
    cc.value = 64;
    cc.beatPosition = 0.5;
    clip->midiCCData.push_back(cc);

    REQUIRE(ClipManager::getInstance().canSaveClipToLibrary(clipId));
    REQUIRE(ClipManager::getInstance().saveClipToLibrary(clipId));

    REQUIRE(clip->midi().sourceFilePath.isNotEmpty());
    juce::File savedFile(clip->midi().sourceFilePath);
    REQUIRE(savedFile.existsAsFile());
    REQUIRE(savedFile.hasFileExtension(".mid"));

    juce::File expectedDir(
        juce::String(magda::media::MediaDbContext::getInstance().midiClipsDir().string()));
    REQUIRE(savedFile.getParentDirectory() == expectedDir);
    REQUIRE(magda::media::isFileIndexed(
        std::filesystem::path(clip->midi().sourceFilePath.toStdString())));

    const auto firstPath = clip->midi().sourceFilePath;
    clip->midiNotes.front().velocity = 80;
    REQUIRE(ClipManager::getInstance().saveClipToLibrary(clipId));
    REQUIRE(clip->midi().sourceFilePath == firstPath);
}

TEST_CASE("Saved audio library warp markers survive BPM mismatch re-import",
          "[project][serialization][media_db][warp]") {
    ProjectTestFixture fixture;
    ScopedTestDataDir dataDir("magda-audio-warp-library-test");

    auto sourceFile = dataDir.dir.getChildFile("drum_loop_135bpm.wav");
    REQUIRE(sourceFile.replaceWithText("not decoded in this regression test"));

    auto trackId = TrackManager::getInstance().createTrack("Audio Track", TrackType::Media);
    auto clipId = ClipManager::getInstance().createAudioClipBeats(
        trackId, 0.0, 8.0, sourceFile.getFullPathName(), ClipView::Arrangement);
    REQUIRE(clipId != INVALID_CLIP_ID);

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->isAudio());

    primaryEventOf(clip)->autoTempo = true;
    primaryEventOf(clip)->interpBpm = 140.0;
    primaryEventOf(clip)->interpTotalBeats = 9.3333333333;
    primaryEventOf(clip)->beatsFrom = Provenance::User;
    primaryEventOf(clip)->warpEnabled = true;
    primaryEventOf(clip)->warpMarkers = {{0.0, 0.0}, {1.234, 1.75}, {3.5, 4.0}};

    REQUIRE(ClipManager::getInstance().saveClipToLibrary(clipId));

    ClipManager::getInstance().clearAllClips();
    auto reimportedId = ClipManager::getInstance().createAudioClipBeats(
        trackId, 0.0, 8.0, sourceFile.getFullPathName(), ClipView::Arrangement);
    REQUIRE(reimportedId != INVALID_CLIP_ID);

    auto* reimported = ClipManager::getInstance().getClip(reimportedId);
    REQUIRE(reimported != nullptr);
    REQUIRE(reimported->isAudio());
    REQUIRE(primaryEventOf(reimported)->warpEnabled);
    REQUIRE(primaryEventOf(reimported)->interpBpm == Approx(140.0));
    REQUIRE(primaryEventOf(reimported)->interpTotalBeats == Approx(9.3333333333));
    REQUIRE(primaryEventOf(reimported)->warpMarkers.size() == 3);
    REQUIRE(primaryEventOf(reimported)->warpMarkers[1].sourceTime == Approx(1.234));
    REQUIRE(primaryEventOf(reimported)->warpMarkers[1].warpTime == Approx(1.75));
    REQUIRE(primaryEventOf(reimported)->warpMarkers[2].sourceTime == Approx(3.5));
    REQUIRE(primaryEventOf(reimported)->warpMarkers[2].warpTime == Approx(4.0));
}

TEST_CASE("MidiFileWriter writes MIDI clip data to a stable destination",
          "[project][serialization][midi][writer]") {
    ProjectTestFixture fixture;
    auto midiFilePath = fixture.createTempFile(".mid");

    MidiNote note;
    note.startBeat = 0.0;
    note.lengthBeats = 2.0;
    note.noteNumber = 64;
    note.velocity = 96;

    MidiCCData cc;
    cc.controller = 74;
    cc.value = 90;
    cc.beatPosition = 1.0;

    MidiPitchBendData pitchBend;
    pitchBend.value = 9000;
    pitchBend.beatPosition = 1.5;

    std::vector<magda::daw::ChordMarker> markers = {{0.0, 4.0, "Cmaj7"}};

    REQUIRE(magda::daw::MidiFileWriter::writeToFile(midiFilePath, {note}, {cc}, {pitchBend}, 120.0,
                                                    "Writer Clip", markers));
    REQUIRE(midiFilePath.existsAsFile());

    juce::MidiFile midiFile;
    auto stream = midiFilePath.createInputStream();
    REQUIRE(stream != nullptr);
    REQUIRE(midiFile.readFrom(*stream));
    REQUIRE(midiFile.getNumTracks() == 1);

    const auto* track = midiFile.getTrack(0);
    REQUIRE(track != nullptr);

    bool sawTrackName = false;
    bool sawNote = false;
    bool sawCc = false;
    bool sawPitchBend = false;
    bool sawChordMarker = false;
    for (int i = 0; i < track->getNumEvents(); ++i) {
        const auto& msg = track->getEventPointer(i)->message;
        if (msg.isTrackNameEvent() && msg.getTextFromTextMetaEvent() == "Writer Clip")
            sawTrackName = true;
        if (msg.isNoteOn() && msg.getNoteNumber() == 64)
            sawNote = true;
        if (msg.isController() && msg.getControllerNumber() == 74 && msg.getControllerValue() == 90)
            sawCc = true;
        if (msg.isPitchWheel() && msg.getPitchWheelValue() == 9000)
            sawPitchBend = true;
        if (msg.isTextMetaEvent() && msg.getMetaEventType() == 6 &&
            msg.getTextFromTextMetaEvent().startsWith("CHORD:Cmaj7:"))
            sawChordMarker = true;
    }

    REQUIRE(sawTrackName);
    REQUIRE(sawNote);
    REQUIRE(sawCc);
    REQUIRE(sawPitchBend);
    REQUIRE(sawChordMarker);
}

TEST_CASE("Clip serialization validates type and audio schema", "[project][serialization][audio]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("Track", TrackType::Media);

    ClipInfo clip;
    clip.id = 7;
    clip.trackId = trackId;
    clip.name = "Schema";
    clip.setAudioContent();
    clip.setPlacementBeats(0.0, 16.0);
    magda::test::giveAudioEvent(clip, "/tmp/schema.wav");
    magda::test::setSourceDuration(clip, 4.0);
    magda::test::audioEvent(clip).interpBpm = 120.0;
    magda::test::audioEvent(clip).interpTotalBeats = 8.0;
    magda::test::audioEvent(clip).autoTempo = true;
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopLengthBeats(8.0);
    magda::test::audioEvent(clip).setLoopLengthSeconds(4.0);
    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.name = "Schema Validation";
    info.tempo = 120.0;

    SECTION("Unknown clip type is rejected") {
        auto json = ProjectSerializer::serializeProject(info);
        auto* rootObj = json.getDynamicObject();
        REQUIRE(rootObj != nullptr);
        auto* projectObj = rootObj->getProperty("project").getDynamicObject();
        REQUIRE(projectObj != nullptr);
        projectObj->setProperty("tempo", 0.0);

        auto* clips = rootObj->getProperty("clips").getArray();
        REQUIRE(clips != nullptr);
        auto* clipObj = clips->getReference(0).getDynamicObject();
        REQUIRE(clipObj != nullptr);

        clipObj->setProperty("type", 999);

        ProjectInfo loaded;
        REQUIRE_FALSE(ProjectSerializer::deserializeProject(json, loaded));
        REQUIRE(ProjectSerializer::getLastError() == "clips[0].type: unknown clip type 999");
    }

    SECTION("MIDI clip with audio payload is rejected") {
        auto json = ProjectSerializer::serializeProject(info);
        auto* rootObj = json.getDynamicObject();
        REQUIRE(rootObj != nullptr);
        auto* clips = rootObj->getProperty("clips").getArray();
        REQUIRE(clips != nullptr);
        auto* clipObj = clips->getReference(0).getDynamicObject();
        REQUIRE(clipObj != nullptr);

        clipObj->setProperty("type", static_cast<int>(ClipType::MIDI));

        ProjectInfo loaded;
        REQUIRE_FALSE(ProjectSerializer::deserializeProject(json, loaded));
        REQUIRE(ProjectSerializer::getLastError() ==
                "clips[0].audio: a MIDI clip cannot hold audio");
    }

    SECTION("Legacy audioSource payload migrates to the audio model") {
        auto json = ProjectSerializer::serializeProject(info);
        auto* rootObj = json.getDynamicObject();
        REQUIRE(rootObj != nullptr);
        auto* clips = rootObj->getProperty("clips").getArray();
        REQUIRE(clips != nullptr);
        auto* clipObj = clips->getReference(0).getDynamicObject();
        REQUIRE(clipObj != nullptr);

        clipObj->removeProperty("audio");
        auto* sourceObj = new juce::DynamicObject();
        sourceObj->setProperty("filePath", "/tmp/legacy.wav");
        sourceObj->setProperty("offsetSeconds", 0.5);
        sourceObj->setProperty("offsetBeats", 1.0);
        sourceObj->setProperty("loopStartSeconds", 0.25);
        sourceObj->setProperty("loopLengthSeconds", 4.0);
        sourceObj->setProperty("loopStartBeats", 0.5);
        sourceObj->setProperty("loopLengthBeats", 8.0);
        sourceObj->setProperty("speedRatio", 1.25);
        sourceObj->setProperty("sourceNumBeats", 8.0);
        sourceObj->setProperty("sourceBPM", 120.0);
        sourceObj->setProperty("warpEnabled", true);
        auto* warpObj = new juce::DynamicObject();
        warpObj->setProperty("sourceTime", 1.0);
        warpObj->setProperty("warpTime", 1.25);
        juce::Array<juce::var> warpMarkers;
        warpMarkers.add(juce::var(warpObj));
        sourceObj->setProperty("warpMarkers", warpMarkers);
        clipObj->setProperty("audioSource", juce::var(sourceObj));
        // Not looping, so the free-loop migration (#3060) leaves the fields as read.
        clipObj->setProperty("loopEnabled", false);

        ClipManager::getInstance().clearAllClips();

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        auto* restored = ClipManager::getInstance().getClip(clip.id);
        REQUIRE(restored != nullptr);
        REQUIRE(restored->isAudio());
        REQUIRE(primaryEventOf(restored)->sourceFilePath() == "/tmp/legacy.wav");
        REQUIRE(primaryEventOf(restored)->sourceDurationSeconds() == Approx(4.0));
        REQUIRE(primaryEventOf(restored)->interpTotalBeats == Approx(8.0));
        REQUIRE(primaryEventOf(restored)->interpBpm == Approx(120.0));
        REQUIRE(primaryEventOf(restored)->anchorSeconds() == Approx(0.5));
        REQUIRE(primaryEventOf(restored)->anchorBeats() == Approx(1.0));
        REQUIRE(primaryEventOf(restored)->loopStartSeconds() == Approx(0.25));
        REQUIRE(primaryEventOf(restored)->loopLengthSeconds() == Approx(4.0));
        REQUIRE(primaryEventOf(restored)->loopStartBeats() == Approx(0.5));
        REQUIRE(primaryEventOf(restored)->loopLengthBeats() == Approx(8.0));
        REQUIRE(primaryEventOf(restored)->speedRatio == Approx(1.25));
        REQUIRE(primaryEventOf(restored)->warpEnabled);
        REQUIRE(primaryEventOf(restored)->warpMarkers.size() == 1);
        REQUIRE(primaryEventOf(restored)->warpMarkers.front().sourceTime == Approx(1.0));
        REQUIRE(primaryEventOf(restored)->warpMarkers.front().warpTime == Approx(1.25));
    }

    SECTION("Legacy flat audio clip payload migrates placement and audio model") {
        auto json = ProjectSerializer::serializeProject(info);
        auto* rootObj = json.getDynamicObject();
        REQUIRE(rootObj != nullptr);
        auto* clips = rootObj->getProperty("clips").getArray();
        REQUIRE(clips != nullptr);
        auto* clipObj = clips->getReference(0).getDynamicObject();
        REQUIRE(clipObj != nullptr);

        clipObj->removeProperty("placement");
        clipObj->removeProperty("audio");
        clipObj->setProperty("startTime", 2.0);
        clipObj->setProperty("length", 6.0);
        clipObj->removeProperty("startBeats");
        clipObj->removeProperty("lengthBeats");
        clipObj->setProperty("audioFilePath", "/tmp/flat-legacy.wav");
        clipObj->setProperty("offset", 0.25);
        clipObj->setProperty("offsetBeats", 0.5);
        clipObj->setProperty("loopStart", 0.125);
        clipObj->setProperty("loopLength", 6.0);
        clipObj->setProperty("loopStartBeats", 0.25);
        clipObj->setProperty("loopLengthBeats", 12.0);
        clipObj->setProperty("speedRatio", 1.5);
        clipObj->setProperty("sourceNumBeats", 12.0);
        clipObj->setProperty("sourceBPM", 120.0);
        // Not looping, so the free-loop migration (#3060) leaves the fields as read.
        clipObj->setProperty("loopEnabled", false);

        ClipManager::getInstance().clearAllClips();

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        auto* restored = ClipManager::getInstance().getClip(clip.id);
        REQUIRE(restored != nullptr);
        REQUIRE(restored->isAudio());
        REQUIRE(restored->placement.startBeat == Approx(4.0));
        REQUIRE(restored->placement.lengthBeats == Approx(12.0));
        REQUIRE(primaryEventOf(restored)->sourceFilePath() == "/tmp/flat-legacy.wav");
        REQUIRE(primaryEventOf(restored)->sourceDurationSeconds() == Approx(6.0));
        REQUIRE(primaryEventOf(restored)->interpTotalBeats == Approx(12.0));
        REQUIRE(primaryEventOf(restored)->interpBpm == Approx(120.0));
        REQUIRE(primaryEventOf(restored)->anchorSeconds() == Approx(0.25));
        REQUIRE(primaryEventOf(restored)->anchorBeats() == Approx(0.5));
        REQUIRE(primaryEventOf(restored)->loopStartSeconds() == Approx(0.125));
        REQUIRE(primaryEventOf(restored)->loopLengthSeconds() == Approx(6.0));
        REQUIRE(primaryEventOf(restored)->loopStartBeats() == Approx(0.25));
        REQUIRE(primaryEventOf(restored)->loopLengthBeats() == Approx(12.0));
        REQUIRE(primaryEventOf(restored)->speedRatio == Approx(1.5));
    }
}

TEST_CASE("Automation serialization uses beat-domain property names",
          "[project][serialization][automation][beats]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("Automation", TrackType::Media);
    auto& automation = AutomationManager::getInstance();
    const auto target = ControlTarget::trackVolume(trackId);
    auto laneId = automation.createLane(target, AutomationLaneType::ClipBased);
    automation.setLaneSnapEditsToBeatGrid(laneId, false);
    automation.beginTargetGesture(target);
    REQUIRE(automation.getLane(laneId)->authorityState == AutomationAuthorityState::Touching);
    auto clipId = automation.createClip(laneId, 4.0, 8.0);
    REQUIRE(clipId != INVALID_AUTOMATION_CLIP_ID);
    automation.setClipLooping(clipId, true);
    automation.setClipLoopLength(clipId, 2.0);
    automation.setClipSnapX(clipId, false, 1, 16);
    automation.setClipSnapY(clipId, true, 1, 12);
    auto pointId = automation.addPointToClip(clipId, 1.5, 0.75, AutomationCurveType::Bezier);
    REQUIRE(pointId != INVALID_AUTOMATION_POINT_ID);
    BezierHandle inHandle;
    inHandle.beatOffset = -0.25;
    inHandle.value = -0.1;
    BezierHandle outHandle;
    outHandle.beatOffset = 0.5;
    outHandle.value = 0.2;
    automation.setPointHandlesInClip(clipId, pointId, inHandle, outHandle);

    ProjectInfo info;
    info.name = "Automation Beats";
    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* automationObj = rootObj->getProperty("automation").getDynamicObject();
    REQUIRE(automationObj != nullptr);
    auto* lanes = automationObj->getProperty("lanes").getArray();
    REQUIRE(lanes != nullptr);
    REQUIRE(lanes->size() == 1);
    auto* laneObj = lanes->getReference(0).getDynamicObject();
    REQUIRE(laneObj != nullptr);
    REQUIRE(laneObj->hasProperty("snapEditsToBeatGrid"));
    REQUIRE(laneObj->hasProperty("bypass"));
    REQUIRE_FALSE(static_cast<bool>(laneObj->getProperty("bypass")));
    REQUIRE_FALSE(laneObj->hasProperty("snapToBeatGrid"));
    REQUIRE_FALSE(laneObj->hasProperty("snapTime"));
    REQUIRE(static_cast<bool>(laneObj->getProperty("snapEditsToBeatGrid")) == false);

    auto* clips = automationObj->getProperty("clips").getArray();
    REQUIRE(clips != nullptr);
    REQUIRE(clips->size() == 1);

    auto* obj = clips->getReference(0).getDynamicObject();
    REQUIRE(obj != nullptr);
    REQUIRE(obj->hasProperty("startBeats"));
    REQUIRE(obj->hasProperty("lengthBeats"));
    REQUIRE(obj->hasProperty("loopLengthBeats"));
    REQUIRE_FALSE(obj->hasProperty("startTime"));
    REQUIRE_FALSE(obj->hasProperty("length"));
    REQUIRE_FALSE(obj->hasProperty("loopLength"));
    REQUIRE(static_cast<double>(obj->getProperty("startBeats")) == Approx(4.0));
    REQUIRE(static_cast<double>(obj->getProperty("lengthBeats")) == Approx(8.0));
    REQUIRE(static_cast<double>(obj->getProperty("loopLengthBeats")) == Approx(2.0));
    REQUIRE(static_cast<bool>(obj->getProperty("snapXEnabled")) == false);
    REQUIRE(static_cast<int>(obj->getProperty("snapXNumerator")) == 1);
    REQUIRE(static_cast<int>(obj->getProperty("snapXDenominator")) == 16);
    REQUIRE(static_cast<bool>(obj->getProperty("snapYEnabled")) == true);
    REQUIRE(static_cast<int>(obj->getProperty("snapYNumerator")) == 1);
    REQUIRE(static_cast<int>(obj->getProperty("snapYDenominator")) == 12);

    auto* points = obj->getProperty("points").getArray();
    REQUIRE(points != nullptr);
    REQUIRE(points->size() == 1);
    auto* pointObj = points->getReference(0).getDynamicObject();
    REQUIRE(pointObj != nullptr);
    REQUIRE(pointObj->hasProperty("beatPosition"));
    REQUIRE_FALSE(pointObj->hasProperty("time"));
    REQUIRE(static_cast<double>(pointObj->getProperty("beatPosition")) == Approx(1.5));

    auto* inHandleObj = pointObj->getProperty("inHandle").getDynamicObject();
    auto* outHandleObj = pointObj->getProperty("outHandle").getDynamicObject();
    REQUIRE(inHandleObj != nullptr);
    REQUIRE(outHandleObj != nullptr);
    REQUIRE(inHandleObj->hasProperty("beatOffset"));
    REQUIRE(outHandleObj->hasProperty("beatOffset"));
    REQUIRE_FALSE(inHandleObj->hasProperty("time"));
    REQUIRE_FALSE(outHandleObj->hasProperty("time"));
    REQUIRE(static_cast<double>(inHandleObj->getProperty("beatOffset")) == Approx(-0.25));
    REQUIRE(static_cast<double>(outHandleObj->getProperty("beatOffset")) == Approx(0.5));

    REQUIRE(ProjectSerializer::deserializeProject(json, info));
    const auto& restoredClips = AutomationManager::getInstance().getClips();
    REQUIRE(restoredClips.size() == 1);
    REQUIRE(restoredClips[0].startBeats == Approx(4.0));
    REQUIRE(restoredClips[0].lengthBeats == Approx(8.0));
    REQUIRE(restoredClips[0].loopLengthBeats == Approx(2.0));
    REQUIRE(restoredClips[0].snapXEnabled == false);
    REQUIRE(restoredClips[0].snapXNumerator == 1);
    REQUIRE(restoredClips[0].snapXDenominator == 16);
    REQUIRE(restoredClips[0].snapYEnabled == true);
    REQUIRE(restoredClips[0].snapYNumerator == 1);
    REQUIRE(restoredClips[0].snapYDenominator == 12);
    REQUIRE(restoredClips[0].points.size() == 1);
    REQUIRE(restoredClips[0].points[0].beatPosition == Approx(1.5));
    REQUIRE(restoredClips[0].points[0].inHandle.beatOffset == Approx(-0.25));
    REQUIRE(restoredClips[0].points[0].outHandle.beatOffset == Approx(0.5));
    const auto* restoredLane = AutomationManager::getInstance().getLane(laneId);
    REQUIRE(restoredLane != nullptr);
    REQUIRE_FALSE(restoredLane->snapEditsToBeatGrid);
    REQUIRE(restoredLane->authorityState == AutomationAuthorityState::Reading);
}

TEST_CASE("Automation serialization persists only explicit disablement",
          "[project][serialization][automation][authority]") {
    ProjectTestFixture fixture;

    const auto trackId = TrackManager::getInstance().createTrack("Automation", TrackType::Media);
    auto& automation = AutomationManager::getInstance();
    const auto laneId =
        automation.createLane(ControlTarget::trackVolume(trackId), AutomationLaneType::Absolute);
    automation.setLaneEnabled(laneId, false);

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* automationObj = rootObj->getProperty("automation").getDynamicObject();
    REQUIRE(automationObj != nullptr);
    auto* lanes = automationObj->getProperty("lanes").getArray();
    REQUIRE(lanes != nullptr);
    REQUIRE(lanes->size() == 1);
    auto* laneObj = lanes->getReference(0).getDynamicObject();
    REQUIRE(laneObj != nullptr);
    REQUIRE(static_cast<bool>(laneObj->getProperty("bypass")));

    REQUIRE(ProjectSerializer::deserializeProject(json, info));
    const auto* restoredLane = AutomationManager::getInstance().getLane(laneId);
    REQUIRE(restoredLane != nullptr);
    REQUIRE(restoredLane->authorityState == AutomationAuthorityState::Disabled);
}

TEST_CASE("Automation serialization reads legacy time-named beat properties",
          "[project][serialization][automation][beats]") {
    ProjectTestFixture fixture;

    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", 9);
    obj->setProperty("laneId", 4);
    obj->setProperty("name", "Legacy Auto");
    obj->setProperty("colour", "#ff00ff00");
    obj->setProperty("startTime", 3.0);
    obj->setProperty("length", 6.0);
    obj->setProperty("looping", true);
    obj->setProperty("loopLength", 1.5);

    auto* pointObj = new juce::DynamicObject();
    pointObj->setProperty("id", 13);
    pointObj->setProperty("time", 2.25);
    pointObj->setProperty("value", 0.4);
    pointObj->setProperty("curveType", static_cast<int>(AutomationCurveType::Bezier));
    pointObj->setProperty("tension", 0.1);

    auto* inHandleObj = new juce::DynamicObject();
    inHandleObj->setProperty("time", -0.5);
    inHandleObj->setProperty("value", -0.2);
    inHandleObj->setProperty("linked", false);
    pointObj->setProperty("inHandle", juce::var(inHandleObj));

    auto* outHandleObj = new juce::DynamicObject();
    outHandleObj->setProperty("time", 0.75);
    outHandleObj->setProperty("value", 0.3);
    outHandleObj->setProperty("linked", false);
    pointObj->setProperty("outHandle", juce::var(outHandleObj));

    juce::Array<juce::var> points;
    points.add(juce::var(pointObj));
    obj->setProperty("points", juce::var(points));

    juce::Array<juce::var> clips;
    clips.add(juce::var(obj));

    auto* automationObj = new juce::DynamicObject();
    automationObj->setProperty("lanes", juce::Array<juce::var>{});
    automationObj->setProperty("clips", juce::var(clips));

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    rootObj->setProperty("automation", juce::var(automationObj));

    const bool decoded = ProjectSerializer::deserializeProject(json, info);
    INFO(ProjectSerializer::getLastError());
    REQUIRE(decoded);
    const auto& restoredClips = AutomationManager::getInstance().getClips();
    REQUIRE(restoredClips.size() == 1);
    REQUIRE(restoredClips[0].startBeats == Approx(3.0));
    REQUIRE(restoredClips[0].lengthBeats == Approx(6.0));
    REQUIRE(restoredClips[0].looping);
    REQUIRE(restoredClips[0].loopLengthBeats == Approx(1.5));
    REQUIRE(restoredClips[0].points.size() == 1);
    REQUIRE(restoredClips[0].points[0].beatPosition == Approx(2.25));
    REQUIRE(restoredClips[0].points[0].inHandle.beatOffset == Approx(-0.5));
    REQUIRE(restoredClips[0].points[0].outHandle.beatOffset == Approx(0.75));
}

TEST_CASE("Project with Tracks", "[project][serialization][tracks]") {
    ProjectTestFixture fixture;

    SECTION("Save and load project with tracks") {
        auto& trackManager = TrackManager::getInstance();
        auto& projectManager = ProjectManager::getInstance();

        // Create a couple tracks
        trackManager.createTrack("Audio 1", TrackType::Media);
        trackManager.createTrack("MIDI 1", TrackType::Media);

        REQUIRE(trackManager.getTracks().size() == 2);

        // Create unique temp file
        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);

        // Save
        bool saved = projectManager.saveProjectAs(tempFile);
        REQUIRE(saved == true);

        // Clear tracks
        trackManager.clearAllTracks();
        REQUIRE(trackManager.getTracks().size() == 0);

        // Load back
        bool loaded = projectManager.loadProject(actualFile);
        REQUIRE(loaded == true);

        // Verify tracks restored
        const auto& tracks = trackManager.getTracks();
        REQUIRE(tracks.size() == 2);
        REQUIRE(tracks[0].name == "Audio 1");
        REQUIRE(tracks[0].type == TrackType::Media);
        REQUIRE(tracks[1].name == "MIDI 1");
        REQUIRE(tracks[1].type == TrackType::Media);

        // Cleanup
        trackManager.clearAllTracks();
    }
}

TEST_CASE("normalizeForType clears input state on input-less tracks",
          "[project][tracks][invariants]") {
    SECTION("Group track loses external input, monitor, and record-arm") {
        TrackInfo group;
        group.type = TrackType::Group;
        group.recordArmed = true;
        group.inputMonitor = InputMonitorMode::In;
        group.midiInputDevice = "all";
        group.audioInputDevice = "input:1";

        group.normalizeForType();

        REQUIRE(group.recordArmed == false);
        REQUIRE(group.inputMonitor == InputMonitorMode::Off);
        REQUIRE(group.midiInputDevice.isEmpty());
        REQUIRE(group.audioInputDevice.isEmpty());
    }

    SECTION("Aux track loses external input, monitor, and record-arm") {
        TrackInfo aux;
        aux.type = TrackType::Aux;
        aux.recordArmed = true;
        aux.inputMonitor = InputMonitorMode::Auto;
        aux.midiInputDevice = "all";
        aux.audioInputDevice = "input:2";

        aux.normalizeForType();

        REQUIRE(aux.recordArmed == false);
        REQUIRE(aux.inputMonitor == InputMonitorMode::Off);
        REQUIRE(aux.midiInputDevice.isEmpty());
        REQUIRE(aux.audioInputDevice.isEmpty());
    }

    SECTION("Input-taking track keeps its input state") {
        TrackInfo audio;
        audio.type = TrackType::Media;
        audio.recordArmed = true;
        audio.inputMonitor = InputMonitorMode::In;
        audio.midiInputDevice = "all";
        audio.audioInputDevice = "input:3";

        audio.normalizeForType();

        REQUIRE(audio.recordArmed == true);
        REQUIRE(audio.inputMonitor == InputMonitorMode::In);
        REQUIRE(audio.midiInputDevice == "all");
        REQUIRE(audio.audioInputDevice == "input:3");
    }
}

TEST_CASE("Restoring a legacy group track normalizes stale input state",
          "[project][tracks][invariants][restore]") {
    ProjectTestFixture fixture;
    auto& trackManager = TrackManager::getInstance();

    // Simulate a group track saved before the input-less invariant existed:
    // it carries record-arm, input monitoring, and MIDI/audio input routing.
    TrackInfo legacyGroup;
    legacyGroup.id = 4200;
    legacyGroup.type = TrackType::Group;
    legacyGroup.name = "Legacy Group";
    legacyGroup.recordArmed = true;
    legacyGroup.inputMonitor = InputMonitorMode::In;
    legacyGroup.midiInputDevice = "all";
    legacyGroup.audioInputDevice = "input:1";

    trackManager.restoreTrack(legacyGroup);

    const auto* restored = trackManager.getTrack(4200);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->type == TrackType::Group);
    REQUIRE(restored->recordArmed == false);
    REQUIRE(restored->inputMonitor == InputMonitorMode::Off);
    REQUIRE(restored->midiInputDevice.isEmpty());
    REQUIRE(restored->audioInputDevice.isEmpty());
}

TEST_CASE("Project File Format", "[project][serialization][file]") {
    ProjectTestFixture fixture;

    SECTION("File has .mgd extension") {
        auto& projectManager = ProjectManager::getInstance();

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);

        bool saved = projectManager.saveProjectAs(tempFile);
        REQUIRE(saved == true);
        REQUIRE(actualFile.hasFileExtension(".mgd") == true);
    }

    SECTION("File is not empty") {
        auto& projectManager = ProjectManager::getInstance();

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);

        bool saved = projectManager.saveProjectAs(tempFile);
        REQUIRE(saved == true);
        REQUIRE(actualFile.getSize() > 0);
    }
}

TEST_CASE("Project Manager State", "[project][manager]") {
    ProjectTestFixture fixture;

    SECTION("hasUnsavedChanges tracks dirty state") {
        auto& projectManager = ProjectManager::getInstance();
        auto& trackManager = TrackManager::getInstance();

        // Create new project (should be clean)
        projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard);
        REQUIRE(projectManager.hasUnsavedChanges() == false);

        // Make a change
        trackManager.createTrack("Test", TrackType::Media);
        projectManager.markDirty();

        REQUIRE(projectManager.hasUnsavedChanges() == true);

        // Save should clear dirty flag
        auto tempFile = fixture.createTempProjectFile(".mgd");

        REQUIRE(projectManager.saveProjectAs(tempFile) == true);
        REQUIRE(projectManager.hasUnsavedChanges() == false);

        // Cleanup
        trackManager.clearAllTracks();
    }

    SECTION("getCurrentProjectFile returns correct file") {
        auto& projectManager = ProjectManager::getInstance();

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        REQUIRE(projectManager.saveProjectAs(tempFile) == true);

        auto currentFile = projectManager.getCurrentProjectFile();
        REQUIRE(currentFile.getFullPathName() == actualFile.getFullPathName());
    }

    SECTION("hasOpenProject tracks project lifecycle correctly") {
        auto& projectManager = ProjectManager::getInstance();

        // Create new project - should be open even though clean and unsaved
        projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard);
        REQUIRE(projectManager.hasOpenProject() == true);
        REQUIRE(projectManager.hasUnsavedChanges() == false);

        // Save project - should still be open
        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        REQUIRE(projectManager.saveProjectAs(tempFile) == true);
        REQUIRE(projectManager.hasOpenProject() == true);

        // Close project - should not be open
        projectManager.closeProject(ProjectManager::UnsavedChangesPolicy::Discard);
        REQUIRE(projectManager.hasOpenProject() == false);

        // Load project - should be open again
        projectManager.loadProject(actualFile);
        REQUIRE(projectManager.hasOpenProject() == true);

        // Close again
        projectManager.closeProject(ProjectManager::UnsavedChangesPolicy::Discard);
        REQUIRE(projectManager.hasOpenProject() == false);

        // Cleanup
    }

    SECTION("project boundaries reset transport and session state") {
        auto& projectManager = ProjectManager::getInstance();
        ProjectBoundaryResetEngine engine;
        ScopedProjectAudioEngine scopedEngine(&engine);

        REQUIRE(projectManager.newProject(ProjectManager::UnsavedChangesPolicy::Discard) == true);

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        REQUIRE(projectManager.saveProjectAs(tempFile) == true);

        REQUIRE(projectManager.loadProject(actualFile) == true);
        REQUIRE(projectManager.closeProject(ProjectManager::UnsavedChangesPolicy::Discard) == true);

        REQUIRE(engine.stopCalls == 3);
        REQUIRE(engine.deactivateCalls == 3);
        REQUIRE(engine.setLoopingCalls == 3);
        REQUIRE(engine.locateCalls == 3);
        REQUIRE(engine.playing == false);
        REQUIRE(engine.recording == false);
        REQUIRE(engine.looping == false);
        REQUIRE(engine.position == Approx(0.0));
    }
}

TEST_CASE("Error Handling", "[project][serialization][errors]") {
    ProjectTestFixture fixture;

    SECTION("Load non-existent file fails gracefully") {
        auto& projectManager = ProjectManager::getInstance();

        auto nonExistentFile =
            testTempRoot().getNonexistentChildFile("this_does_not_exist", ".mgd");

        bool loaded = projectManager.loadProject(nonExistentFile);
        REQUIRE(loaded == false);
        REQUIRE(projectManager.getLastError().isNotEmpty() == true);
    }

    SECTION("Save to invalid path fails gracefully") {
        auto& projectManager = ProjectManager::getInstance();

        // Use a path inside a regular file (not a directory) so directory
        // creation fails - you can't create a subdirectory inside a file.
        auto blockingFile = testTempRoot().getChildFile("blocking_file_for_project_test");
        blockingFile.create();
        auto invalidFile = blockingFile.getChildFile("sub").getChildFile("test.mgd");

        bool saved = projectManager.saveProjectAs(invalidFile);
        REQUIRE(saved == false);

        // Cleanup
        blockingFile.deleteFile();
    }
}

TEST_CASE("Comprehensive Project Serialization", "[project][serialization][comprehensive]") {
    ProjectTestFixture fixture;

    SECTION("Save and load project with clips and devices") {
        auto& projectManager = ProjectManager::getInstance();
        auto& trackManager = TrackManager::getInstance();
        auto& clipManager = ClipManager::getInstance();

        // Create a track
        auto trackId = trackManager.createTrack("Test MIDI Track", TrackType::Media);
        auto* track = trackManager.getTrack(trackId);
        REQUIRE(track != nullptr);

        // Add a device to the track
        DeviceInfo device;
        device.id = 1;
        device.name = "Test Synth";
        device.pluginId = "TestSynth";
        device.manufacturer = "Test";
        device.format = PluginFormat::VST3;
        device.isInstrument = true;
        device.bypassed = false;
        trackManager.addDeviceToTrack(trackId, device);

        // Add a MIDI clip to the track
        auto clipId = clipManager.createMidiClipBeats(trackId, 0.0, 8.0);

        // Get the clip and add some MIDI notes directly
        auto* clip = clipManager.getClip(clipId);
        REQUIRE(clip != nullptr);

        MidiNote note1;
        note1.noteNumber = 60;
        note1.velocity = 100;
        note1.startBeat = 0.0;
        note1.lengthBeats = 1.0;
        clip->midiNotes.push_back(note1);

        MidiNote note2;
        note2.noteNumber = 64;
        note2.velocity = 80;
        note2.startBeat = 1.0;
        note2.lengthBeats = 1.0;
        clip->midiNotes.push_back(note2);

        // Save the project
        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        bool saved = projectManager.saveProjectAs(tempFile);
        REQUIRE(saved == true);

        // Clear everything
        trackManager.clearAllTracks();
        clipManager.clearAllClips();

        // Verify cleared
        REQUIRE(trackManager.getTracks().empty() == true);
        REQUIRE(clipManager.getClips().empty() == true);

        // Load the project back
        bool loaded = projectManager.loadProject(actualFile);
        REQUIRE(loaded == true);

        // Verify the track was restored
        const auto& tracks = trackManager.getTracks();
        REQUIRE(tracks.size() == 1);
        REQUIRE(tracks[0].type == TrackType::Media);

        // Verify the device was restored
        REQUIRE(tracks[0].chain.fxChainElements.size() == 1);
        REQUIRE(isDevice(tracks[0].chain.fxChainElements[0]) == true);
        const auto& restoredDevice = getDevice(tracks[0].chain.fxChainElements[0]);
        REQUIRE(restoredDevice.name == "Test Synth");
        REQUIRE(restoredDevice.isInstrument == true);

        // Verify the clip was restored
        const auto& clips = clipManager.getClips();
        REQUIRE(clips.size() == 1);
        REQUIRE(clips[0].name == "MIDI 1");  // Default name from createMidiClip
        REQUIRE(clips[0].getType() == ClipType::MIDI);
        REQUIRE(clips[0].midiNotes.size() == 2);
        REQUIRE(clips[0].midiNotes[0].noteNumber == 60);
        REQUIRE(clips[0].midiNotes[1].noteNumber == 64);

        // Cleanup
    }

    SECTION("Save and load project with rack") {
        auto& projectManager = ProjectManager::getInstance();
        auto& trackManager = TrackManager::getInstance();

        // Create a track
        auto trackId = trackManager.createTrack("Test Audio Track", TrackType::Media);

        // Add a rack to the track
        auto rackId = trackManager.addRackToTrack(trackId, "Test Rack");
        REQUIRE(rackId != INVALID_RACK_ID);

        // Save the project
        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        bool saved = projectManager.saveProjectAs(tempFile);
        REQUIRE(saved == true);

        // Clear everything
        trackManager.clearAllTracks();

        // Load the project back
        bool loaded = projectManager.loadProject(actualFile);
        REQUIRE(loaded == true);

        // Verify the track was restored
        const auto& tracks = trackManager.getTracks();
        REQUIRE(tracks.size() == 1);

        // Verify the rack was restored
        REQUIRE(tracks[0].chain.fxChainElements.size() == 1);
        REQUIRE(isRack(tracks[0].chain.fxChainElements[0]) == true);
        const auto& restoredRack = getRack(tracks[0].chain.fxChainElements[0]);
        REQUIRE(restoredRack.name == "Test Rack");

        // Cleanup
    }
}

TEST_CASE("Project metadata fields roundtrip", "[project][serialization][metadata]") {
    ProjectTestFixture fixture;

    SECTION("sampleRate, keyRoot, keyQuality serialize and deserialize") {
        ProjectInfo info;
        info.name = "Metadata Test";
        info.tempo = 140.0;
        info.sampleRate = 96000.0;
        info.keyRoot = 7;     // G
        info.keyQuality = 1;  // minor

        auto json = ProjectSerializer::serializeProject(info);
        REQUIRE(json.isObject() == true);

        ProjectInfo loaded;
        bool success = ProjectSerializer::deserializeProject(json, loaded);
        REQUIRE(success == true);

        REQUIRE(loaded.sampleRate == 96000.0);
        REQUIRE(loaded.keyRoot == 7);
        REQUIRE(loaded.keyQuality == 1);
    }

    SECTION("Missing metadata fields use defaults (backward compat)") {
        // Simulate an old project JSON without the new fields
        ProjectInfo info;
        info.name = "Old Project";
        info.tempo = 120.0;
        // Don't set sampleRate, keyRoot, keyQuality - use defaults

        auto json = ProjectSerializer::serializeProject(info);

        // Manually strip the new fields from the project object
        auto* rootObj = json.getDynamicObject();
        auto projectVar = rootObj->getProperty("project");
        auto* projectObj = projectVar.getDynamicObject();
        projectObj->removeProperty("sampleRate");
        projectObj->removeProperty("keyRoot");
        projectObj->removeProperty("keyQuality");

        ProjectInfo loaded;
        bool success = ProjectSerializer::deserializeProject(json, loaded);
        REQUIRE(success == true);

        // Should fall back to defaults
        REQUIRE(loaded.sampleRate == 44100.0);
        REQUIRE(loaded.keyRoot == -1);
        REQUIRE(loaded.keyQuality == 0);
    }
}

TEST_CASE("Project title and credits roundtrip", "[project][serialization][metadata]") {
    ProjectTestFixture fixture;

    // Every field gets a value derived from its own key, so a mapping that
    // crosses two fields over reads as the wrong string rather than passing by
    // coincidence.
    auto filled = []() {
        ProjectMetadata metadata;
        for (const auto& field : kProjectMetadataFields)
            metadata.*field.member = juce::String("value-") + field.key;
        return metadata;
    };

    auto projectObjectOf = [](const juce::var& json) {
        auto* root = json.getDynamicObject();
        REQUIRE(root != nullptr);
        auto* project = root->getProperty("project").getDynamicObject();
        REQUIRE(project != nullptr);
        return project;
    };

    SECTION("every DAWproject metadata field survives a save and load") {
        ProjectInfo info;
        info.name = "Credits";
        info.metadata = filled();

        ProjectInfo loaded;
        REQUIRE(ProjectSerializer::deserializeProject(ProjectSerializer::serializeProject(info),
                                                      loaded));

        for (const auto& field : kProjectMetadataFields) {
            INFO(field.key);
            REQUIRE(loaded.metadata.*field.member == juce::String("value-") + field.key);
        }
    }

    SECTION("an uncredited project writes no metadata object at all") {
        ProjectInfo info;
        info.name = "Uncredited";
        REQUIRE(info.metadata.isEmpty());

        // The var owns the DynamicObject the pointers below run through, so it
        // has to outlive them.
        const auto json = ProjectSerializer::serializeProject(info);
        REQUIRE_FALSE(projectObjectOf(json)->hasProperty("metadata"));
    }

    SECTION("only the fields that were filled in are written") {
        ProjectInfo info;
        info.metadata.artist = "Solo";

        const auto json = ProjectSerializer::serializeProject(info);
        const auto metadata = projectObjectOf(json)->getProperty("metadata");
        auto* metadataObj = metadata.getDynamicObject();
        REQUIRE(metadataObj != nullptr);
        REQUIRE(metadataObj->getProperties().size() == 1);
        REQUIRE(metadataObj->getProperty("artist").toString() == "Solo");
    }

    SECTION("a project saved before the block existed loads with empty credits") {
        ProjectInfo info;
        info.name = "Old Project";
        auto json = ProjectSerializer::serializeProject(info);

        // Loading into a struct that already holds someone else's credits has to
        // clear them, or the previous project's artist shows under this one's
        // name for as long as the window stays open.
        ProjectInfo loaded;
        loaded.metadata = filled();
        REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
        REQUIRE(loaded.metadata.isEmpty());
    }
}

TEST_CASE("A new project is seeded with the stored credit defaults",
          "[project][manager][metadata]") {
    ProjectTestFixture fixture;

    auto& config = Config::getInstance();
    const auto restore = config.getProjectMetadataDefaults();
    const juce::ScopeGuard restoreConfig{
        [&config, restore] { config.setProjectMetadataDefaults(restore); }};

    std::map<std::string, std::string> defaults;
    for (const auto& field : kProjectMetadataFields)
        defaults[field.key] = std::string("default-") + field.key;
    config.setProjectMetadataDefaults(defaults);

    REQUIRE(
        ProjectManager::getInstance().newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    const auto& metadata = ProjectManager::getInstance().getCurrentProjectInfo().metadata;

    for (const auto& field : kProjectMetadataFields) {
        INFO(field.key);
        if (field.seededFromDefaults) {
            // Describes the person, so it carries over.
            REQUIRE(metadata.*field.member == juce::String("default-") + field.key);
        } else {
            // Describes the work. A stored value for the title or the year would
            // be wrong in every project after the first, so it is ignored even
            // when the config file has one.
            REQUIRE((metadata.*field.member).isEmpty());
        }
    }

    REQUIRE(
        ProjectManager::getInstance().closeProject(ProjectManager::UnsavedChangesPolicy::Discard));
    CHECK_FALSE(ProjectManager::getInstance().hasOpenProject());
    CHECK(ProjectManager::getInstance().getCurrentProjectInfo().metadata.isEmpty());
    CHECK(ProjectManager::getInstance().getCurrentProjectInfo().timelineLengthBars ==
          config.getDefaultTimelineLengthBars());
}

TEST_CASE("A project snapshot captures creation defaults and the editable colour palette",
          "[project][manager][defaults]") {
    auto& config = Config::getInstance();
    const auto oldTimelineBars = config.getDefaultTimelineLengthBars();
    const auto oldZoomBars = config.getDefaultZoomViewBars();
    const auto oldAutoCrossfade = config.getAutoCrossfadeByDefault();
    const auto oldOverlap = config.getClipOverlapPlaysBoth();
    const auto oldChordPreview = config.getChordPreviewOnByDefault();
    const auto oldPostFx = config.getPostFxPostFaderByDefault();
    const auto oldColourMode = config.getClipColourMode();
    const auto oldPalette = config.getTrackColourPalette();
    const juce::ScopeGuard restore{[&config, oldTimelineBars, oldZoomBars, oldAutoCrossfade,
                                    oldOverlap, oldChordPreview, oldPostFx, oldColourMode,
                                    oldPalette] {
        config.setDefaultTimelineLengthBars(oldTimelineBars);
        config.setDefaultZoomViewBars(oldZoomBars);
        config.setAutoCrossfadeByDefault(oldAutoCrossfade);
        config.setClipOverlapPlaysBoth(oldOverlap);
        config.setChordPreviewOnByDefault(oldChordPreview);
        config.setPostFxPostFaderByDefault(oldPostFx);
        config.setClipColourMode(oldColourMode);
        config.setTrackColourPalette(oldPalette);
    }};

    config.setDefaultTimelineLengthBars(619);
    config.setDefaultZoomViewBars(13);
    config.setAutoCrossfadeByDefault(false);
    config.setClipOverlapPlaysBoth(true);
    config.setChordPreviewOnByDefault(true);
    config.setPostFxPostFaderByDefault(false);
    config.setClipColourMode(1);
    config.setTrackColourPalette({{0xFF102938, "User cyan"}, {0xFF564738, "User brown"}});

    ProjectInfo project;
    ProjectManager::seedProjectFromConfig(project);
    CHECK(project.timelineLengthBars == 619);
    CHECK(project.defaults.zoomViewBars == 13);
    CHECK_FALSE(project.defaults.autoCrossfade);
    CHECK(project.defaults.overlapPlaysBoth);
    CHECK(project.defaults.chordPreview);
    CHECK_FALSE(project.defaults.postFxPostFader);
    CHECK(project.defaults.clipColourMode == 1);
    REQUIRE(project.defaults.colourPalette.size() == Config::defaultColourPalette.size() + 2);
    CHECK(project.defaults.colourPalette[Config::defaultColourPalette.size()].colour == 0xFF102938);
    CHECK(project.defaults.colourPalette[Config::defaultColourPalette.size()].name == "User cyan");
    CHECK(project.defaults.colourPalette.back().colour == 0xFF564738);
    CHECK(project.defaults.colourPalette.back().name == "User brown");

    const auto snapshot = ProjectManager::captureCreationSettingsFromConfig();
    config.setDefaultTimelineLengthBars(111);
    config.setTrackColourPalette({{0xFF998877, "Changed later"}});
    CHECK(snapshot.timelineLengthBars == 619);
    CHECK(snapshot.defaults.colourPalette.back().colour == 0xFF564738);

    auto legacyJson = ProjectSerializer::serializeProject(ProjectInfo{});
    auto* legacyProject = legacyJson.getDynamicObject()->getProperty("project").getDynamicObject();
    REQUIRE(legacyProject != nullptr);
    legacyProject->removeProperty("timelineLengthBars");
    legacyProject->removeProperty("defaults");

    const auto file = createTestTempFile(".mgd");
    const juce::ScopeGuard removeFile{[file] { file.deleteFile(); }};
    {
        juce::FileOutputStream output(file);
        REQUIRE(output.openedOk());
        juce::GZIPCompressorOutputStream gzip(output, 9);
        gzip.writeText(juce::JSON::toString(legacyJson), false, false, nullptr);
        gzip.flush();
    }

    StagedProjectData staged;
    REQUIRE(ProjectSerializer::loadAndStage(file, staged, snapshot));
    CHECK(staged.info.timelineLengthBars == 619);
    CHECK(staged.info.defaults.colourPalette.back().colour == 0xFF564738);
}

TEST_CASE("Preferences palette changes reach an open project only when explicitly applied",
          "[project][manager][defaults]") {
    ProjectTestFixture fixture;
    auto& projects = ProjectManager::getInstance();
    if (projects.isDirty())
        REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

    auto& config = Config::getInstance();
    const auto previousPalette = config.getTrackColourPalette();
    const juce::ScopeGuard restoreConfig{
        [&config, previousPalette] { config.setTrackColourPalette(previousPalette); }};
    const auto savedPalette = projects.getCurrentProjectInfo().defaults.colourPalette;

    config.setTrackColourPalette({{0xFFEE1188, "Hot Pink"}});
    CHECK(projects.getCurrentProjectInfo().defaults.colourPalette == savedPalette);

    projects.applyConfigPaletteToCurrentProject();
    REQUIRE(projects.getCurrentProjectInfo().defaults.colourPalette.size() ==
            kDefaultColourPalette.size() + 1);
    CHECK(projects.getCurrentProjectInfo().defaults.colourPalette.back().colour == 0xFFEE1188);
    CHECK(projects.getCurrentProjectInfo().defaults.colourPalette.back().name == "Hot Pink");
    CHECK(projects.isDirty());

    REQUIRE(projects.saveProjectAs(fixture.createTempProjectFile(".mgd")));
    REQUIRE(projects.closeProject(ProjectManager::UnsavedChangesPolicy::Discard));
}

TEST_CASE("DeviceInfo pluginState roundtrip", "[project][serialization][pluginState]") {
    ProjectTestFixture fixture;

    SECTION("pluginState is serialized and deserialized") {
        auto& trackManager = TrackManager::getInstance();

        auto trackId = trackManager.createTrack("Plugin State Track", TrackType::Media);

        DeviceInfo device;
        device.id = 1;
        device.name = "Test Plugin";
        device.pluginId = "TestPlugin";
        device.manufacturer = "TestCo";
        device.format = PluginFormat::VST3;
        device.isInstrument = true;
        device.pluginState = "SGVsbG8gV29ybGQ=";  // base64 for "Hello World"
        trackManager.addDeviceToTrack(trackId, device);

        auto& projectManager = ProjectManager::getInstance();
        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        bool saved = projectManager.saveProjectAs(tempFile);
        REQUIRE(saved == true);

        trackManager.clearAllTracks();

        bool loaded = projectManager.loadProject(actualFile);
        REQUIRE(loaded == true);

        const auto& tracks = trackManager.getTracks();
        REQUIRE(tracks.size() == 1);
        REQUIRE(tracks[0].chain.fxChainElements.size() == 1);
        REQUIRE(isDevice(tracks[0].chain.fxChainElements[0]) == true);

        const auto& restoredDevice = getDevice(tracks[0].chain.fxChainElements[0]);
        REQUIRE(restoredDevice.pluginState == juce::String("SGVsbG8gV29ybGQ="));
    }

    SECTION("Device without pluginState roundtrips with empty state") {
        auto& trackManager = TrackManager::getInstance();
        auto& projectManager = ProjectManager::getInstance();

        auto trackId = trackManager.createTrack("No State Track", TrackType::Media);

        DeviceInfo device;
        device.id = 1;
        device.name = "No State Plugin";
        device.pluginId = "NoState";
        device.format = PluginFormat::Internal;
        // pluginState is empty by default
        trackManager.addDeviceToTrack(trackId, device);

        auto tempFile = fixture.createTempProjectFile(".mgd");
        auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
        REQUIRE(projectManager.saveProjectAs(tempFile) == true);

        trackManager.clearAllTracks();
        REQUIRE(projectManager.loadProject(actualFile) == true);

        const auto& tracks = trackManager.getTracks();
        REQUIRE(tracks.size() == 1);
        REQUIRE(tracks[0].chain.fxChainElements.size() == 1);
        REQUIRE(isDevice(tracks[0].chain.fxChainElements[0]) == true);
        const auto& restoredDevice = getDevice(tracks[0].chain.fxChainElements[0]);
        REQUIRE(restoredDevice.pluginState.isEmpty());
    }
}

TEST_CASE("A track's enable and a missing device's state survive a round trip",
          "[project][serialization][track][3101]") {
    ProjectTestFixture fixture;
    auto& trackManager = TrackManager::getInstance();
    auto& projectManager = ProjectManager::getInstance();

    const auto offId = trackManager.createTrack("Off", TrackType::Media);
    REQUIRE(trackManager.setTrackEnabled(offId, false));

    const auto heldId = trackManager.createTrack("Held", TrackType::Media);
    DeviceInfo device;
    device.name = "From A Newer Build";
    device.pluginId = "from_a_newer_build";
    device.format = PluginFormat::Internal;
    device.pluginState = "SGVsbG8gV29ybGQ=";
    trackManager.addDeviceToTrack(heldId, device);

    auto tempFile = fixture.createTempProjectFile(".mgd");
    auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
    REQUIRE(projectManager.saveProjectAs(tempFile));
    trackManager.clearAllTracks();
    REQUIRE(projectManager.loadProject(actualFile));

    const auto& tracks = trackManager.getTracks();
    REQUIRE(tracks.size() == 2);
    CHECK_FALSE(tracks[0].enabled);

    // Held off, but never written off: a build that has the device opens it as saved.
    CHECK(tracks[1].enabled);
    CHECK_FALSE(trackManager.isTrackEnabled(tracks[1].id));
    REQUIRE(tracks[1].chain.fxChainElements.size() == 1);
    const auto& restored = getDevice(tracks[1].chain.fxChainElements[0]);
    CHECK(restored.pluginId == juce::String("from_a_newer_build"));
    CHECK(restored.pluginState == juce::String("SGVsbG8gV29ybGQ="));
}

TEST_CASE("TrackInfo persistent runtime seeds roundtrip", "[project][serialization][track]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto trackId = trackManager.createTrack("Session Track", TrackType::Media);
    auto* track = trackManager.getTrack(trackId);
    REQUIRE(track != nullptr);
    track->volume = 0.25f;
    track->pan = -0.5f;
    track->manualVolume = 0.75f;
    track->manualPan = 0.25f;
    track->playbackMode = TrackPlaybackMode::Session;
    track->mixerChannelWidth = 137;
    track->mixerFaderTopInset = 42;

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* tracks = rootObj->getProperty("tracks").getArray();
    REQUIRE(tracks != nullptr);
    REQUIRE(tracks->size() == 1);
    auto* trackObj = tracks->getReference(0).getDynamicObject();
    REQUIRE(trackObj != nullptr);
    REQUIRE(trackObj->hasProperty("manualVolume"));
    REQUIRE(trackObj->hasProperty("manualPan"));
    REQUIRE(trackObj->hasProperty("playbackMode"));
    REQUIRE(trackObj->hasProperty("mixerChannelWidth"));
    REQUIRE(trackObj->hasProperty("mixerFaderTopInset"));

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
    auto* loaded = trackManager.getTrack(trackId);
    REQUIRE(loaded != nullptr);
    REQUIRE(loaded->volume == Approx(0.25f));
    REQUIRE(loaded->pan == Approx(-0.5f));
    REQUIRE(loaded->manualVolume == Approx(0.75f));
    REQUIRE(loaded->manualPan == Approx(0.25f));
    REQUIRE(loaded->playbackMode == TrackPlaybackMode::Session);
    REQUIRE(loaded->mixerChannelWidth == 137);
    REQUIRE(loaded->mixerFaderTopInset == 42);
}

TEST_CASE("TrackInfo mixer layout commands undo redo",
          "[project][serialization][track][mixer][undo]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto& undoManager = UndoManager::getInstance();
    auto trackId = trackManager.createTrack("Resizable", TrackType::Media);
    auto* track = trackManager.getTrack(trackId);
    REQUIRE(track != nullptr);

    undoManager.executeCommand(std::make_unique<SetTrackMixerChannelWidthCommand>(trackId, 128));
    REQUIRE(track->mixerChannelWidth == 128);
    REQUIRE(undoManager.undo());
    REQUIRE(track->mixerChannelWidth == 0);
    REQUIRE(undoManager.redo());
    REQUIRE(track->mixerChannelWidth == 128);

    undoManager.executeCommand(std::make_unique<SetTrackMixerFaderTopInsetCommand>(trackId, 55));
    REQUIRE(track->mixerFaderTopInset == 55);
    REQUIRE(undoManager.undo());
    REQUIRE(track->mixerFaderTopInset == 0);
    REQUIRE(undoManager.redo());
    REQUIRE(track->mixerFaderTopInset == 55);

    undoManager.clearHistory();
    {
        CompoundOperationScope scope("Reset Mixer Channel Width");
        undoManager.executeCommand(
            std::make_unique<SetTrackMixerChannelWidthCommand>(trackId, 128, 0));
    }
    REQUIRE(track->mixerChannelWidth == 0);
    REQUIRE(undoManager.undo());
    REQUIRE(track->mixerChannelWidth == 128);

    {
        CompoundOperationScope scope("Reset Mixer Fader Height");
        undoManager.executeCommand(
            std::make_unique<SetTrackMixerFaderTopInsetCommand>(trackId, 55, 0));
    }
    REQUIRE(track->mixerFaderTopInset == 0);
    REQUIRE(undoManager.undo());
    REQUIRE(track->mixerFaderTopInset == 55);

    auto* master = trackManager.getTrack(MASTER_TRACK_ID);
    REQUIRE(master != nullptr);
    undoManager.clearHistory();

    undoManager.executeCommand(
        std::make_unique<SetTrackMixerChannelWidthCommand>(MASTER_TRACK_ID, 142));
    REQUIRE(master->mixerChannelWidth == 142);
    REQUIRE(undoManager.undo());
    REQUIRE(master->mixerChannelWidth == 0);

    undoManager.executeCommand(
        std::make_unique<SetTrackMixerFaderTopInsetCommand>(MASTER_TRACK_ID, 64));
    REQUIRE(master->mixerFaderTopInset == 64);
    REQUIRE(undoManager.undo());
    REQUIRE(master->mixerFaderTopInset == 0);
}

TEST_CASE("DeviceInfo panel UI state roundtrip", "[project][serialization][device]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto trackId = trackManager.createTrack("Device Track", TrackType::Media);

    DeviceInfo device;
    device.id = 23;
    device.name = "AI Device";
    device.pluginId = "internal.ai";
    device.format = PluginFormat::Internal;
    device.modPanelOpen = true;
    device.gainPanelOpen = true;
    device.paramPanelOpen = true;
    device.aiPanelOpen = true;
    device.aiPanelOutput = "transient output";
    REQUIRE(trackManager.addDeviceToTrack(trackId, device) != INVALID_DEVICE_ID);

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
    auto* loadedTrack = trackManager.getTrack(trackId);
    REQUIRE(loadedTrack != nullptr);
    REQUIRE(loadedTrack->chain.fxChainElements.size() == 1);
    REQUIRE(isDevice(loadedTrack->chain.fxChainElements[0]));
    const auto& loaded = getDevice(loadedTrack->chain.fxChainElements[0]);
    REQUIRE(loaded.modPanelOpen);
    REQUIRE(loaded.gainPanelOpen);
    REQUIRE(loaded.paramPanelOpen);
    REQUIRE(loaded.aiPanelOpen);
    REQUIRE(loaded.aiPanelOutput.isEmpty());
}

TEST_CASE("A device's faceplate and parameter views survive a project roundtrip",
          "[project][serialization][device]") {
    const auto roundTrip = [](bool faceplateShown, bool paramsShown) {
        ProjectTestFixture fixture;
        auto& trackManager = TrackManager::getInstance();
        const auto trackId = trackManager.createTrack("Faceplate", TrackType::Media);

        DeviceInfo device;
        device.id = 29;
        device.name = "Faceplate Device";
        device.pluginId = "internal.faceplate";
        device.format = PluginFormat::Internal;
        device.faceplateShown = faceplateShown;
        device.paramsShown = paramsShown;
        REQUIRE(trackManager.addDeviceToTrack(trackId, device) != INVALID_DEVICE_ID);

        ProjectInfo info;
        const auto json = ProjectSerializer::serializeProject(info);
        ProjectInfo loadedInfo;
        REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
        const auto* track = trackManager.getTrack(trackId);
        REQUIRE(track != nullptr);
        REQUIRE(track->chain.fxChainElements.size() == 1);
        const auto& loaded = getDevice(track->chain.fxChainElements[0]);
        return std::pair{loaded.faceplateShown, loaded.paramsShown};
    };

    CHECK(roundTrip(true, true) == std::pair{true, true});
    CHECK(roundTrip(true, false) == std::pair{true, false});
    CHECK(roundTrip(false, true) == std::pair{false, true});
    // One of the two always shows.
    CHECK(roundTrip(false, false) == std::pair{false, true});
}

TEST_CASE("A device's hidden plot survives a project roundtrip (#3894)",
          "[project][serialization][device]") {
    ProjectTestFixture fixture;
    auto& trackManager = TrackManager::getInstance();
    const auto trackId = trackManager.createTrack("Sampler", TrackType::Media);

    DeviceInfo device;
    device.name = "Sampler";
    device.pluginId = "magdasampler";
    device.format = PluginFormat::Internal;
    device.vizShown = false;
    REQUIRE(trackManager.addDeviceToTrack(trackId, device) != INVALID_DEVICE_ID);

    ProjectInfo info;
    const auto json = ProjectSerializer::serializeProject(info);
    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
    const auto* track = trackManager.getTrack(trackId);
    REQUIRE(track != nullptr);
    REQUIRE(track->chain.fxChainElements.size() == 1);
    CHECK_FALSE(getDevice(track->chain.fxChainElements[0]).vizShown);
}

TEST_CASE("A sequencer's hidden time bend survives a project roundtrip",
          "[project][serialization][device]") {
    ProjectTestFixture fixture;
    auto& trackManager = TrackManager::getInstance();
    const auto trackId = trackManager.createTrack("Time Bend", TrackType::Media);

    DeviceInfo device;
    device.id = 30;
    device.name = "Sequencer";
    device.pluginId = "internal.sequencer";
    device.format = PluginFormat::Internal;
    device.timeBendShown = false;
    device.filterPanelShown = false;
    device.envelopePanelShown = false;
    REQUIRE(trackManager.addDeviceToTrack(trackId, device) != INVALID_DEVICE_ID);

    ProjectInfo info;
    const auto json = ProjectSerializer::serializeProject(info);
    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
    const auto* track = trackManager.getTrack(trackId);
    REQUIRE(track != nullptr);
    REQUIRE(track->chain.fxChainElements.size() == 1);
    const auto& loaded = getDevice(track->chain.fxChainElements[0]);
    CHECK_FALSE(loaded.timeBendShown);
    CHECK_FALSE(loaded.filterPanelShown);
    CHECK_FALSE(loaded.envelopePanelShown);
}

TEST_CASE("Device channel counts survive a project roundtrip", "[project][serialization][device]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto trackId = trackManager.createTrack("Channel Counts", TrackType::Media);

    DeviceInfo mono;
    mono.id = 31;
    mono.name = "Mono Effect";
    mono.pluginId = "internal.mono";
    mono.format = PluginFormat::Internal;
    mono.audioInputChannels = 1;
    mono.audioOutputChannels = 1;
    REQUIRE(trackManager.addDeviceToTrack(trackId, mono) != INVALID_DEVICE_ID);

    DeviceInfo stereo;
    stereo.id = 32;
    stereo.name = "Stereo Effect";
    stereo.pluginId = "internal.stereo";
    stereo.format = PluginFormat::Internal;
    REQUIRE(trackManager.addDeviceToTrack(trackId, stereo) != INVALID_DEVICE_ID);

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
    auto* loadedTrack = trackManager.getTrack(trackId);
    REQUIRE(loadedTrack != nullptr);
    REQUIRE(loadedTrack->chain.fxChainElements.size() == 2);

    const auto& loadedMono = getDevice(loadedTrack->chain.fxChainElements[0]);
    CHECK(loadedMono.audioInputChannels == 1);
    CHECK(loadedMono.audioOutputChannels == 1);

    const auto& loadedStereo = getDevice(loadedTrack->chain.fxChainElements[1]);
    CHECK(loadedStereo.audioInputChannels == 2);
    CHECK(loadedStereo.audioOutputChannels == 2);
}

TEST_CASE("A zero output count is never written to a project", "[project][serialization][device]") {
    // The one count that can silence the chain behind a device. It has to come
    // from a plugin that is really there: on a machine where the plugin is
    // missing it would starve a chain the current engine would have passed
    // straight through.
    DeviceInfo silentDevice;
    silentDevice.id = 34;
    silentDevice.name = "MIDI Only";
    silentDevice.pluginId = "internal.midionly";
    silentDevice.format = PluginFormat::Internal;
    silentDevice.audioInputChannels = 1;
    silentDevice.audioOutputChannels = 0;

    const auto json = ProjectSerializer::serializeDeviceInfo(silentDevice);
    REQUIRE(json.isObject());
    CHECK(json.getDynamicObject()->hasProperty("audioInputChannels"));
    CHECK_FALSE(json.getDynamicObject()->hasProperty("audioOutputChannels"));

    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
    CHECK(loaded.audioInputChannels == 1);
    CHECK(loaded.audioOutputChannels == 2);
}

TEST_CASE("A zero output count already on disk is ignored", "[project][serialization][device]") {
    // Checked on the way in too, so a hand-edited or older project cannot
    // silence a chain either.
    DeviceInfo device;
    device.id = 35;
    device.name = "Hand Edited";
    device.pluginId = "internal.handedited";
    device.format = PluginFormat::Internal;

    auto json = ProjectSerializer::serializeDeviceInfo(device);
    REQUIRE(json.isObject());
    json.getDynamicObject()->setProperty("audioOutputChannels", 0);

    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
    CHECK(loaded.audioOutputChannels == 2);
}

TEST_CASE("A device with no channel counts written loads as stereo",
          "[project][serialization][device]") {
    // What a project saved before the counts existed looks like. Stereo is the
    // default and also what the current engine falls back to when it cannot ask
    // the plugin, so an old project keeps the graph it had.
    DeviceInfo device;
    device.id = 33;
    device.name = "Legacy";
    device.pluginId = "internal.legacy";
    device.format = PluginFormat::Internal;

    const auto json = ProjectSerializer::serializeDeviceInfo(device);
    REQUIRE(json.isObject());
    CHECK_FALSE(json.getDynamicObject()->hasProperty("audioInputChannels"));
    CHECK_FALSE(json.getDynamicObject()->hasProperty("audioOutputChannels"));

    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
    CHECK(loaded.audioInputChannels == 2);
    CHECK(loaded.audioOutputChannels == 2);
}

TEST_CASE("A modelled sidechain source survives a roundtrip", "[project][serialization][device]") {
    DeviceInfo device;
    device.id = 41;
    device.name = "Compressor";
    device.pluginId = "magda_compressor";
    device.format = PluginFormat::Internal;
    device.sidechainPort = magda::monoAudioSidechain;
    device.sidechain.type = SidechainConfig::Type::Audio;
    device.sidechain.sourceTrackId = 7;
    device.sidechain.tapPoint = ModTapPoint::PreFx;
    device.sidechain.gainDb = -4.5f;
    device.sidechain.listen = true;
    device.sidechain.enabled = false;
    device.sidechain.highPassEnabled = true;
    device.sidechain.highPassHz = 150.0f;
    device.sidechain.lowPassHz = 8000.0f;
    device.sidechain.noteLow = 36;
    device.sidechain.noteHigh = 40;

    const auto json = ProjectSerializer::serializeDeviceInfo(device);
    REQUIRE(json.isObject());

    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
    CHECK(loaded.sidechainPort == magda::monoAudioSidechain);
    CHECK(loaded.sidechain.type == SidechainConfig::Type::Audio);
    CHECK(loaded.sidechain.sourceTrackId == 7);
    CHECK(loaded.sidechain.tapPoint == ModTapPoint::PreFx);
    CHECK(loaded.sidechain.gainDb == Catch::Approx(-4.5f));
    CHECK(loaded.sidechain.listen);
    CHECK_FALSE(loaded.sidechain.enabled);
    CHECK(loaded.sidechain.highPassEnabled);
    CHECK(loaded.sidechain.highPassHz == Catch::Approx(150.0f));
    CHECK_FALSE(loaded.sidechain.lowPassEnabled);
    CHECK(loaded.sidechain.lowPassHz == Catch::Approx(8000.0f));
    CHECK(loaded.sidechain.noteLow == 36);
    CHECK(loaded.sidechain.noteHigh == 40);
    CHECK(loaded.sidechain.isConfigured());
    CHECK_FALSE(loaded.sidechain.isActive());
}

TEST_CASE("A sidechain saved before the source had a shape reads as it sounded",
          "[project][serialization][device]") {
    // What a project written before #2329 carries: a type, a track, and the
    // capability flag that has since become a declared port. Everything the
    // source grew has to read back as the behaviour that project had.
    DeviceInfo device;
    device.id = 42;
    device.name = "Compressor";
    device.pluginId = "magda_compressor";
    device.format = PluginFormat::Internal;
    device.sidechain.type = SidechainConfig::Type::Audio;
    device.sidechain.sourceTrackId = 7;

    auto json = ProjectSerializer::serializeDeviceInfo(device);
    REQUIRE(json.isObject());
    auto* object = json.getDynamicObject();
    object->removeProperty("sidechainPortKind");
    object->removeProperty("sidechainPortChannels");
    object->setProperty("canSidechain", true);

    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
    CHECK(loaded.sidechainPort == magda::monoAudioSidechain);
    CHECK(loaded.sidechain.tapPoint == ModTapPoint::PostFader);
    CHECK(loaded.sidechain.gainDb == 0.0f);
    CHECK_FALSE(loaded.sidechain.listen);
    CHECK(loaded.sidechain.enabled);
}

TEST_CASE("Section-scoped device ids survive project roundtrip",
          "[project][serialization][devices]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto trackId = trackManager.createTrack("Section IDs", TrackType::Media);

    DeviceInfo fx;
    fx.name = "FX";
    fx.pluginId = "fx";
    DeviceInfo post;
    post.name = "Post";
    post.pluginId = "post";
    DeviceInfo analysis;
    analysis.name = "Analysis";
    analysis.pluginId = "oscilloscope";

    REQUIRE(trackManager.addDeviceToTrack(trackId, fx) == 1);
    REQUIRE(trackManager.addDeviceToPostFx(trackId, post) == 1);
    REQUIRE(trackManager.addDeviceToMixerAnalysis(trackId, analysis) == 1);

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));

    auto* loadedTrack = trackManager.getTrack(trackId);
    REQUIRE(loadedTrack != nullptr);
    REQUIRE(loadedTrack->chain.fxChainElements.size() == 1);
    REQUIRE(loadedTrack->chain.postFxChainElements.size() == 1);
    REQUIRE(loadedTrack->chain.mixerAnalysisElements.size() == 1);
    REQUIRE(getDevice(loadedTrack->chain.fxChainElements[0]).id == 1);
    REQUIRE(loadedTrack->chain.postFxChainElements[0].device.id == 1);
    REQUIRE(loadedTrack->chain.mixerAnalysisElements[0].device.id == 1);

    fx.name = "FX 2";
    post.name = "Post 2";
    analysis.name = "Spectrum";
    analysis.pluginId = "spectrumanalyzer";

    REQUIRE(trackManager.addDeviceToTrack(trackId, fx) == 2);
    REQUIRE(trackManager.addDeviceToPostFx(trackId, post) == 2);
    REQUIRE(trackManager.addDeviceToMixerAnalysis(trackId, analysis) == 2);
}

TEST_CASE("Post-FX parameter selections survive project roundtrip",
          "[project][serialization][devices]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto trackId = trackManager.createTrack("Post FX Params", TrackType::Media);

    DeviceInfo fx;
    fx.name = "FX";
    fx.pluginId = "fx";
    DeviceInfo post;
    post.name = "Post";
    post.pluginId = "post";

    const auto fxId = trackManager.addDeviceToTrack(trackId, fx);
    const auto postId = trackManager.addDeviceToPostFx(trackId, post);
    REQUIRE(fxId == 1);
    REQUIRE(postId == 1);

    const auto fxPath = ChainNodePath::topLevelDevice(trackId, fxId);
    const auto postPath = ChainNodePath::postFxDevice(trackId, postId);
    trackManager.setDeviceVisibleParameters(fxPath, {1, 2});
    trackManager.setDeviceMiniMixerParameters(fxPath, {3});
    trackManager.setDeviceAiSoundDesignerParameters(fxPath, {8, 9});
    trackManager.setDeviceAiSoundDesignerPrompt(fxPath, "Keep the low end mono.");
    trackManager.setDeviceVisibleParameters(postPath, {4, 5});
    trackManager.setDeviceMiniMixerParameters(postPath, {6, 7});
    trackManager.setDeviceAiSoundDesignerParameters(postPath, {10, 11});
    trackManager.setDeviceAiSoundDesignerPrompt(postPath, "Prefer subtle modulation.");

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));

    auto* loadedFx = trackManager.getDeviceInChainByPath(fxPath);
    auto* loadedPost = trackManager.getDeviceInChainByPath(postPath);
    REQUIRE(loadedFx != nullptr);
    REQUIRE(loadedPost != nullptr);
    REQUIRE(loadedFx->visibleParameters == std::vector<int>{1, 2});
    REQUIRE(loadedFx->miniMixerParameters == std::vector<int>{3});
    REQUIRE(loadedFx->aiSoundDesignerParameters == std::vector<int>{8, 9});
    REQUIRE(loadedFx->aiSoundDesignerPrompt == "Keep the low end mono.");
    REQUIRE(loadedPost->visibleParameters == std::vector<int>{4, 5});
    REQUIRE(loadedPost->miniMixerParameters == std::vector<int>{6, 7});
    REQUIRE(loadedPost->aiSoundDesignerParameters == std::vector<int>{10, 11});
    REQUIRE(loadedPost->aiSoundDesignerPrompt == "Prefer subtle modulation.");
}

TEST_CASE("Mixer analysis plugin state survives project roundtrip",
          "[project][serialization][devices][pluginState]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto& projectManager = ProjectManager::getInstance();
    auto firstTrackId = trackManager.createTrack("First", TrackType::Media);
    auto secondTrackId = trackManager.createTrack("Second", TrackType::Media);

    DeviceInfo firstScope;
    firstScope.name = "Oscilloscope";
    firstScope.pluginId = "oscilloscope";
    firstScope.format = PluginFormat::Internal;
    firstScope.deviceType = DeviceType::Analysis;
    firstScope.pluginState = "<PLUGIN type=\"oscilloscope\" traceColour=\"1\"/>";

    DeviceInfo secondScope = firstScope;
    secondScope.pluginState = "<PLUGIN type=\"oscilloscope\" traceColour=\"5\"/>";

    REQUIRE(trackManager.addDeviceToMixerAnalysis(firstTrackId, firstScope) != INVALID_DEVICE_ID);
    REQUIRE(trackManager.addDeviceToMixerAnalysis(secondTrackId, secondScope) != INVALID_DEVICE_ID);

    auto tempFile = fixture.createTempProjectFile(".mgd");
    auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
    REQUIRE(projectManager.saveProjectAs(tempFile));

    trackManager.clearAllTracks();
    REQUIRE(projectManager.loadProject(actualFile));

    auto* firstTrack = trackManager.getTrack(firstTrackId);
    auto* secondTrack = trackManager.getTrack(secondTrackId);
    REQUIRE(firstTrack != nullptr);
    REQUIRE(secondTrack != nullptr);
    REQUIRE(firstTrack->chain.mixerAnalysisElements.size() == 1);
    REQUIRE(secondTrack->chain.mixerAnalysisElements.size() == 1);
    REQUIRE(firstTrack->chain.mixerAnalysisElements[0].device.pluginState ==
            juce::String("<PLUGIN type=\"oscilloscope\" traceColour=\"1\"/>"));
    REQUIRE(secondTrack->chain.mixerAnalysisElements[0].device.pluginState ==
            juce::String("<PLUGIN type=\"oscilloscope\" traceColour=\"5\"/>"));
}

TEST_CASE("Master mixer analysis plugin state survives project roundtrip",
          "[project][serialization][master][pluginState]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto& projectManager = ProjectManager::getInstance();

    DeviceInfo scope;
    scope.name = "Oscilloscope";
    scope.pluginId = "oscilloscope";
    scope.format = PluginFormat::Internal;
    scope.deviceType = DeviceType::Analysis;
    scope.pluginState = "<PLUGIN type=\"oscilloscope\" traceColour=\"3\"/>";

    REQUIRE(trackManager.addDeviceToMixerAnalysis(MASTER_TRACK_ID, scope) != INVALID_DEVICE_ID);

    auto tempFile = fixture.createTempProjectFile(".mgd");
    auto actualFile = ProjectTestFixture::wrappedPath(tempFile);
    REQUIRE(projectManager.saveProjectAs(tempFile));

    trackManager.clearAllTracks();
    REQUIRE(projectManager.loadProject(actualFile));

    auto* masterTrack = trackManager.getTrack(MASTER_TRACK_ID);
    REQUIRE(masterTrack != nullptr);
    REQUIRE(masterTrack->chain.mixerAnalysisElements.size() == 1);
    REQUIRE(masterTrack->chain.mixerAnalysisElements[0].device.pluginState ==
            juce::String("<PLUGIN type=\"oscilloscope\" traceColour=\"3\"/>"));

    auto childTrackId = trackManager.createTrack("Later Track", TrackType::Media);
    DeviceInfo siblingScope = scope;
    siblingScope.pluginState = "<PLUGIN type=\"oscilloscope\" traceColour=\"6\"/>";
    REQUIRE(trackManager.addDeviceToMixerAnalysis(childTrackId, siblingScope) == 2);
}

TEST_CASE("Post-fx device params are not automation targets",
          "[project][serialization][automation]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto& automationManager = AutomationManager::getInstance();
    auto trackId = trackManager.createTrack("Automation Section IDs", TrackType::Media);

    DeviceInfo fx;
    fx.name = "FX";
    fx.pluginId = "fx";
    DeviceInfo post;
    post.name = "Post";
    post.pluginId = "post";

    auto fxId = trackManager.addDeviceToTrack(trackId, fx);
    auto postId = trackManager.addDeviceToPostFx(trackId, post);
    REQUIRE(fxId == 1);
    REQUIRE(postId == 1);

    juce::ignoreUnused(fxId);
    const auto postFxPath = ChainNodePath::postFxDevice(trackId, postId);
    const auto laneId = automationManager.createLane(ControlTarget::pluginParam(postFxPath, 0),
                                                     AutomationLaneType::Absolute);
    REQUIRE(laneId == INVALID_AUTOMATION_LANE_ID);

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));

    const auto& lanes = automationManager.getLanes();
    REQUIRE(lanes.empty());
}

TEST_CASE("ParameterInfo display metadata roundtrip", "[project][serialization][parameter]") {
    ProjectTestFixture fixture;

    auto& trackManager = TrackManager::getInstance();
    auto trackId = trackManager.createTrack("Parameter Track", TrackType::Media);

    ParameterInfo param;
    param.paramIndex = 12;
    param.stableId = "feedback-bank";
    param.name = "FB Bank";
    param.unit = "dB";
    param.minValue = -48.0f;
    param.maxValue = 12.0f;
    param.valueConvention = ParameterValueConvention::Normalized;
    param.defaultValue = 0.5f;
    param.currentValue = 0.25f;
    param.teMinValue = 0.0f;
    param.teMaxValue = 1.0f;
    param.scale = ParameterScale::Logarithmic;
    param.skewFactor = 0.75f;
    param.scaleAnchor = -6.0f;
    param.displayFormat = DisplayFormat::Decibels;
    param.modulatable = false;
    param.bipolarModulation = true;
    param.choices = {"Off", "Low", "High"};
    param.labelTicks = {{0.0f, "Off"}, {2.0f, "High"}};
    param.valueTable = {"Off", "A", "B", "C"};
    param.gateSlotIndex = 7;
    param.gateNegated = true;
    param.hidden = true;
    param.momentary = true;
    param.displayText = std::make_shared<ParameterInfo::DisplayTextProvider>();

    DeviceInfo device;
    device.id = 52;
    device.name = "Feedback";
    device.pluginId = "internal.feedback";
    device.format = PluginFormat::Internal;
    device.parameters.push_back(param);
    REQUIRE(trackManager.addDeviceToTrack(trackId, device) != INVALID_DEVICE_ID);

    ProjectInfo info;
    auto json = ProjectSerializer::serializeProject(info);

    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);
    auto* tracks = rootObj->getProperty("tracks").getArray();
    REQUIRE(tracks != nullptr);
    REQUIRE(tracks->size() == 1);
    auto* trackObj = tracks->getReference(0).getDynamicObject();
    REQUIRE(trackObj != nullptr);
    auto* elements = trackObj->getProperty("chainElements").getArray();
    REQUIRE(elements != nullptr);
    REQUIRE(elements->size() == 1);
    auto* elementObj = elements->getReference(0).getDynamicObject();
    REQUIRE(elementObj != nullptr);
    auto* deviceObj = elementObj->getProperty("device").getDynamicObject();
    REQUIRE(deviceObj != nullptr);
    auto* params = deviceObj->getProperty("parameters").getArray();
    REQUIRE(params != nullptr);
    REQUIRE(params->size() == 1);
    auto* paramObj = params->getReference(0).getDynamicObject();
    REQUIRE(paramObj != nullptr);
    REQUIRE(paramObj->hasProperty("stableId"));
    REQUIRE(paramObj->hasProperty("teMinValue"));
    REQUIRE(paramObj->hasProperty("teMaxValue"));
    REQUIRE(paramObj->hasProperty("valueConvention"));
    REQUIRE(paramObj->hasProperty("scaleAnchor"));
    REQUIRE(paramObj->hasProperty("displayFormat"));
    REQUIRE(paramObj->hasProperty("labelTicks"));
    REQUIRE(paramObj->hasProperty("valueTable"));
    REQUIRE(paramObj->hasProperty("gateSlotIndex"));
    REQUIRE(paramObj->hasProperty("gateNegated"));
    REQUIRE(paramObj->hasProperty("hidden"));
    REQUIRE(paramObj->hasProperty("momentary"));

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
    auto* loadedTrack = trackManager.getTrack(trackId);
    REQUIRE(loadedTrack != nullptr);
    REQUIRE(loadedTrack->chain.fxChainElements.size() == 1);
    REQUIRE(isDevice(loadedTrack->chain.fxChainElements[0]));
    const auto& loadedDevice = getDevice(loadedTrack->chain.fxChainElements[0]);
    REQUIRE(loadedDevice.parameters.size() == 1);
    const auto& loaded = loadedDevice.parameters[0];
    REQUIRE(loaded.paramIndex == 12);
    REQUIRE(loaded.stableId == "feedback-bank");
    REQUIRE(loaded.name == "FB Bank");
    REQUIRE(loaded.unit == "dB");
    REQUIRE(loaded.minValue == Approx(-48.0f));
    REQUIRE(loaded.maxValue == Approx(12.0f));
    REQUIRE(loaded.valueConvention == ParameterValueConvention::Normalized);
    REQUIRE(loaded.defaultValue == Approx(0.5f));
    REQUIRE(loaded.currentValue == Approx(0.25f));
    REQUIRE(loaded.teMinValue == Approx(0.0f));
    REQUIRE(loaded.teMaxValue == Approx(1.0f));
    REQUIRE(loaded.scale == ParameterScale::Logarithmic);
    REQUIRE(loaded.skewFactor == Approx(0.75f));
    REQUIRE(loaded.scaleAnchor == Approx(-6.0f));
    REQUIRE(loaded.displayFormat == DisplayFormat::Decibels);
    REQUIRE_FALSE(loaded.modulatable);
    REQUIRE(loaded.bipolarModulation);
    REQUIRE(loaded.choices.size() == 3);
    REQUIRE(loaded.choices[1] == "Low");
    REQUIRE(loaded.labelTicks.size() == 2);
    REQUIRE(loaded.labelTicks[1].first == Approx(2.0f));
    REQUIRE(loaded.labelTicks[1].second == "High");
    REQUIRE(loaded.valueTable.size() == 4);
    REQUIRE(loaded.valueTable[2] == "B");
    REQUIRE(loaded.gateSlotIndex == 7);
    REQUIRE(loaded.gateNegated);
    REQUIRE(loaded.hidden);
    REQUIRE(loaded.momentary);
    REQUIRE_FALSE(static_cast<bool>(loaded.displayText));
}

TEST_CASE("Parameter value conventions migrate at their owning device boundary",
          "[project][serialization][parameter][2623]") {
    DeviceInfo device;
    device.format = PluginFormat::VST3;
    device.parameters.emplace_back(2, "Cutoff", "Hz", 20.0f, 20000.0f, 0.5f);
    device.parameters.back().valueConvention = ParameterValueConvention::Normalized;

    auto json = ProjectSerializer::serializeDeviceInfo(device);
    auto* obj = json.getDynamicObject();
    REQUIRE(obj != nullptr);
    auto* params = obj->getProperty("parameters").getArray();
    REQUIRE(params != nullptr);
    REQUIRE(params->size() == 1);
    auto* parameter = params->getReference(0).getDynamicObject();
    REQUIRE(parameter != nullptr);

    SECTION("an explicit convention roundtrips") {
        DeviceInfo loaded;
        REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
        REQUIRE(loaded.parameters.size() == 1);
        CHECK(loaded.parameters[0].valueConvention == ParameterValueConvention::Normalized);
    }

    SECTION("legacy hosted values are inferred as normalized") {
        parameter->removeProperty("valueConvention");
        DeviceInfo loaded;
        REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
        REQUIRE(loaded.parameters.size() == 1);
        CHECK(loaded.parameters[0].valueConvention == ParameterValueConvention::Normalized);
    }

    SECTION("legacy internal values are inferred as real") {
        obj->setProperty("format", static_cast<int>(PluginFormat::Internal));
        parameter->removeProperty("valueConvention");
        DeviceInfo loaded;
        REQUIRE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
        REQUIRE(loaded.parameters.size() == 1);
        CHECK(loaded.parameters[0].valueConvention == ParameterValueConvention::Real);
    }

    SECTION("an unknown explicit convention is rejected") {
        parameter->setProperty("valueConvention", 99);
        DeviceInfo loaded;
        CHECK_FALSE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
    }

    SECTION("a malformed explicit convention is rejected") {
        parameter->setProperty("valueConvention", "normalized");
        DeviceInfo loaded;
        CHECK_FALSE(ProjectSerializer::deserializeDeviceInfo(json, loaded));
    }
}

TEST_CASE("Expressive MIDI events and stable ids roundtrip", "[project][serialization][midi]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("MIDI", TrackType::Media);

    ClipInfo clip;
    clip.id = 51;
    clip.trackId = trackId;
    clip.name = "Curves";
    clip.setMidiContent();
    clip.setPlacementBeats(0.0, 4.0);

    MidiNote keyswitch;
    keyswitch.id = 1;
    keyswitch.noteNumber = 36;
    keyswitch.velocity = 100;
    keyswitch.startBeat = 0.0;
    keyswitch.lengthBeats = 0.25;
    keyswitch.keyswitch = true;
    keyswitch.muted = true;
    clip.midiNotes.push_back(keyswitch);

    MidiCCData cc;
    cc.controller = 74;
    cc.value = 96;
    cc.beatPosition = 1.5;
    cc.curveType = MidiCurveType::Bezier;
    cc.tension = 0.25;
    cc.inHandle = {-0.25, -0.1, false};
    cc.outHandle = {0.5, 0.2, false};
    cc.id = 2;
    clip.midiCCData.push_back(cc);

    MidiPitchBendData pb;
    pb.value = 9000;
    pb.beatPosition = 2.0;
    pb.curveType = MidiCurveType::Linear;
    pb.tension = -0.5;
    pb.inHandle = {-0.1, 0.3, true};
    pb.outHandle = {0.4, -0.2, false};
    pb.id = 3;
    clip.midiPitchBendData.push_back(pb);

    clip.midiChannelPressureData.push_back({80, 2.5, 4});
    clip.midiPolyAftertouchData.push_back({60, 70, 3.0, 5});
    clip.midiProgramChangeData.push_back({12, 1, 3, 3.5, 6});
    clip.midiProgramChangeData.push_back({7, -1, -1, 0.0, 7});
    clip.midi().nextEventId = 8;

    ClipManager::getInstance().restoreClip(clip);

    ProjectInfo info;
    info.tempo = 120.0;
    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loadedInfo;
    REQUIRE(ProjectSerializer::deserializeProject(json, loadedInfo));
    auto* loaded = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(loaded != nullptr);
    REQUIRE(loaded->midiNotes.size() == 1);
    REQUIRE(loaded->midiNotes[0].id == 1);
    REQUIRE(loaded->midiNotes[0].keyswitch);
    REQUIRE(loaded->midiNotes[0].muted);
    REQUIRE(loaded->midiCCData.size() == 1);
    REQUIRE(loaded->midiCCData[0].id == 2);
    REQUIRE(loaded->midiCCData[0].curveType == MidiCurveType::Bezier);
    REQUIRE(loaded->midiCCData[0].tension == Approx(0.25));
    REQUIRE(loaded->midiCCData[0].inHandle.dx == Approx(-0.25));
    REQUIRE(loaded->midiCCData[0].inHandle.dy == Approx(-0.1));
    REQUIRE_FALSE(loaded->midiCCData[0].inHandle.linked);
    REQUIRE(loaded->midiCCData[0].outHandle.dx == Approx(0.5));
    REQUIRE(loaded->midiCCData[0].outHandle.dy == Approx(0.2));
    REQUIRE_FALSE(loaded->midiCCData[0].outHandle.linked);

    REQUIRE(loaded->midiPitchBendData.size() == 1);
    REQUIRE(loaded->midiPitchBendData[0].id == 3);
    REQUIRE(loaded->midiPitchBendData[0].curveType == MidiCurveType::Linear);
    REQUIRE(loaded->midiPitchBendData[0].tension == Approx(-0.5));
    REQUIRE(loaded->midiPitchBendData[0].inHandle.dx == Approx(-0.1));
    REQUIRE(loaded->midiPitchBendData[0].inHandle.dy == Approx(0.3));
    REQUIRE(loaded->midiPitchBendData[0].inHandle.linked);
    REQUIRE(loaded->midiPitchBendData[0].outHandle.dx == Approx(0.4));
    REQUIRE(loaded->midiPitchBendData[0].outHandle.dy == Approx(-0.2));
    REQUIRE_FALSE(loaded->midiPitchBendData[0].outHandle.linked);
    REQUIRE(loaded->midiChannelPressureData == std::vector<MidiChannelPressureData>{{80, 2.5, 4}});
    REQUIRE(loaded->midiPolyAftertouchData ==
            std::vector<MidiPolyAftertouchData>{{60, 70, 3.0, 5}});
    REQUIRE(loaded->midiProgramChangeData ==
            std::vector<MidiProgramChangeData>{{12, 1, 3, 3.5, 6}, {7, -1, -1, 0.0, 7}});
    REQUIRE(loaded->midi().nextEventId == 8);
}

TEST_CASE("A MIDI take keeps its program changes through a save",
          "[project][serialization][3412]") {
    ClipInfo clip;
    clip.id = 4;
    clip.trackId = 1;
    clip.setMidiContent();
    clip.setPlacementBeats(0.0, 4.0);

    MidiTake first;
    first.programChanges.push_back({3, 0, -1, 1.0, 1});
    MidiTake second;
    clip.midi().takes = {first, second};
    clip.midi().currentTakeIndex = 1;

    ClipInfo loaded;
    const bool decoded =
        ProjectSerializer::deserializeClipInfo(ProjectSerializer::serializeClipInfo(clip), loaded);
    INFO(ProjectSerializer::getLastError());
    REQUIRE(decoded);
    REQUIRE(loaded.midi().takes.size() == 2);
    CHECK(loaded.midi().takes[0].programChanges == first.programChanges);
    CHECK(loaded.midi().takes[1].programChanges.empty());
}

TEST_CASE("A rack's MIDI source keeps its note range through a roundtrip",
          "[project][serialization][rack][3757]") {
    RackInfo rack;
    rack.id = 4;
    rack.name = "Rack";
    rack.sidechain.type = SidechainConfig::Type::MIDI;
    rack.sidechain.sourceTrackId = 7;
    rack.sidechain.noteLow = 36;
    rack.sidechain.noteHigh = 40;

    RackInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack), loaded));
    CHECK(loaded.sidechain == rack.sidechain);
}

TEST_CASE("RackInfo panel UI state roundtrip", "[project][serialization][rack][ui_state]") {
    RackInfo rack;
    rack.id = 7;
    rack.name = "Panel Rack";
    rack.expanded = false;
    rack.modPanelOpen = true;
    rack.paramPanelOpen = true;

    ChainInfo chain;
    chain.id = 8;
    chain.name = "Chain 1";
    rack.chains.push_back(std::move(chain));

    auto json = ProjectSerializer::serializeRackInfo(rack);

    RackInfo loaded;
    REQUIRE(ProjectSerializer::deserializeRackInfo(json, loaded));

    REQUIRE(loaded.id == rack.id);
    REQUIRE(loaded.name == rack.name);
    REQUIRE(loaded.expanded == false);
    REQUIRE(loaded.modPanelOpen == true);
    REQUIRE(loaded.paramPanelOpen == true);
    REQUIRE(loaded.chains.size() == 1);
}

TEST_CASE("A rack's chain selector and chain zones roundtrip",
          "[project][serialization][rack][1808]") {
    RackInfo rack;
    rack.id = 7;
    rack.chainSelector = 42.5f;

    ChainInfo chain;
    chain.id = 8;
    chain.zones.keyLow = 36;
    chain.zones.keyHigh = 59;
    chain.zones.keyFadeHigh = 4;
    chain.zones.velocityLow = 64;
    chain.zones.selectorLow = 20;
    chain.zones.selectorHigh = 90;
    chain.zones.selectorFadeLow = 10;
    chain.zones.selectorFadeHigh = 5;
    rack.chains.push_back(chain);

    RackInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack), loaded));
    CHECK(loaded.chainSelector == 42.5f);
    REQUIRE(loaded.chains.size() == 1);
    CHECK(loaded.chains[0].zones == chain.zones);
}

TEST_CASE("A rack's variations and how they take turns roundtrip",
          "[project][serialization][rack][3915]") {
    RackInfo rack;
    rack.id = 7;
    for (const int id : {8, 9}) {
        ChainInfo chain;
        chain.id = id;
        rack.chains.push_back(chain);
    }

    // A rack without variations is saved as it was before there were any.
    const auto plain = ProjectSerializer::serializeRackInfo(rack);
    for (const auto* property : {"variationOrder", "cutRepeats", "variationKeys", "variationKey"})
        CHECK_FALSE(plain.hasProperty(property));
    CHECK_FALSE(plain["chains"][0].hasProperty("variation"));
    RackInfo loaded;
    REQUIRE(ProjectSerializer::deserializeRackInfo(plain, loaded));
    CHECK_FALSE(loaded.playsVariations());
    CHECK(loaded.variationOrder == VariationOrder::Forward);
    CHECK_FALSE(loaded.cutRepeats);
    CHECK_FALSE(loaded.variationKeys);

    rack.variationOrder = VariationOrder::Random;
    rack.cutRepeats = true;
    rack.variationKeys = true;
    rack.variationKey = 24;
    rack.chains[1].variation = 3;
    const auto json = ProjectSerializer::serializeRackInfo(rack);
    REQUIRE(ProjectSerializer::deserializeRackInfo(json, loaded));
    CHECK(loaded.variationOrder == VariationOrder::Random);
    CHECK(loaded.cutRepeats);
    CHECK(loaded.variationKeys);
    CHECK(loaded.variationKey == 24);
    REQUIRE(loaded.chains.size() == 2);
    CHECK(loaded.chains[0].variation == 0);
    CHECK(loaded.chains[1].variation == 3);

    json["chains"][1].getDynamicObject()->setProperty("variation", 900);
    json.getDynamicObject()->setProperty("variationOrder", "sideways");
    REQUIRE(ProjectSerializer::deserializeRackInfo(json, loaded));
    CHECK(loaded.chains[1].variation == ChainInfo::kMaxVariation);
    CHECK(loaded.variationOrder == VariationOrder::Forward);
}

TEST_CASE("Saved round-robin chains load as variations", "[project][serialization][rack][3915]") {
    RackInfo rack;
    rack.id = 7;
    for (const int id : {8, 9}) {
        ChainInfo chain;
        chain.id = id;
        chain.zones.keyHigh = 100;
        rack.chains.push_back(chain);
    }
    const auto json = ProjectSerializer::serializeRackInfo(rack);
    for (int i = 0; i < 2; ++i)
        json["chains"][i]["zones"].getDynamicObject()->setProperty("roundRobin", true);
    RackInfo loaded;
    REQUIRE(ProjectSerializer::deserializeRackInfo(json, loaded));
    CHECK(loaded.chains[0].variation == 1);
    CHECK(loaded.chains[1].variation == 2);
    CHECK_FALSE(loaded.chains[0].zones.roundRobin);
}

TEST_CASE("A pad's choke group roundtrips and is clamped on load",
          "[project][serialization][rack][3534]") {
    RackInfo rack;
    rack.id = 7;
    ChainInfo pad;
    pad.id = 8;
    pad.chokeGroup = 3;
    rack.chains.push_back(pad);
    ChainInfo open;
    open.id = 9;
    rack.chains.push_back(open);

    const auto json = ProjectSerializer::serializeRackInfo(rack);
    CHECK_FALSE(json["chains"][1].getDynamicObject()->hasProperty("chokeGroup"));
    RackInfo loaded;
    REQUIRE(ProjectSerializer::deserializeRackInfo(json, loaded));
    REQUIRE(loaded.chains.size() == 2);
    CHECK(loaded.chains[0].chokeGroup == 3);
    CHECK(loaded.chains[1].chokeGroup == 0);

    json["chains"][0].getDynamicObject()->setProperty("chokeGroup", 99);
    REQUIRE(ProjectSerializer::deserializeRackInfo(json, loaded));
    CHECK(loaded.chains[0].chokeGroup == ChainInfo::kMaxChokeGroup);
}

TEST_CASE("A chain's note delay roundtrips and is clamped on load",
          "[project][serialization][rack][3578]") {
    RackInfo rack;
    rack.id = 7;
    ChainInfo chain;
    chain.id = 8;
    chain.noteDelay.mode = ChainNoteDelay::Mode::Synced;
    chain.noteDelay.ms = 25.0;
    chain.noteDelay.noteValue = 6;
    rack.chains.push_back(chain);

    RackInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack), loaded));
    REQUIRE(loaded.chains.size() == 1);
    CHECK(loaded.chains[0].noteDelay == chain.noteDelay);

    auto json = ProjectSerializer::serializeRackInfo(rack);
    auto chainJson = json["chains"][0];
    chainJson["noteDelay"].getDynamicObject()->setProperty("ms", 1.0e9);
    chainJson["noteDelay"].getDynamicObject()->setProperty("noteValue", 99);
    REQUIRE(ProjectSerializer::deserializeRackInfo(json, loaded));
    CHECK(loaded.chains[0].noteDelay.ms == ChainNoteDelay::kMaxMs);
    CHECK(loaded.chains[0].noteDelay.noteValue ==
          static_cast<int>(ChainNoteDelay::kNoteValues.size()) - 1);

    RackInfo plain;
    plain.chains.push_back(ChainInfo{});
    const auto plainJson = ProjectSerializer::serializeRackInfo(plain);
    CHECK_FALSE(plainJson["chains"][0].hasProperty("noteDelay"));
}

TEST_CASE("Links to a chain's volume and pan roundtrip", "[project][serialization][rack][3533]") {
    RackInfo rack;
    rack.id = 7;
    ChainInfo chain;
    chain.id = 8;
    rack.chains.push_back(chain);
    rack.mods = createDefaultMods(1);
    const auto chainPath = ChainNodePath::chain(1, 7, 8);
    rack.macros[0].links.push_back(
        MacroLink{ControlTarget::rackChainVolume(chainPath), -0.5f, false});
    rack.mods[0].links.push_back({ControlTarget::rackChainPan(chainPath), 0.25f});

    RackInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack), loaded));
    REQUIRE(loaded.macros[0].links.size() == 1);
    CHECK(loaded.macros[0].links[0].target == ControlTarget::rackChainVolume(chainPath));
    CHECK(loaded.macros[0].links[0].amount == -0.5f);
    REQUIRE(loaded.mods.size() == 1);
    REQUIRE(loaded.mods[0].links.size() == 1);
    CHECK(loaded.mods[0].links[0].target == ControlTarget::rackChainPan(chainPath));
    CHECK(loaded.mods[0].links[0].amount == 0.25f);
}

TEST_CASE("A modifier's start delay roundtrips and is clamped on load",
          "[project][serialization][3531]") {
    ModInfo mod(0);
    mod.startDelay.mode = ChainNoteDelay::Mode::Synced;
    mod.startDelay.ms = 12.0;
    mod.startDelay.noteValue = 9;

    ModInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeModInfo(ProjectSerializer::serializeModInfo(mod), loaded));
    CHECK(loaded.startDelay == mod.startDelay);

    auto json = ProjectSerializer::serializeModInfo(mod);
    json["startDelay"].getDynamicObject()->setProperty("ms", -5.0);
    json["startDelay"].getDynamicObject()->setProperty("noteValue", 99);
    REQUIRE(ProjectSerializer::deserializeModInfo(json, loaded));
    CHECK(loaded.startDelay.ms == 0.0);
    CHECK(loaded.startDelay.noteValue == static_cast<int>(ChainNoteDelay::kNoteValues.size()) - 1);

    CHECK_FALSE(ProjectSerializer::serializeModInfo(ModInfo(0)).hasProperty("startDelay"));
}

TEST_CASE("A modifier's velocity depth and curve roundtrip and are clamped on load",
          "[project][serialization][3532]") {
    ModInfo mod(0);
    mod.velocityDepth = 0.75f;
    mod.velocityCurve = -0.25f;

    ModInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeModInfo(ProjectSerializer::serializeModInfo(mod), loaded));
    CHECK(loaded.velocityDepth == 0.75f);
    CHECK(loaded.velocityCurve == -0.25f);

    auto json = ProjectSerializer::serializeModInfo(mod);
    json.getDynamicObject()->setProperty("velocityDepth", 3.0);
    json.getDynamicObject()->setProperty("velocityCurve", -2.0);
    REQUIRE(ProjectSerializer::deserializeModInfo(json, loaded));
    CHECK(loaded.velocityDepth == 1.0f);
    CHECK(loaded.velocityCurve == -0.5f);

    const auto plain = ProjectSerializer::serializeModInfo(ModInfo(0));
    CHECK_FALSE(plain.hasProperty("velocityDepth"));
    CHECK_FALSE(plain.hasProperty("velocityCurve"));
}

TEST_CASE("A multiband rack's crossovers roundtrip and repair", "[project][serialization][rack]") {
    RackInfo rack;
    rack.id = 3;
    rack.multiband = true;
    rack.crossovers = {{180.0f, CrossoverSlope::Db12}, {3200.0f, CrossoverSlope::Db48}};
    for (ChainId id : {1, 2, 3}) {
        ChainInfo chain;
        chain.id = id;
        rack.chains.push_back(std::move(chain));
    }

    RackInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack), loaded));
    CHECK(loaded.multiband);
    CHECK(loaded.crossovers == rack.crossovers);

    SECTION("a stored rack missing a crossover gets one by splitting the top band") {
        rack.crossovers.pop_back();
        RackInfo repaired;
        REQUIRE(ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack),
                                                       repaired));
        REQUIRE(repaired.crossovers.size() == 2);
        CHECK(repaired.crossovers[1].frequencyHz > 180.0f);
    }
}

TEST_CASE("Delta solo state roundtrips and defaults off for older projects",
          "[project][serialization][delta_solo]") {
    DeviceInfo device;
    device.id = 11;
    device.name = "Delta Effect";
    device.deltaSolo = true;

    auto deviceJson = ProjectSerializer::serializeDeviceInfo(device);
    DeviceInfo loadedDevice;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(deviceJson, loadedDevice));
    CHECK(loadedDevice.deltaSolo);

    deviceJson.getDynamicObject()->removeProperty("deltaSolo");
    DeviceInfo legacyDevice;
    legacyDevice.deltaSolo = false;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(deviceJson, legacyDevice));
    CHECK_FALSE(legacyDevice.deltaSolo);

    RackInfo rack;
    rack.id = 12;
    rack.name = "Delta Rack";
    rack.deltaSolo = true;

    auto rackJson = ProjectSerializer::serializeRackInfo(rack);
    RackInfo loadedRack;
    REQUIRE(ProjectSerializer::deserializeRackInfo(rackJson, loadedRack));
    CHECK(loadedRack.deltaSolo);

    rackJson.getDynamicObject()->removeProperty("deltaSolo");
    RackInfo legacyRack;
    legacyRack.deltaSolo = false;
    REQUIRE(ProjectSerializer::deserializeRackInfo(rackJson, legacyRack));
    CHECK_FALSE(legacyRack.deltaSolo);
}

TEST_CASE("Saved automation targets keep the flag that makes a track path valid",
          "[serialization][automation]") {
    // The project writer previously omitted isTrackLevel, so every saved
    // TrackVolume/TrackPan/SendLevel target reloaded as a path carrying a track
    // id but addressing no node.
    auto& tracks = TrackManager::getInstance();
    auto& automation = AutomationManager::getInstance();
    automation.clearAll();
    tracks.clearAllTracks();

    const auto trackId = tracks.createTrack("Bass", TrackType::Media);

    AutomationTarget target;
    target.kind = ControlTarget::Kind::TrackVolume;
    target.devicePath = ChainNodePath::trackLevel(trackId);
    REQUIRE(automation.createLane(target, AutomationLaneType::Absolute) !=
            INVALID_AUTOMATION_LANE_ID);

    const auto json = ProjectSerializer::serializeAutomation();
    const auto* lanes = json["lanes"].getArray();
    REQUIRE(lanes != nullptr);
    REQUIRE(lanes->size() == 1);

    const auto devicePath = lanes->getReference(0)["target"]["devicePath"];
    REQUIRE(devicePath.isObject());
    CHECK(static_cast<bool>(devicePath["isTrackLevel"]));

    // What was written must parse back to the path that was saved.
    ChainNodePath reloaded;
    REQUIRE(fromVar(devicePath, reloaded));
    CHECK(reloaded == ChainNodePath::trackLevel(trackId));
    CHECK(reloaded.isValid());

    automation.clearAll();
    tracks.clearAllTracks();
}

TEST_CASE("A hardware insert's send and return roundtrip", "[project][serialization][insert]") {
    // What an insert is has to survive a save (#2245). The engine compiles a
    // send op and a return op from the model, and the model is what a project
    // writes down.
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("Outboard", TrackType::Media);

    DeviceInfo device;
    device.id = 1;
    device.name = "External FX";
    device.pluginId = "insert";
    device.deviceType = DeviceType::Effect;
    device.insert.sendType = InsertConfig::Endpoint::Audio;
    device.insert.returnType = InsertConfig::Endpoint::Audio;
    device.insert.sendDevice = "Out 3-4";
    device.insert.returnDevice = "In 3-4";

    // Negative on purpose. An interface reports its own buffering and knows
    // nothing about the converter and the cable past it, so a person with a
    // loopback corrects in both directions and a field that clamped would lose
    // half of what they measured.
    device.insert.manualAdjustMs = -2.5;

    TrackManager::getInstance().addDeviceToTrack(trackId, device);

    ProjectInfo info;
    info.name = "Inserts";
    info.tempo = 120.0;

    auto json = ProjectSerializer::serializeProject(info);

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));

    const auto* track = TrackManager::getInstance().getTrack(trackId);
    REQUIRE(track != nullptr);
    REQUIRE(track->chain.fxChainElements.size() == 1);
    REQUIRE(magda::isDevice(track->chain.fxChainElements.front()));

    const auto& restored = magda::getDevice(track->chain.fxChainElements.front()).insert;
    CHECK(restored.sendType == InsertConfig::Endpoint::Audio);
    CHECK(restored.returnType == InsertConfig::Endpoint::Audio);
    CHECK(restored.sendDevice == "Out 3-4");
    CHECK(restored.returnDevice == "In 3-4");
    CHECK(restored.manualAdjustMs == Approx(-2.5));
    CHECK(restored.isActive());
}

TEST_CASE("An insert's channel, CC port and CC knobs roundtrip, routed or not",
          "[project][serialization][insert][3164]") {
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("Outboard", TrackType::Media);

    // Nothing routed yet: the knobs are still the insert's.
    DeviceInfo device;
    device.id = 1;
    device.name = "External FX";
    device.pluginId = "insert";
    device.deviceType = DeviceType::Effect;
    device.format = PluginFormat::Internal;
    device.insert.midiChannel = 3;
    device.insert.ccDevice = "Analog Heat";
    const int drive = insert_cc::addKnob(device);
    const int removed = insert_cc::addKnob(device);
    insert_cc::removeKnob(device, removed);
    insert_cc::setKnobCc(device, drive, 9);
    device.parameters.front().currentValue = 72.0f;
    TrackManager::getInstance().addDeviceToTrack(trackId, device);

    ProjectInfo info;
    info.name = "CC knobs";
    info.tempo = 120.0;
    auto json = ProjectSerializer::serializeProject(info);
    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));

    const auto* track = TrackManager::getInstance().getTrack(trackId);
    REQUIRE(track != nullptr);
    REQUIRE(track->chain.fxChainElements.size() == 1);
    const auto& restored = magda::getDevice(track->chain.fxChainElements.front());
    CHECK(restored.insert.midiChannel == 3);
    CHECK(restored.insert.ccDevice == "Analog Heat");
    REQUIRE(restored.insert.ccSlots.size() == 1);
    CHECK(restored.insert.ccSlots.front().paramIndex == drive);
    CHECK(restored.insert.ccSlots.front().ccNumber == 9);
    CHECK(restored.insert.nextCcParamIndex == removed + 1);
    const auto* param = restored.findParameterByIndex(drive);
    REQUIRE(param != nullptr);
    CHECK(param->name == "CC 9");
    CHECK(param->currentValue == Approx(72.0f));
}

TEST_CASE("A device that is not an insert writes no insert block",
          "[project][serialization][insert]") {
    // The mirror, and it is what keeps the field from costing every project in
    // the corpus a block it has no use for: an insert is the only device that
    // has one, and isActive() is what says so without anything having to know a
    // plugin id.
    ProjectTestFixture fixture;

    auto trackId = TrackManager::getInstance().createTrack("Ordinary", TrackType::Media);

    DeviceInfo device;
    device.id = 1;
    device.name = "Reverb";
    device.deviceType = DeviceType::Effect;
    TrackManager::getInstance().addDeviceToTrack(trackId, device);

    ProjectInfo info;
    info.name = "No Inserts";
    info.tempo = 120.0;

    auto json = ProjectSerializer::serializeProject(info);
    auto* rootObj = json.getDynamicObject();
    REQUIRE(rootObj != nullptr);

    auto* tracks = rootObj->getProperty("tracks").getArray();
    REQUIRE(tracks != nullptr);
    REQUIRE_FALSE(tracks->isEmpty());

    auto* trackObj = tracks->getReference(0).getDynamicObject();
    REQUIRE(trackObj != nullptr);
    auto* elements = trackObj->getProperty("chainElements").getArray();
    REQUIRE(elements != nullptr);
    REQUIRE_FALSE(elements->isEmpty());

    auto* deviceObj =
        elements->getReference(0).getDynamicObject()->getProperty("device").getDynamicObject();
    REQUIRE(deviceObj != nullptr);
    CHECK_FALSE(deviceObj->hasProperty("insert"));

    // And a project with no block loads as a device that is not an insert,
    // which is every project saved before this existed.
    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));

    const auto* track = TrackManager::getInstance().getTrack(trackId);
    REQUIRE(track != nullptr);
    REQUIRE(track->chain.fxChainElements.size() == 1);
    CHECK_FALSE(magda::getDevice(track->chain.fxChainElements.front()).insert.isActive());
}

TEST_CASE("A hosted device saves only the values something addresses", "[project][serialization]") {
    ProjectTestFixture fixture;
    auto& tracks = TrackManager::getInstance();

    // As an older project loads: every slot the plugin has, beside its chunk.
    DeviceInfo plugin;
    plugin.name = "Plugin";
    plugin.pluginId = "com.example.plugin";
    plugin.format = PluginFormat::VST3;
    for (int slot = 2; slot < 6; ++slot)
        plugin.parameters.emplace_back(slot, "P" + juce::String(slot), "", 0.0f, 1.0f, 0.5f);

    const auto trackId = tracks.createTrack("Synth", TrackType::Media);
    const auto deviceId = tracks.addDeviceToTrack(trackId, plugin);
    REQUIRE(deviceId != INVALID_DEVICE_ID);

    const auto path = chain_walk::deviceIn(ChainNodePath::trackLevel(trackId), deviceId);
    AutomationManager::getInstance().createLane(ControlTarget::pluginParam(path, 3),
                                                AutomationLaneType::Absolute);

    const auto json = ProjectSerializer::serializeProject(ProjectInfo{});

    const juce::var* savedDevice = nullptr;
    for (const auto& track : *json["tracks"].getArray())
        if (static_cast<int>(track["id"]) == trackId)
            savedDevice = &track["chainElements"].getArray()->getReference(0)["device"];
    REQUIRE(savedDevice != nullptr);

    DeviceInfo restored;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(*savedDevice, restored));
    REQUIRE(restored.parameters.size() == 1);
    CHECK(restored.parameters[0].paramIndex == 3);
    CHECK(restored.parameters[0].currentValue == Catch::Approx(0.5f));

    // The save writes a copy; the open project keeps what it holds.
    const auto* live = tracks.getDeviceInChainByPath(path);
    REQUIRE(live != nullptr);
    CHECK(live->parameters.size() == 4);
}

TEST_CASE("Session scene identity and metadata roundtrip through native projects",
          "[project][serialization][session][2835]") {
    ProjectTestFixture fixture;
    ProjectInfo info;
    info.name = "Scene metadata";
    info.scenes = {{41, "Intro", 0xFF123456}, {77, "Drop", 0xFFABCDEF}};
    info.nextSceneId = 91;

    ProjectInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeProject(ProjectSerializer::serializeProject(info), loaded));
    REQUIRE(loaded.scenes == info.scenes);
    REQUIRE(loaded.nextSceneId == 91);
}

TEST_CASE("Legacy unassigned Session clips migrate into deterministic durable slots",
          "[project][serialization][session][migration][2835]") {
    ProjectTestFixture fixture;
    const auto trackId = TrackManager::getInstance().createTrack("Legacy", TrackType::Media);
    const auto first =
        ClipManager::getInstance().createMidiClipBeats(trackId, 0.0, 8.0, ClipView::Session);
    const auto second =
        ClipManager::getInstance().createMidiClipBeats(trackId, 0.0, 8.0, ClipView::Session);
    REQUIRE(first != INVALID_CLIP_ID);
    REQUIRE(second != INVALID_CLIP_ID);

    auto json = ProjectSerializer::serializeProject(ProjectInfo{});
    auto* project = json["project"].getDynamicObject();
    REQUIRE(project != nullptr);
    project->removeProperty("scenes");
    project->removeProperty("nextSceneId");

    ProjectInfo loaded;
    REQUIRE(ProjectSerializer::deserializeProject(json, loaded));
    REQUIRE(loaded.scenes.size() == kDefaultSessionSceneCount);
    REQUIRE(ClipManager::getInstance().getClip(first)->sceneIndex == 0);
    REQUIRE(ClipManager::getInstance().getClip(second)->sceneIndex == 1);
}

TEST_CASE("A track's MIDI channels and MIDI Out to a track survive a save",
          "[project][tracks][2209]") {
    TrackInfo track;
    track.id = 4;
    track.type = TrackType::Media;
    track.midiOutputDevice = "track:9";
    track.midiInputChannel = 2;
    track.midiOutputChannel = 10;

    TrackInfo loaded;
    REQUIRE(ProjectSerializer::deserializeTrackInfo(ProjectSerializer::serializeTrackInfo(track),
                                                    loaded));
    CHECK(loaded.midiOutputDevice == "track:9");
    CHECK(loaded.midiInputChannel == 2);
    CHECK(loaded.midiOutputChannel == 10);

    // An older project has neither key: any channel in, as it is out.
    TrackInfo plain;
    plain.type = TrackType::Media;
    TrackInfo plainLoaded;
    REQUIRE(ProjectSerializer::deserializeTrackInfo(ProjectSerializer::serializeTrackInfo(plain),
                                                    plainLoaded));
    CHECK(plainLoaded.midiInputChannel == 0);
    CHECK(plainLoaded.midiOutputChannel == 0);
}

TEST_CASE("The preset names a device and a track show survive a roundtrip",
          "[project][serialization][presets]") {
    DeviceInfo device;
    device.name = "Poly Synth";
    device.presetName = "Bass/808";
    DeviceInfo loadedDevice;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(device),
                                                     loadedDevice));
    CHECK(loadedDevice.presetName == "Bass/808");

    TrackInfo track;
    track.type = TrackType::Media;
    track.chainPresetName = "Vocal Chain";
    TrackInfo loadedTrack;
    REQUIRE(ProjectSerializer::deserializeTrackInfo(ProjectSerializer::serializeTrackInfo(track),
                                                    loadedTrack));
    CHECK(loadedTrack.chainPresetName == "Vocal Chain");

    RackInfo rack;
    rack.name = "Layers";
    rack.presetName = "Drums/Kick Stack";
    RackInfo loadedRack;
    REQUIRE(ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack),
                                                   loadedRack));
    CHECK(loadedRack.presetName == "Drums/Kick Stack");
    RackInfo copied;
    copied = rack;
    CHECK(copied.presetName == "Drums/Kick Stack");

    // An older project has neither key.
    DeviceInfo plainDevice;
    DeviceInfo plainDeviceLoaded;
    plainDeviceLoaded.presetName = "stale";
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(
        ProjectSerializer::serializeDeviceInfo(plainDevice), plainDeviceLoaded));
    CHECK(plainDeviceLoaded.presetName.isEmpty());
}

TEST_CASE("A clip's beat 1 survives a save, and an unset one writes nothing",
          "[project][serialization][clip]") {
    ClipInfo midi;
    midi.id = 95;
    midi.setMidiContent();
    midi.setPlacementBeats(0.0, 8.0);
    auto json = ProjectSerializer::serializeClipInfo(midi);
    CHECK_FALSE(json.getDynamicObject()->hasProperty("beatOneBeats"));

    midi.midi().beatOneBeats = 2.75;
    json = ProjectSerializer::serializeClipInfo(midi);
    ClipInfo loadedMidi;
    REQUIRE(ProjectSerializer::deserializeClipInfo(json, loadedMidi));
    REQUIRE(loadedMidi.midi().beatOneBeats.has_value());
    CHECK(*loadedMidi.midi().beatOneBeats == Approx(2.75));

    ClipInfo audio;
    audio.id = 96;
    audio.setPlacementBeats(0.0, 8.0);
    magda::test::giveAudioEvent(audio, "/tmp/beat_one.wav", 4.0);
    magda::test::audioEvent(audio).beatOneSamples = 12345;
    json = ProjectSerializer::serializeClipInfo(audio);
    ClipInfo loadedAudio;
    REQUIRE(ProjectSerializer::deserializeClipInfo(json, loadedAudio));
    REQUIRE(loadedAudio.primaryEvent() != nullptr);
    CHECK(loadedAudio.primaryEvent()->beatOneSamples == 12345);
}

TEST_CASE("Set 1 Here on an audio clip puts beat 1 on the editor's ruler at that source position",
          "[project][clip][audio]") {
    ProjectTestFixture fixture;
    const auto trackId = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    ClipInfo clip;
    clip.id = 97;
    clip.trackId = trackId;
    clip.setPlacementBeats(0.0, 8.0);
    magda::test::giveAudioEvent(clip, "/tmp/beat_one_display.wav", 4.0);
    magda::test::audioEvent(clip).speedRatio = 2.0;
    ClipManager::getInstance().restoreClip(clip);

    ClipManager::getInstance().setAudioBeatOne(clip.id, 1.0);
    const auto* live = ClipManager::getInstance().getClip(clip.id);
    REQUIRE(live != nullptr);
    CHECK(live->primaryEvent()->beatOneSeconds() == Approx(1.0));
    // At double speed a source second is half a second on the editor's ruler.
    CHECK(ClipDisplayInfo::from(*live, 120.0, 4.0).beatOnePositionSeconds == Approx(0.5));
}
