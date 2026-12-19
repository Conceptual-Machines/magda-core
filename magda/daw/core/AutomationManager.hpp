// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_events/juce_events.h>

#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "AutomationInfo.hpp"
#include "AutomationTypes.hpp"
#include "IdAllocator.hpp"
#include "TrackManager.hpp"
#include "TypeIds.hpp"

namespace magda {

/**
 * @brief Listener interface for automation changes
 */
class AutomationManagerListener {
  public:
    virtual ~AutomationManagerListener() = default;

    // Called when lanes are added, removed, or reordered
    virtual void automationLanesChanged() = 0;

    // Called when a specific lane's properties change
    virtual void automationLanePropertyChanged(AutomationLaneId laneId) {
        juce::ignoreUnused(laneId);
    }

    // Called when automation clips change on a lane
    virtual void automationClipsChanged(AutomationLaneId laneId) {
        juce::ignoreUnused(laneId);
    }

    // Called when points change (added, removed, moved)
    virtual void automationPointsChanged(AutomationLaneId laneId) {
        juce::ignoreUnused(laneId);
    }

    // Called when a point is being dragged (for preview)
    virtual void automationPointDragPreview(AutomationLaneId laneId, AutomationPointId pointId,
                                            double previewTime, double previewValue) {
        juce::ignoreUnused(laneId, pointId, previewTime, previewValue);
    }

    // Called whenever a lane's effective value (at the current playhead or
    // during a drag preview) changes. UI controls use this to follow
    // automation without polling: drag previews, stopped commits, and
    // playback evaluation all route through here. The value is the MAGDA
    // 0..1 normalized form; listeners convert to their display domain.
    virtual void automationValueChanged(AutomationLaneId laneId, double normalizedValue) {
        juce::ignoreUnused(laneId, normalizedValue);
    }

    // Called when the transport's automation mode changes
    virtual void automationModeChanged(AutomationMode mode) {
        juce::ignoreUnused(mode);
    }
};

/**
 * @brief Singleton manager for automation data
 *
 * Provides CRUD operations for automation lanes, clips, and points.
 * Handles curve interpolation for real-time value retrieval.
 * Listens to TrackManager for volume/pan changes to update automation lanes.
 */
class AutomationManager : public TrackManagerListener {
  public:
    static AutomationManager& getInstance();

    // Prevent copying
    AutomationManager(const AutomationManager&) = delete;
    AutomationManager& operator=(const AutomationManager&) = delete;

    // ========================================================================
    // Lane Management
    // ========================================================================

    /**
     * @brief Create a new automation lane
     * @param target What the lane automates
     * @param type Absolute or clip-based
     * @return The ID of the new lane
     */
    AutomationLaneId createLane(const AutomationTarget& target, AutomationLaneType type);

    /**
     * @brief Get or create a lane for a target
     * @param target What to automate
     * @param type Lane type if creating
     * @return Lane ID (existing or new)
     */
    AutomationLaneId getOrCreateLane(const AutomationTarget& target, AutomationLaneType type);

    /**
     * @brief Convert an absolute lane to clip-based: wrap its points into
     *        one clip spanning the data range (point positions become
     *        clip-local). minLengthBeats floors the clip length — callers
     *        pass one bar from the current time signature so a lane with a
     *        single seed point yields a bar-long clip, not a sliver. An
     *        empty lane just flips type. Returns the created clip id,
     *        INVALID when no clip was needed.
     */
    AutomationClipId convertLaneToClipBased(AutomationLaneId laneId, double minLengthBeats = 4.0);

    /**
     * @brief Convert a clip-based lane to absolute: flatten its clips
     *        (loops unrolled, gap holds baked in) into absolutePoints and
     *        delete the clips.
     */
    void convertLaneToAbsolute(AutomationLaneId laneId);

    /**
     * @brief Restore a lane's full state (type + points + clips) in place.
     *        Undo support for lane type conversion: `clips` replaces every
     *        clip currently owned by the lane, ids preserved.
     */
    void restoreLaneState(const AutomationLaneInfo& laneState,
                          const std::vector<AutomationClipInfo>& clips);

    /// Set a lane's whole state with its ids, creating it at @p index when missing (#3526).
    /// @p clips replace the lane's clips; the id counters stay above every id it holds.
    void setLaneState(AutomationLaneInfo laneState, const std::vector<AutomationClipInfo>& clips,
                      size_t index);

    /**
     * @brief Delete an automation lane
     */
    void deleteLane(AutomationLaneId laneId);

    /**
     * @brief Get lane info by ID
     */
    AutomationLaneInfo* getLane(AutomationLaneId laneId);
    const AutomationLaneInfo* getLane(AutomationLaneId laneId) const;

