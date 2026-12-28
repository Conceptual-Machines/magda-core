// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <set>

#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"
#include "magda/daw/project/serialization/ProjectStore.hpp"

#if !JUCE_WINDOWS
    #include <sys/resource.h>

    #include <csignal>
#endif

// The content-addressed project store (#3130) and its versions (#3131).

using namespace magda;

namespace {

struct ScratchProject {
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getNonexistentChildFile("magda-project-store", "");
    juce::File file = folder.getChildFile("Song.mgd");

    ScratchProject() {
        folder.createDirectory();
    }
    ~ScratchProject() {
        folder.deleteRecursively();
    }
    ScratchProject(const ScratchProject&) = delete;
    ScratchProject& operator=(const ScratchProject&) = delete;

    std::set<juce::String> blobs() const {
        std::set<juce::String> out;
        for (const auto& blob :
             ProjectStore(file).directory().getChildFile("objects").findChildFiles(
                 juce::File::findFiles, true))
            out.insert(blob.getParentDirectory().getFileName() + blob.getFileName());
        return out;
    }

    juce::var onDisk() const {
        juce::var json;
        juce::String error;
        REQUIRE(readCompressedJson(file, json, error));
        return json;
    }
};

juce::var parse(const char* text) {
    juce::var json;
    REQUIRE(juce::JSON::parse(text, json).wasOk());
    return json;
}

/// Clips and lanes of two tracks interleaved, and plugin states at two depths.
juce::var document() {
    return parse(R"({
        "magdaVersion": "1.0.0", "schemaVersion": 3, "lastModified": "2026-12-04T10:00:00.000Z",
        "project": {"name": "Song", "tempo": 120.5, "loop": {"enabled": false}},
        "tracks": [
            {"id": 1, "name": "Synth", "chainElements": [
                {"id": 10, "pluginState": "AAAA"},
                {"id": 13, "chains": [{"elements": [{"id": 11, "pluginState": "BBBB"}]}]}]},
            {"id": 2, "name": "Drums", "chainElements": []}],
        "sources": [{"id": 1, "filePath": "Song_Media/a.wav"}],
        "clips": [{"id": 1, "trackId": 2}, {"id": 2, "trackId": 1}, {"id": 3, "trackId": 2}],
        "automation": {
            "lanes": [{"id": 5, "target": {"trackId": 1}}, {"id": 6, "target": {"trackId": 0}},
                      {"id": 9, "target": {"trackId": 1}}],
            "clips": [{"id": 7, "laneId": 6}, {"id": 8, "laneId": 5}]},
        "masterTrack": {"id": 0, "chainElements": [{"id": 12, "pluginState": "CCCC"}]}
    })");
}

juce::var resolved(const ScratchProject& project, const juce::var& manifest) {
    juce::String error;
    const auto document = ProjectStore(project.file).resolve(manifest, error);
    INFO(error);
    REQUIRE(document.has_value());
    return *document;
}

}  // namespace

TEST_CASE("A document saved to the store resolves to the same document", "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));
    REQUIRE(ProjectStore::isManifest(project.onDisk()));
    CHECK(ProjectStore::canonical(resolved(project, project.onDisk())) ==
          ProjectStore::canonical(document()));
}

TEST_CASE("Saving the same state twice writes no new blobs", "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));
    CHECK(store.blobsWritten() > 0);
    const auto first = project.blobs();

    auto again = document();
    again.getDynamicObject()->setProperty("lastModified", "2026-12-05T09:00:00.000Z");
    REQUIRE(store.save(again, error));
    CHECK(store.blobsWritten() == 0);
    CHECK(project.blobs() == first);
}

TEST_CASE("One plugin's state change rewrites its slice and its track's record only",
          "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));

    auto changed = document();
    auto* nested =
        changed["tracks"][0]["chainElements"][1]["chains"][0]["elements"][0].getDynamicObject();
    nested->setProperty("pluginState", "DDDD");
    REQUIRE(store.save(changed, error));
    CHECK(store.blobsWritten() == 2);
    CHECK(ProjectStore::canonical(resolved(project, project.onDisk())) ==
          ProjectStore::canonical(changed));
}

TEST_CASE("A crash between blob write and manifest swap leaves the previous tip loadable",
          "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));

    auto next = document();
    next["tracks"][1].getDynamicObject()->setProperty("name", "Percussion");
    REQUIRE(store.writeSlices(next, error).has_value());
    CHECK(store.blobsWritten() > 0);

    CHECK(ProjectStore::canonical(resolved(project, project.onDisk())) ==
          ProjectStore::canonical(document()));
}

