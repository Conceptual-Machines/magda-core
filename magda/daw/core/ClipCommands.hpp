// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

#include "ClipInfo.hpp"
#include "ClipManager.hpp"
#include "ClipStateCapture.hpp"
#include "CommandPattern.hpp"
#include "RestoreCommands.hpp"
#include "TimeTypes.hpp"

namespace magda {

// Forward declarations
class AudioEngine;
class TempoMap;
struct OfflineRenderRequest;

/**
 * @brief Inclusive-start, exclusive-end arrangement range in musical beats.
 *
 * Bounce operations keep this in the project's authoritative timeline unit
 * until the renderer needs seconds.
 */
struct BounceRange {
    double startBeats = 0.0;
    double endBeats = 0.0;

    bool isValid() const {
        return endBeats > startBeats;
    }
};

/**
 * @brief A bounce range resolved for the seconds-based renderer.
 *
 * Placement remains beat-based; seconds are derived from a TempoMap only for
 * the renderer and external-insert capture pass.
 */
struct BounceRenderRange {
    double startBeats = 0.0;
    double endBeats = 0.0;
    double startSeconds = 0.0;
    double endSeconds = 0.0;

    bool isValid() const {
        return endBeats > startBeats;
    }

    double lengthBeats() const {
        return endBeats - startBeats;
    }
};

/** Resolve the active time range or, when absent, the range of selected clips. */
BounceRange resolveBounceSelectionRange(const BounceRange& timeSelection,
                                        bool hasActiveTimeSelection,
                                        const std::vector<ClipInfo>& selectedClips);

/** @brief What decided the range of a whole-track bounce (#2068). */
enum class TrackBounceExtent { Content, TimeSelection, Loop };

/** @brief The range a whole-track bounce renders, and what decided it. */
struct TrackBounceRange {
    BounceRange range;
    TrackBounceExtent extent = TrackBounceExtent::Content;
};

/**
 * @brief The range a bounce of the whole of @p trackId covers (#2068): @p timeSelection, else
 *        @p loop, else every arrangement clip its output plays. Pass an unset range as invalid.
 */
TrackBounceRange resolveTrackBounceRange(TrackId trackId, const BounceRange& timeSelection,
                                         const BounceRange& loop);

/** Resolve a requested bounce range against a source clip and tempo map. */
BounceRenderRange resolveBounceRenderRange(const ClipInfo& clip, const BounceRange& requestedRange,
                                           const TempoMap* tempoMap, bool constrainToClip);

/**
 * @brief The render a bounce of @p clipId on @p trackId asks for: exactly @p range, with no
 *        tail past its end (#3693), through the track's effects only when @p trackEffects.
 */
OfflineRenderRequest bounceRenderRequest(const BounceRenderRange& range, TrackId trackId,
                                         ClipId clipId, const juce::File& destination, int bitDepth,
                                         double sampleRate, bool trackEffects);

/**
 * @brief Replaces a MIDI clip range with a bounced audio file and restores it on undo.
 *
 * The helper owns the source-fragment bookkeeping needed when only the middle
 * of a clip is bounced, so it can be tested independently of offline rendering.
 */
class BounceInPlaceReplacement {
  public:
    void setOriginalClip(const ClipInfo& originalClip);

    const ClipInfo& getOriginalClip() const {
        return originalClip_;
    }

    ClipId getNewClipId() const {
        return newClipId_;
    }

    bool replace(ClipManager& clipManager, ClipId sourceClipId, const BounceRenderRange& range,
                 const juce::String& renderedFilePath, double projectBPM);
    void undo(ClipManager& clipManager);

  private:
    void restoreOriginalClip(ClipManager& clipManager);

    ClipInfo originalClip_;
    std::vector<ClipId> sourceFragmentIds_;
    ClipId newClipId_ = INVALID_CLIP_ID;
};

/**
 * @brief Command for splitting a clip at a given beat position
 *
 * Uses SnapshotCommand for complete state capture and reliable undo.
 * Creates a new clip (right half) and modifies the original (left half).
 */
class SplitClipCommand : public SnapshotCommand<ClipInfo> {
  public:
    SplitClipCommand(ClipId clipId, BeatPosition splitBeat, double tempo = 0.0);

    juce::String getDescription() const override {
        return "Split Clip";
    }

    bool canExecute() const override;

    // Get the ID of the right (new) clip created by the split
    ClipId getRightClipId() const {
        return rightClipId_;
    }
    std::optional<EditForm> editForm() const override;

  protected:
    ClipInfo captureState() override;
    void restoreState(const ClipInfo& state) override;
    void performAction() override;
    bool validateState() const override;

