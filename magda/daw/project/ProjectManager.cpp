// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ProjectManager.hpp"

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <unordered_set>

#include "../audio/AudioThumbnailManager.hpp"
#include "../audio/CompService.hpp"
#include "../audio/FourOscMigration.hpp"
#include "../audio/sampling/SamplerMedia.hpp"
#include "../core/AppPaths.hpp"
#include "../core/AutomationManager.hpp"
#include "../core/ClipManager.hpp"
#include "../core/Config.hpp"
#include "../core/StringTable.hpp"
#include "../core/TempoUtils.hpp"
#include "../core/TrackManager.hpp"
#include "../core/UndoManager.hpp"
#include "../engine/AudioEngine.hpp"
#include "ProjectVersionMigration.hpp"
#include "serialization/ProjectSerializer.hpp"
#include "version.hpp"

namespace magda {

// The media directory has three roots, each with a distinct meaning to the
// user: what they recorded, what MAGDA computed from the timeline, and what
// they brought in from outside. kMediaSubdirs is the single source of truth —
// creation and migration both read it, and every accessor below derives from
// it (#2170).
static const char* const kRecordingsDir = "recordings";
static const char* const kRendersDir = "renders";
static const char* const kImportedDir = "imported";
static const char* const kMediaSubdirs[] = {kRecordingsDir, kRendersDir, kImportedDir};

// Roots retired by #2170, and the surviving root each one folds into.
struct LegacyMediaSubdir {
    const char* from;
    const char* to;
};
static const LegacyMediaSubdir kLegacyMediaSubdirs[] = {
    {"bounces", kRendersDir},
    {"external-edits", kImportedDir},
    {"stems", kRendersDir},
};
// Written into the media root when a fold actually moves something, so a later
// load can tell where a file went instead of guessing from its name (#2170).
static const char* const kMediaMovesFile = ".magda-media-moves.json";
static const char* const kTempRootDir = "MAGDA";
static const char* const kTempPrefix = "UnsavedProject_";
static constexpr int kStaleTempDays = 7;
static constexpr int kRecoveryRetentionDays = 30;
static constexpr int kDefaultAutoSaveIntervalMs = 60000;
static const char* const kProjectChangedWhileLoading =
    "The current project changed while the new project was loading. "
    "Open the file again to avoid losing those changes.";

namespace {

/** @brief Log why @p file failed to load and return what the user is told. Loading thread. */
juce::String reportLoadFailure(const juce::File& file) {
    juce::Logger::writeToLog("Failed to load project " + file.getFullPathName() + ": " +
                             ProjectSerializer::getLastError());
    if (ProjectSerializer::getLastLoadFailure() == ProjectLoadFailure::NewerSchema)
        return "This project was saved with a newer version of MAGDA. Update MAGDA to open it.";
    if (ProjectSerializer::getLastLoadFailure() == ProjectLoadFailure::MissingVersionsFolder)
        return "The versions folder of this project is missing. MAGDA looked for \"" +
               ProjectStore(file).directory().getFileName() +
               "\" next to the project file. If you renamed or moved the project file, change it "
               "back, or rename or move the folder too.";
    return "The project file could not be opened. It may be corrupted or from an "
           "incompatible version.";
}

juce::File getWritableTempRoot() {
    auto envTmp = juce::SystemStats::getEnvironmentVariable("TMPDIR", {});
    if (envTmp.isNotEmpty()) {
        auto envRoot = juce::File(envTmp);
        if (envRoot.createDirectory())
            return envRoot;
    }

    auto systemRoot = juce::File::getSpecialLocation(juce::File::tempDirectory);
    if (systemRoot.createDirectory())
        return systemRoot;

    auto privateTmp = juce::File("/private/tmp");
    if (privateTmp.createDirectory())
        return privateTmp;

    return systemRoot;
}

std::vector<juce::File> getTempRoots() {
    std::vector<juce::File> roots;
    const auto addUnique = [&roots](const juce::File& root) {
        if (root != juce::File() && std::find(roots.begin(), roots.end(), root) == roots.end())
            roots.push_back(root);
    };

    addUnique(getWritableTempRoot());
    addUnique(juce::File::getSpecialLocation(juce::File::tempDirectory));
    addUnique(juce::File("/tmp"));
    addUnique(juce::File("/private/tmp"));
    return roots;
}

bool isManagedTempMediaDirectory(const juce::File& directory) {
    if (!directory.isDirectory() || !directory.getFileName().startsWith(kTempPrefix))
        return false;

    for (const auto& root : getTempRoots()) {
        if (directory.isAChildOf(root.getChildFile(kTempRootDir)))
            return true;
    }
    return false;
}

juce::File createTempMediaDirectoryOnDisk() {
    auto tempRoot = getWritableTempRoot().getChildFile(kTempRootDir);
    tempRoot.createDirectory();

    if (!tempRoot.isDirectory()) {
        tempRoot = juce::File("/tmp").getChildFile(kTempRootDir);
        tempRoot.createDirectory();
    }

    const auto timestamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
    auto directory = tempRoot.getNonexistentChildFile(kTempPrefix + timestamp, {});
    directory.createDirectory();

    if (!directory.isDirectory()) {
        auto fallbackRoot = juce::File("/tmp").getChildFile(kTempRootDir);
        fallbackRoot.createDirectory();
        directory = fallbackRoot.getNonexistentChildFile(kTempPrefix + timestamp, {});
        directory.createDirectory();
    }
    return directory;
}

void resetTransportForProjectBoundary() {
    auto* audioEngine = TrackManager::getInstance().getAudioEngine();
    if (!audioEngine)
        return;

    audioEngine->stop();
    audioEngine->deactivateAllSessionClips();
    audioEngine->setLooping(false);
    audioEngine->locate(0.0);
}

// Paths are recorded relative to the media root, with '/' separators, so the
// record survives the project folder being moved, renamed, or opened on another
// platform. Returns an empty string for a path outside the tree.
juce::String mediaRelativePath(const juce::File& mediaRoot, const juce::File& file) {
    if (!file.isAChildOf(mediaRoot))
        return {};
    return file.getRelativePathFrom(mediaRoot).replaceCharacter('\\', '/');
}

std::map<juce::String, juce::String> readMediaMoves(const juce::File& mediaRoot) {
    std::map<juce::String, juce::String> record;
    const auto file = mediaRoot.getChildFile(kMediaMovesFile);
    if (!file.existsAsFile())
        return record;

    const auto parsed = juce::JSON::parse(file.loadFileAsString());
    if (auto* object = parsed.getDynamicObject())
        for (const auto& entry : object->getProperties())
            record[entry.name.toString()] = entry.value.toString();
    return record;
}

void writeMediaMoves(const juce::File& mediaRoot,
                     const std::map<juce::String, juce::String>& record) {
    auto object = std::make_unique<juce::DynamicObject>();
    for (const auto& [from, to] : record)
        object->setProperty(from, to);
    mediaRoot.getChildFile(kMediaMovesFile)
        .replaceWithText(juce::JSON::toString(juce::var(object.release())));
}

// What to do with a file whose destination name is already taken. Never
// overwrite either way: clobbering would destroy a file some other clip still
// points at.
enum class OnCollision {
    // Land beside it under a unique name. For a move that writes its new paths
    // out in the same operation, so nothing may be left behind.
    Uniquify,
    // Leave the file where it is. For the legacy fold, whose new paths only
    // reach the .mgd when the user next saves — a file that stays put keeps the
    // path already in the .mgd valid, and keeps every file that did move
    // resolvable by name alone.
    Skip,
};

// A file added during cleanup must survive, even if the directory looked empty (#3853).
void removeEmptyMediaFolders(const juce::File& dir) {
    if (!dir.isDirectory() || dir.isSymbolicLink())
        return;
    for (const auto& child : dir.findChildFiles(juce::File::findDirectories, false))
        removeEmptyMediaFolders(child);
    dir.deleteFile();
}

// Move or copy every file under srcDir into dstDir, nested structure intact,
// recording where each one landed so the references to it can follow.
bool moveMediaTree(const juce::File& srcDir, const juce::File& dstDir,
                   std::map<juce::String, juce::String>& moves, OnCollision onCollision,
                   ProjectManager::MediaTransfer transfer) {
    if (!srcDir.isDirectory() || srcDir == dstDir)
        return true;

    if (!dstDir.createDirectory())
        return false;
    bool complete = true;

    // Snapshot the listing before moving anything — iterating a directory while
    // emptying it is not something every platform defines.
    for (const auto& srcFile : srcDir.findChildFiles(juce::File::findFiles, true)) {
        auto dstFile = dstDir.getChildFile(srcFile.getRelativePathFrom(srcDir));
        dstFile.getParentDirectory().createDirectory();
        if (dstFile.exists()) {
            if (onCollision == OnCollision::Skip)
                continue;
            dstFile = dstFile.getNonexistentSibling();
        }
        const auto landed = transfer == ProjectManager::MediaTransfer::Copy
                                ? srcFile.copyFileTo(dstFile)
                                : srcFile.moveFileTo(dstFile);
        if (landed)
            moves[srcFile.getFullPathName()] = dstFile.getFullPathName();
        else
            complete = false;
    }

    if (transfer == ProjectManager::MediaTransfer::Copy || onCollision == OnCollision::Uniquify)
        return complete;

    // Only the empty skeleton is left once every file has moved out. A skipped
    // collision keeps the directory alive, and the next load tries it again.
    removeEmptyMediaFolders(srcDir);
    return complete;
}

// Re-point everything that can name a media file — pooled clip sources, take
// paths, and sampler/drum-pad samples — through `resolve`, which returns the
// new path for a file that moved or an empty string for one that did not.
// Returns the distinct old paths that were actually re-pointed.
std::set<juce::String> relinkMediaPaths(
    const std::function<juce::String(const juce::String&)>& resolve) {
    auto& clipManager = ClipManager::getInstance();
    auto& pool = SourcePool::getInstance();
    auto& thumbs = AudioThumbnailManager::getInstance();

    std::vector<ClipId> updatedClipIds;
    std::unordered_set<SourceId> relinkedSources;
    std::set<juce::String> relinkedPaths;

    for (const auto& clipInfo : clipManager.getClips()) {
        if (!clipInfo.isAudio())
            continue;

        bool touched = false;

        // Sources are pooled per file, so a moved file is relinked once however
        // many clips reference it; the clip loop only decides which clips need
        // re-notifying.
        for (const auto& event : clipInfo.audio().events) {
            const auto oldPath = event.sourceFilePath();
            const auto newPath = resolve(oldPath);
            if (newPath.isEmpty())
                continue;

            if (event.sourceId == INVALID_SOURCE_ID)
                continue;

            if (!relinkedSources.insert(event.sourceId).second) {
                touched = true;
                relinkedPaths.insert(oldPath);
                continue;
            }

            const auto owner = pool.relink(event.sourceId, newPath);
            if (owner == INVALID_SOURCE_ID)
                continue;
            if (owner != INVALID_SOURCE_ID && owner != event.sourceId) {
                // The destination was already pooled under another source: move
                // the events across rather than leaving two entries claiming
                // one file.
                clipManager.repointEventsToSource(event.sourceId, owner);
            }
            thumbs.invalidateFile(oldPath);
            thumbs.invalidateFile(newPath);
            touched = true;
            relinkedPaths.insert(oldPath);
        }

        if (auto* clip = clipManager.getClip(clipInfo.id)) {
            for (auto& take : clip->audio().takes) {
                const auto oldPath = take.filePath;
                const auto newPath = resolve(oldPath);
                if (newPath.isEmpty())
                    continue;
                thumbs.invalidateFile(oldPath);
                thumbs.invalidateFile(newPath);
                take.filePath = newPath;
                touched = true;
                relinkedPaths.insert(oldPath);
            }
        }

        if (touched)
            updatedClipIds.push_back(clipInfo.id);
    }

    if (!updatedClipIds.empty())
        clipManager.forceNotifyMultipleClipPropertiesChanged(updatedClipIds);

    // Collected samples live in imported/, so a media tree that moves takes the
    // samplers and drum pads pointing into it along too.
    for (auto& reference : magda::SamplerMedia::getInstance().references()) {
        const auto oldPath = reference.source.getFullPathName();
        const auto newPath = resolve(oldPath);
        if (newPath.isNotEmpty()) {
            reference.replace(juce::File(newPath));
            relinkedPaths.insert(oldPath);
        }
    }

    return relinkedPaths;
}

juce::StringArray pathComponents(juce::String path) {
    path = path.replaceCharacter('\\', '/');
    juce::StringArray components;
    components.addTokens(path, "/", {});
    components.removeEmptyStrings();
    return components;
}

int commonPathSuffixLength(const juce::String& first, const juce::String& second) {
    const auto firstParts = pathComponents(first);
    const auto secondParts = pathComponents(second);
    int score = 0;
    for (int firstIndex = firstParts.size() - 1, secondIndex = secondParts.size() - 1;
         firstIndex >= 0 && secondIndex >= 0 &&
         firstParts[firstIndex].equalsIgnoreCase(secondParts[secondIndex]);
         --firstIndex, --secondIndex) {
        ++score;
    }
    return score;
}

}  // namespace

ProjectCreationSettings ProjectManager::captureCreationSettingsFromConfig() {
    const auto& config = Config::getInstance();
    ProjectCreationSettings settings;
    settings.timelineLengthBars = config.getDefaultTimelineLengthBars();
    settings.defaults.zoomViewBars = config.getDefaultZoomViewBars();
    settings.defaults.autoCrossfade = config.getAutoCrossfadeByDefault();
    settings.defaults.overlapPlaysBoth = config.getClipOverlapPlaysBoth();
    settings.defaults.chordPreview = config.getChordPreviewOnByDefault();
    settings.defaults.postFxPostFader = config.getPostFxPostFaderByDefault();
    settings.defaults.clipColourMode = config.getClipColourMode();

    const auto customPalette = config.getTrackColourPalette();
    settings.defaults.colourPalette.reserve(settings.defaults.colourPalette.size() +
                                            customPalette.size());
    for (const auto& entry : customPalette)
        settings.defaults.colourPalette.push_back({entry.colour, juce::String(entry.name)});

    return settings;
}

void ProjectManager::seedProjectFromConfig(ProjectInfo& project) {
    const auto& config = Config::getInstance();
    auto settings = captureCreationSettingsFromConfig();
    project.timelineLengthBars = settings.timelineLengthBars;
    project.defaults = std::move(settings.defaults);

    project.sampleRate = config.getRenderSampleRate();
    project.renderBitDepth = config.getRenderBitDepth();
    project.bounceBitDepth = config.getBounceBitDepth();

    // Credits describing the person rather than the work. Only the fields
    // flagged for it are seeded - a stored default for the title or the year
    // would be wrong in every project after the first.
    const auto& metadataDefaults = config.getProjectMetadataDefaults();
    for (const auto& field : kProjectMetadataFields) {
        if (!field.seededFromDefaults)
            continue;
        const auto entry = metadataDefaults.find(field.key);
        if (entry != metadataDefaults.end())
            project.metadata.*field.member = juce::String(entry->second);
    }
}

void ProjectManager::applyConfigPaletteToCurrentProject() {
    if (!isProjectOpen_)
        return;

    auto palette = captureCreationSettingsFromConfig().defaults.colourPalette;
    if (currentProject_.defaults.colourPalette == palette)
        return;
    currentProject_.defaults.colourPalette = std::move(palette);
    markDirty();
}

ProjectManager& ProjectManager::getInstance() {
    static ProjectManager instance;
    return instance;
}

ProjectManager::ProjectManager() {
    // Initialize with default project info
    currentProject_.name = "Untitled";
    currentProject_.version = MAGDA_VERSION;

    // Create temp media directory so recordings/renders have a home even before
    // the user explicitly creates or saves a project.
    createTempMediaDirectory();
    ensureMediaSubdirectories(mediaDirectory_);

    startAutoSaveTimer(kDefaultAutoSaveIntervalMs);
}

/**
 * @brief Start autosaving, if there is a message thread to autosave on.
 *
 * A headless host reaches this singleton too, and has no message loop: the
 * test binary does, through the timeline's tempo sync. Making a timer there
 * costs the process its exit, because JUCE tears its timer thread down after
 * the message manager, waiting on it without a deadline.
 */
void ProjectManager::startAutoSaveTimer(int intervalMs) {
    if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
        return;

    if (autoSaveTimer_ == nullptr)
        autoSaveTimer_ = std::make_unique<juce::TimedCallback>([this] { autoSaveTick(); });

    autoSaveTimer_->startTimer(intervalMs);
}

ProjectManager::~ProjectManager() {
    autoSaveTimer_.reset();
    autosaveCapture_.reset();
    joinBackgroundThread();
    joinSaveThread();
    joinAutosaveThread();
}

void ProjectManager::joinBackgroundThread() {
    if (loadThread_.joinable())
        loadThread_.join();
}

// ============================================================================
// Project Lifecycle
// ============================================================================

bool ProjectManager::newProject(UnsavedChangesPolicy policy) {
    if (isDirty_ && (policy == UnsavedChangesPolicy::Refuse ||
                     (policy == UnsavedChangesPolicy::AskUser && !showUnsavedChangesDialog()))) {
        return false;
    }

    beginProjectTeardown();

    // The user either saved or explicitly abandoned the previous project.
    deleteAutosaveFile();

    // Clear all project content from singleton managers. Source ids are
    // project-scoped like clip ids, so the pool empties here rather than in
    // clearAllClips, which the project LOAD path also calls after staging.
    TrackManager::getInstance().clearAllTracks();
    ClipManager::getInstance().clearAllClips();
    SourcePool::getInstance().clear();
    AutomationManager::getInstance().clearAll();

    // Reset project state
    currentProject_ = ProjectInfo();
    currentProject_.name = "Untitled";
    currentProject_.version = MAGDA_VERSION;
    seedProjectFromConfig(currentProject_);
    currentFile_ = juce::File();
    isProjectOpen_ = true;
    interactiveRecoveryAllowedForCurrentOpen_ = true;

    // Create temp media directory for unsaved project
    createTempMediaDirectory();
    ensureMediaSubdirectories(mediaDirectory_);

    // The old project's commands reference ids that no longer exist.
    UndoManager::getInstance().clearHistory();
    clearDirty();
    notifyProjectOpened();

    return true;
}

void ProjectManager::seedCurrentProjectFromConfig() {
    if (!isProjectOpen_) {
        auto settings = captureCreationSettingsFromConfig();
        currentProject_.timelineLengthBars = settings.timelineLengthBars;
        currentProject_.defaults = std::move(settings.defaults);
    }
}

bool ProjectManager::requiresV1ProjectCopy() const {
    return currentFile_ != juce::File{} &&
           project_version::needsV1Copy(currentProject_.version, MAGDA_VERSION);
}

bool ProjectManager::canSaveInPlace() {
    if (requiresV1ProjectCopy()) {
        lastError_ = "Save this v0 project as a new v1 project using Save As.";
        return false;
    }
    if (currentFile_.getFullPathName().isEmpty() ||
        !currentFile_.getParentDirectory().isDirectory()) {
        lastError_ = "No file path set. Use Save As.";
        return false;
    }
    return true;
}

bool ProjectManager::saveProject() {
    return canSaveInPlace() && saveProjectAs(currentFile_);
}

void ProjectManager::saveProjectInBackground(std::function<void(bool)> onDone) {
    if (canSaveInPlace())
        saveProjectInBackground(currentFile_, std::move(onDone));
    else if (onDone)
        onDone(false);
}

bool ProjectManager::commitVersion(const juce::String& message) {
    return freezeVersion(message, 0);
}

bool ProjectManager::freezeVersion(const juce::String& message, int beforeRestoring) {
    joinSaveThread();
    if (!isProjectOpen_ || !currentFile_.existsAsFile()) {
        lastError_ = "Save the project before committing a version.";
        return false;
    }
    ProjectStore store(currentFile_);
    const bool converting = !store.exists();
    // With the store folder in place the save goes through the store, which converts it.
    if (!store.directory().createDirectory()) {
        lastError_ = "Failed to create " + store.directory().getFullPathName();
        return false;
    }
    if (!saveProject()) {
        if (converting)
            store.directory().deleteRecursively();
        return false;
    }
    juce::String error;
    if (!store.commit(message, beforeRestoring, error)) {
        lastError_ = error;
        return false;
    }
    notifyVersionsChanged();
    return true;
}

bool ProjectManager::restoreVersion(int number,
                                    const std::function<void(const ProjectInfo&)>& onBeforeCommit) {
    const auto versions = getVersions();
    if (std::ranges::none_of(versions, [number](const auto& v) { return v.number == number; })) {
        lastError_ = "There is no version " + juce::String(number) + " to restore.";
        return false;
    }
    const auto file = currentFile_;
    ProjectStore store(file);
    if (!saveProject())
        return false;
    juce::String error;
    if (store.versionHoldingTip() == 0 && !store.commit({}, number, error)) {
        lastError_ = error;
        return false;
    }
    if (!store.restore(number, error)) {
        lastError_ = error;
        return false;
    }
    return loadProject(file, onBeforeCommit);
}

std::vector<ProjectVersion> ProjectManager::getVersions() const {
    if (!isProjectOpen_ || currentFile_ == juce::File())
        return {};
    return ProjectStore(currentFile_).versions();
}

ProjectManager::WorkingVersionState ProjectManager::getWorkingVersionState() const {
    const auto versions = getVersions();
    if (versions.empty())
        return {};
    const ProjectStore store(currentFile_);
    const int restored = store.restoredFrom();
    return {isDirty_ ? 0 : store.versionHoldingTip(),
            restored != 0 ? restored : versions.back().number};
}

bool ProjectManager::saveProjectAs(const juce::File& file, MediaTransfer transfer) {
    joinSaveThread();
    auto pending = prepareSave(file, transfer);
    if (!pending)
        return false;
    juce::String error;
    const bool written = writeSave(*pending, error);
    return commitSave(std::move(*pending), written, error);
}

void ProjectManager::saveProjectInBackground(const juce::File& file,
                                             std::function<void(bool)> onDone,
                                             MediaTransfer transfer) {
    // One at a time, and never beside an autosave: both write through the same files.
    if (saveInFlight_) {
        lastError_ = "The project is still being saved.";
        if (onDone)
            onDone(false);
        return;
    }
    joinSaveThread();
    joinAutosaveThread();
    auto pending = prepareSave(file, transfer);
    if (!pending) {
        if (onDone)
            onDone(false);
        return;
    }
    saveInFlight_ = true;
    saveThread_ =
        std::thread([pending = std::move(*pending), onDone = std::move(onDone)]() mutable {
            juce::String error;
            const bool written = writeSave(pending, error);
            juce::MessageManager::callAsync([pending = std::move(pending),
                                             onDone = std::move(onDone), written, error]() mutable {
                auto& projects = ProjectManager::getInstance();
                projects.saveInFlight_ = false;
                const bool saved = projects.commitSave(std::move(pending), written, error);
                if (onDone)
                    onDone(saved);
            });
        });
}

void ProjectManager::joinSaveThread() {
    if (saveThread_.joinable())
        saveThread_.join();
}

std::optional<ProjectManager::PendingSave> ProjectManager::prepareSave(const juce::File& file,
                                                                       MediaTransfer transfer) {
    // Ensure the .mgd file lives inside a wrapper folder named after the project.
    // If the user picked /path/to/MyProject.mgd, wrap it as /path/to/MyProject/MyProject.mgd.
    // If it's already inside a matching folder, use it as-is.
    auto actualFile = saveTargetFor(file);
    if (requiresV1ProjectCopy()) {
        if (!project_version::isSeparateProject(currentFile_, actualFile)) {
            // A name is a folder (saveTargetFor), so the original's name anywhere is the original.
            lastError_ = actualFile == currentFile_
                             ? "A project with this name is the v0 original, which v1 does not "
                               "overwrite. Give the v1 project a different name."
                             : "Save this v0 project as a new v1 project in a separate folder. "
                               "The original project must remain available to v0.";
            return std::nullopt;
        }
        transfer = MediaTransfer::Copy;
    }
    auto projectName = file.getFileNameWithoutExtension();
    if (!actualFile.getParentDirectory().createDirectory()) {
        lastError_ = "Failed to create project directory: " +
                     actualFile.getParentDirectory().getFullPathName();
        return std::nullopt;
    }

    // Set up the target media directory before serializing so any clips that
    // point at the unsaved project's temp media folder are rewritten to the
    // durable project media folder in the saved .mgd.
    PendingSave pending;
    auto oldMediaDir = mediaDirectory_;
    juce::String mediaDirName = actualFile.getFileNameWithoutExtension() + "_Media";
    auto targetMediaDir = actualFile.getParentDirectory().getChildFile(mediaDirName);
    ensureMediaSubdirectories(targetMediaDir);

    if (oldMediaDir != juce::File() && oldMediaDir != targetMediaDir && oldMediaDir.isDirectory()) {
        // No saved project names temp media, so a copy would only leave it behind.
        if (isManagedTempMediaDirectory(oldMediaDir))
            transfer = MediaTransfer::Move;
        pending.previousMedia = oldMediaDir;
        pending.transfer = transfer;
        if (!migrateMediaFiles(pending, targetMediaDir)) {
            restoreMedia(pending);
            lastError_ = "Could not transfer project media to " + targetMediaDir.getFullPathName();
            return std::nullopt;
        }
    }
    // Switched now, not at the commit: media recorded while the file is written lands with the
    // rest (#3738).
    mediaDirectory_ = targetMediaDir;
    // A comp render still running was stitched from the old folder; it is dropped when it lands.
    if (oldMediaDir != mediaDirectory_)
        CompService::getInstance().rerenderPending();

    if (requiresV1ProjectCopy() &&
        daw::audio::convertFourOscDevices(TrackManager::getInstance()) > 0)
        markDirty();

    // Capture live plugin state before serializing. Runs after the migration
    // above, not before it: the migration re-points samplers and drum pads at
    // the files it just moved, and a state captured before that would freeze
    // the pre-move paths into the .mgd, leaving their samples missing when the
    // saved project is reopened.
    if (onBeforeSave)
        onBeforeSave();

    pending.file = std::move(actualFile);
    pending.name = std::move(projectName);
    pending.generation = projectGeneration_;
    pending.sequence = ++saveSequence_;

    ProjectInfo info = currentProject_;
    info.filePath = pending.file.getFullPathName();
    info.name = pending.name;
    info.autosaveMediaDirectory.clear();
    // Which engine wrote it, so opening it under the other one knows whether
    // this project has been through that engine's migration (#2437).
    info.savedWithEngine = "magda";
    info.version = MAGDA_VERSION;
    // A copy of its own: the writer may read it off this thread while the model moves on.
    pending.document = ProjectSerializer::serializeProject(info, pending.file).clone();
    pending.historyState = UndoManager::getInstance().captureSaveState();
    pending.externalRevision = externalRevision_;
    return pending;
}

bool ProjectManager::writeSave(const PendingSave& pending, juce::String& error) {
    try {
        if (ProjectSerializer::writeProject(pending.file, pending.document))
            return true;
        error = ProjectSerializer::getLastError();
    } catch (const std::exception& e) {
        error = e.what();
    } catch (...) {
        error = "Unknown exception while saving";
    }
    return false;
}

bool ProjectManager::commitSave(PendingSave pending, bool written, const juce::String& error) {
    if (!written) {
        if (pending.generation == projectGeneration_ && pending.sequence == saveSequence_ &&
            pending.previousMedia != juce::File())
            restoreMedia(pending);
        DBG("Failed to save project: " + error);
        lastError_ =
            "The project could not be saved. Please check disk space and file permissions.";
        return false;
    }
    // The file is written; a project closed or replaced since, or a later save already committed,
    // keeps its own state.
    if (pending.generation != projectGeneration_ || pending.sequence < committedSaveSequence_)
        return true;
    committedSaveSequence_ = pending.sequence;
    if (pending.transfer == MediaTransfer::Move &&
        isManagedTempMediaDirectory(pending.previousMedia))
        removeEmptyMediaFolders(pending.previousMedia);

    const bool wasOpen = isProjectOpen_;
    currentProject_.filePath = pending.file.getFullPathName();
    currentProject_.name = pending.name;
    currentProject_.autosaveMediaDirectory.clear();
    currentProject_.savedWithEngine = "magda";
    currentProject_.version = MAGDA_VERSION;
    currentFile_ = std::move(pending.file);
    isProjectOpen_ = true;
    if (!wasOpen)
        interactiveRecoveryAllowedForCurrentOpen_ = true;
    // Undo may have returned to the previous checkpoint while this write ran (#3854).
    externalDirty_ = externalRevision_ != pending.externalRevision;
    UndoManager::getInstance().markStateSaved(pending.historyState);
    if (!isDirty_)
        deleteAutosaveFile();

    if (!wasOpen) {
        notifyProjectOpened();
    } else {
        notifyProjectSaved();
    }

    return true;
}

juce::File ProjectManager::saveTargetFor(const juce::File& file) {
    const auto projectName = file.getFileNameWithoutExtension();
    const auto parent = file.getParentDirectory();
    if (parent.getFileName() == projectName)
        return file;
    return parent.getChildFile(projectName).getChildFile(file.getFileName());
}

juce::File ProjectManager::projectReplacedUnasked(const juce::File& file,
                                                  const juce::File& confirmed) const {
    const auto target = saveTargetFor(file);
    if (target == confirmed || target == currentFile_ || !target.existsAsFile())
        return {};
    return target;
}

bool ProjectManager::loadProject(const juce::File& file,
                                 const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                                 bool allowInteractiveRecovery) {
    // Check for unsaved changes in current project
    if (isDirty_ && !showUnsavedChangesDialog()) {
        return false;
    }

    // Check file exists
    if (!file.existsAsFile()) {
        lastError_ = "File does not exist: " + file.getFullPathName();
        return false;
    }

    auto fileToLoad = file;
    const auto recovery = recoverySession().projectCandidate(file);
    if (recovery.snapshot.existsAsFile() && markRecoveryOffered(recovery)) {
        switch (promptRecovery(recovery)) {
            case RecoveryChoice::Recover:
                fileToLoad = recovery.snapshot;
                break;
            case RecoveryChoice::Discard:
                discardRecovery(recovery);
                break;
            case RecoveryChoice::Cancel:
                lastError_.clear();
                return false;
        }
    }

    // Stage first (file I/O + parse + validate)
    StagedProjectData staged;
    if (!ProjectSerializer::loadAndStage(fileToLoad, staged)) {
        lastError_ = reportLoadFailure(fileToLoad);
        return false;
    }

    if (fileToLoad != file)
        return commitRecovery(recovery, staged, onBeforeCommit, allowInteractiveRecovery);
    commitStagedProject(staged, file, false, onBeforeCommit, allowInteractiveRecovery);

    return true;
}

void ProjectManager::commitStagedProject(
    StagedProjectData& staged, const juce::File& file, bool recoveredFromAutosave,
    const std::function<void(const ProjectInfo&)>& onBeforeCommit, bool allowInteractiveRecovery) {
    beginProjectTeardown();
    if (!recoveredFromAutosave)
        deleteAutosaveFile();

    // Set tempo/time sig/loop on the audio engine BEFORE committing tracks & clips,
    // so that audio engine clip sync uses the correct BPM.
    if (onBeforeCommit)
        onBeforeCommit(staged.info);

    ProjectSerializer::commitStaged(staged);

    // Always the original file as the canonical project file, even when recovered from autosave.
    currentProject_ = staged.info;
    currentProject_.filePath = file.getFullPathName();
    currentFile_ = file;
    isProjectOpen_ = true;
    interactiveRecoveryAllowedForCurrentOpen_ = allowInteractiveRecovery;

    juce::String mediaDirName = file.getFileNameWithoutExtension() + "_Media";
    mediaDirectory_ = file.getParentDirectory().getChildFile(mediaDirName);
    ensureMediaSubdirectories(mediaDirectory_);

    // The previous project's undo stack references track and clip ids that are gone.
    UndoManager::getInstance().clearHistory();
    clearDirty();

    // Projects saved before #2170 still have the retired media roots on disk.
    // Runs after clearDirty() so the dirty flag it raises survives.
    foldLegacyMediaDirectories(mediaDirectory_);

    if (recoveredFromAutosave) {
        markDirty();
        currentProject_.lastModified = staged.info.lastModified;
    }

    notifyProjectOpened();

    if (onAfterLoad)
        onAfterLoad(currentProject_);
}

bool ProjectManager::exportDawProject(const juce::File& file) {
    if (onBeforeSave)
        onBeforeSave();

    ProjectInfo exportInfo = currentProject_;
    if (exportInfo.name.isEmpty())
        exportInfo.name = file.getFileNameWithoutExtension();
    exportInfo.touch();

    if (!ProjectSerializer::exportToDawProject(file, exportInfo)) {
        DBG("Failed to export DAWproject: " + ProjectSerializer::getLastError());
        lastError_ = ProjectSerializer::getLastError();
        return false;
    }

    return true;
}

void ProjectManager::importDawProjectAsync(
    const juce::File& file, const std::function<void(const ProjectInfo&)>& onBeforeCommit,
    const std::function<void(bool, const juce::String&)>& onComplete) {
    // Pre-flight checks on the message thread.
    if (isDirty_ && !showUnsavedChangesDialog()) {
        if (onComplete)
            onComplete(false, {});  // empty error = user cancelled
        return;
    }

    if (!file.existsAsFile()) {
        if (onComplete)
            onComplete(false, "File does not exist: " + file.getFullPathName());
        return;
    }

    // Stage embedded media in a new directory without replacing the current
    // project's media root. The new root becomes active only after the import
    // has fully staged and its revision check succeeds.
    const auto importMediaDirectory = createTempMediaDirectoryOnDisk();
    ensureMediaSubdirectories(importMediaDirectory);
    const auto importedDir = importMediaDirectory.getChildFile(kImportedDir);

    // Join any previous background load before starting a new one.
    joinBackgroundThread();

    // Config is mutable on the message thread. Never read it from the loader.
    const auto creationSettings = captureCreationSettingsFromConfig();

    const auto startingRevision = mutationRevision_;
    const auto& fileCopy = file;
    loadThread_ = std::thread([fileCopy, importedDir, importMediaDirectory, startingRevision,
                               creationSettings, onBeforeCommit, onComplete, this]() {
        auto staged = std::make_shared<StagedProjectData>();
        const bool ok = ProjectSerializer::loadDawProjectAndStage(fileCopy, *staged, importedDir,
                                                                  creationSettings);
        juce::String error;
        if (!ok) {
            DBG("Failed to import DAWproject: " + ProjectSerializer::getLastError());
            error = ProjectSerializer::getLastError();
        }

        // Bounce back to the message thread for commit + notification.
        juce::MessageManager::callAsync([this, staged, ok, error, importMediaDirectory,
                                         startingRevision, onBeforeCommit, onComplete]() {
            if (ok) {
                if (mutationRevision_ != startingRevision) {
                    importMediaDirectory.deleteRecursively();
                    if (onComplete)
                        onComplete(false, kProjectChangedWhileLoading);
                    return;
                }

                beginProjectTeardown();
                deleteAutosaveFile();

                if (onBeforeCommit)
                    onBeforeCommit(staged->info);

                ProjectSerializer::commitStaged(*staged);

                currentProject_ = staged->info;
                currentProject_.filePath = {};
                currentFile_ = juce::File();
                mediaDirectory_ = importMediaDirectory;
                isProjectOpen_ = true;
                interactiveRecoveryAllowedForCurrentOpen_ = true;

                // An import has never been saved as a .mgd, so it starts dirty
                // — but the previous project's undo stack still has to go.
                UndoManager::getInstance().clearHistory();
                clearDirty();
                markDirty();
                notifyProjectOpened();

                if (onAfterLoad)
                    onAfterLoad(currentProject_);
            } else {
                importMediaDirectory.deleteRecursively();
            }

            if (onComplete)
                onComplete(ok, error);
        });
    });
}

void ProjectManager::loadProjectAsync(
    const juce::File& file, const std::function<void(const ProjectInfo&)>& onBeforeCommit,
    const std::function<void(bool, const juce::String&)>& onComplete) {
    // Pre-flight checks on the message thread
    if (isDirty_ && !showUnsavedChangesDialog()) {
        if (onComplete)
            onComplete(false, {});  // empty error = user cancelled, not a failure
        return;
    }

    if (!file.existsAsFile()) {
        if (onComplete)
            onComplete(false, "File does not exist: " + file.getFullPathName());
        return;
    }

    auto fileToLoad = file;
    const auto recovery = recoverySession().projectCandidate(file);
    bool recoveredFromAutosave = false;
    if (recovery.snapshot.existsAsFile() && markRecoveryOffered(recovery)) {
        switch (promptRecovery(recovery)) {
            case RecoveryChoice::Recover:
                fileToLoad = recovery.snapshot;
                recoveredFromAutosave = true;
                break;
            case RecoveryChoice::Discard:
                discardRecovery(recovery);
                break;
            case RecoveryChoice::Cancel:
                if (onComplete)
                    onComplete(false, {});
                return;
        }
    }

    // Capture file path for the background thread
    auto fileCopy = fileToLoad;

    // Join any previous background load before starting a new one
    joinBackgroundThread();

    // Snapshot mutable Preferences before launching the background loader.
    const auto creationSettings = captureCreationSettingsFromConfig();

    const auto startingRevision = mutationRevision_;
    const auto& originalFile = file;

    // Launch background thread for I/O + parse + staging
    loadThread_ =
        std::thread([fileCopy, originalFile, recoveredFromAutosave, recovery, creationSettings,
                     onBeforeCommit, onComplete, startingRevision, this]() {
            auto staged = std::make_shared<StagedProjectData>();
            bool ok = ProjectSerializer::loadAndStage(fileCopy, *staged, creationSettings);
            juce::String error;
            if (!ok)
                error = reportLoadFailure(fileCopy);

            // Bounce back to the message thread for commit + notification
            juce::MessageManager::callAsync([this, staged, ok, error, originalFile,
                                             recoveredFromAutosave, recovery, startingRevision,
                                             onBeforeCommit, onComplete]() {
                if (ok) {
                    if (mutationRevision_ != startingRevision) {
                        if (onComplete)
                            onComplete(false, kProjectChangedWhileLoading);
                        return;
                    }

                    if (recoveredFromAutosave) {
                        const bool recovered = commitRecovery(recovery, *staged, onBeforeCommit);
                        if (onComplete)
                            onComplete(recovered, recovered ? juce::String() : lastError_);
                        return;
                    }
                    commitStagedProject(*staged, originalFile, false, onBeforeCommit);
                }

                if (onComplete)
                    onComplete(ok, error);
            });
        });
}

void ProjectManager::loadProjectAsyncControlled(
    const juce::File& file, ControlledLoadOptions options,
    const std::function<void(const ProjectInfo&)>& onBeforeCommit,
    const std::function<void(ControlledLoadResult)>& onComplete) {
    const auto finish = [onComplete](ControlledLoadResult result) {
        if (onComplete)
            onComplete(std::move(result));
    };
    if (options.shouldCancel && options.shouldCancel()) {
        finish({ControlledLoadStatus::Cancelled, false, {}});
        return;
    }
    if (isDirty_ && options.unsavedChanges != UnsavedChangesPolicy::Discard) {
        finish({ControlledLoadStatus::Conflict, false, {}});
        return;
    }
    if (!file.hasFileExtension(".mgd")) {
        finish({ControlledLoadStatus::InvalidFormat, false, {}});
        return;
    }
    if (!file.existsAsFile()) {
        finish({ControlledLoadStatus::NotFound, false, {}});
        return;
    }

    auto fileToLoad = file;
    auto recovery = recoverySession().projectCandidate(file, true);
    if (!recovery.snapshot.existsAsFile())
        recovery = inspectLegacyRecovery(file.getSiblingFile(file.getFileName() + ".autosave"));
    const auto autosaveFile = recovery.snapshot;
    bool recoveredFromAutosave = false;
    if (autosaveFile.existsAsFile()) {
        if (options.autosaveRecovery == AutosaveRecoveryPolicy::Fail) {
            finish({ControlledLoadStatus::Conflict, false, {}});
            return;
        }
        if (options.autosaveRecovery == AutosaveRecoveryPolicy::Recover) {
            fileToLoad = autosaveFile;
            recoveredFromAutosave = true;
        }
    }

    joinBackgroundThread();
    const auto creationSettings = captureCreationSettingsFromConfig();
    const auto startingRevision = mutationRevision_;
    loadThread_ = std::thread([this, fileToLoad, file, recoveredFromAutosave, recovery,
                               creationSettings, options = std::move(options), onBeforeCommit,
                               finish, startingRevision]() mutable {
        auto staged = std::make_shared<StagedProjectData>();
        if (!ProjectSerializer::loadAndStage(fileToLoad, *staged, creationSettings)) {
            reportLoadFailure(fileToLoad);
            juce::MessageManager::callAsync([finish] {
                finish({ControlledLoadStatus::Failed, false, {}});
            });
            return;
        }
        if (options.shouldCancel && options.shouldCancel()) {
            juce::MessageManager::callAsync([finish] {
                finish({ControlledLoadStatus::Cancelled, false, {}});
            });
            return;
        }

        const auto inspection = options.inspect ? options.inspect(*staged) : LoadInspection{};
        if ((!options.allowMissingMedia && inspection.missingMediaCount > 0) ||
            (!options.allowUnavailableDevices && inspection.unavailableDeviceCount > 0)) {
            juce::MessageManager::callAsync([finish, inspection] {
                finish({ControlledLoadStatus::Conflict, false, inspection});
            });
            return;
        }

        juce::MessageManager::callAsync([this, staged, file, recoveredFromAutosave, recovery,
                                         startingRevision, shouldCancel = options.shouldCancel,
                                         inspection, onBeforeCommit, finish]() mutable {
            if (shouldCancel && shouldCancel()) {
                finish({ControlledLoadStatus::Cancelled, false, inspection});
                return;
            }
            if (mutationRevision_ != startingRevision) {
                finish({ControlledLoadStatus::Conflict, false, inspection});
                return;
            }
            if (recoveredFromAutosave) {
                if (!commitRecovery(recovery, *staged, onBeforeCommit, false)) {
                    finish({ControlledLoadStatus::Failed, false, inspection});
                    return;
                }
            } else {
                commitStagedProject(*staged, file, false, onBeforeCommit, false);
            }
            finish({ControlledLoadStatus::Succeeded, recoveredFromAutosave, inspection});
        });
    });
}

bool ProjectManager::closeProject(UnsavedChangesPolicy policy) {
    if (isDirty_ && (policy == UnsavedChangesPolicy::Refuse ||
                     (policy == UnsavedChangesPolicy::AskUser && !showUnsavedChangesDialog()))) {
        return false;
    }

    beginProjectTeardown();
    deleteAutosaveFile();

    // Clear all project content from singleton managers. Source ids are
    // project-scoped like clip ids, so the pool empties here rather than in
    // clearAllClips, which the project LOAD path also calls after staging.
    TrackManager::getInstance().clearAllTracks();
    ClipManager::getInstance().clearAllClips();
    SourcePool::getInstance().clear();
    AutomationManager::getInstance().clearAll();

    // Reset state
    currentProject_ = ProjectInfo();
    isProjectOpen_ = false;
    interactiveRecoveryAllowedForCurrentOpen_ = true;
    seedCurrentProjectFromConfig();
    currentFile_ = juce::File();
    mediaDirectory_ = juce::File();
    UndoManager::getInstance().clearHistory();
    clearDirty();
    notifyProjectClosed();

    return true;
}

// ============================================================================
// Project State
// ============================================================================

juce::String ProjectManager::getProjectName() const {
    if (currentFile_.existsAsFile()) {
        return currentFile_.getFileNameWithoutExtension();
    }
    return currentProject_.name;
}

void ProjectManager::setTempo(double tempo) {
    const double clampedTempo = clampBpm(tempo);
    if (currentProject_.tempo != clampedTempo) {
        currentProject_.tempo = clampedTempo;
        markDirty();
        for (auto* listener : listeners_)
            listener->projectPropertiesChanged();
    }
}

void ProjectManager::setTimeSignature(int numerator, int denominator) {
    const int clampedNumerator = clampTimeSignatureValue(numerator);
    const int clampedDenominator = clampTimeSignatureValue(denominator);
    if (currentProject_.timeSignatureNumerator != clampedNumerator ||
        currentProject_.timeSignatureDenominator != clampedDenominator) {
        currentProject_.timeSignatureNumerator = clampedNumerator;
        currentProject_.timeSignatureDenominator = clampedDenominator;
        markDirty();
        for (auto* listener : listeners_)
            listener->projectPropertiesChanged();
    }
}

void ProjectManager::setTimeSignatureChanges(std::vector<ProjectTimeSignatureChange> changes) {
    changes = normalizedTimeSignatureChanges(std::move(changes));
    if (currentProject_.timeSignatureChanges == changes)
        return;
    currentProject_.timeSignatureChanges = std::move(changes);
    markDirty();
    for (auto* listener : listeners_)
        listener->projectPropertiesChanged();
}

void ProjectManager::setKey(int root, int quality) {
    root = juce::jlimit(-1, 11, root);
    quality = juce::jlimit(0, 1, quality);
    if (currentProject_.keyRoot != root || currentProject_.keyQuality != quality) {
        currentProject_.keyRoot = root;
        currentProject_.keyQuality = quality;
        markDirty();
        for (auto* listener : listeners_)
            listener->projectPropertiesChanged();
    }
}

void ProjectManager::setLoopSettings(bool enabled, double startBeats, double endBeats) {
    if (currentProject_.loopEnabled != enabled || currentProject_.loopStartBeats != startBeats ||
        currentProject_.loopEndBeats != endBeats) {
        currentProject_.loopEnabled = enabled;
        currentProject_.loopStartBeats = startBeats;
        currentProject_.loopEndBeats = endBeats;
        markDirty();
        for (auto* listener : listeners_)
            listener->projectPropertiesChanged();
    }
}

SceneId ProjectManager::appendSessionScene() {
    const auto index = static_cast<int>(currentProject_.scenes.size());
    const auto id = currentProject_.nextSceneId++;
    currentProject_.scenes.push_back(makeDefaultProjectScene(id, index));
    markDirty();
    for (auto* listener : listeners_)
        listener->projectPropertiesChanged();
    return id;
}

bool ProjectManager::removeLastSessionScene() {
    if (currentProject_.scenes.size() <= 1)
        return false;
    currentProject_.scenes.pop_back();
    markDirty();
    for (auto* listener : listeners_)
        listener->projectPropertiesChanged();
    return true;
}

void ProjectManager::replaceSessionScenes(std::vector<ProjectScene> scenes, SceneId nextSceneId) {
    if (currentProject_.scenes == scenes && currentProject_.nextSceneId == nextSceneId)
        return;
    currentProject_.scenes = std::move(scenes);
    currentProject_.nextSceneId = nextSceneId;
    markDirty();
    for (auto* listener : listeners_)
        listener->projectPropertiesChanged();
}

void ProjectManager::markDirty() {
    ++mutationRevision_;
    currentProject_.touch();
    if (undoableMutationDepth_ == 0) {
        ++externalRevision_;
        externalDirty_ = true;
    }
    refreshDirtyState();
}

void ProjectManager::clearDirty() {
    externalDirty_ = false;
    UndoManager::getInstance().markCurrentStateSaved();
    refreshDirtyState();
}

void ProjectManager::beginUndoableMutation() {
    ++undoableMutationDepth_;
}

void ProjectManager::endUndoableMutation() {
    jassert(undoableMutationDepth_ > 0);
    if (undoableMutationDepth_ > 0)
        --undoableMutationDepth_;

    // A command just changed project state. Most commands never call
    // markDirty() themselves, so the revision has to move here or an in-flight
    // background load would not notice edits made while it was parsing.
    ++mutationRevision_;
    currentProject_.touch();
}

void ProjectManager::setUndoHistoryDirty(bool dirty) {
    // Deliberately no revision bump. This runs from the dirty-state
    // bookkeeping, which clearDirty() drives on every save, so counting it as a
    // mutation would make saving during a background load abandon that load
    // and report that the project changed underneath it.
    if (dirty)
        currentProject_.touch();
    undoHistoryDirty_ = dirty;
    refreshDirtyState();
}

ProjectManager::UndoableMutationScope::UndoableMutationScope() {
    ProjectManager::getInstance().beginUndoableMutation();
}

ProjectManager::UndoableMutationScope::~UndoableMutationScope() {
    ProjectManager::getInstance().endUndoableMutation();
}

void ProjectManager::refreshDirtyState() {
    const bool shouldBeDirty = externalDirty_ || undoHistoryDirty_;
    if (isDirty_ != shouldBeDirty) {
        isDirty_ = shouldBeDirty;
        notifyDirtyStateChanged();
    }
}

// ============================================================================
// Listeners
// ============================================================================

void ProjectManager::addListener(ProjectManagerListener* listener) {
    if (listener != nullptr) {
        // Avoid adding the same listener multiple times
        auto it = std::ranges::find(listeners_, listener);
        if (it == listeners_.end()) {
            listeners_.push_back(listener);
        }
    }
}

void ProjectManager::removeListener(ProjectManagerListener* listener) {
    listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), listener), listeners_.end());
}

