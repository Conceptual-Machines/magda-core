// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "ProjectInfo.hpp"
#include "RecoverySession.hpp"
#include "serialization/ProjectStore.hpp"

namespace magda {

struct StagedProjectData;

/**
 * @brief Listener interface for project lifecycle events
 */
class ProjectManagerListener {
  public:
    virtual ~ProjectManagerListener() = default;

    /**
     * @brief Called when the current project's runtime is over
     *
     * Fired by every path that replaces the project - load, import, new,
     * close - after the transport has stopped and before the model is
     * cleared. A listener that has to drop what it built for the outgoing
     * project does it here rather than inferring the gap from an empty model
     * (#2576).
     */
    virtual void projectTeardown() {}

    /**
     * @brief Called when a project is opened or created
     */
    virtual void projectOpened(const ProjectInfo& info) {
        juce::ignoreUnused(info);
    }

    /**
     * @brief Called when a project is saved
     */
    virtual void projectSaved(const ProjectInfo& info) {
        juce::ignoreUnused(info);
    }

    /**
     * @brief Called when a project is closed
     */
    virtual void projectClosed() {}

    /**
     * @brief Called when the project dirty state changes
     * @param isDirty True if there are unsaved changes
     */
    virtual void projectDirtyStateChanged(bool isDirty) {
        juce::ignoreUnused(isDirty);
    }

    /// Tempo, time signature, loop settings, or another persisted project
    /// property changed without replacing the project.
    virtual void projectPropertiesChanged() {}

    /// A version was committed; a restore reports through projectOpened instead.
    virtual void projectVersionsChanged() {}
};

/**
 * @brief Singleton manager for project lifecycle and dirty state tracking
 *
 * Handles new/open/save/close operations and tracks unsaved changes.
 */
class ProjectManager {
  public:
    static ProjectManager& getInstance();

    // Prevent copying
    ProjectManager(const ProjectManager&) = delete;
    ProjectManager& operator=(const ProjectManager&) = delete;

    // ========================================================================
    // Project Lifecycle
    // ========================================================================

    /**
     * @brief Create a new empty project
     * @return true on success
     */
    enum class UnsavedChangesPolicy { AskUser, Refuse, Discard };
    enum class AutosaveRecoveryPolicy { Fail, Recover, Ignore };

    struct LoadInspection {
        int missingMediaCount = 0;
        int unavailableDeviceCount = 0;
    };

    struct ControlledLoadOptions {
        UnsavedChangesPolicy unsavedChanges = UnsavedChangesPolicy::Refuse;
        AutosaveRecoveryPolicy autosaveRecovery = AutosaveRecoveryPolicy::Fail;
        bool allowMissingMedia = false;
        bool allowUnavailableDevices = false;
        std::function<bool()> shouldCancel;
        std::function<LoadInspection(const StagedProjectData&)> inspect;
    };

    enum class ControlledLoadStatus {
        Succeeded,
        Cancelled,
        Conflict,
        NotFound,
        InvalidFormat,
        Failed,
    };

    struct ControlledLoadResult {
        ControlledLoadStatus status = ControlledLoadStatus::Failed;
        bool recoveredAutosave = false;
        LoadInspection inspection;
    };

    bool newProject(UnsavedChangesPolicy policy = UnsavedChangesPolicy::AskUser);

    /** Copy Config's new-project preferences into a ProjectInfo snapshot. */
    static void seedProjectFromConfig(ProjectInfo& project);

    /** Capture only the creation settings used by legacy loads and imports. Call on the UI thread.
     */
    static ProjectCreationSettings captureCreationSettingsFromConfig();

    /** Explicitly replace the open project's palette with the current Preferences palette. */
    void applyConfigPaletteToCurrentProject();

    /**
     * Seed the initial or closed-project placeholder after Config has been loaded.
     * This does not notify listeners or mark the project dirty.
     */
    void seedCurrentProjectFromConfig();

    /**
     * @brief Save project to current file
     * @return true on success, false if no current file or save failed
     */
    bool saveProject();
    /// saveProject() with the write off the message thread; @p onDone gets the result.
    void saveProjectInBackground(std::function<void(bool)> onDone);