TEST_CASE("Garbage collection drops unreferenced blobs and keeps referenced ones",
          "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));
    const auto frozen = project.onDisk();
    const auto frozenFile = store.manifestsDirectory().getChildFile("v1");
    REQUIRE(store.manifestsDirectory().createDirectory());
    REQUIRE(writeCompressedText(frozenFile, juce::JSON::toString(frozen, true), error));

    auto next = document();
    next["tracks"][1].getDynamicObject()->setProperty("name", "Percussion");
    REQUIRE(store.save(next, error));
    CHECK(ProjectStore::canonical(resolved(project, frozen)) ==
          ProjectStore::canonical(document()));

    REQUIRE(frozenFile.deleteFile());
    CHECK(store.collectGarbage(project.onDisk()) == 1);
    std::set<juce::String> named;
    const auto tip = project.onDisk();
    for (const auto& hash : *tip["objects"].getArray())
        named.insert(hash.toString());
    CHECK(project.blobs() == named);
    CHECK(ProjectStore::canonical(resolved(project, tip)) == ProjectStore::canonical(next));
}

TEST_CASE("A manifest naming a missing or invalid slice does not resolve", "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));

    auto manifest = project.onDisk();
    manifest.getDynamicObject()->setProperty("project", "../../Song.mgd");
    CHECK_FALSE(store.resolve(manifest, error).has_value());
    CHECK(error.contains("invalid slice"));

    error.clear();
    const auto hash = project.onDisk()["tracks"][0].toString();
    REQUIRE(store.directory()
                .getChildFile("objects")
                .getChildFile(hash.substring(0, 2))
                .getChildFile(hash.substring(2))
                .deleteFile());
    CHECK_FALSE(store.resolve(project.onDisk(), error).has_value());
    CHECK(error.contains("missing"));
}

TEST_CASE("A plain project converts to the store and saves through it", "[project][store]") {
    TrackManager::getInstance().clearAllTracks();
    ClipManager::getInstance().clearAllClips();
    AutomationManager::getInstance().clearAll();
    UndoManager::getInstance().clearHistory();
    const auto synth = TrackManager::getInstance().createTrack("Synth", TrackType::Media);
    TrackManager::getInstance().createTrack("Bass", TrackType::Media);
    ClipManager::getInstance().createMidiClipBeats(synth, 0.0, 4.0);

    ScratchProject project;
    ProjectInfo info;
    info.name = "Song";
    REQUIRE(ProjectSerializer::saveToFile(project.file, info));
    const auto plain = project.onDisk();
    CHECK_FALSE(ProjectStore::isManifest(plain));
    CHECK_FALSE(ProjectStore(project.file).exists());
    juce::FileInputStream input(project.file);
    juce::GZIPDecompressorInputStream gzip(input);
    CHECK(gzip.readEntireStreamAsString() ==
          juce::JSON::toString(ProjectSerializer::serializeProject(info, project.file), true));

    REQUIRE(ProjectSerializer::convertToStore(project.file));
    REQUIRE(ProjectStore::isManifest(project.onDisk()));
    CHECK(ProjectStore::canonical(resolved(project, project.onDisk())) ==
          ProjectStore::canonical(plain));

    StagedProjectData staged;
    REQUIRE(ProjectSerializer::loadAndStage(project.file, staged));
    CHECK(staged.tracks.size() == 2);
    CHECK(staged.clips.size() == 1);

    const auto before = project.blobs();
    info.lastModified = juce::Time::getCurrentTime() + juce::RelativeTime::hours(1);
    REQUIRE(ProjectSerializer::saveToFile(project.file, info));
    CHECK(ProjectStore::isManifest(project.onDisk()));
    CHECK(project.blobs() == before);

    TrackManager::getInstance().clearAllTracks();
    ClipManager::getInstance().clearAllClips();
}