  private:
    ClipId clipId_;
    double splitBeat_;
    double tempo_;
    ClipId rightClipId_ = INVALID_CLIP_ID;
    ClipStateCapture states_;
};

/**
 * @brief Command for moving a clip to a new beat position
 *
 * Supports merging consecutive small moves into a single undo step.
 */
class MoveClipCommand : public ValidatedCommand {
  public:
    /// @p targetTrackId moves it to another track in the same step; @p together are the clips
    /// moving with it, which it does not trim (ClipManager::resolveOverlaps).
    MoveClipCommand(ClipId clipId, BeatPosition newStartBeat, double tempo = 0.0,
                    TrackId targetTrackId = INVALID_TRACK_ID,
                    std::unordered_set<ClipId> together = {});

    juce::String getDescription() const override {
        return "Move Clip";
    }

    void execute() override;
    void undo() override;

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeWith(const UndoableCommand* other) override;
    std::optional<EditForm> editForm() const override;

    /// Cmd at the drop: keep what it lands on, both clips playing (#3664).
    void setKeepsOverlap(bool keeps) {
        keepsOverlap_ = keeps;
    }

  private:
    ClipId clipId_;
    double newStartBeat_;
    double tempo_;
    TrackId targetTrackId_;
    bool keepsOverlap_ = false;
    std::unordered_set<ClipId> together_;
    std::vector<ClipInfo> arrangementSnapshot_;
    ClipStateCapture states_;
    /// A move that trimmed takes no later move into it: redo replays only the last target.
    bool trimmed_ = false;
};

/**
 * @brief Trim what a gesture's clips landed on, once every one of them is in place (#3664).
 *
 * For copies placed with ClipManager::OverlapsHeld: trimming as each landed could cut a source
 * that a later copy still had to be made from. Takes the copies' commands, from the same compound
 * step, since a redone copy has a new id.
 */
class DuplicateClipCommand;

class TrimUnderClipsCommand : public UndoableCommand {
  public:
    explicit TrimUnderClipsCommand(std::vector<const DuplicateClipCommand*> copies);

    juce::String getDescription() const override {
        return "Trim Under Clips";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;

    /// Cmd at the drop: keep what it lands on, both clips playing (#3664).
    void setKeepsOverlap(bool keeps) {
        keepsOverlap_ = keeps;
    }

  private:
    std::vector<const DuplicateClipCommand*> copies_;
    bool keepsOverlap_ = false;
    std::vector<std::pair<TrackId, std::vector<ClipInfo>>> lanes_;
    ClipStateCapture states_;
    bool executed_ = false;
};

/**
 * @brief Command for moving a session clip to a different slot (track + scene index)
 *
 * Used for drag-and-drop in the session view clip grid.
 */
class MoveSessionClipCommand : public ValidatedCommand {
  public:
    MoveSessionClipCommand(ClipId clipId, TrackId targetTrackId, int targetSceneIndex);

    juce::String getDescription() const override {
        return "Move Session Clip";
    }

    bool canExecute() const override;
    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;

  private:
    ClipId clipId_;
    TrackId targetTrackId_;
    int targetSceneIndex_;
    TrackId originalTrackId_ = INVALID_TRACK_ID;
    int originalSceneIndex_ = -1;
    ClipStateCapture states_;
};

/**
 * @brief Command for moving a clip to a different track
 */
class MoveClipToTrackCommand : public ValidatedCommand {
  public:
    MoveClipToTrackCommand(ClipId clipId, TrackId newTrackId,
                           std::unordered_set<ClipId> together = {});

    juce::String getDescription() const override {
        return "Move Clip to Track";
    }

    bool canExecute() const override;
    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;

  private:
    ClipId clipId_;
    TrackId newTrackId_;
    std::unordered_set<ClipId> together_;
    std::vector<ClipInfo> arrangementSnapshot_;
    ClipStateCapture states_;
};

/**
 * @brief Command for resizing a clip to a new beat length
 *
 * Supports merging consecutive resize operations.
 */
class ResizeClipCommand : public SnapshotCommand<ClipInfo> {
  public:
    ResizeClipCommand(ClipId clipId, BeatDuration newLength, bool fromStart = false,
                      double tempo = 0.0);

    juce::String getDescription() const override {
        return "Resize Clip";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeWith(const UndoableCommand* other) override;
    std::optional<EditForm> editForm() const override;

    /// Off for a step a later edit finishes, so the clips under it are trimmed once, to its end.
    void setTrimsUnder(bool trims) {
        trimsUnder_ = trims;
    }

    /// The clips resized in the same gesture, which never trim one another.
    void setTogether(std::unordered_set<ClipId> together) {
        together_ = std::move(together);
    }

    /// Cmd at the drop: keep what it lands on, both clips playing (#3664).
    void setKeepsOverlap(bool keeps) {
        keepsOverlap_ = keeps;
    }

  protected:
    ClipInfo captureState() override;
    void restoreState(const ClipInfo& state) override;
    void performAction() override;

  private:
    ClipId clipId_;
    double newLengthBeats_;
    bool fromStart_;
    double tempo_;
    bool trimsUnder_ = true;
    bool keepsOverlap_ = false;
    std::unordered_set<ClipId> together_;
    /// See MoveClipCommand::trimmed_.
    bool trimmed_ = false;
    /// The lane before the resize, which may trim its neighbours.
    std::vector<ClipInfo> laneBefore_;
    ClipStateCapture states_;
};

/**
 * @brief Command for deleting a clip
 *
 * Stores the full clip info for restoration on undo.
 */
class DeleteClipCommand : public SnapshotCommand<ClipInfo> {
  public:
    explicit DeleteClipCommand(ClipId clipId);