    /// A v0 project must be saved into a separate v1 project folder.
    bool requiresV1ProjectCopy() const;

    std::uint64_t getProjectGeneration() const {
        return projectGeneration_;
    }

    /// What a Save As does with the media the project is carrying.
    enum class MediaTransfer {
        /// The project is moving: its media goes with it, and the project it was
        /// saved from no longer has any.
        Move,
        /// Both projects stay playable: the new one gets copies and the one
        /// being saved from keeps the files its .mgd still names (#2437).
        Copy,
    };

    /**
     * @brief Save project to a new file
     * @param file Target file path
     * @param transfer What happens to the media folder. An untitled project's temp media
     *        always moves.
     * @return true on success
     */
    bool saveProjectAs(const juce::File& file, MediaTransfer transfer = MediaTransfer::Copy);

    /**
     * @brief Save As whose compression and disk write run off the message thread (#3738).
     *
     * The model is read here; @p onDone gets the result on the message thread. An edit made
     * while the file is written leaves the project dirty.
     */
    void saveProjectInBackground(const juce::File& file, std::function<void(bool)> onDone,
                                 MediaTransfer transfer = MediaTransfer::Copy);

    /** Resolve the on-disk .mgd written by Save As, including its wrapper folder. */
    static juce::File saveTargetFor(const juce::File& file);

    /**
     * @brief The other project that saving to @p file would replace without the file dialog
     * having asked, or an empty file.
     * @param confirmed The path the dialog returned, which is the only one it checked (#3775).
     */
    juce::File projectReplacedUnasked(const juce::File& file, const juce::File& confirmed) const;

    /** @brief Saves the project and freezes it as the next version (#3131).
     *  The first commit converts the project to its store. A never-saved project fails. */
    bool commitVersion(const juce::String& message);

    /** @brief Reopens the project as version @p number, committing the open state first unless a
     *  version holds it. Like an open, it clears undo history; that commit is the way back. */
    bool restoreVersion(int number,
                        const std::function<void(const ProjectInfo&)>& onBeforeCommit = nullptr);

    /// The open project's versions, oldest first; empty when it is not versioned.
    std::vector<ProjectVersion> getVersions() const;

    /** @brief Where the open state stands against the versions (#3132). */
    struct WorkingVersionState {
        /// The version holding the open state; 0 when it is unsaved or none holds it.
        int matches = 0;
        /// The version it descends from: the one restored, else the latest; 0 when none.
        int since = 0;
    };
    WorkingVersionState getWorkingVersionState() const;

    /**
     * @brief Load project from file (synchronous)
     * @param file Source file path
     * @param onBeforeCommit Optional callback invoked after staging but before committing data.
     *                       Use this to set tempo/time sig on the audio engine so that clip sync
     *                       uses the correct BPM. Receives the loaded ProjectInfo.
     * @param allowInteractiveRecovery false keeps the missing-media prompt away, for a caller
     *                       that brings the files in itself (#3665).
     * @return true on success
     */
    bool loadProject(const juce::File& file,
                     const std::function<void(const ProjectInfo&)>& onBeforeCommit = nullptr,
                     bool allowInteractiveRecovery = true);

    /**
     * @brief Make staged data the open project, as both load paths do after staging.
     *
     * @p file is where the project is saved, and decides its media directory.
     * @p recoveredFromAutosave leaves the project dirty so the user saves it properly.
     */
    void commitStagedProject(StagedProjectData& staged, const juce::File& file,
                             bool recoveredFromAutosave,
                             const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                             bool allowInteractiveRecovery = true);

    bool interactiveRecoveryAllowedForCurrentOpen() const {
        return interactiveRecoveryAllowedForCurrentOpen_;
    }

    /**
     * @brief Export the current project to a .dawproject interchange archive.
     */
    bool exportDawProject(const juce::File& file);