TEST_CASE("Commits are numbered and record what was restored", "[project][store][3131]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));
    CHECK(store.versionHoldingTip() == 0);

    const auto first = store.commit("first", 0, error);
    REQUIRE(first.has_value());
    CHECK(first->number == 1);
    CHECK(store.versionHoldingTip() == 1);

    auto next = document();
    next["tracks"][1].getDynamicObject()->setProperty("name", "Percussion");
    REQUIRE(store.save(next, error));
    CHECK(store.versionHoldingTip() == 0);
    REQUIRE(store.commit({}, 1, error).has_value());

    REQUIRE(store.restore(1, error));
    CHECK(store.restoredFrom() == 1);
    CHECK(store.versionHoldingTip() == 1);
    CHECK(ProjectStore::canonical(resolved(project, project.onDisk())) ==
          ProjectStore::canonical(document()));
    const auto after = store.commit("after", 0, error);
    REQUIRE(after.has_value());
    CHECK(after->restoredFrom == 1);
    CHECK(store.restoredFrom() == 0);
    CHECK(store.commit("again", 0, error)->restoredFrom == 0);

    const auto versions = store.versions();
    REQUIRE(versions.size() == 4);
    CHECK(versions[0].message == "first");
    CHECK(versions[1].beforeRestoring == 1);
    CHECK(versions[2].number == 3);
    CHECK_FALSE(store.restore(9, error));
}

TEST_CASE("A crashed commit's temporary file neither blocks GC nor counts as a version",
          "[project][store][3131]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));
    REQUIRE(store.manifestsDirectory().createDirectory());
    REQUIRE(store.manifestsDirectory().getChildFile("v1_temp1234").replaceWithText("partial"));

    auto next = document();
    next["tracks"][1].getDynamicObject()->setProperty("name", "Percussion");
    REQUIRE(store.save(next, error));
    CHECK(store.versions().empty());
    std::set<juce::String> named;
    const auto tip = project.onDisk();
    for (const auto& hash : *tip["objects"].getArray())
        named.insert(hash.toString());
    CHECK(project.blobs() == named);
}

namespace {

juce::String sessionState() {
    juce::StringArray out;
    for (const auto& track : TrackManager::getInstance().getTracks())
        out.add(juce::JSON::toString(ProjectSerializer::serializeTrackInfo(track)));
    auto clips = ClipManager::getInstance().getClips();
    std::ranges::sort(clips, {}, &ClipInfo::id);
    for (const auto& clip : clips)
        out.add(juce::JSON::toString(ProjectSerializer::serializeClipInfo(clip)));
    return out.joinIntoString("\n");
}

struct VersionsListener : ProjectManagerListener {
    int commits = 0;
    VersionsListener() {
        ProjectManager::getInstance().addListener(this);
    }
    ~VersionsListener() override {
        ProjectManager::getInstance().removeListener(this);
    }
    void projectVersionsChanged() override {
        ++commits;
    }
};

}  // namespace

TEST_CASE("Versions commit, restore exactly and survive a reopen", "[project][store][3131]") {
    auto& projects = ProjectManager::getInstance();
    VersionsListener listener;
    auto& tracks = TrackManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    CHECK_FALSE(projects.commitVersion("unsaved"));

    ScratchProject project;
    const auto synth = tracks.createTrack("Synth", TrackType::Media);
    ClipManager::getInstance().createMidiClipBeats(synth, 0.0, 4.0);
    REQUIRE(projects.saveProjectAs(project.file));
    const auto file = projects.getCurrentProjectFile();
    REQUIRE_FALSE(ProjectStore(file).exists());
    CHECK(projects.getWorkingVersionState().since == 0);

    REQUIRE(projects.commitVersion("one track"));
    CHECK(listener.commits == 1);
    juce::var tip;
    juce::String error;
    REQUIRE(readCompressedJson(file, tip, error));
    CHECK(ProjectStore::isManifest(tip));
    const auto one = sessionState();

    tracks.createTrack("Bass", TrackType::Media);
    REQUIRE(projects.commitVersion("two tracks"));
    CHECK(projects.getWorkingVersionState().matches == 2);
    tracks.createTrack("Drums", TrackType::Media);
    projects.setTempo(131.0);
    const auto unsaved = sessionState();
    CHECK(projects.getWorkingVersionState().matches == 0);
    CHECK(projects.getWorkingVersionState().since == 2);

    REQUIRE(projects.restoreVersion(1));
    CHECK(sessionState() == one);
    CHECK_FALSE(projects.isDirty());
    CHECK(projects.getWorkingVersionState().matches == 1);
    CHECK(projects.getWorkingVersionState().since == 1);
    REQUIRE(projects.commitVersion("from one"));
    CHECK(projects.getWorkingVersionState().since == 4);
    CHECK(listener.commits == 3);

    auto versions = projects.getVersions();
    REQUIRE(versions.size() == 4);
    CHECK(versions[1].message == "two tracks");
    CHECK(versions[2].beforeRestoring == 1);
    CHECK(versions[3].restoredFrom == 1);

    REQUIRE(projects.closeProject(ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE(projects.loadProject(file));
    CHECK(projects.getVersions().size() == 4);
    REQUIRE(projects.restoreVersion(3));
    CHECK(sessionState() == unsaved);
    CHECK(projects.getVersions().size() == 4);

    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
}

TEST_CASE("A new version keeps the number of one that cannot be read", "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));
    REQUIRE(store.commit("first", 0, error).has_value());
    REQUIRE(store.commit("second", 0, error).has_value());
    const auto second = store.manifestsDirectory().getChildFile("v2");
    REQUIRE(second.replaceWithText("not readable"));

    const auto next = store.commit("third", 0, error);
    REQUIRE(next.has_value());
    CHECK(next->number == 3);
    CHECK(second.loadFileAsString() == "not readable");
}

TEST_CASE("A versioned project without its versions folder says what is missing",
          "[project][store]") {
    auto& projects = ProjectManager::getInstance();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    ScratchProject project;
    TrackManager::getInstance().createTrack("Synth", TrackType::Media);
    REQUIRE(projects.saveProjectAs(project.file));
    REQUIRE(projects.commitVersion("first"));
    const auto file = projects.getCurrentProjectFile();
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));

    const auto renamed = file.getSiblingFile("Renamed.mgd");
    REQUIRE(file.moveFileTo(renamed));
    CHECK_FALSE(projects.loadProject(renamed));
    CHECK(ProjectSerializer::getLastLoadFailure() == ProjectLoadFailure::MissingVersionsFolder);
    CHECK(projects.getLastError().contains("Renamed_Versions"));

    REQUIRE(renamed.moveFileTo(file));
    CHECK(projects.loadProject(file));
    CHECK(projects.getVersions().size() == 1);
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
}