    /** Notify listeners (UI, playback engine) that a lane's underlying
        ParameterInfo has effectively changed — typically because a mode flag
        on the target (e.g. an LFO's tempoSync) flipped, swapping the lane's
        scale/labels and the bake target. Same wire as the private
        property-change notification but reachable from AudioBridge.
    */
    void invalidateLane(AutomationLaneId laneId) {
        notifyLanePropertyChanged(laneId);
    }

    /**
     * @brief Get all lanes
     */
    const std::vector<AutomationLaneInfo>& getLanes() const {
        return lanes_;
    }

    /**
     * @brief Get all clips
     */
    const std::vector<AutomationClipInfo>& getClips() const {
        return clips_;
    }

    /**
     * @brief Get lanes for a specific track
     */
    std::vector<AutomationLaneId> getLanesForTrack(TrackId trackId) const;

    /**
     * @brief Get edit-scoped lanes (global targets with no owning track/device,
     *        e.g. Tempo). These render in a pinned host rather than under a track.
     */
    std::vector<AutomationLaneId> getEditScopedLanes() const;

    /**
     * @brief Get lane for a specific target
     * @return INVALID_AUTOMATION_LANE_ID if not found
     */
    AutomationLaneId getLaneForTarget(const AutomationTarget& target) const;

    // ========================================================================
    // Lane Properties
    // ========================================================================

    void setLaneName(AutomationLaneId laneId, const juce::String& name);
    void setLaneVisible(AutomationLaneId laneId, bool visible);
    void setLaneExpanded(AutomationLaneId laneId, bool expanded);
    /** Explicit power control. This is the only authority transition that persists. */
    void setLaneEnabled(AutomationLaneId laneId, bool enabled);

    // Global session-only show/hide: when false, all automation lane viewports
    // are hidden across every track regardless of per-lane `visible` flags.
    bool isGlobalLaneVisibilityEnabled() const {
        return globalLaneVisibilityEnabled_;
    }
    void setGlobalLaneVisibility(bool enabled);

    /** Enter transient Touching/Writing authority for the target's lane. */
    void beginTargetGesture(const AutomationTarget& target);

    /** Return a transient target gesture to Reading. Disabled remains Disabled. */
    void endTargetGesture(const AutomationTarget& target);

    /** Safety net for gestures interrupted by component destruction or transport stop. */
    void resetRuntimeAuthorityStates();

    // Tracks which automation targets the user is actively manipulating via
    // a mouse/touch gesture. This is set even when no
    // lane exists yet, so the recording engine can tell "user is touching" from
    // "playback engine echoed a curve value back into TrackManager" during
    // active playback — preventing feedback loops that overwrite baked curves.
    void setTargetUserTouched(const AutomationTarget& target, bool touched);
    bool isTargetUserTouched(const AutomationTarget& target) const;
    // Snapshot of all currently touched targets, used by AutomationRecordingEngine
    // to detect release transitions for Latch mode.
    std::vector<AutomationTarget> getUserTouchedTargets() const;

    // Touch baseline: the parameter's normalized value (0..1) just before the
    // user started a gesture. AutomationRecordingEngine reads this on the
    // first record event of a Touch gesture and writes it back as a
    // bounce-back point on release. Set by sliders in mouseDown, cleared on
    // mouseUp. Track volume / pan have their own engine-internal baseline
    // (via seedBaselines / mix state) and don't rely on this map.
    void setTouchBaseline(const AutomationTarget& target, double normalizedValue);
    std::optional<double> getTouchBaseline(const AutomationTarget& target) const;
    void clearTouchBaseline(const AutomationTarget& target);

    /**
     * @brief Compute the visual state for a target's bound control.
     *
     * Single source of truth so widgets don't re-derive the lane authority
     * state machine in their own paint paths.
     */
    AutomationVisualState getVisualState(const AutomationTarget& target) const;

    /// The transport's recording mode; the rendering engine records by it (#2760).
    void setAutomationMode(AutomationMode mode);
    AutomationMode getAutomationMode() const {
        return automationMode_;
    }
    bool isWriteModeEnabled() const {
        return automationMode_ != AutomationMode::Off;
    }

    // Current live normalized value for a target, independent of whether its
    // automation lane is active. Used by disabled lanes to show where the
    // manual value sits against the stored curve.
    static std::optional<double> getCurrentTargetValue(const AutomationTarget& target);