void ProjectManager::beginProjectTeardown() {
    // A save still writing finishes first, so the next open never reads a file mid-write.
    joinSaveThread();
    ++projectGeneration_;
    // An autosave in flight is of the project going away, recovery included.
    ++autosaveEpoch_;
    autosavedRevision_.reset();
    // The transport first: a listener about to drop what it built for this
    // project should not be dropping it out from under a running render.
    resetTransportForProjectBoundary();

    for (auto* listener : listeners_) {
        listener->projectTeardown();
    }
}

void ProjectManager::notifyProjectOpened() {
    for (auto* listener : listeners_) {
        listener->projectOpened(currentProject_);
    }
}

void ProjectManager::notifyProjectSaved() {
    for (auto* listener : listeners_) {
        listener->projectSaved(currentProject_);
    }
}

void ProjectManager::notifyProjectClosed() {
    for (auto* listener : listeners_) {
        listener->projectClosed();
    }
}

void ProjectManager::notifyDirtyStateChanged() {
    for (auto* listener : listeners_) {
        listener->projectDirtyStateChanged(isDirty_);
    }
}

void ProjectManager::notifyVersionsChanged() {
    for (auto* listener : listeners_)
        listener->projectVersionsChanged();
}

// ============================================================================
// Media Directories
// ============================================================================