    juce::String getDescription() const override {
        return "Delete Clip";
    }
    std::optional<EditForm> editForm() const override;

  protected:
    ClipInfo captureState() override;
    void restoreState(const ClipInfo& state) override;
    void performAction() override;
    bool validateState() const override;

  private:
    ClipId clipId_;
    ClipStateCapture states_;
};

/**
 * @brief Command for creating a new clip
 *
 * For undo, deletes the created clip. A Session clip is placed in sceneIndex,
 * which must be an empty slot.
 */
class CreateClipCommand : public ValidatedCommand {
  public:
    CreateClipCommand(ClipType type, TrackId trackId, BeatPosition startBeat,
                      BeatDuration lengthBeats, juce::String audioFilePath = {},
                      ClipView view = ClipView::Arrangement,
                      ClipOverlapPolicy overlapPolicy = ClipOverlapPolicy::PreserveExisting,
                      int sceneIndex = -1);

    juce::String getDescription() const override {
        return type_ == ClipType::Audio ? "Create Audio Clip" : "Create MIDI Clip";
    }

    bool canExecute() const override;
    void execute() override;
    void undo() override;

    ClipId getCreatedClipId() const {
        return createdClipId_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    ClipType type_;
    TrackId trackId_;
    double startBeat_;
    double lengthBeats_;
    juce::String audioFilePath_;
    ClipView view_;
    ClipOverlapPolicy overlapPolicy_;
    int sceneIndex_;
    ClipId createdClipId_ = INVALID_CLIP_ID;
    std::vector<ClipInfo> arrangementSnapshot_;
    ClipStateCapture states_;
};

/**
 * @brief Command for duplicating a clip
 */
class DuplicateClipCommand : public ValidatedCommand {
  public:
    explicit DuplicateClipCommand(ClipId sourceClipId, bool asGhost = false);
    DuplicateClipCommand(ClipId sourceClipId, BeatPosition startBeat,
                         TrackId targetTrackId = INVALID_TRACK_ID, double tempo = 0.0,
                         int targetSceneIndex = -1, bool asGhost = false);
    static std::unique_ptr<DuplicateClipCommand> forSessionSlot(
        ClipId sourceClipId, TrackId targetTrackId = INVALID_TRACK_ID, int targetSceneIndex = -1);

    juce::String getDescription() const override {
        return asGhost_ ? "Duplicate Clip as Ghost" : "Duplicate Clip";
    }

    bool canExecute() const override;
    void execute() override;
    void undo() override;

    ClipId getDuplicatedClipId() const {
        return duplicatedClipId_;
    }
    ClipId getSourceClipId() const {
        return sourceClipId_;
    }
    std::optional<EditForm> editForm() const override;

    /// Off for a copy a later edit finishes (ResizeClipCommand::setTrimsUnder).
    void setTrimsUnder(bool trims) {
        trimsUnder_ = trims;
    }

    /// Cmd at the drop: keep what it lands on, both clips playing (#3664).
    void setKeepsOverlap(bool keeps) {
        keepsOverlap_ = keeps;
    }

  private:
    ClipId sourceClipId_;
    bool trimsUnder_ = true;
    /// The arrangement lane the copy lands on, before it trims anything there.
    TrackId laneTrack_ = INVALID_TRACK_ID;
    std::vector<ClipInfo> laneBefore_;
    /// The copy the first run made, which a redo restores under the same id.
    ClipId madeClipId_ = INVALID_CLIP_ID;
    bool keepsOverlap_ = false;
    bool hasExplicitStartBeat_ = false;
    double startBeat_ = 0.0;
    TrackId targetTrackId_;           // INVALID = same track
    double tempo_;                    // BPM for derived seconds cache (0 = project tempo)
    int targetSceneIndex_;            // -1 = keep/unplaced; session clips only
    bool asGhost_ = false;            // copy joins the source's link group (ghost clip)
    bool sourceWasUnlinked_ = false;  // execute created the source's link group
    ClipId duplicatedClipId_ = INVALID_CLIP_ID;
    ClipStateCapture states_;
};

std::vector<std::unique_ptr<DuplicateClipCommand>> createArrangementBlockDuplicateCommands(
    const std::unordered_set<ClipId>& clipIds, double tempo, bool asGhost = false);

/**
 * @brief Command for detaching a ghost clip from its link group
 */
class MakeClipUniqueCommand : public ValidatedCommand {
  public:
    explicit MakeClipUniqueCommand(ClipId clipId);

    juce::String getDescription() const override {
        return "Make Clip Unique";
    }

    bool canExecute() const override;
    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