    using AuthorityStateListener =
        std::function<void(AutomationLaneId, AutomationAuthorityState, AutomationAuthorityState)>;
    void setAuthorityStateListener(AuthorityStateListener listener) {
        authorityStateListener_ = std::move(listener);
    }

    void setLaneSnapEditsToBeatGrid(AutomationLaneId laneId, bool snap);
    void setLaneSnapValue(AutomationLaneId laneId, bool snap);
    void setLaneHeight(AutomationLaneId laneId, int height);

    // ========================================================================
    // Automation Clips (for clip-based lanes)
    // ========================================================================

    /**
     * @brief Create an automation clip on a lane
     */
    AutomationClipId createClip(AutomationLaneId laneId, double startBeats, double lengthBeats);

    /**
     * @brief Delete an automation clip
     */
    void deleteClip(AutomationClipId clipId);

    /**
     * @brief Get clip info by ID
     */
    AutomationClipInfo* getClip(AutomationClipId clipId);
    const AutomationClipInfo* getClip(AutomationClipId clipId) const;

    /**
     * @brief Move a clip to a new position
     */
    void moveClip(AutomationClipId clipId, double newStartBeats);

    /**
     * @brief Resize a clip
     */
    void resizeClip(AutomationClipId clipId, double newLength, bool fromStart = false);

    /**
     * @brief Duplicate a clip
     */
    AutomationClipId duplicateClip(AutomationClipId clipId);

    // ========================================================================
    // Clip Properties
    // ========================================================================

    void setClipName(AutomationClipId clipId, const juce::String& name);
    void setClipColour(AutomationClipId clipId, juce::Colour colour);
    /// Colour of the track the lane's target lives on; nullopt for
    /// edit-scoped targets (tempo) with no owning track.
    std::optional<juce::Colour> getLaneTrackColour(AutomationLaneId laneId) const;
    void setClipLooping(AutomationClipId clipId, bool looping);
    void setClipLoopLength(AutomationClipId clipId, double length);
    void setClipSnapX(AutomationClipId clipId, bool enabled, int numerator, int denominator);
    void setClipSnapY(AutomationClipId clipId, bool enabled, int numerator, int denominator);
    /// Replace a clip's points wholesale (fresh ids, sorted, one notify).
    void setClipPoints(AutomationClipId clipId, std::vector<AutomationPoint> points);
    /// Flip an EMPTY lane (no points, no clips) to the given type; lanes
    /// with data keep their type. Returns true when the lane ends up with
    /// the requested type.
    bool retypeEmptyLane(AutomationLaneId laneId, AutomationLaneType type);
    /// Move a clip to the front of its lane's clipIds: playback resolves
    /// overlapping clips as first-in-clipIds, so the front clip wins.
    void moveClipToFront(AutomationClipId clipId);

    // ========================================================================
    // Point Management (Absolute lanes)
    // ========================================================================

    /**
     * @brief Add a point to an absolute lane
     */
    AutomationPointId addPoint(AutomationLaneId laneId, double beatPosition, double value,
                               AutomationCurveType curveType = AutomationCurveType::Linear);

    /**
     * @brief Add a point to a clip
     */
    AutomationPointId addPointToClip(AutomationClipId clipId, double localBeatPosition,
                                     double value,
                                     AutomationCurveType curveType = AutomationCurveType::Linear);

    /**
     * @brief Delete a point from a lane
     */
    void deletePoint(AutomationLaneId laneId, AutomationPointId pointId);

    /**
     * @brief Delete all points from an absolute lane
     */
    void clearLanePoints(AutomationLaneId laneId);

    /**
     * @brief Replace every point on an absolute lane in one shot (fresh ids),
     *        then notify once. Used by the tempo-lane bridge to mirror
     *        the tempo map into the lane without per-point churn.
     */
    void replaceLanePoints(AutomationLaneId laneId, const std::vector<AutomationPoint>& points);

    /**
     * @brief Replace the absolute points inside [startBeat, endBeat] in one
     *        shot, leaving points outside the range untouched (ids preserved).
     *
     * Incoming points with a valid id keep it — that is how an undo restores
     * the exact points it removed without invalidating ids referenced
     * elsewhere in the undo stack — while id-less points get fresh ids.
     * Notifies once. Returns the removed points (with their ids) for undo
     * capture. Used by BakeModulationCommand.
     */
    std::vector<AutomationPoint> replacePointsInRange(AutomationLaneId laneId, double startBeat,
                                                      double endBeat,
                                                      const std::vector<AutomationPoint>& points);

    /**
     * @brief Delete a point from a clip
     */
    void deletePointFromClip(AutomationClipId clipId, AutomationPointId pointId);