juce::File ProjectManager::getRecordingsDirectory() const {
    if (mediaDirectory_ == juce::File())
        return {};
    return mediaDirectory_.getChildFile(kRecordingsDir);
}

juce::File ProjectManager::getRendersDirectory() const {
    if (mediaDirectory_ == juce::File())
        return {};
    return mediaDirectory_.getChildFile(kRendersDir);
}

juce::File ProjectManager::getImportedDirectory() const {
    if (mediaDirectory_ == juce::File())
        return {};
    return mediaDirectory_.getChildFile(kImportedDir);
}

std::vector<ProjectManager::MissingMediaFile> ProjectManager::getReferencedMediaFiles() const {
    std::vector<MissingMediaFile> referenced;
    std::map<juce::String, size_t> indexByPath;

    const auto add = [&referenced, &indexByPath](const juce::String& path) {
        if (path.isEmpty())
            return;

        const auto found = indexByPath.find(path);
        if (found != indexByPath.end()) {
            ++referenced[found->second].referenceCount;
            return;
        }

        indexByPath[path] = referenced.size();
        referenced.push_back({path, 1});
    };

    for (const auto& clip : ClipManager::getInstance().getClips()) {
        if (!clip.isAudio())
            continue;
        for (const auto& event : clip.audio().events)
            add(event.sourceFilePath());
        for (const auto& take : clip.audio().takes)
            add(take.filePath);
    }

    for (const auto& reference : magda::SamplerMedia::getInstance().references())
        add(reference.source.getFullPathName());

    std::ranges::sort(referenced, {}, [](const MissingMediaFile& file) { return file.path; });
    return referenced;
}

