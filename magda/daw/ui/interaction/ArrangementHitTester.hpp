// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <set>
#include <vector>

namespace magda::interaction {

// ============================================================================
// ARRANGEMENT HIT TESTER (#1718, #1719)
//
// One pure zone model for the arrangement's pointer surfaces, shared by the
// cursor chooser and (eventually, #1721) the mouseDown gesture dispatch.
//
// The invariant this file exists to enforce: the cursor must always
// truthfully predict what a click would do. That is only guaranteed when
// both are projections of the same hit test, computed here from plain-data
// snapshots — no component state, no singletons — so every zone rule is
// headless-testable (tests/test_arrangement_hit_tester.cpp).
//
// Two surfaces, matching the two components that own pointer events:
//
//   panelZone()  — TrackContentPanel space: time-selection edges take priority;
//                  the selection body owns empty space and the lower zone,
//                  while an upper-zone clip remains draggable.
//   clipHit()    — ClipComponent-local space: fade handles, volume handle,
//                  lower-half time-selection band, resize edges, body.
//
// Cursor policy lives in panelCursor()/clipCursor() as flat lookup tables
// over those zones — the single place where "selected clip body shows a
// grab hand" style decisions are visible.
//
// CursorKind (not juce::MouseCursor) keeps this translation unit free of
// CursorManager/app resources; toJuceCursor() maps to real cursors and is
// compiled only into the app target (ArrangementCursorMap.cpp).
// ============================================================================

/** Cursor vocabulary for the arrangement surfaces. Mapped to real
 *  juce::MouseCursor / CursorManager cursors by toJuceCursor(). */
enum class CursorKind {
    Normal,
    LeftRightResize,
    UpDownResize,
    UpDownLeftRightResize,
    DraggingHand,
    PointingHand,
    Crosshair,
    IBeam,
    Copying,
    NoteDraw,   // CursorManager::getNoteDrawCursor()
    Erase,      // CursorManager::getEraseCursor()
    Blade,      // CursorManager::getBladeCursor()
    GhostCopy,  // CursorManager::getGhostCopyCursor() — link glyph, Alt+Shift copy-drag
    Overlap,    // CursorManager::getOverlapCursor() — Cmd on a clip drag keeps the overlap
};

/** Plain-bool modifier snapshot so tests don't need juce::ModifierKeys. */
struct ModifierSnapshot {
    bool shift = false;
    bool ctrl = false;
    bool alt = false;
    bool command = false;

    static ModifierSnapshot from(const juce::ModifierKeys& mods) {
        return {mods.isShiftDown(), mods.isCtrlDown(), mods.isAltDown(), mods.isCommandDown()};
    }
};

/** @brief How the active tool divides a lane and its clips (#3869). */
enum class ZoneMode {
    Split,  ///< Upper half moves and marquees, lower half selects a time range.
    Move,   ///< All of it is the upper half.
    Range,  ///< All of it is the lower half, edges and handles included.
};

// ============================================================================
// Panel surface (TrackContentPanel space)
// ============================================================================

/** Pixel distance from a time-selection boundary that counts as the edge
 *  (resize) zone. Canonical value — TrackContentPanel::isOnSelectionEdge
 *  uses this same constant. */
constexpr int SELECTION_EDGE_THRESHOLD = 8;

enum class PanelZone {
    None,                // outside any lane / non-selectable area
    SelectionEdgeLeft,   // within threshold of the selection start, on a selected track
    SelectionEdgeRight,  // within threshold of the selection end, on a selected track
    SelectionBody,       // inside an active time selection, on a selected track
    OverClip,            // a clip component owns this point (panel shows Normal)
    EmptyLaneUpper,      // empty upper half of a lane: marquee / draw-clip zone
    EmptyLaneLower,      // empty lower half of a lane: time-selection zone
};

/** Everything panelZone() needs, as plain data. Built per-query by the
 *  panel from its live state; built directly by tests. */
struct PanelSnapshot {
    // Active time selection (TimelineState::SelectionState semantics:
    // empty selectedTracks = all tracks).
    bool selectionActive = false;
    double selStartBeats = 0.0;
    double selEndBeats = 0.0;
    const std::set<int>* selectedTracks = nullptr;  // nullptr == empty == all

    // Beat <-> pixel mapping (TrackContentPanel::pixelToBeats/beatsToPixel).
    double pixelsPerBeat = 0.0;  // currentZoom; <= 0 degrades like the panel
    int leftPadding = 0;         // LayoutConfig::TIMELINE_LEFT_PADDING
    double scrollX = 0.0;        // Whole content pixels left of the panel's x = 0

    /** One visible lane. hitTop/hitHeight is the track's own vertical hit
     *  band (excludes its automation lanes, like getTrackIndexAtY); area is
     *  the full lane rectangle (getTrackLaneArea) used for the upper/lower
     *  midpoint and the selectable-area test. */
    struct Lane {
        int hitTop = 0;
        int hitHeight = 0;
        juce::Rectangle<int> area;
    };
    std::vector<Lane> lanes;

    // Whether a ClipComponent is under the query point (panel-level cursor
    // defers to the clip there). Computed by the caller: hit-testing child
    // components is the one thing that can't be plain data.
    bool clipAtPoint = false;

