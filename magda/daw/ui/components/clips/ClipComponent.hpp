// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <limits>
#include <optional>

#include "../../interaction/ArrangementHitTester.hpp"
#include "../../interaction/SnapBypass.hpp"
#include "core/ClipInfo.hpp"
#include "core/ClipManager.hpp"
#include "core/ClipOcclusion.hpp"
#include "core/ClipTypes.hpp"
#include "utils/DragThrottle.hpp"

namespace magda {
class ClipEnvelopeOverlay;
}

namespace magda {

// Forward declarations
class TrackContentPanel;

/**
 * @brief Visual representation of a clip in the arrange view
 *
 * Handles:
 * - Clip rendering (different styles for Audio vs MIDI)
 * - Drag to move (horizontally and to other tracks)
 * - Resize handles (left/right edges)
 * - Selection
 */
class ClipComponent : public juce::Component,
                      public juce::TooltipClient,
                      public ClipManagerListener,
                      public juce::ChangeListener,
                      private juce::Timer {
  public:
    explicit ClipComponent(ClipId clipId, TrackContentPanel* parent);
    ~ClipComponent() override;

    ClipId getClipId() const {
        return clipId_;
    }

    /**
     * @brief Place the whole clip at @p extent, in the panel's coordinates.
     *
     * The component covers only the part within a margin of the panel (#3569), so its local
     * coordinates stay small however far the clip runs off screen.
     */
    void setExtent(juce::Rectangle<int> extent);

    /** @brief The whole clip in local coordinates; x < 0 where its start is cut off. */
    juce::Rectangle<int> extentBounds() const {
        return {-cutLeft_, 0, extentWidth_ > 0 ? extentWidth_ : getWidth(), getHeight()};
    }

    /** @brief The whole clip in the panel's coordinates. */
    juce::Rectangle<int> getExtentInParent() const {
        return extentBounds() + getPosition();
    }

    // Component overrides
    void paint(juce::Graphics& g) override;
    void resized() override;
    bool hitTest(int x, int y) override;

    // Mouse handling
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    juce::String getTooltip() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void modifierKeysChanged(const juce::ModifierKeys& mods) override;

    // Keyboard handling
    bool keyPressed(const juce::KeyPress& key) override;

    // ClipManagerListener
    void clipsChanged() override;
    void clipPropertyChanged(ClipId clipId) override;
    void clipSelectionChanged(ClipId clipId) override;

    // ChangeListener - the audio thumbnail broadcasts as its samples stream in,
    // so we repaint to fill the waveform progressively while a long file loads.
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    // Selection state
    bool isSelected() const {
        return isSelected_;
    }
    void setSelected(bool selected);

    /// The placement this clip would have if the mouse were released now, in
    /// beats. False when it is not being dragged, or when the gesture leaves it
    /// where it is (alt-drag duplicates the clip rather than moving it).
    bool previewPlacementBeats(double tempo, double& startBeat, double& lengthBeats) const;
    /// Mid-drag: the drop moves or resizes the clip, so it trims or keeps what it lands on.
    bool placesOnDrop() const;
    /// Mid-drag: the drop moves the clip, keeping what it already plays through with.
    bool movesOnDrop() const {
        return isDragging_ && dragMode_ == DragMode::Move && !isDuplicating_;
    }
    /// Mid-drag: Cmd is held, so the drop keeps what the clip lands on (#3664).
    bool dropKeepsOverlap() const {
        return dropKeepsOverlap_;
    }

    // Stretches of this clip where a clip it overlaps is playing with it, in
    // timeline beats (#2003). Pushed by the panel because it takes the whole
    // lane to work out, and hatched: an overlap that plays only the top clip
    // looks exactly like a single clip, so only this one is marked.
    void setBothPlayRanges(std::vector<BeatRange> ranges);

    /// Stretches where this clip stands on a clip that is still heard, so its
    /// body has to let it be seen. Pushed by the panel.
    void setShowThroughRanges(std::vector<BeatRange> ranges);

    /// Pixel span of a beat range inside this clip.
    juce::Rectangle<int> coveringRangeBounds(const BeatRange& range,
                                             juce::Rectangle<int> bounds) const;

    // Marquee highlight state (visual hint during marquee drag)
    bool isMarqueeHighlighted() const {
        return isMarqueeHighlighted_;
    }
    void setMarqueeHighlighted(bool highlighted);

    // Check if this clip is part of a multi-selection
    bool isPartOfMultiSelection() const;

    // Drag state (for parent to check)
    bool isCurrentlyDragging() const {
        return isDragging_;
    }
    void clearDragging() {
        isDragging_ = false;
    }

    // Callbacks
    /// clipId, newStartBeat, and the track it moves to, or INVALID_TRACK_ID for its own.
    /// clipId, newStartBeat, targetTrack, keepsOverlap (Cmd at the drop)
    std::function<void(ClipId, double, TrackId, bool)> onClipMoved;
    /// clipId, newLengthBeats, fromStart, keepsOverlap
    std::function<void(ClipId, double, bool, bool)> onClipResized;
    std::function<void(ClipId)> onClipSelected;
    std::function<void(ClipId)> onClipDoubleClicked;
    std::function<void(ClipId, double)> onClipSplit;          // clipId, splitBeat (Alt+click)
    std::function<void(ClipId)> onClipRenderRequested;        // clipId (render clip to new file)
    std::function<void()> onRenderTimeSelectionRequested;     // render time selection
    std::function<void()> onInsertTimeRequested;              // ripple-insert empty time
    std::function<void()> onDuplicateTimeRangeRequested;      // ripple-duplicate time range
    std::function<void()> onDuplicateLoopRangeRequested;      // ripple-duplicate the loop region
    std::function<void()> onSplitAllTracksAtCursorRequested;  // split all clips at edit cursor
    std::function<void()> onCopyTimeRangeRequested;           // copy the time selection's content
    std::function<void()> onCutTimeRangeRequested;     // copy time selection, then ripple-delete
    std::function<void()> onDeleteTimeRangeRequested;  // ripple-delete the time selection
    std::function<void()> onCopyLoopRangeRequested;    // copy the loop region (all tracks)
    std::function<void()> onCutLoopRangeRequested;     // copy loop region, then ripple-delete
    std::function<void()> onDeleteLoopRangeRequested;  // ripple-delete the loop region
    std::function<void()> onPasteRippleRequested;      // ripple-insert clipboard span, then paste
    std::function<void(ClipId)> onBounceInPlaceRequested;  // bounce MIDI clip in place (synth only)
    std::function<void(ClipId)>
        onBounceToNewTrackRequested;                // bounce clip to new track (full chain)
    std::function<double(double)> snapBeatsToGrid;  // Optional grid snapping, in beats

    /** @brief A clip on a chord track, drawn as chord blocks rather than notes. */
    static bool isChordClip(const ClipInfo& clip);

    // Reactive recompute (#1720): re-derive hover flags + cursor from the
    // current mouse position when hit-test inputs change without a mouse
    // event (selection state, gesture end, tool). No-op unless idle-hovering.
    void refreshHoverFromMouse();

  private:
    /// The gain envelope over the body while the clip shows it (#3064).
    std::unique_ptr<ClipEnvelopeOverlay> gainEnvelope_;
    void syncGainEnvelope();
    ClipId clipId_;
    TrackContentPanel* parentPanel_;
    bool isSelected_ = false;
    std::vector<BeatRange> bothPlayRanges_;
    std::vector<BeatRange> showThroughRanges_;
    bool isMarqueeHighlighted_ = false;

    // Interaction state
    enum class DragMode {
        None,
        Move,
        ResizeLeft,
        ResizeRight,
        StretchLeft,
        StretchRight,
        FadeIn,
        FadeOut,
        CrossfadeIn,   // fade-in handle drives the overlap with the previous clip (#1499)
        CrossfadeOut,  // fade-out handle drives the overlap with the next clip
        VolumeDrag
    };
    DragMode dragMode_ = DragMode::None;

    // Drag state
    juce::Point<int> dragStartPos_;
    double dragStartScrollX_ = 0.0;        // The panel scrolls under a drag; deltas add it back
    juce::Point<int> dragStartBoundsPos_;  // Original bounds position at drag start
    double dragStartLength_ = 0.0;         // seconds, the fade handles' scale
    double dragStartBeats_ = 0.0;
    TrackId dragStartTrackId_ = INVALID_TRACK_ID;

    // Preview state during drag (visual only, not committed until mouseUp)
    double previewLengthBeats_ = 0.0;  // right-edge resize and stretch: the length, in beats
    double previewStartBeats_ = 0.0;   // move and left-edge drags: the start, kept in beats
    bool isDragging_ = false;
    bool isCommitting_ = false;             // True during mouseUp commit phase
    bool shouldDeselectOnMouseUp_ = false;  // Delayed deselection for multi-selection
    bool pendingCopyDragAction_ =
        false;  // copy-drag modifier: copy on drag, edit cursor on release
    /// Cmd press: toggles the selection on a plain release, or moves on a drag (#3664).
    bool pendingSelectionToggle_ = false;
    bool dropKeepsOverlap_ = false;
    bool pendingCopyDragIsGhost_ = false;  // the pending copy is a ghost copy

    // Audio clip drag state
    double dragStartSpeedRatio_ = 1.0;
    double dragStartFileDuration_ = 0.0;
    ClipInfo dragStartClipSnapshot_;  // Full clip state at drag start (for undo)
    ClipInfo resizePreviewClip_;      // Preview clip state during resize-left drag
    std::unordered_map<ClipId, ClipInfo>
        dragStartSelectedClipSnapshots_;  // Other selected clips at drag start, for multi-resize
    double multiResizeMaxRightBeats_ =
        std::numeric_limits<double>::max();  // Beats the right edge can move forward
    double multiResizeMaxLeftBeats_ =
        std::numeric_limits<double>::max();  // Beats the left edge can move back
    /// The same limit counting only bar 0, for a Cmd resize that keeps overlaps (#3664).
    double multiResizeMaxLeftToZeroBeats_ = std::numeric_limits<double>::max();
    DragThrottle stretchThrottle_{50};
    // Neighbours have to repaint while this clip is dragged: a crossfade is a
    // property of a pair, so the other side's overlay changes too (#2003).
    DragThrottle crossfadeRepaintThrottle_{33};
    DragThrottle resizeThrottle_{50};

    // Alt+drag duplicate state
    bool isDuplicating_ = false;
    bool isDuplicatingGhost_ = false;  // Alt+Shift: the copy joins the link group
    interaction::SnapBypass snapBypass_;
    ClipId duplicateClipId_ = INVALID_CLIP_ID;

    // Magnetic snap threshold in pixels (higher = snappier)
    static constexpr int SNAP_THRESHOLD_PIXELS = 15;

    // Hover state for resize handles
    bool hoverLeftEdge_ = false;
    bool hoverRightEdge_ = false;

    // Lower half of the clip body is a time-selection zone (I-beam), mirroring
    // empty-lane behaviour. hoverLowerZone_ drives the cursor; while a lower-zone
    // gesture is active its mouse events are forwarded to the parent panel so the
    // panel's time-selection machinery runs instead of moving the clip.
    bool hoverLowerZone_ = false;
    bool forwardingToPanel_ = false;

    // Fade handle state
    bool hoverFadeIn_ = false;
    bool hoverFadeOut_ = false;
    double dragStartFadeIn_ = 0.0;
    double dragStartFadeOut_ = 0.0;
    std::unordered_map<ClipId, ClipInfo>
        dragStartSelectedFadeSnapshots_;  // Original state of other selected clips for fade undo

    // Crossfade drag state (#1499): the pair being edited and the neighbour's
    // pre-drag snapshot (this clip's snapshot lives in dragStartClipSnapshot_).
    ClipManager::CrossfadeInfo crossfadeDragPair_{};
    ClipInfo crossfadeOtherSnapshot_;

    // Volume handle state
    bool hoverVolumeHandle_ = false;
    float dragStartVolumeDB_ = 0.0f;
    bool volumeDragAdjustsGain_ = false;  // Shift on the handle drags clip gain instead

    // Visual constants (hit-relevant ones are canonical in the shared hit
    // tester so zone math can never drift from the paint metrics, #1719)
    static constexpr int RESIZE_HANDLE_WIDTH = interaction::ClipMetrics::RESIZE_HANDLE_WIDTH;
    static constexpr int CORNER_RADIUS = 0;  // clips are square-cornered

    /// How far a cut edge sits past the component, so no stroke on it shows.
    static constexpr int CUT_BLEED = 8;
    int cutLeft_ = 0;      ///< Extent pixels left of the component's x = 0
    int extentWidth_ = 0;  ///< The whole clip's width; 0 until setExtent

    /** @brief @p r cut to what can show, so float shapes and pixel loops stay small. */
    juce::Rectangle<int> shapeOf(juce::Rectangle<int> r) const {
        return r.getIntersection(getLocalBounds().expanded(CUT_BLEED, 0));
    }
    static constexpr int HEADER_HEIGHT = interaction::ClipMetrics::HEADER_HEIGHT;
    static constexpr int MIN_WIDTH_FOR_NAME = 40;
    /// HEADER_HEIGHT, or 0 on a compact lane.
    int headerHeight() const {
        return interaction::ClipMetrics::headerHeightFor(getHeight());
    }
    static constexpr int FADE_HANDLE_SIZE = 8;
    static constexpr int FADE_HANDLE_HIT_WIDTH = interaction::ClipMetrics::FADE_HANDLE_HIT_WIDTH;

    // Effective fades for display/interaction (#1499): a crossfaded edge shows
    // the overlap-derived fade (what actually plays) instead of the stored
    // fadeIn/fadeOut, which return once the clips are pulled apart. The same
    // call the engine syncs from, so the curve on screen is the one played.
    using EffectiveFades = ClipManager::EffectiveFades;
    EffectiveFades computeEffectiveFades(const ClipInfo& clip) const;

    /// What this clip has to draw about the clips it shares the lane with. The
    /// panel pushes these for the committed lane; while a clip in the lane is
    /// being dragged they are re-resolved against the previewed placements, so
    /// they follow the mouse instead of updating on release (#2003).
    struct OverlapDisplay {
        std::vector<BeatRange> bothPlay;     // hatched
        std::vector<BeatRange> showThrough;  // left translucent
    };
    OverlapDisplay overlapDisplay(const ClipInfo& clip) const;

    // The audio clip abutting/overlapping this clip's start (previous) or end
    // (next) that a crossfade could be created with. INVALID_CLIP_ID if none.
    ClipId findCrossfadeNeighbour(bool atStart) const;

    /// The selected clips ordered by where they start, which is the order Join
    /// consumes them in.
    std::vector<ClipId> selectedClipsInTimelineOrder() const;

    // Painting helpers
    /// The clip's background, translucent where a clip below it is still heard.
    void paintClipBody(juce::Graphics& g, juce::Rectangle<int> bounds, juce::Colour bgColour,
                       const std::vector<BeatRange>& showThrough);
    void paintAudioClip(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> bounds,
                        const std::vector<BeatRange>& showThrough);
    void paintMidiClip(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> bounds,
                       const std::vector<BeatRange>& showThrough);
    void paintMidiNotes(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> noteArea,
                        juce::Colour noteColour);
    /** @brief The length drawn, in beats: the drag preview's while dragging, else the clip's. */
    double displayLengthBeats(const ClipInfo& clip) const;
    // Chord-track clips render their chordAnnotations as named blocks instead of
    // a MIDI-note preview.
    void paintChordClip(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> bounds);
    void paintClipHeader(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> bounds);
    /** @brief The clip's colour as drawn: grey while it is disabled. */
    juce::Colour displayColour(const ClipInfo& clip) const;
    /** @brief The tinted body: brighter while selected, translucent for ghosts. */
    juce::Colour bodyColour(const ClipInfo& clip) const;
    bool isShownSelected() const;
    static void paintSelectionOutline(juce::Graphics& g, juce::Rectangle<int> bounds);
    void paintResizeHandles(juce::Graphics& g, juce::Rectangle<int> bounds);
    static void paintFadeOverlays(juce::Graphics& g, const ClipInfo& clip,
                                  const EffectiveFades& fades, juce::Rectangle<int> waveformArea,
                                  double pixelsPerSecond);
    void paintFadeHandles(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> bounds);
    void paintVolumeLine(juce::Graphics& g, const ClipInfo& clip,
                         juce::Rectangle<int> waveformArea);
    void paintVolumeHandle(juce::Graphics& g);
    void repaintVolumeHandle();
    void commitGainDrag();

    // Interaction helpers
    bool isOnLeftEdge(int x) const;
    bool isOnRightEdge(int x) const;
    bool isOnFadeInHandle(int x, int y) const;
    bool isOnFadeOutHandle(int x, int y) const;
    // Snapshot for the shared hit tester (#1719): hover flags and the cursor
    // both derive from interaction::clipHit() so they can never disagree.
    interaction::ClipSnapshot makeHitSnapshot() const;
    void updateCursor(const juce::ModifierKeys& mods = {});
    /// The overlap cursor while Cmd is held on a move or resize drag; false when not dragging.
    bool updateDragCursor(const juce::ModifierKeys& mods);

    // Helper to get current clip info
    const ClipInfo* getClipInfo() const;

    // Capture pre-drag length + full state of the other selected clips so a
    // multi-clip resize can preview them live and restore them before commit.
    void captureMultiResizeSnapshots();

    // Context menu
    void showContextMenu();

    // Waveform render cache — avoids re-drawing from thumbnail on every paint.
    // During zoom, the cached image is stretched (cheap blit). A debounce timer
    // re-renders at full quality after zoom settles.
    juce::Image waveformCache_;
    int cachedWidth_ = 0;
    int cachedHeight_ = 0;
    size_t cachedClipHash_ = 0;
    bool waveformCacheDirty_ = true;
    bool mouseIsOver_ = false;

    static size_t computeWaveformHash(const ClipInfo& clip);
    void paintAudioClipDirect(juce::Graphics& g, const ClipInfo& clip,
                              juce::Rectangle<int> waveformArea, double lengthBeats,
                              juce::Colour waveColourOverride = {});
    void timerCallback() override;

    // Register/unregister as a change listener on the clip's audio thumbnail
    // while it is still loading, so the waveform repaints as data streams in and
    // the listener is dropped once the thumbnail is fully loaded. Idempotent.
    void updateWaveformLoadListener(const juce::String& audioFilePath);
    juce::String waveformListenerPath_;  // thumbnail path we are currently listening to (or empty)

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ClipComponent)
};

}  // namespace magda