std::vector<ProjectManager::MissingMediaFile> ProjectManager::findMissingMediaFiles(
    const std::vector<MissingMediaFile>& referenced, const std::function<bool()>& shouldStop) {
    std::vector<MissingMediaFile> missing;
    for (const auto& file : referenced) {
        if (shouldStop && shouldStop())
            return {};
        const auto localFile = localFileForStoredMediaPath(file.path);
        if (localFile == juce::File{} || !localFile.existsAsFile())
            missing.push_back(file);
    }
    return missing;
}

std::vector<ProjectManager::MissingMediaFile> ProjectManager::getMissingMediaFiles() const {
    return findMissingMediaFiles(getReferencedMediaFiles());
}

juce::String ProjectManager::missingMediaFileName(juce::String path) {
    path = path.replaceCharacter('\\', '/');
    return path.fromLastOccurrenceOf("/", false, false);
}

juce::File ProjectManager::localFileForStoredMediaPath(juce::String path) {
    if (path.isEmpty())
        return {};

    const auto normalized = path.replaceCharacter('\\', '/');
    const bool hasDrive = normalized.length() >= 3 &&
                          juce::CharacterFunctions::isLetter(normalized[0]) &&
                          normalized[1] == ':' && normalized[2] == '/';
    const bool isUnc = normalized.startsWith("//");

#if JUCE_WINDOWS
    if (!hasDrive && !isUnc)
        return {};
    return juce::File(normalized.replaceCharacter('/', '\\'));
#else
    if (hasDrive || isUnc || !normalized.startsWithChar('/'))
        return {};
    return juce::File(normalized);
#endif
}