    /**
     * @brief Import a .dawproject archive as a new unsaved Magda project.
     *
     * Heavy I/O (zip extraction, embedded-audio unpacking, XML parse) runs on a
     * background thread; commit + notifications happen on the message thread.
     * Mirrors loadProjectAsync so a large import does not freeze the UI.
     * @param onComplete (success, errorMessage); empty error on user cancel.
     */
    void importDawProjectAsync(const juce::File& file,
                               const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                               const std::function<void(bool, const juce::String&)>& onComplete);

    /**
     * @brief Load project asynchronously (heavy I/O on background thread, commit on message thread)
     * @param file Source file path
     * @param onBeforeCommit Callback invoked on message thread before committing staged data.
     *                       Use this to set tempo/time sig on the audio engine so that clip sync
     *                       uses the correct BPM. Receives the loaded ProjectInfo.
     * @param onComplete Callback invoked on message thread after commit: (success, errorMessage)
     */
    void loadProjectAsync(const juce::File& file,
                          const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                          const std::function<void(bool, const juce::String&)>& onComplete);

    void loadProjectAsyncControlled(const juce::File& file, ControlledLoadOptions options,
                                    const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                                    const std::function<void(ControlledLoadResult)>& onComplete);

    /**
     * @brief Close current project
     * @return true on success, false if user cancels due to unsaved changes
     */
    bool closeProject(UnsavedChangesPolicy policy = UnsavedChangesPolicy::AskUser);

    // ========================================================================
    // Project State
    // ========================================================================

    /**
     * @brief Check if there are unsaved changes
     */
    bool hasUnsavedChanges() const {
        return isDirty_;
    }

    /**
     * @brief Get current project file path
     */
    juce::File getCurrentProjectFile() const {
        return currentFile_;
    }

    /**
     * @brief Get current project info
     */
    const ProjectInfo& getCurrentProjectInfo() const {
        return currentProject_;
    }

    /**
     * @brief Get mutable project info (for capturing live state before save)
     */
    ProjectInfo& getMutableProjectInfo() {
        return currentProject_;
    }

    /**
     * @brief Check if a project is currently open
     */
    bool hasOpenProject() const {
        return isProjectOpen_;
    }

    /**
     * @brief Get the project name (filename without extension)
     */
    juce::String getProjectName() const;

    /**
     * @brief Set project tempo
     */
    void setTempo(double tempo);

    /**
     * @brief Set project time signature
     */
    void setTimeSignature(int numerator, int denominator);

    /** Replace the time signature changes along the arrangement (#3858). */
    void setTimeSignatureChanges(std::vector<ProjectTimeSignatureChange> changes);

    /**
     * @brief Set the project key; root -1 clears it
     */
    void setKey(int root, int quality);

    /**
     * @brief Set project loop settings
     */
    void setLoopSettings(bool enabled, double startBeats, double endBeats);

    /** Append one durable Session scene and return its stable identity. */
    SceneId appendSessionScene();

    /** Remove the final Session scene metadata. Callers own occupied-slot policy. */
    bool removeLastSessionScene();

    /** Atomically replace ordered scene metadata for lifecycle commands/undo. */
    void replaceSessionScenes(std::vector<ProjectScene> scenes, SceneId nextSceneId);

    /**
     * @brief Check if the project has unsaved changes
     */
    bool isDirty() const {
        return isDirty_;
    }

    /**
     * @brief Show unsaved changes dialog and ask whether to proceed
     * @return true if the user chooses to proceed, false if cancelled
     */
    bool showUnsavedChangesDialog();

    /**
     * @brief Mark project as dirty (unsaved changes)
     * Called by managers when data changes
     */
    void markDirty();

    // ========================================================================
    // Listeners
    // ========================================================================

    void addListener(ProjectManagerListener* listener);
    void removeListener(ProjectManagerListener* listener);

    /**
     * @brief Callback invoked before saving to capture live state (e.g., plugin native state)
     * Set by AudioBridge or the audio engine at initialization.
     */
    std::function<void()> onBeforeSave;

    /// What the timer's autosave captures instead of onBeforeSave: the same, minus plugin reads.
    std::function<void()> onBeforeAutosave;

    /**
     * @brief One step per hosted plugin, each reading that plugin into the model. The timer's
     * autosave runs one per message-loop turn, so the UI runs between reads.
     */
    std::function<std::vector<std::function<void()>>()> pluginStateCaptures;