    /**
     * @brief Move a point to a new beat/value
     */
    void movePoint(AutomationLaneId laneId, AutomationPointId pointId, double newBeatPosition,
                   double newValue);

    /**
     * @brief Move a point within a clip
     */
    void movePointInClip(AutomationClipId clipId, AutomationPointId pointId, double newBeatPosition,
                         double newValue);

    /**
     * @brief Set bezier handles for a point
     */
    void setPointHandles(AutomationLaneId laneId, AutomationPointId pointId,
                         const BezierHandle& inHandle, const BezierHandle& outHandle);

    /**
     * @brief Set bezier handles for a point in a clip
     */
    void setPointHandlesInClip(AutomationClipId clipId, AutomationPointId pointId,
                               const BezierHandle& inHandle, const BezierHandle& outHandle);

    /**
     * @brief Set curve type for a point
     */
    void setPointCurveType(AutomationLaneId laneId, AutomationPointId pointId,
                           AutomationCurveType curveType);

    /**
     * @brief Set curve type for a point in a clip
     */
    void setPointCurveTypeInClip(AutomationClipId clipId, AutomationPointId pointId,
                                 AutomationCurveType curveType);

    /**
     * @brief Set tension for a curve segment
     * @param tension Range -1.0 (concave) to 0.0 (linear) to +1.0 (convex)
     */
    void setPointTension(AutomationLaneId laneId, AutomationPointId pointId, double tension);

    /**
     * @brief Set tension for a curve segment in a clip
     */
    void setPointTensionInClip(AutomationClipId clipId, AutomationPointId pointId, double tension);

    // ========================================================================
    // Value Interpolation
    // ========================================================================

    /**
     * @brief Get interpolated value at a beat position on a lane
     * @param laneId Lane to query
     * @param beatPosition Position in beats
     * @return Normalized value 0-1 (0.5 if no points)
     */
    double getValueAtBeat(AutomationLaneId laneId, double beatPosition) const;

    /**
     * @brief Get interpolated value at a beat position within a clip
     * @param clipId Clip to query
     * @param localBeatPosition Beat position within clip (0 to length)
     * @return Normalized value 0-1
     */
    double getClipValueAtBeat(AutomationClipId clipId, double localBeatPosition) const;

    /**
     * @brief Interpolate a raw point list at a beat, curve-type aware
     *        (linear/tension, bezier, step, hard corner) — the model's exact
     *        curve for renderers working outside lane/clip lookups.
     */
    static double interpolatePoints(const std::vector<AutomationPoint>& points,
                                    double beatPosition);

    // ========================================================================
    // Listener Management
    // ========================================================================

    void addListener(AutomationManagerListener* listener);
    void removeListener(AutomationManagerListener* listener);

    // Coalesce automationPointsChanged notifications across a batch. While
    // suppression is active, notifyPointsChanged() records the affected lane
    // IDs and returns without firing. The outermost endBatch() fires one
    // notification per distinct lane. Nestable via a counter — safe to call
    // from compound undo ops that themselves wrap other batched work.
    void beginNotificationBatch();
    void endNotificationBatch();

    /// RAII helper for beginNotificationBatch/endNotificationBatch.
    class BatchScope {
      public:
        BatchScope() {
            AutomationManager::getInstance().beginNotificationBatch();
        }
        ~BatchScope() {
            try {
                AutomationManager::getInstance().endNotificationBatch();
            } catch (const std::exception& e) {
                juce::Logger::writeToLog(juce::String("[AutomationManager::BatchScope] ") +
                                         e.what());
            } catch (...) {
                juce::Logger::writeToLog("[AutomationManager::BatchScope] unknown exception");
            }
        }
        BatchScope(const BatchScope&) = delete;
        BatchScope& operator=(const BatchScope&) = delete;
    };

    /**
     * @brief Broadcast point drag preview event
     */
    void notifyPointDragPreview(AutomationLaneId laneId, AutomationPointId pointId,
                                double previewTime, double previewValue);

    /**
     * @brief Broadcast a lane's effective value change to UI listeners.
     *
     * Fired by AutomationPlaybackEngine on drag preview, stopped commits, and
     * live playback-driven parameter changes. UI controls subscribe to this
     * to track automation without polling.
     *
     * @param laneId          The lane whose value is being reported.
     * @param normalizedValue The MAGDA 0..1 normalized value to display.
     */
    void notifyValueChanged(AutomationLaneId laneId, double normalizedValue);

    // ========================================================================
    // Project Management
    // ========================================================================

    void clearAll();

    /**
     * @brief Restore a lane from deserialized data (project load)
     */
    void restoreLane(AutomationLaneInfo& lane);