std::vector<ProjectManager::MissingMediaReplacement> ProjectManager::searchForMissingMedia(
    const std::vector<MissingMediaFile>& missing, const juce::File& directory,
    const std::function<bool()>& shouldStop) {
    if (!directory.isDirectory() || missing.empty())
        return {};

    std::map<juce::String, int> missingCountByName;
    for (const auto& file : missing)
        ++missingCountByName[missingMediaFileName(file.path).toLowerCase()];

    std::map<juce::String, std::vector<juce::File>> candidatesByName;
    for (const auto& entry :
         juce::RangedDirectoryIterator(directory, true, "*", juce::File::findFiles)) {
        if (shouldStop && shouldStop())
            return {};
        const auto file = entry.getFile();
        const auto name = file.getFileName().toLowerCase();
        if (missingCountByName.contains(name))
            candidatesByName[name].push_back(file);
    }

    // Build proposals first, then reject any replacement selected for two old
    // paths. A single kick.wav must never silently replace two different kicks.
    std::vector<MissingMediaReplacement> proposals;
    for (const auto& file : missing) {
        if (shouldStop && shouldStop())
            return {};

        const auto nameKey = missingMediaFileName(file.path).toLowerCase();
        const auto candidatesIt = candidatesByName.find(nameKey);
        if (candidatesIt == candidatesByName.end())
            continue;
        const auto& candidates = candidatesIt->second;

        if (candidates.size() == 1 && missingCountByName[nameKey] == 1) {
            proposals.push_back({file.path, candidates.front()});
            continue;
        }

        int bestScore = 0;
        int bestCount = 0;
        juce::File best;
        for (const auto& candidate : candidates) {
            const int score = commonPathSuffixLength(file.path, candidate.getFullPathName());
            if (score > bestScore) {
                bestScore = score;
                bestCount = 1;
                best = candidate;
            } else if (score == bestScore) {
                ++bestCount;
            }
        }
        // A score of one is the filename itself. Require at least one unique
        // trailing directory component before resolving duplicate names.
        if (bestScore > 1 && bestCount == 1)
            proposals.push_back({file.path, best});
    }

    std::map<juce::String, int> proposalCountByReplacement;
    for (const auto& proposal : proposals)
        ++proposalCountByReplacement[proposal.replacement.getFullPathName()];

    std::vector<MissingMediaReplacement> matches;
    for (auto& proposal : proposals)
        if (proposalCountByReplacement[proposal.replacement.getFullPathName()] == 1)
            matches.push_back(std::move(proposal));
    return matches;
}