  private:
    ClipId clipId_;
    int prevLinkGroupId_ = 0;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief Command for pasting clips from clipboard
 */
class PasteClipCommand : public ValidatedCommand {
  public:
    PasteClipCommand(BeatPosition pasteBeat, TrackId targetTrackId = INVALID_TRACK_ID,
                     ClipView targetView = ClipView::Arrangement, int targetSceneIndex = -1,
                     double tempo = 0.0);

    juce::String getDescription() const override {
        return "Paste Clip";
    }

    bool canExecute() const override;
    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

    const std::vector<ClipId>& getPastedClipIds() const {
        return pastedClipIds_;
    }

  private:
    double pasteBeat_;
    TrackId targetTrackId_;
    ClipView targetView_;
    int targetSceneIndex_;
    double tempo_;
    std::vector<ClipId> pastedClipIds_;
    std::vector<ClipInfo> arrangementSnapshot_;
    std::vector<ClipInfo> sessionSnapshot_;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief State for JoinClipsCommand - stores both clip snapshots
 */
struct JoinClipsState {
    ClipInfo leftClip;
    ClipInfo rightClip;
};

/**
 * @brief Command for joining two adjacent clips into one
 *
 * Merges the right clip into the left clip and deletes the right clip.
 * This is the inverse of split.
 */
class JoinClipsCommand : public SnapshotCommand<JoinClipsState> {
  public:
    JoinClipsCommand(ClipId leftClipId, ClipId rightClipId, double tempo = 120.0);

    juce::String getDescription() const override {
        return "Join Clips";
    }

    bool canExecute() const override;

    /// Whether lengthening @p left over @p right plays what @p right played (#3345): the same file
    /// read on, at the same level and playback, with no fade at the seam.
    static bool keepsAudio(const ClipInfo& left, const ClipInfo& right, double bpm);

  protected:
    JoinClipsState captureState() override;
    void restoreState(const JoinClipsState& state) override;
    void performAction() override;
    bool validateState() const override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return wasExecuted() && states_.changed();
    }

  private:
    ClipId leftClipId_;
    ClipId rightClipId_;
    double tempo_;
    void join();
    ClipStateCapture states_;
};

/**
 * @brief Replaces joined clips with one clip on the file they were rendered to (#3345).
 *
 * Undo puts the originals back. The rendered file stays, so a redo needs no render.
 */
class ReplaceWithRenderedClipCommand : public UndoableCommand {
  public:
    ReplaceWithRenderedClipCommand(std::vector<ClipId> clipIds, juce::File rendered);

    juce::String getDescription() const override {
        return "Join Clips";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

    ClipId getJoinedClipId() const {
        return joinedId_;
    }

    /// Whether only @p clipIds sound across their span, so rendering it renders just them.
    static bool spanHoldsOnly(const std::vector<ClipId>& clipIds);

    /// The render that joins @p clipIds into a new file, clips only as Render Time Selection
    /// renders them. False when one is gone.
    static bool fillRender(OfflineRenderRequest& request, const std::vector<ClipId>& clipIds);

  private:
    void join();

    std::vector<ClipId> clipIds_;
    juce::File rendered_;
    std::vector<ClipInfo> originals_;
    ClipId joinedId_ = INVALID_CLIP_ID;
    ClipStateCapture states_;
};

/// Why @p clipIds cannot join, or nothing when they can. Audio clips join across gaps and
/// overlaps; MIDI clips only where each ends as the next begins (#3652).
std::optional<juce::String> joinRefusal(const std::vector<ClipId>& clipIds);

/// The clip a join made, or INVALID_CLIP_ID and why; no reason when the user cancelled it.
struct JoinResult {
    ClipId joined = INVALID_CLIP_ID;
    juce::String refusal;
};

/**
 * @brief Joins clips as Glue and Join Clips do (#3345).
 *
 * Lengthens the first where every clip carries on the one before in one file, and otherwise
 * renders them into a new file behind a progress window.
 */
JoinResult joinClipsInApp(std::vector<ClipId> clipIds, AudioEngine* engine, double bpm);

/**
 * @brief Command for stretching a clip (time-stretch)
 *
 * Since stretch operations modify the clip directly during drag (for live preview),
 * this command takes the before-state saved at drag start. The clip is already in
 * its final state when execute() is called, so performAction is a no-op.
 * Undo restores the full ClipInfo snapshot from before the stretch began.
 */
class StretchClipCommand : public UndoableCommand {
  public:
    StretchClipCommand(ClipId clipId, ClipInfo beforeState);

    juce::String getDescription() const override {
        return "Stretch Clip";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;

  private:
    ClipId clipId_;
    ClipInfo beforeState_;
    ClipInfo afterState_;
};

/**
 * @brief Command for adjusting fade in/out durations via drag handles
 *
 * Since fade operations modify the clip directly during drag (for live preview),
 * this command takes the before-state saved at drag start. The clip is already in
 * its final state when execute() is called, so performAction is a no-op.
 * Undo restores the full ClipInfo snapshot from before the fade drag began.
 */
class SetFadeCommand : public UndoableCommand {
  public:
    SetFadeCommand(ClipId clipId, ClipInfo beforeState);