    /**
     * @brief Insert a lane at a specific index (used by undo after delete)
     *
     * Out-of-range indices clamp to the end, matching restoreLane's push_back
     * semantics. Fires lanesChanged so listeners rebuild.
     */
    void insertLaneAt(AutomationLaneInfo& lane, size_t index);

    /**
     * @brief Restore a clip from deserialized data (project load)
     */
    void restoreClip(AutomationClipInfo& clip);

    /** Restore every property of an existing clip, preserving its id and lane. */
    bool restoreClipState(const AutomationClipInfo& clip);

    /**
     * @brief Update ID counters to avoid collisions after restoring lanes/clips
     */
    void refreshIdCountersFromLanes();

    /// The allocator for @p kind, or null for a kind another manager owns.
    IdAllocator* idAllocator(IdKind kind);
    /// Notes every lane, clip and point id, so a range just added skips the ones in use.
    void noteIdsInUse();

    // ========================================================================
    // TrackManagerListener - Updates automation when faders move
    // ========================================================================

    void tracksChanged() override {}
    void trackPropertyChanged(int trackId) override;

    /**
     * @brief Set by AutomationPlaybackEngine during value application
     *
     * When true, trackPropertyChanged() is suppressed to prevent feedback loops
     * where automation-driven volume/pan changes would corrupt automation curves.
     */
    void setPlaybackActive(bool active) {
        playbackActive_ = active;
    }
    bool isPlaybackActive() const {
        return playbackActive_;
    }

    /**
     * @brief Re-entrancy flag set only while AutomationPlaybackEngine is echoing
     *        an automated value back into TrackManager via setTrackVolume /
     *        setTrackPan. Listeners that would otherwise push the value back
     *        into the audio engine (AudioBridge) check this to avoid fighting
     *        the engine's own automation curve, while still letting user-initiated
     *        fader/pan edits on any track reach the engine during playback.
     *
     *        Use AutomationWriteScope RAII to toggle — always pair set/unset.
     *        Single-threaded (message thread) so a plain bool is sufficient.
     */
    bool isApplyingAutomationWrite() const {
        return applyingAutomationWrite_;
    }

    struct AutomationWriteScope {
        AutomationWriteScope() {
            AutomationManager::getInstance().applyingAutomationWrite_ = true;
        }
        ~AutomationWriteScope() {
            AutomationManager::getInstance().applyingAutomationWrite_ = false;
        }
        AutomationWriteScope(const AutomationWriteScope&) = delete;
        AutomationWriteScope& operator=(const AutomationWriteScope&) = delete;
    };

  private:
    AutomationManager();
    ~AutomationManager() override;

    std::vector<AutomationLaneInfo> lanes_;
    std::vector<AutomationClipInfo> clips_;
    juce::ListenerList<AutomationManagerListener> listeners_;

    bool playbackActive_ = false;
    bool applyingAutomationWrite_ = false;
    AutomationMode automationMode_ = AutomationMode::Off;

    // Targets under an active user touch gesture (mouseDown..mouseUp on a
    // DraggableValueLabel / TextSlider bound to this target). Separate from
    // lane-level authority because touches start before a lane exists
    // — see setTargetUserTouched().
    std::vector<AutomationTarget> userTouchedTargets_;
    // Per-target normalized baseline captured at touch start; see
    // setTouchBaseline.
    std::vector<std::pair<AutomationTarget, double>> touchBaselines_;

    AuthorityStateListener authorityStateListener_;

    IdAllocator laneIds_;
    IdAllocator clipIds_;
    IdAllocator pointIds_;
    void noteLaneIds(const AutomationLaneInfo& lane);
    void noteClipIds(const AutomationClipInfo& clip);

    int notificationBatchDepth_ = 0;
    std::vector<AutomationLaneId> pendingPointsChangedLanes_;

    bool globalLaneVisibilityEnabled_ = true;

    // Notification helpers
    void notifyLanesChanged();
    void notifyLanePropertyChanged(AutomationLaneId laneId);
    void notifyClipsChanged(AutomationLaneId laneId);
    void notifyPointsChanged(AutomationLaneId laneId);
    void dispatchAuthorityEvent(AutomationLaneId laneId, AutomationAuthorityEvent event);

    // Interpolation helpers

    // Point management helpers
    static AutomationPoint* findPoint(std::vector<AutomationPoint>& points,
                                      AutomationPointId pointId);
    static const AutomationPoint* findPoint(const std::vector<AutomationPoint>& points,
                                            AutomationPointId pointId);
    static void sortPoints(std::vector<AutomationPoint>& points);
};

}  // namespace magda