int ProjectManager::relinkMissingMediaFiles(
    const std::vector<MissingMediaReplacement>& replacements) {
    if (replacements.empty())
        return 0;

    std::map<juce::String, juce::String> paths;
    for (const auto& replacement : replacements) {
        if (replacement.missingPath.isNotEmpty() && replacement.replacement.existsAsFile()) {
            paths[replacement.missingPath] = replacement.replacement.getFullPathName();
        }
    }
    if (paths.empty())
        return 0;

    const auto changedPaths = relinkMediaPaths([&paths](const juce::String& path) {
        const auto found = paths.find(path);
        return found == paths.end() ? juce::String{} : found->second;
    });
    if (changedPaths.empty())
        return 0;

    markDirty();
    return static_cast<int>(changedPaths.size());
}

bool ProjectManager::relinkMissingMediaFile(const juce::String& missingPath,
                                            const juce::File& replacement) {
    return relinkMissingMediaFiles({{missingPath, replacement}}) == 1;
}

void ProjectManager::createTempMediaDirectory() {
    mediaDirectory_ = createTempMediaDirectoryOnDisk();
}

void ProjectManager::ensureMediaSubdirectories(const juce::File& mediaRoot) {
    if (mediaRoot == juce::File())
        return;
    for (const auto* subdir : kMediaSubdirs) {
        mediaRoot.getChildFile(subdir).createDirectory();
    }
}

bool ProjectManager::migrateMediaFiles(PendingSave& pending, const juce::File& newDir) {
    const auto transfer = [&](const char* from, const char* to) {
        return moveMediaTree(pending.previousMedia.getChildFile(from), newDir.getChildFile(to),
                             pending.mediaPaths, OnCollision::Uniquify, pending.transfer);
    };
    for (const auto* subdir : kMediaSubdirs)
        if (!transfer(subdir, subdir))
            return false;
    for (const auto& legacy : kLegacyMediaSubdirs)
        if (!transfer(legacy.from, legacy.to))
            return false;

    relinkMediaPaths([&](const juce::String& path) {
        const auto it = pending.mediaPaths.find(path);
        return it == pending.mediaPaths.end() ? juce::String() : it->second;
    });
    return true;
}

void ProjectManager::restoreMedia(const PendingSave& pending) {
    // Only undo our own transfers. New takes made during the write keep their paths (#3855).
    std::map<juce::String, juce::String> restore;
    for (const auto& [from, to] : pending.mediaPaths) {
        const juce::File source(from);
        if (pending.transfer == MediaTransfer::Move &&
            (source.exists() || !juce::File(to).moveFileTo(source))) {
            // A failed rollback must still point at the surviving file (#3853).
            restore[from] = to;
        } else {
            restore[to] = from;
        }
    }
    const bool switched = mediaDirectory_ != pending.previousMedia;
    mediaDirectory_ = pending.previousMedia;
    relinkMediaPaths([&](const juce::String& path) {
        const auto it = restore.find(path);
        return it == restore.end() ? juce::String() : it->second;
    });
    if (switched)
        CompService::getInstance().rerenderPending();
}

void ProjectManager::foldLegacyMediaDirectories(const juce::File& mediaRoot) {
    if (mediaRoot == juce::File() || !mediaRoot.isDirectory())
        return;

    auto record = readMediaMoves(mediaRoot);

    std::map<juce::String, juce::String> moves;
    for (const auto& legacy : kLegacyMediaSubdirs)
        moveMediaTree(mediaRoot.getChildFile(legacy.from), mediaRoot.getChildFile(legacy.to), moves,
                      OnCollision::Skip, MediaTransfer::Move);

    // Record what moved before relinking. The new paths only reach the .mgd
    // when the user next saves, so without this the next load would have
    // nothing but a filename to go on.
    if (!moves.empty()) {
        for (const auto& [from, to] : moves) {
            const auto fromRel = mediaRelativePath(mediaRoot, juce::File(from));
            const auto toRel = mediaRelativePath(mediaRoot, juce::File(to));
            if (fromRel.isNotEmpty() && toRel.isNotEmpty())
                record[fromRel] = toRel;
        }
        writeMediaMoves(mediaRoot, record);
    }

    const auto resolve = [&moves, &record, &mediaRoot](const juce::String& path) -> juce::String {
        const auto it = moves.find(path);
        if (it != moves.end())
            return it->second;

        // A project folded on an earlier load but never saved still names the
        // old location in its .mgd. Only the record of what a fold actually
        // moved can say where the file went: a destination that merely shares
        // the name may be an unrelated file, and the .mgd may name something
        // that was already missing before any fold ran.
        const auto relative = mediaRelativePath(mediaRoot, juce::File(path));
        if (relative.isEmpty())
            return {};

        const auto recorded = record.find(relative);
        if (recorded == record.end())
            return {};

        const auto moved = mediaRoot.getChildFile(recorded->second);
        return moved.existsAsFile() ? moved.getFullPathName() : juce::String();
    };

    // The paths in the .mgd on disk still name folders that just went away, so
    // the project genuinely differs from its file until it is saved again.
    if (!relinkMediaPaths(resolve).empty())
        markDirty();
}