    /// True while the transport plays or records: the timer's autosave then reads no plugin,
    /// because a read suspends it.
    std::function<bool()> isTransportRunning;

    /**
     * @brief Callback invoked after loading a project to restore UI state (zoom, view mode)
     */
    std::function<void(const ProjectInfo&)> onAfterLoad;

    /**
     * @brief Get last error message from failed operation
     */
    const juce::String& getLastError() const {
        return lastError_;
    }

    // ========================================================================
    // Auto-Save
    // ========================================================================

    /**
     * @brief Enable or disable auto-save
     * @param enabled Whether auto-save is active
     * @param intervalSeconds Interval between auto-save checks (default 60s)
     */
    void setAutoSaveEnabled(bool enabled, int intervalSeconds = 60);

    bool isAutoSaveEnabled() const {
        return autoSaveEnabled_;
    }

    /** Run the same dirty/enabled check and save used by the autosave timer, all on this thread. */
    bool performAutosave();

    /// The timer's autosave: plugins read one per message-loop turn, the file written off it.
    void autosaveInBackground();

    /** @brief An autosave between its steps: the document built on the message thread, where it
     *         goes, and the project state it was taken from. */
    struct PendingAutosave {
        juce::var document;
        juce::File target;
        RecoveryEntry entry;
        std::uint64_t epoch = 0;
        std::uint64_t revision = 0;
        /// False when a plugin was not read for it: playing, or the project changed mid-read.
        bool pluginsCurrent = true;
    };

    /// The autosave's steps (#3675): prepare and commit on the message thread, write on any. The
    /// timer writes on a thread of its own; a save, open or close in between makes the commit drop
    /// it.
    std::optional<PendingAutosave> prepareAutosave(bool readPlugins = true);

    /** @brief A save between its steps, as autosave splits them. */
    struct PendingSave {
        juce::var document;
        juce::File file;
        juce::String name;
        std::uint64_t generation = 0;
        std::uint64_t sequence = 0;
        std::uint64_t historyState = 0;
        std::uint64_t externalRevision = 0;
        juce::File previousMedia;
        MediaTransfer transfer = MediaTransfer::Copy;
        std::map<juce::String, juce::String> mediaPaths;
    };
    std::optional<PendingSave> prepareSave(const juce::File& file, MediaTransfer transfer);
    static bool writeSave(const PendingSave& pending, juce::String& error);
    bool commitSave(PendingSave pending, bool written, const juce::String& error);
    static bool writeAutosave(const PendingAutosave& pending);
    bool commitAutosave(const PendingAutosave& pending, bool written);

    void startRecoverySession();
    juce::File getAutosaveFile();
    RecoveryEntry getStartupRecovery();
    std::vector<RecoveryEntry> getRecoveryEntries();
    static RecoveryEntry inspectLegacyRecovery(const juce::File& file);
    bool discardRecovery(const RecoveryEntry& entry);
    void cleanupRecovery();

    enum class RecoveryChoice { Recover, Discard, Cancel };
    static RecoveryChoice promptRecovery(const RecoveryEntry& entry, bool atStartup = false);
    static juce::String describeRecovery(const RecoveryEntry& entry);
    bool markRecoveryOffered(const RecoveryEntry& entry);
    bool recoverProject(const RecoveryEntry& entry,
                        const std::function<void(const ProjectInfo&)>& onBeforeCommit = nullptr,
                        UnsavedChangesPolicy policy = UnsavedChangesPolicy::AskUser);

    /** Remove this session's recovery state after the user approves a clean quit. */
    void prepareForCleanShutdown(const juce::File& copiedDataDirectory = {});

    // ========================================================================
    // Media Directories
    // ========================================================================

    /**
     * @brief Get the project media directory root
     */
    juce::File getMediaDirectory() const {
        return mediaDirectory_;
    }

    /**
     * @brief Get the recordings subdirectory
     */
    juce::File getRecordingsDirectory() const;