#if !JUCE_WINDOWS
namespace {

/// Fails writes past @p bytes in a file, as a full disk does. Output is held back meanwhile.
class FileSizeLimit {
  public:
    explicit FileSizeLimit(rlim_t bytes) : handler_(std::signal(SIGXFSZ, SIG_IGN)) {
        getrlimit(RLIMIT_FSIZE, &saved_);
        auto limited = saved_;
        limited.rlim_cur = bytes;
        setrlimit(RLIMIT_FSIZE, &limited);
    }
    ~FileSizeLimit() {
        setrlimit(RLIMIT_FSIZE, &saved_);
        std::signal(SIGXFSZ, handler_);
    }
    FileSizeLimit(const FileSizeLimit&) = delete;
    FileSizeLimit& operator=(const FileSizeLimit&) = delete;

  private:
    void (*handler_)(int);
    rlimit saved_{};
};

/// Text that stays about as long when compressed.
juce::String incompressible(int bytes) {
    juce::Random random(42);
    juce::MemoryBlock block(static_cast<size_t>(bytes));
    random.fillBitsRandomly(block.getData(), block.getSize());
    return block.toBase64Encoding();
}

}  // namespace

TEST_CASE("A write that runs out of space fails and keeps the old file", "[project][store]") {
    ScratchProject project;
    juce::String error;
    REQUIRE(writeCompressedText(project.file, "\"before\"", error));
    const auto before = project.file.loadFileAsString();

    // Smaller and larger than the stream's buffer, so both ways a write can fail are covered.
    for (const int size : {8 * 1024, 256 * 1024}) {
        const auto text = incompressible(size);
        bool written = true;
        {
            const FileSizeLimit limit(4 * 1024);
            written = writeCompressedText(project.file, text, error);
        }
        CHECK_FALSE(written);
        CHECK(error.isNotEmpty());
        CHECK(project.file.loadFileAsString() == before);
    }
}

TEST_CASE("A slice that runs out of space is written again by the next save", "[project][store]") {
    ScratchProject project;
    ProjectStore store(project.file);
    juce::String error;
    REQUIRE(store.save(document(), error));
    const auto before = resolved(project, project.onDisk());

    auto next = document();
    next["masterTrack"].getDynamicObject()->setProperty("notes", incompressible(64 * 1024));
    bool saved = true;
    {
        const FileSizeLimit limit(4 * 1024);
        saved = store.save(next, error);
    }
    CHECK_FALSE(saved);
    CHECK(ProjectStore::canonical(resolved(project, project.onDisk())) ==
          ProjectStore::canonical(before));

    error.clear();
    REQUIRE(store.save(next, error));
    CHECK(ProjectStore::canonical(resolved(project, project.onDisk())) ==
          ProjectStore::canonical(next));
}
#endif