void ProjectManager::cleanupStaleTempDirectories(const juce::File& protectedDirectory,
                                                 const juce::File& tempRootOverride) {
    auto cutoff = juce::Time::getCurrentTime() - juce::RelativeTime::days(kStaleTempDays);
    auto& manager = getInstance();
    std::set<juce::String> retainedMedia;
    for (const auto& entry : manager.recoverySession().entries(true))
        retainedMedia.insert(entry.mediaDirectory);
    for (const auto& entry : manager.getRecoveryEntries())
        retainedMedia.insert(entry.mediaDirectory);

    const auto roots = tempRootOverride == juce::File() ? getTempRoots()
                                                        : std::vector<juce::File>{tempRootOverride};
    for (const auto& root : roots) {
        const auto tempRoot = root.getChildFile(kTempRootDir);
        if (!tempRoot.isDirectory())
            continue;

        for (const auto& entry :
             juce::RangedDirectoryIterator(tempRoot, false, "*", juce::File::findDirectories)) {
            const auto dir = entry.getFile();
            if (!dir.getFileName().startsWith(kTempPrefix))
                continue;
            if (protectedDirectory != juce::File() && dir == protectedDirectory)
                continue;
            if (retainedMedia.contains(dir.getFullPathName()))
                continue;
            if (dir.getLastModificationTime() < cutoff)
                dir.deleteRecursively();
        }
    }
}

// ============================================================================
// Auto-Save
// ============================================================================

void ProjectManager::setAutoSaveEnabled(bool enabled, int intervalSeconds) {
    autoSaveEnabled_ = enabled;
    if (enabled) {
        startAutoSaveTimer(intervalSeconds * 1000);
    } else {
        autoSaveTimer_.reset();
        autosaveCapture_.reset();
    }
}

void ProjectManager::autoSaveTick() {
    autosaveInBackground();
}

bool ProjectManager::autosaveWanted() {
    if (!autoSaveEnabled_ || !isDirty_)
        return false;
    if (autosavedRevision_ != mutationRevision_ || !recoverySession().snapshot().existsAsFile())
        return true;
    // Nothing changed since the last snapshot, so capturing again would only cost time (#3739),
    // unless it skipped plugins and the transport has stopped to let them be read.
    return !autosavedPluginsCurrent_ && !(isTransportRunning && isTransportRunning());
}

void ProjectManager::autosaveInBackground() {
    // One at a time, and not beside a save: a tick while either runs waits for the next.
    if (autosaveInFlight_ != juce::File() || saveInFlight_ || autosaveCapture_ || !autosaveWanted())
        return;
    if (!onBeforeAutosave || !pluginStateCaptures) {
        writeAutosaveInBackground(true, true);
        return;
    }
    // Playing, the snapshot keeps the plugin states the model already holds.
    if (isTransportRunning && isTransportRunning()) {
        writeAutosaveInBackground(false, false);
        return;
    }
    autosaveCapture_ = std::make_unique<AutosaveCapture>();
    autosaveCapture_->steps = pluginStateCaptures();
    autosaveCapture_->epoch = autosaveEpoch_;
    autosaveCapture_->revision = mutationRevision_;
    runAutosaveCaptureStep();
}

/**
 * @brief Read one plugin, then come back on the next message-loop turn for the next: the UI
 * waits for the slowest plugin rather than for all of them (4.9 s on a 34-plugin project).
 *
 * A save, a replaced project or autosave switched off drops the capture. A transport started
 * midway ends the reads; the rest keep the states the model holds.
 */
void ProjectManager::runAutosaveCaptureStep() {
    if (autosaveCapture_ == nullptr)
        return;
    if (!autoSaveEnabled_ || saveInFlight_ || !isDirty_ ||
        autosaveCapture_->epoch != autosaveEpoch_) {
        autosaveCapture_.reset();
        return;
    }

    const bool transportRunning = isTransportRunning && isTransportRunning();
    if (!transportRunning && autosaveCapture_->next < autosaveCapture_->steps.size()) {
        // Moved out first: a step drains engine work that may end this capture.
        auto step = std::move(autosaveCapture_->steps[autosaveCapture_->next++]);
        step();
        if (autosaveCapture_ == nullptr)
            return;
        if (autosaveCapture_->next < autosaveCapture_->steps.size()) {
            juce::MessageManager::callAsync([] { getInstance().runAutosaveCaptureStep(); });
            return;
        }
    }

    // An edit during the reads may have moved a plugin away from the path its step reads.
    const bool pluginsCurrent = autosaveCapture_->next == autosaveCapture_->steps.size() &&
                                autosaveCapture_->revision == mutationRevision_;
    autosaveCapture_.reset();
    writeAutosaveInBackground(false, pluginsCurrent);
}

void ProjectManager::writeAutosaveInBackground(bool readPlugins, bool pluginsCurrent) {
    auto pending = prepareAutosave(readPlugins);
    if (!pending)
        return;
    pending->pluginsCurrent = pluginsCurrent;

    joinAutosaveThread();
    autosaveInFlight_ = pending->target;
    autosaveThread_ = std::thread([pending = std::move(*pending)]() mutable {
        const bool written = writeAutosave(pending);
        juce::MessageManager::callAsync([pending = std::move(pending), written] {
            ProjectManager::getInstance().commitAutosave(pending, written);
        });
    });
}

void ProjectManager::joinAutosaveThread() {
    if (autosaveThread_.joinable())
        autosaveThread_.join();
}

RecoverySession& ProjectManager::recoverySession() {
    const auto root = paths::dataDir().getChildFile("autosave").getChildFile("sessions");
    if (!recoverySession_ || recoverySession_->root() != root) {
        const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        const auto build = executable.getFullPathName() + " | " + MAGDA_VERSION +
#if JUCE_DEBUG
                           " | Debug";
#else
                           " | Release";
#endif
        recoverySession_ = std::make_unique<RecoverySession>(root, build);
    }
    return *recoverySession_;
}

void ProjectManager::startRecoverySession() {
    recoverySession();
    cleanupRecovery();
}

juce::File ProjectManager::getAutosaveFile() {
    return recoverySession().snapshot();
}

bool ProjectManager::performAutosave() {
    auto pending = prepareAutosave();
    return pending && commitAutosave(*pending, writeAutosave(*pending));
}

std::optional<ProjectManager::PendingAutosave> ProjectManager::prepareAutosave(bool readPlugins) {
    if (!autosaveWanted())
        return std::nullopt;
    const auto target = recoverySession().nextSnapshot();
    if (target == juce::File())
        return std::nullopt;
    if (readPlugins || !onBeforeAutosave) {
        if (onBeforeSave)
            onBeforeSave();
    } else {
        onBeforeAutosave();
    }

    ProjectInfo info = currentProject_;
    info.version = MAGDA_VERSION;
    info.autosaveMediaDirectory =
        currentFile_ == juce::File() ? mediaDirectory_.getFullPathName() : juce::String();
    PendingAutosave pending;
    pending.target = target;
    pending.epoch = autosaveEpoch_;
    pending.revision = mutationRevision_;
    pending.entry.name = info.name;
    pending.entry.version = MAGDA_VERSION;
    pending.entry.originalFile = currentFile_.getFullPathName();
    pending.entry.mediaDirectory = info.autosaveMediaDirectory;
    pending.entry.created = info.createdAt;
    pending.entry.edited = info.lastModified;
    pending.entry.saved = juce::Time::getCurrentTime();
    pending.entry.tracks = static_cast<int>(TrackManager::getInstance().getTracks().size());
    pending.entry.clips = static_cast<int>(ClipManager::getInstance().getClips().size());

    // A copy of its own: the writer reads it off this thread while the model moves on.
    pending.document = ProjectSerializer::serializeProject(info, target).clone();
    return pending;
}

bool ProjectManager::writeAutosave(const PendingAutosave& pending) {
    if (ProjectSerializer::writeDocument(pending.target, pending.document))
        return true;
    pending.target.deleteFile();
    return false;
}

bool ProjectManager::commitAutosave(const PendingAutosave& pending, bool written) {
    if (autosaveInFlight_ == pending.target)
        autosaveInFlight_ = juce::File();
    if (!written || pending.epoch != autosaveEpoch_ || !recoverySession_) {
        pending.target.deleteFile();
        return false;
    }
    if (!recoverySession_->commit(pending.entry, pending.target))
        return false;
    autosavedRevision_ = pending.revision;
    autosavedPluginsCurrent_ = pending.pluginsCurrent;
    return true;
}

void ProjectManager::deleteAutosaveFile() {
    ++autosaveEpoch_;
    autosavedRevision_.reset();
    if (recoverySession_) {
        recoverySession_->clear();
        if (recoverySession_->snapshot().existsAsFile())
            return;
    }
    if (currentFile_ == juce::File() && isManagedTempMediaDirectory(mediaDirectory_))
        mediaDirectory_.deleteRecursively();
}