    ZoneMode zones = ZoneMode::Split;
};

/** Track index whose hit band contains y, or -1 (getTrackIndexAtY). */
int laneIndexAtY(int y, const PanelSnapshot& s);

/** Full panel-space hit result: the winning zone plus the raw per-test
 *  facts the gesture code branches on (#1721). `insideSelection` is the
 *  plain rectangle test — unlike `zone`, it stays true when the point is
 *  also within the edge threshold. */
struct PanelHit {
    PanelZone zone = PanelZone::None;
    int laneIndex = -1;        // hit-band lane under y, or -1
    bool inUpperZone = false;  // lane's upper half (clip/marquee zone)
    bool selectable = false;   // inside any lane rectangle
    bool onSelectionEdge = false;
    bool selectionEdgeIsLeft = false;
    bool insideSelection = false;
};

PanelHit panelHit(int x, int y, const PanelSnapshot& s);

/** The winning zone for a point. Convenience for panelHit(...).zone. */
PanelZone panelZone(int x, int y, const PanelSnapshot& s);

/** Cursor for a panel zone. The hover cursor is modifier-independent: the
 *  draw-clip (pen) cursor only appears once a Shift-draw actually begins, so
 *  Shift stays free for Shift+wheel horizontal scroll without the pen flashing
 *  on every Shift press. */
CursorKind panelCursor(PanelZone zone);

/** @brief panelCursor(hit.zone), except Option alone inside the selection shows the copy cursor,
 *         since Option+drag there copies the selected slice from either half (#3308). */
CursorKind panelCursor(const PanelHit& hit, const ModifierSnapshot& mods);

// ============================================================================
// Clip surface (ClipComponent-local space)
// ============================================================================

/** Clip geometry constants shared with ClipComponent (canonical here). */
namespace ClipMetrics {
constexpr int RESIZE_HANDLE_WIDTH = 6;
constexpr int HEADER_HEIGHT = 16;
/// Clips shorter than this drop the header and overlay the name on the body.
constexpr int COMPACT_CLIP_HEIGHT = 44;
constexpr int headerHeightFor(int clipHeight) {
    return clipHeight < COMPACT_CLIP_HEIGHT ? 0 : HEADER_HEIGHT;
}
constexpr int FADE_HANDLE_HIT_WIDTH = 14;
constexpr float VOLUME_HANDLE_SIZE = 8.0f;
constexpr float VOLUME_HANDLE_HIT_SIZE = 14.0f;
}  // namespace ClipMetrics

enum class ClipZone {
    FadeIn,     // fade-in handle (selected audio clips)
    FadeOut,    // fade-out handle (selected audio clips)
    Volume,     // volume handle on the line (selected audio clips, away from edges/fades)
    LowerHalf,  // lower body half, away from edges: time-selection band
    EdgeLeft,   // resize edge
    EdgeRight,  // resize edge
    Body,       // everything else
};

/** Result of a clip-space hit test: the winning zone plus the raw per-zone
 *  flags (a point can be on an edge AND a fade handle; the zone applies the
 *  priority order, the flags feed hover painting). */
struct ClipHit {
    ClipZone zone = ClipZone::Body;
    bool onLeftEdge = false;
    bool onRightEdge = false;
    bool onFadeIn = false;
    bool onFadeOut = false;
    bool onVolume = false;
    bool lowerHalf = false;
    ZoneMode zones = ZoneMode::Split;
};

/** Everything clipHit() needs, as plain data. The audio-only fields carry
 *  the *effective* fades (crossfade-aware, ClipComponent::computeEffectiveFades)
 *  and the clip's timeline length at the current tempo. */
struct ClipSnapshot {
    int left = 0;   ///< The clip's start in local x; negative when the component is cut (#3569)
    int width = 0;  ///< The whole clip's width, not the component's
    int height = 0;
    bool selected = false;
    bool isAudio = false;
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    double clipLengthSeconds = 0.0;
    float volumeGainLinear = 1.0f;  // jlimit(0,1, decibelsToGain(volumeDB))
    bool volumeLineShown = true;    // false under a shown gain envelope (#3064)
    bool mixHandles = true;         // false where an ARA plugin plays the clip raw (#1579)
    ZoneMode zones = ZoneMode::Split;
};

/** Zone + hover flags for a clip-local point. Priority: fade handles >
 *  volume handle > lower half > edges > body, with the historical gating
 *  (fades/volume only on selected audio clips; volume excludes edges and
 *  fades; lower half excludes edges). */
ClipHit clipHit(int x, int y, const ClipSnapshot& s);

/** Raw handle hit tests, ungated by selection (audio-only still applies).
 *  Gesture code that checks selection itself uses these; clipHit() applies
 *  the selected gate on top (#1721). */
bool clipFadeInHandleHit(int x, int y, const ClipSnapshot& s);
bool clipFadeOutHandleHit(int x, int y, const ClipSnapshot& s);

/** @brief The volume handle's drawn square: on the line at the clip's centre, kept inside the
 *         waveform area. Empty where the clip has no volume line to grab. Only the handle takes
 *         a volume drag, so a press near the top of the clip still moves it (#3340). */
juce::Rectangle<float> clipVolumeHandleBounds(const ClipSnapshot& s);

/** Cursor for a clip hit. Modifier tools take priority (Shift+Ctrl erase,
 *  Alt copy-drag, Cmd+Alt blade), then the zone table. `selected` gates the
 *  handle and grab cursors, though the Move tool grabs any clip; the resize
 *  edges show on any clip (#3869). */
CursorKind clipCursor(const ClipHit& hit, bool selected, const ModifierSnapshot& mods);

// ============================================================================
// App-side mapping
// ============================================================================

/** Map a CursorKind to a real cursor. Defined in ArrangementCursorMap.cpp
 *  (app target only — uses CursorManager, which tests don't link). */
juce::MouseCursor toJuceCursor(CursorKind kind);

}  // namespace magda::interaction