    /**
     * @brief Get the renders subdirectory.
     *
     * Everything MAGDA computed from the timeline: clip and track renders,
     * comp renders, bounces, and one sub-folder per stem split (#1288).
     */
    juce::File getRendersDirectory() const;

    /**
     * @brief Get the imported media subdirectory.
     *
     * Everything that arrived from outside the timeline: audio copied in by
     * "Collect files" (clip sources, sampler and drum-pad samples, #1407) and
     * the copy-on-edit files handed to an external audio editor.
     */
    juce::File getImportedDirectory() const;

    /** One distinct project media path which cannot currently be opened. */
    struct MissingMediaFile {
        juce::String path;
        int referenceCount = 0;

        bool operator==(const MissingMediaFile&) const = default;
    };

    /** A user- or search-selected replacement for one missing path. */
    struct MissingMediaReplacement {
        juce::String missingPath;
        juce::File replacement;

        bool operator==(const MissingMediaReplacement&) const = default;
    };

    /** Return every distinct referenced clip, take, sampler and drum-pad path. */
    std::vector<MissingMediaFile> getReferencedMediaFiles() const;

    /**
     * Filter a reference snapshot down to paths which do not exist locally.
     * This performs filesystem I/O and is safe to run away from the message
     * thread once getReferencedMediaFiles() has captured the model state.
     */
    static std::vector<MissingMediaFile> findMissingMediaFiles(
        const std::vector<MissingMediaFile>& referenced,
        const std::function<bool()>& shouldStop = {});

    /** Synchronous convenience wrapper, primarily for non-UI callers and tests. */
    std::vector<MissingMediaFile> getMissingMediaFiles() const;

    /** Filename display which accepts paths authored on any supported platform. */
    static juce::String missingMediaFileName(juce::String path);

    /**
     * Convert a stored path to a local file only when its syntax belongs to
     * the current platform. Foreign absolute paths return an empty File.
     */
    static juce::File localFileForStoredMediaPath(juce::String path);

    /**
     * Search a directory tree for conservative, unambiguous filename matches.
     * Duplicate filenames are resolved only when their trailing directory
     * components identify one candidate uniquely. This method performs only
     * filesystem I/O and is safe to run away from the message thread.
     */
    static std::vector<MissingMediaReplacement> searchForMissingMedia(
        const std::vector<MissingMediaFile>& missing, const juce::File& directory,
        const std::function<bool()>& shouldStop = {});

    /**
     * Repoint all project references named by replacements. Invalid targets and
     * paths which are no longer referenced are ignored. Returns the number of
     * distinct paths actually repaired and marks the project dirty when nonzero.
     */
    int relinkMissingMediaFiles(const std::vector<MissingMediaReplacement>& replacements);

    bool relinkMissingMediaFile(const juce::String& missingPath, const juce::File& replacement);

    /**
     * @brief Delete temp media directories older than 7 days.
     * Call once at app launch.
     */
    static void cleanupStaleTempDirectories(const juce::File& protectedDirectory = {},
                                            const juce::File& tempRoot = {});

    /**
     * @brief Brackets an undoable command while it runs.
     *
     * markDirty() calls made from inside a command are redundant: the undo
     * history already tracks that mutation, and routing them to externalDirty_
     * would make the dirty flag unclearable by undo. This scope suppresses
     * them, and unwinds on exceptions so a throwing command cannot leave the
     * suppression permanently latched.
     */
    class UndoableMutationScope {
      public:
        UndoableMutationScope();
        ~UndoableMutationScope();

        UndoableMutationScope(const UndoableMutationScope&) = delete;
        UndoableMutationScope& operator=(const UndoableMutationScope&) = delete;
    };

  private:
    friend class UndoManager;

    ProjectManager();
    ~ProjectManager();

    void joinBackgroundThread();
    void writeAutosaveInBackground(bool readPlugins, bool pluginsCurrent);
    void runAutosaveCaptureStep();
    bool autosaveWanted();
    void joinAutosaveThread();
    /// commitVersion, marking the commit a restore makes first with the version it goes to.
    bool freezeVersion(const juce::String& message, int beforeRestoring);
    void startAutoSaveTimer(int intervalMs);
    void autoSaveTick();
    void deleteAutosaveFile();
    RecoverySession& recoverySession();
    bool commitRecovery(const RecoveryEntry& entry, StagedProjectData& staged,
                        const std::function<void(const ProjectInfo&)>& onBeforeCommit,
                        bool allowInteractiveRecovery = true);
    std::unique_ptr<RecoverySession> recoverySession_;