RecoveryEntry ProjectManager::inspectLegacyRecovery(const juce::File& file) {
    RecoveryEntry entry;
    if (!file.existsAsFile() || !file.hasFileExtension("autosave"))
        return entry;
    if (file.getParentDirectory().getChildFile("session.json").existsAsFile()) {
        for (const auto& candidate : getInstance().recoverySession().entries())
            if (candidate.snapshot == file)
                return candidate;
        return entry;
    }
    entry.snapshot = file;
    entry.saved = file.getLastModificationTime();
    entry.name = file.getFileNameWithoutExtension();
    if (file.getFileName().endsWithIgnoreCase(".mgd.autosave"))
        entry.originalFile =
            file.getSiblingFile(file.getFileNameWithoutExtension()).getFullPathName();
    StagedProjectData staged;
    if (ProjectSerializer::loadAndStage(file, staged)) {
        entry.name = staged.info.name;
        entry.version = staged.info.version;
        entry.created = staged.info.createdAt;
        entry.edited = staged.info.lastModified;
        entry.mediaDirectory = staged.info.autosaveMediaDirectory;
        entry.tracks = static_cast<int>(staged.tracks.size());
        entry.clips = static_cast<int>(staged.clips.size());
    }
    return entry;
}

std::vector<RecoveryEntry> ProjectManager::getRecoveryEntries() {
    auto entries = recoverySession().entries();
    const auto legacy = inspectLegacyRecovery(
        paths::dataDir().getChildFile("autosave").getChildFile("Untitled.autosave"));
    if (legacy.snapshot.existsAsFile())
        entries.push_back(legacy);
    return entries;
}

RecoveryEntry ProjectManager::getStartupRecovery() {
    return recoverySession().startupCandidate();
}

bool ProjectManager::markRecoveryOffered(const RecoveryEntry& entry) {
    return recoverySession().markOffered(entry);
}

bool ProjectManager::discardRecovery(const RecoveryEntry& entry) {
    const bool legacy =
        entry.directory == juce::File() && entry.snapshot.hasFileExtension("autosave");
    const bool removed = legacy ? entry.snapshot.deleteFile() : recoverySession().discard(entry);
    if (!removed)
        return false;
    const juce::File media(entry.mediaDirectory);
    bool referenced = media == mediaDirectory_;
    for (const auto& retained : recoverySession().entries(true))
        referenced |= retained.mediaDirectory == entry.mediaDirectory;
    if (!referenced && isManagedTempMediaDirectory(media))
        media.deleteRecursively();
    return true;
}

void ProjectManager::cleanupRecovery() {
    const auto cutoff =
        juce::Time::getCurrentTime() - juce::RelativeTime::days(kRecoveryRetentionDays);
    for (const auto& entry : getRecoveryEntries())
        if (entry.saved < cutoff)
            discardRecovery(entry);
    recoverySession().pruneEmptySessions();
}

void ProjectManager::prepareForCleanShutdown(const juce::File& copiedDataDirectory) {
    autoSaveEnabled_ = false;
    autoSaveTimer_.reset();
    autosaveCapture_.reset();
    // A snapshot still being written is never committed now: its commit would follow the finish.
    ++autosaveEpoch_;
    joinSaveThread();
    joinAutosaveThread();
    if (autosaveInFlight_ != juce::File()) {
        autosaveInFlight_.deleteFile();
        autosaveInFlight_ = juce::File();
    }
    bool retainedSnapshot = false;
    if (recoverySession_) {
        recoverySession_->finish(
            copiedDataDirectory == juce::File()
                ? juce::File()
                : copiedDataDirectory.getChildFile("autosave").getChildFile("sessions"));
        retainedSnapshot = recoverySession_->snapshot().existsAsFile();
        recoverySession_.reset();
    }
    if (!retainedSnapshot && currentFile_ == juce::File() &&
        isManagedTempMediaDirectory(mediaDirectory_))
        mediaDirectory_.deleteRecursively();
}

juce::String ProjectManager::describeRecovery(const RecoveryEntry& entry) {
    const auto date = [](juce::Time time) {
        return time.toMilliseconds() == 0 ? juce::String("Unknown") : time.toString(true, true);
    };
    return "Project: " + entry.name + "\nCreated: " + date(entry.created) +
           "\nLast edited: " + date(entry.edited) + "\nAutosaved: " + date(entry.saved) +
           "\nTracks: " + juce::String(entry.tracks) + "   Clips: " + juce::String(entry.clips) +
           "\nMAGDA version: " + (entry.version.isEmpty() ? "Unknown" : entry.version) +
           (entry.originalFile.isEmpty() ? juce::String() : "\nFile: " + entry.originalFile) +
           (entry.build.isEmpty() ? juce::String() : "\nBuild: " + entry.build);
}

ProjectManager::RecoveryChoice ProjectManager::promptRecovery(const RecoveryEntry& entry,
                                                              bool atStartup) {
    const auto message =
        describeRecovery(entry) +
        (atStartup ? "\n\nThe previous session did not close cleanly. You can recover this project "
                     "now, or find it later under File > Recover Unsaved Project."
                   : "\n\nWould you like to recover this project?");
    const int result = juce::AlertWindow::showYesNoCancelBox(
        juce::AlertWindow::QuestionIcon, "Recover Unsaved Project", message, "Recover", "Discard",
        atStartup ? "Later" : "Cancel");
    return result == 1   ? RecoveryChoice::Recover
           : result == 2 ? RecoveryChoice::Discard
                         : RecoveryChoice::Cancel;
}

bool ProjectManager::recoverProject(const RecoveryEntry& entry,
                                    const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                                    UnsavedChangesPolicy policy) {
    StagedProjectData staged;
    if (!ProjectSerializer::loadAndStage(entry.snapshot, staged)) {
        reportLoadFailure(entry.snapshot);
        lastError_ = "The autosave could not be recovered. It has been kept so you can try again.";
        return false;
    }
    if (isDirty_ && (policy == UnsavedChangesPolicy::Refuse ||
                     (policy == UnsavedChangesPolicy::AskUser && !showUnsavedChangesDialog())))
        return false;
    return commitRecovery(entry, staged, onBeforeCommit);
}

bool ProjectManager::commitRecovery(const RecoveryEntry& entry, StagedProjectData& staged,
                                    const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                                    bool allowInteractiveRecovery) {
    // Publish an owned copy before consuming the source, including when autosave
    // is disabled. A second crash must still have a recoverable snapshot.
    const auto previousMedia = mediaDirectory_;
    const bool legacy =
        entry.directory == juce::File() && entry.snapshot.hasFileExtension("autosave");
    const bool adopted =
        legacy ? recoverySession().write(
                     entry, [&](const juce::File& file) { return entry.snapshot.copyFileTo(file); })
               : recoverySession().adopt(entry);
    if (!adopted) {
        lastError_ = "Could not claim the autosave. The original recovery file has been kept.";
        return false;
    }
    if (legacy)
        entry.snapshot.deleteFile();

    if (entry.originalFile.isNotEmpty()) {
        commitStagedProject(staged, juce::File(entry.originalFile), true, onBeforeCommit,
                            allowInteractiveRecovery);
    } else {
        beginProjectTeardown();
        if (onBeforeCommit)
            onBeforeCommit(staged.info);
        ProjectSerializer::commitStaged(staged);
        currentProject_ = staged.info;
        currentProject_.filePath.clear();
        currentProject_.autosaveMediaDirectory.clear();
        currentFile_ = juce::File();
        isProjectOpen_ = true;
        interactiveRecoveryAllowedForCurrentOpen_ = allowInteractiveRecovery;
        const juce::File recoveredMedia(entry.mediaDirectory);
        if (isManagedTempMediaDirectory(recoveredMedia))
            mediaDirectory_ = recoveredMedia;
        else
            createTempMediaDirectory();
        ensureMediaSubdirectories(mediaDirectory_);
        UndoManager::getInstance().clearHistory();
        clearDirty();
        markDirty();
        currentProject_.lastModified = staged.info.lastModified;
        notifyProjectOpened();
        if (onAfterLoad)
            onAfterLoad(currentProject_);
    }
    if (previousMedia != mediaDirectory_ && isManagedTempMediaDirectory(previousMedia))
        previousMedia.deleteRecursively();
    return true;
}

bool ProjectManager::showUnsavedChangesDialog() {
    // Modal dialog: returns 1 for "Save", 2 for "Don't Save", 0 for "Cancel"
    const auto title = juce::String(juce::CharPointer_UTF8("Save changes to \xe2\x80\x9c")) +
                       getProjectName() + juce::String(juce::CharPointer_UTF8("\xe2\x80\x9d?"));
    int result = juce::AlertWindow::showYesNoCancelBox(
        juce::AlertWindow::QuestionIcon, title, "Your changes will be lost if you don't save them.",
        "Save", "Don't Save", "Cancel");

    if (result == 0) {
        // Cancel — abort the operation. Empty lastError_ so callers can
        // distinguish "user cancelled" from "save actually failed" and
        // suppress the spurious error dialog they would otherwise show.
        lastError_.clear();
        return false;
    }

    if (result == 1) {
        // Save — attempt to save, abort if save fails
        if (!currentFile_.getFullPathName().isEmpty() && !requiresV1ProjectCopy()) {
            if (!saveProject()) {
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                       "Save Failed",
                                                       "Could not save project: " + lastError_);
                return false;
            }
        } else {
            // Untitled project: run the Save-As file picker inline rather than
            // dead-ending with a "use Save As first" prompt and aborting the
            // outer New/Open/Close flow. JUCE_MODAL_LOOPS_PERMITTED is on for
            // this build, so a modal FileChooser is fine here.
            juce::FileChooser chooser(
                "Save Project As",
                juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.mgd", true);
            if (!chooser.browseForFileToSave(true)) {
                // User cancelled the chooser — treat as overall cancel.
                lastError_.clear();
                return false;
            }
            auto file = chooser.getResult();
            if (!file.getFileExtension().equalsIgnoreCase(".mgd"))
                file = file.withFileExtension("mgd");
            const auto replaced = projectReplacedUnasked(file, chooser.getResult());
            if (replaced != juce::File{} &&
                !juce::AlertWindow::showOkCancelBox(
                    juce::AlertWindow::WarningIcon, tr("dialogs.overwrite_project.title"),
                    tr("dialogs.overwrite_project.body").replace("{0}", replaced.getFullPathName()),
                    tr("dialogs.overwrite"), tr("dialogs.cancel"))) {
                lastError_.clear();
                return false;
            }
            if (!saveProjectAs(file)) {
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                       "Save Failed",
                                                       "Could not save project: " + lastError_);
                return false;
            }
        }
    }

    // result == 2: Don't Save — proceed without saving
    return true;
}

}  // namespace magda