    juce::String getDescription() const override {
        return "Adjust Fade";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;

  private:
    ClipId clipId_;
    ClipInfo beforeState_;
    ClipInfo afterState_;
};

/**
 * @brief Command for creating/resizing/removing a crossfade between two clips
 *
 * A crossfade is the overlap region between two adjacent audio clips (#1499);
 * this command moves both joint edges to the target region via
 * ClipManager::setCrossfadeRegionBeats. Both clips' before-states are captured
 * at construction, so construct it AFTER restoring any live-drag preview.
 * startBeat == endBeat butts the joint (removes the crossfade).
 */
class SetCrossfadeCommand : public UndoableCommand {
  public:
    SetCrossfadeCommand(ClipId leftId, ClipId rightId, double startBeat, double endBeat,
                        double tempo = 0.0);

    juce::String getDescription() const override {
        return "Adjust Crossfade";
    }

    /// Whether the last execute() found the pair crossfade-capable.
    bool succeeded() const {
        return succeeded_;
    }

    void execute() override;
    void undo() override;

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetCrossfadeCommand*>(other))
            return o->leftId_ == leftId_ && o->rightId_ == rightId_;
        return false;
    }
    void mergeWith(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetCrossfadeCommand*>(other);
        startBeat_ = o->startBeat_;
        endBeat_ = o->endBeat_;
        tempo_ = o->tempo_;
        states_.adoptAfter(o->states_);
    }
    std::optional<EditForm> editForm() const override {
        return captured_ ? states_.form() : EditForm{};
    }

  private:
    ClipId leftId_;
    ClipId rightId_;
    double startBeat_;
    double endBeat_;
    double tempo_;
    ClipInfo leftBefore_;
    ClipInfo rightBefore_;
    bool captured_ = false;
    bool succeeded_ = false;
    ClipStateCapture states_;
};

/**
 * @brief Command for adjusting clip volume via drag handle
 *
 * Since volume operations modify the clip directly during drag (for live preview),
 * this command takes the before-state saved at drag start. The clip is already in
 * its final state when execute() is called, so performAction is a no-op.
 * Undo restores the full ClipInfo snapshot from before the volume drag began.
 */
class SetVolumeCommand : public UndoableCommand {
  public:
    SetVolumeCommand(ClipId clipId, ClipInfo beforeState);

    juce::String getDescription() const override {
        return "Adjust Volume";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;

  private:
    ClipId clipId_;
    ClipInfo beforeState_;
    ClipInfo afterState_;
};

/**
 * @brief Command for rendering a clip to a new audio file with all processing baked in
 *
 * Renders speed, pitch, warp, fades, gain, offset/trim into a new WAV file.
 * Replaces the original clip with a clean clip referencing the rendered file.
 * Does NOT include track or master plugins.
 */
class RenderClipCommand : public UndoableCommand {
  public:
    RenderClipCommand(ClipId clipId, AudioEngine* engine);

    juce::String getDescription() const override {
        return "Render Clip";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

    bool wasSuccessful() const {
        return success_;
    }

    ClipId getNewClipId() const {
        return newClipId_;
    }

  private:
    void render();

    ClipId clipId_;
    AudioEngine* engine_;
    ClipInfo originalClipSnapshot_;
    ClipId newClipId_ = INVALID_CLIP_ID;
    juce::File renderedFile_;
    bool success_ = false;
    ClipStateCapture states_;
};

/**
 * @brief Per-track state for RenderTimeSelectionCommand undo
 */
struct RenderTrackState {
    TrackId trackId = INVALID_TRACK_ID;
    std::vector<ClipInfo> originalClips;
    ClipId newClipId = INVALID_CLIP_ID;
    juce::File renderedFile;
};

/**
 * @brief Command for rendering all audio within a time selection range per-track
 *
 * Renders all overlapping clips on each track within the selection to a single
 * clean clip per track. Replaces the originals (standard "consolidate" behavior).
 * Does NOT include track or master plugins.
 */
class RenderTimeSelectionCommand : public UndoableCommand {
  public:
    RenderTimeSelectionCommand(double startBeat, double endBeat,
                               const std::vector<TrackId>& trackIds, AudioEngine* engine);

    juce::String getDescription() const override {
        return "Render Time Selection";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

    bool wasSuccessful() const {
        return success_;
    }

    const std::vector<ClipId>& getNewClipIds() const {
        return newClipIds_;
    }

  private:
    double startBeat_;
    double endBeat_;
    std::vector<TrackId> trackIds_;
    AudioEngine* engine_;
    std::vector<RenderTrackState> trackStates_;
    std::vector<ClipId> newClipIds_;
    bool success_ = false;
    void render();
    ClipStateCapture states_;
};

/**
 * @brief Command for deleting content within a time selection (no ripple)
 *
 * Removes/trims clips that overlap the time range but does NOT shift
 * subsequent clips left. Uses full arrangement snapshot for reliable undo.
 */
class DeleteTimeSelectionCommand : public UndoableCommand {
  public:
    DeleteTimeSelectionCommand(double startBeat, double endBeat,
                               const std::vector<TrackId>& trackIds, double tempo = 120.0);