    ProjectInfo currentProject_;
    juce::File currentFile_;
    juce::File mediaDirectory_;
    bool isDirty_ = false;
    bool externalDirty_ = false;
    bool undoHistoryDirty_ = false;
    bool isProjectOpen_ = false;
    bool autoSaveEnabled_ = true;
    int undoableMutationDepth_ = 0;
    std::uint64_t mutationRevision_ = 0;
    std::uint64_t projectGeneration_ = 0;
    bool interactiveRecoveryAllowedForCurrentOpen_ = true;

    /// Held rather than inherited, and made only when autosave starts: a
    /// juce::Timer that lives as long as this singleton outlives the message
    /// system it needs, and JUCE tears the two down in that order.
    std::unique_ptr<juce::TimedCallback> autoSaveTimer_;

    std::vector<ProjectManagerListener*> listeners_;
    juce::String lastError_;
    std::thread loadThread_;

    /// A background save's writer, running from prepareSave until its commit.
    std::thread saveThread_;
    bool saveInFlight_ = false;
    /// Saves in the order they were prepared; one prepared earlier never commits over a later one.
    std::uint64_t saveSequence_ = 0;
    std::uint64_t committedSaveSequence_ = 0;
    void joinSaveThread();
    bool canSaveInPlace();

    /// The timer's autosave writer, and the snapshot it is writing until committed or dropped.
    std::thread autosaveThread_;
    juce::File autosaveInFlight_;
    /// Bumped by whatever makes an autosave in flight stale: a save, a project replaced, shutdown.
    std::uint64_t autosaveEpoch_ = 0;
    /// The mutation revision the session's snapshot holds; a tick with nothing newer is skipped.
    std::optional<std::uint64_t> autosavedRevision_;
    /// Whether that snapshot read every plugin; if not, the next tick while stopped reads them.
    bool autosavedPluginsCurrent_ = true;

    /// The timer's autosave reading its plugins, one message-loop turn each.
    struct AutosaveCapture {
        std::vector<std::function<void()>> steps;
        std::size_t next = 0;
        std::uint64_t epoch = 0;
        std::uint64_t revision = 0;
    };
    std::unique_ptr<AutosaveCapture> autosaveCapture_;

    void clearDirty();
    void beginUndoableMutation();
    void endUndoableMutation();
    void setUndoHistoryDirty(bool dirty);
    void refreshDirtyState();

    /// Stop the transport and declare the current project's runtime over.
    /// Every path that replaces the project goes through here, before it
    /// clears the model.
    void beginProjectTeardown();

    void notifyProjectOpened();
    void notifyProjectSaved();
    void notifyProjectClosed();
    void notifyDirtyStateChanged();
    void notifyVersionsChanged();

    /**
     * @brief Create a temp media directory for unsaved projects
     */
    void createTempMediaDirectory();

    /**
     * @brief Ensure project media subdirectories exist
     */
    static void ensureMediaSubdirectories(const juce::File& mediaRoot);

    /**
     * @brief Migrate media files from old directory to new, updating clip paths
     */
    static bool migrateMediaFiles(PendingSave& pending, const juce::File& newDir);
    void restoreMedia(const PendingSave& pending);

    /**
     * @brief Fold the media roots retired by #2170 into the surviving three.
     *
     * A project saved before the collapse still has bounces/, external-edits/
     * and stems/ on disk. Their contents move into renders/ and imported/ and
     * every clip, take and sampler reference follows. Marks the project dirty
     * when anything moved: the .mgd on disk still names folders that just
     * went away.
     */
    void foldLegacyMediaDirectories(const juce::File& mediaRoot);

    // Last non-undoable change, tracked separately from the history checkpoint (#3854).
    std::uint64_t externalRevision_ = 0;
};

}  // namespace magda