    juce::String getDescription() const override {
        return "Delete Time Selection";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

  private:
    double startBeat_;
    double endBeat_;
    std::vector<TrackId> trackIds_;
    double tempo_;
    std::vector<ClipInfo> snapshot_;
    bool executed_ = false;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief Command for inserting empty time (ripple insert), beats-native
 *
 * Opens a gap of `durationBeats` at `insertBeat`, shifting every later clip on
 * affected tracks right to make room. Clips spanning the insert point are split
 * (or, if looped, grown). All timeline placement is beat-domain, so the shift is
 * a pure beat delta via setBeatPlacement. Uses a full arrangement snapshot for
 * reliable undo. Empty trackIds means all tracks.
 */
class InsertTimeCommand : public UndoableCommand {
  public:
    InsertTimeCommand(double insertBeat, double durationBeats, const std::vector<TrackId>& trackIds,
                      double tempo = 120.0);

    juce::String getDescription() const override {
        return "Insert Time";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

  private:
    double insertBeat_;
    double durationBeats_;
    std::vector<TrackId> trackIds_;
    double tempo_;
    std::vector<ClipInfo> snapshot_;  // Full arrangement clips snapshot for undo
    bool executed_ = false;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief Command for splitting every clip that crosses a beat, beats-native
 *
 * Splits all arrangement clips on affected tracks that strictly span
 * `splitBeat`, leaving a clean cut at that beat. Clips already starting or
 * ending exactly on the beat are left untouched. Empty trackIds means all
 * tracks. Uses a full arrangement snapshot for reliable undo.
 */
class SplitClipsAtBeatCommand : public UndoableCommand {
  public:
    SplitClipsAtBeatCommand(double splitBeat, const std::vector<TrackId>& trackIds,
                            double tempo = 120.0);

    juce::String getDescription() const override {
        return "Split Clips at Beat";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

    // IDs of the right-hand clips created by the splits (valid after execute()).
    const std::vector<ClipId>& getCreatedClipIds() const {
        return createdClipIds_;
    }

  private:
    double splitBeat_;
    std::vector<TrackId> trackIds_;
    double tempo_;
    std::vector<ClipInfo> snapshot_;  // Full arrangement clips snapshot for undo
    std::vector<ClipId> createdClipIds_;
    bool executed_ = false;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief Command for ripple-deleting a beat range, beats-native
 *
 * Removes all content in [startBeat, endBeat] on affected tracks and shifts
 * every later clip left by the range length to close the gap. The inverse of
 * InsertTimeCommand. Clips spanning a boundary are split/trimmed; looped clips
 * shrink instead of splitting. Empty trackIds means all tracks. Uses a full
 * arrangement snapshot for reliable undo.
 */
class RippleDeleteRangeCommand : public UndoableCommand {
  public:
    RippleDeleteRangeCommand(double startBeat, double endBeat, const std::vector<TrackId>& trackIds,
                             double tempo = 120.0);

    juce::String getDescription() const override {
        return "Delete Time Range";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

  private:
    double startBeat_;
    double endBeat_;
    std::vector<TrackId> trackIds_;
    double tempo_;
    std::vector<ClipInfo> snapshot_;  // Full arrangement clips snapshot for undo
    bool executed_ = false;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief Command for bouncing a MIDI clip in place (synth only, no FX)
 *
 * Renders the clip through just the instrument plugin (bypassing all FX)
 * and replaces the MIDI clip with the resulting audio clip on the same track.
 */
class BounceInPlaceCommand : public UndoableCommand {
  public:
    BounceInPlaceCommand(ClipId clipId, AudioEngine* engine, BounceRange range = {});

    juce::String getDescription() const override {
        return "Bounce In Place";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

    bool wasSuccessful() const {
        return success_;
    }

    ClipId getNewClipId() const {
        return replacement_.getNewClipId();
    }

  private:
    ClipId clipId_;
    AudioEngine* engine_;
    BounceRange range_;
    BounceInPlaceReplacement replacement_;
    juce::File renderedFile_;
    bool success_ = false;
    juce::String errorMessage_;
    void render();
    ClipStateCapture states_;

  public:
    // Non-empty when the bounce failed for a reason worth showing the user
    // (e.g. the bounces directory or disk is not writable). Empty on success
    // or plain user cancellation. The UI caller surfaces this.
    juce::String getErrorMessage() const {
        return errorMessage_;
    }
};

/**
 * @brief Command for bouncing a clip to a new audio track (full signal chain)
 *
 * Renders the clip through all plugins (synth + FX) and places the resulting
 * audio clip on a new Audio track inserted after the source track.
 * The original clip remains untouched.
 */
class BounceToNewTrackCommand : public UndoableCommand {
  public:
    BounceToNewTrackCommand(ClipId clipId, AudioEngine* engine, BounceRange range = {});

    juce::String getDescription() const override {
        return "Bounce To New Track";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return made_.has_value();
    }

    bool wasSuccessful() const {
        return success_;
    }

    ClipId getNewClipId() const {
        return newClipId_;
    }

  private:
    ClipId clipId_;
    AudioEngine* engine_;
    BounceRange range_;
    ClipId newClipId_ = INVALID_CLIP_ID;
    TrackId newTrackId_ = INVALID_TRACK_ID;
    juce::File renderedFile_;
    bool success_ = false;
    juce::String errorMessage_;
    void render();
    /// The track the bounce made, with its clip, which redo puts back.
    std::optional<TrackRestore> made_;

  public:
    // Non-empty when the bounce failed for a reason worth showing the user
    // (e.g. the bounces directory or disk is not writable). Empty on success
    // or plain user cancellation. The UI caller surfaces this.
    juce::String getErrorMessage() const {
        return errorMessage_;
    }
};

/** @brief Where a track bounce puts its audio (#3633). */
enum class TrackBounceTarget { InPlace, NewTrack };

/**
 * @brief The render a bounce of @p trackId over @p range asks for: no clip filter, no tail; the
 *        instrument alone in place, the track's output with its sources to a new track.
 */
OfflineRenderRequest trackBounceRenderRequest(TrackId trackId, const BounceRange& range,
                                              TrackBounceTarget target,
                                              const juce::File& destination, int bitDepth,
                                              double sampleRate);

/**
 * @brief Puts what a track output over a beat range, already rendered, on the timeline (#3633).
 *
 * In place replaces the track's clips in the range with the render; to a new track adds a media
 * track after the source. Undo takes it back; the rendered file stays for a redo.
 */
class BounceTrackRangeCommand : public UndoableCommand {
  public:
    BounceTrackRangeCommand(TrackId trackId, BounceRange range, TrackBounceTarget target,
                            juce::File rendered);

    juce::String getDescription() const override {
        return target_ == TrackBounceTarget::InPlace ? "Bounce In Place" : "Bounce To New Track";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return newClipId_ != INVALID_CLIP_ID;
    }

    ClipId getNewClipId() const {
        return newClipId_;
    }

    /// Why @p trackId cannot bounce to @p target over @p range, or empty when it can.
    static juce::String refusal(TrackId trackId, const BounceRange& range,
                                TrackBounceTarget target);

    /// trackBounceRenderRequest() into a free file in the project's renders folder. Returns
    /// refusal(), or why the folder cannot take the file.
    static juce::String fillRender(OfflineRenderRequest& request, TrackId trackId,
                                   const BounceRange& range, TrackBounceTarget target);

    /// Whether a rendered track has an external insert, whose return only the live capture
    /// pass records (#1623).
    static bool needsInsertCapture(TrackId trackId, TrackBounceTarget target);

  private:
    void bounceInPlace();
    void bounceToNewTrack();

    TrackId trackId_;
    BounceRange range_;
    TrackBounceTarget target_;
    juce::File rendered_;
    ClipId newClipId_ = INVALID_CLIP_ID;
    ClipStateCapture states_;
    /// The track a bounce to a new track made, with its clip, which redo puts back.
    std::optional<TrackRestore> made_;
};

/**
 * @brief Bounces each of @p trackIds over @p range behind a progress window, as one undo step
 *        (#3633). Tracks the bounce refuses are skipped.
 *
 * @return Why nothing or not everything bounced; empty on success or when the user cancelled.
 */
juce::String bounceTracksInApp(const std::vector<TrackId>& trackIds, const BounceRange& range,
                               TrackBounceTarget target, AudioEngine* engine);

/**
 * @brief Command for flattening a MIDI clip (expand loops/offsets into a flat note list)
 *
 * Writes what the clip plays (ClipOperations::flattenMidiClip) into a clip with no loop and its
 * anchor at 0.
 */
class FlattenMidiClipCommand : public UndoableCommand {
  public:
    explicit FlattenMidiClipCommand(ClipId clipId);

    juce::String getDescription() const override {
        return "Flatten MIDI Clip";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

  private:
    ClipId clipId_;
    ClipInfo beforeSnapshot_;
    bool executed_ = false;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief Flatten a stack of overlapping MIDI clips into one clip (#2003)
 *
 * Commits what you hear: every clip in the stack is unrolled (loops expanded,
 * offsets applied) and the notes that actually play are gathered into a single
 * clip spanning the whole stack. Which notes those are follows the overlap
 * preference — under the default the covered ones are dropped, under "play
 * both" everything is kept — so flattening never changes the sound.
 *
 * MIDI only. Two overlapping audio clips cannot be merged without rendering
 * them, which is what Bounce is for.
 */
class FlattenClipStackCommand : public UndoableCommand {
  public:
    explicit FlattenClipStackCommand(ClipId anchorClipId);

    juce::String getDescription() const override {
        return "Flatten Clips";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override;
    bool didMutate() const override {
        return states_.changed();
    }

    /// Every MIDI clip overlapping `anchorClipId` on its track, the anchor
    /// included, walked transitively so a chain of overlaps flattens in one go.
    /// Empty when there is nothing to merge or when an audio clip is involved.
    static std::vector<ClipId> collectStack(ClipId anchorClipId);

  private:
    ClipId anchorId_;
    std::vector<ClipInfo> arrangementSnapshot_;
    bool executed_ = false;
    void run();
    ClipStateCapture states_;
};

/**
 * @brief Post-hoc command for undoing a session-to-arrangement recording pass.
 *
 * The SessionRecorder creates arrangement clips during recording. When it
 * finishes, it pushes this command so the entire recording pass can be
 * undone/redone as a single operation.
 */
class RecordSessionToArrangementCommand : public UndoableCommand {
  public:
    explicit RecordSessionToArrangementCommand(const std::vector<ClipInfo>& preRecordSnapshot);

    juce::String getDescription() const override {
        return "Record Session to Arrangement";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override {
        return clipStatesWithSourcesForm(preRecordSnapshot_, postRecordSnapshot_);
    }

  private:
    std::vector<ClipInfo> preRecordSnapshot_;  // Arrangement state before recording
    std::vector<ClipInfo>
        postRecordSnapshot_;  // Arrangement state after recording (captured on first execute)
    bool snapshotCaptured_ = false;
};

/**
 * @brief A recorded take landing on one track, as an undo step (#2951).
 *
 * Undo returns the track's clips in @p view to @p before, taken just before the take was created;
 * the first execute records the state the take left, for redo.
 */
class RecordTakeCommand : public UndoableCommand {
  public:
    RecordTakeCommand(TrackId trackId, ClipView view, std::vector<ClipInfo> before);

    juce::String getDescription() const override {
        return "Record";
    }

    void execute() override;
    void undo() override;
    std::optional<EditForm> editForm() const override {
        return clipStatesWithSourcesForm(before_, after_);
    }

    /// The track's clips in @p view, for the snapshot taken before a take lands.
    static std::vector<ClipInfo> snapshot(TrackId trackId, ClipView view);

  private:
    void replaceWith(const std::vector<ClipInfo>& clips);

    TrackId trackId_;
    ClipView view_;
    std::vector<ClipInfo> before_;
    std::vector<ClipInfo> after_;
    bool executed_ = false;
};

// ============================================================================
// Slice Utilities
// ============================================================================

/**
 * @brief Split a clip at multiple sorted ascending beats as one undo step.
 *
 * Wraps the splits in a compound operation so a single undo restores
 * the original clip.  Caller must disable warp before calling if the
 * clip has warp enabled (splitClipAtBeat's linear offset formula requires it).
 */
void sliceClipAtBeats(ClipId clipId, const std::vector<double>& splitBeats, double tempo);

/**
 * @brief Slice an audio clip at its warp marker positions.
 *
 * Disables warp, converts each marker's sourceTime to a linear timeline
 * beat, and calls sliceClipAtBeats.
 */
void sliceClipAtWarpMarkers(ClipId clipId, double tempo);

/**
 * @brief Slice a clip at regular grid intervals.
 *
 * @param gridBeats  Grid spacing in beats.
 *
 * Disables warp if enabled, then splits at each grid line inside the clip.
 */
void sliceClipAtGrid(ClipId clipId, double gridBeats, double tempo);

/** @brief One pad's region of the source file, and the beat in the clip where it plays. */
struct DrumGridSlice {
    double sourceStart = 0.0;
    double sourceEnd = 0.0;
    double clipBeat = 0.0;
};

/** @brief The clip's audio between its warp markers, cut to what the clip plays. */
std::vector<DrumGridSlice> drumGridSlicesAtMarkers(const ClipInfo& clip,
                                                   const std::vector<WarpMarker>& markers,
                                                   double bpm);

/** @brief The clip's audio between the lines of a @p gridBeats grid. */
std::vector<DrumGridSlice> drumGridSlicesAtGrid(const ClipInfo& clip, double gridBeats, double bpm);

/**
 * @brief Create a DrumGrid track from an audio clip's warp markers.
 *
 * Each warp marker boundary becomes a pad in a new DrumGridPlugin.
 * A MIDI clip is created with notes that trigger each pad in sequence
 * to reproduce the original pattern.
 */
void sliceWarpMarkersToDrumGrid(ClipId clipId, double tempo);

/**
 * @brief Create a DrumGrid track from an audio clip sliced at grid intervals.
 *
 * Each grid-aligned region becomes a pad in a new DrumGridPlugin.
 * A MIDI clip is created with notes that trigger each pad in sequence
 * to reproduce the original pattern.
 */
void sliceAtGridToDrumGrid(ClipId clipId, double gridBeats, double tempo);

}  // namespace magda
