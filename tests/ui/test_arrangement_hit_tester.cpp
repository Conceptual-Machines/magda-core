// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests for the arrangement pointer hit tester (#1718, #1719): the pure zone
// model shared by the cursor chooser and (eventually) mouseDown dispatch.
// Everything here runs headless on plain-data snapshots.

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/interaction/ArrangementHitTester.hpp"

using namespace magda::interaction;

namespace {

// A panel with two 100px-tall lanes (hit band == lane area, no automation
// lanes), 800px wide, 1px-per-beat zoom, no left padding: beat == pixel.
PanelSnapshot makePanel() {
    PanelSnapshot s;
    s.pixelsPerBeat = 1.0;
    s.leftPadding = 0;
    s.lanes.push_back({0, 100, juce::Rectangle<int>(0, 0, 800, 100)});
    s.lanes.push_back({100, 100, juce::Rectangle<int>(0, 100, 800, 100)});
    return s;
}

PanelSnapshot makePanelWithSelection(double startBeats, double endBeats,
                                     const std::set<int>* tracks = nullptr) {
    auto s = makePanel();
    s.selectionActive = true;
    s.selStartBeats = startBeats;
    s.selEndBeats = endBeats;
    s.selectedTracks = tracks;
    return s;
}

// A 200x60 clip; waveform area is x:[2,198), y:[18,42) (header 16 + 2px
// inset). 2s long => 98 px/s. Selected audio unless overridden.
ClipSnapshot makeAudioClip() {
    ClipSnapshot s;
    s.width = 200;
    s.height = 60;
    s.selected = true;
    s.isAudio = true;
    s.clipLengthSeconds = 2.0;
    s.fadeInSeconds = 0.5;     // handle at x = 2 + 0.5 * 98 = 51
    s.fadeOutSeconds = 0.0;    // handle at x = 198
    s.volumeGainLinear = 0.5;  // line at y = 18 + 0.5 * 24 = 30, handle centred at x = 100
    return s;
}

constexpr ModifierSnapshot NO_MODS{};
constexpr ModifierSnapshot SHIFT{true, false, false, false};

}  // namespace

// ============================================================================
// Panel surface
// ============================================================================

TEST_CASE("Panel: empty lane zones split at the lane midline", "[hit-tester]") {
    const auto s = makePanel();

    REQUIRE(panelZone(400, 20, s) == PanelZone::EmptyLaneUpper);
    REQUIRE(panelZone(400, 80, s) == PanelZone::EmptyLaneLower);
    // Second lane has its own midline.
    REQUIRE(panelZone(400, 120, s) == PanelZone::EmptyLaneUpper);
    REQUIRE(panelZone(400, 180, s) == PanelZone::EmptyLaneLower);

    // The hover cursor is modifier-independent: the pen (NoteDraw) only shows
    // once a Shift-draw actually begins, so Shift stays free for Shift+wheel
    // horizontal scroll instead of flashing the pen on hover.
    REQUIRE(panelCursor(PanelZone::EmptyLaneUpper) == CursorKind::Crosshair);
    REQUIRE(panelCursor(PanelZone::EmptyLaneLower) == CursorKind::IBeam);
}

TEST_CASE("Panel: outside every lane is None / Normal", "[hit-tester]") {
    const auto s = makePanel();
    REQUIRE(panelZone(400, 250, s) == PanelZone::None);
    REQUIRE(panelCursor(PanelZone::None) == CursorKind::Normal);
}

TEST_CASE("Panel: a clip owns its point when no selection is active", "[hit-tester]") {
    auto s = makePanel();
    s.clipAtPoint = true;
    REQUIRE(panelZone(400, 20, s) == PanelZone::OverClip);
    REQUIRE(panelCursor(PanelZone::OverClip) == CursorKind::Normal);
}

TEST_CASE("Panel: an upper-zone clip remains draggable through a selection", "[hit-tester]") {
    auto s = makePanelWithSelection(100.0, 300.0);
    s.clipAtPoint = true;

    REQUIRE(panelZone(200, 20, s) == PanelZone::OverClip);
    REQUIRE(panelZone(200, 80, s) == PanelZone::SelectionBody);
    REQUIRE(panelCursor(PanelZone::OverClip) == CursorKind::Normal);
    REQUIRE(panelCursor(PanelZone::SelectionBody) == CursorKind::DraggingHand);
}

TEST_CASE("Panel: Option inside a selection shows the copy cursor from either half",
          "[hit-tester]") {
    auto s = makePanelWithSelection(100.0, 300.0);
    s.clipAtPoint = true;
    ModifierSnapshot option;
    option.alt = true;
    ModifierSnapshot ghostCopy = option;
    ghostCopy.shift = true;

    REQUIRE(panelCursor(panelHit(200, 20, s), option) == CursorKind::Copying);
    REQUIRE(panelCursor(panelHit(200, 80, s), option) == CursorKind::Copying);
    REQUIRE(panelCursor(panelHit(200, 80, s), {}) == CursorKind::DraggingHand);
    REQUIRE(panelCursor(panelHit(200, 80, s), ghostCopy) == CursorKind::DraggingHand);
    REQUIRE(panelCursor(panelHit(100, 80, s), option) == CursorKind::LeftRightResize);
}

TEST_CASE("Panel: selection edges win within the threshold, left first", "[hit-tester]") {
    const auto s = makePanelWithSelection(100.0, 300.0);

    REQUIRE(panelZone(100, 20, s) == PanelZone::SelectionEdgeLeft);
    REQUIRE(panelZone(100 + SELECTION_EDGE_THRESHOLD, 20, s) == PanelZone::SelectionEdgeLeft);
    REQUIRE(panelZone(300 - SELECTION_EDGE_THRESHOLD, 20, s) == PanelZone::SelectionEdgeRight);
    REQUIRE(panelZone(300 + SELECTION_EDGE_THRESHOLD, 20, s) == PanelZone::SelectionEdgeRight);
    // One past the threshold: interior is body, exterior falls through.
    REQUIRE(panelZone(100 + SELECTION_EDGE_THRESHOLD + 1, 20, s) == PanelZone::SelectionBody);
    REQUIRE(panelZone(300 + SELECTION_EDGE_THRESHOLD + 1, 20, s) == PanelZone::EmptyLaneUpper);

    // A degenerate selection: both boundaries within threshold of x - the
    // left edge is checked first (historical isOnSelectionEdge order).
    const auto tiny = makePanelWithSelection(100.0, 104.0);
    REQUIRE(panelZone(102, 20, tiny) == PanelZone::SelectionEdgeLeft);

    REQUIRE(panelCursor(PanelZone::SelectionEdgeLeft) == CursorKind::LeftRightResize);
    REQUIRE(panelCursor(PanelZone::SelectionEdgeRight) == CursorKind::LeftRightResize);
}

TEST_CASE("Panel: per-track selections only hit their tracks", "[hit-tester]") {
    const std::set<int> secondLaneOnly{1};
    const auto s = makePanelWithSelection(100.0, 300.0, &secondLaneOnly);

    // Lane 0 is not part of the selection: falls through to lane zones.
    REQUIRE(panelZone(200, 20, s) == PanelZone::EmptyLaneUpper);
    REQUIRE(panelZone(100, 20, s) == PanelZone::EmptyLaneUpper);
    // Lane 1 is.
    REQUIRE(panelZone(200, 120, s) == PanelZone::SelectionBody);
    REQUIRE(panelZone(100, 120, s) == PanelZone::SelectionEdgeLeft);

    // Empty track set = all tracks (SelectionState::includesTrack semantics).
    const std::set<int> empty;
    const auto all = makePanelWithSelection(100.0, 300.0, &empty);
    REQUIRE(panelZone(200, 20, all) == PanelZone::SelectionBody);
}

TEST_CASE("Panel: panelHit exposes the raw facts gesture code branches on", "[hit-tester]") {
    const auto s = makePanelWithSelection(100.0, 300.0);

    // A point just inside the left boundary is BOTH on the edge (zone) and
    // inside the selection rectangle - gesture code needs the raw fact, the
    // cursor needs the priority. The old duplicated predicates kept these
    // subtly different; panelHit carries both.
    const auto nearEdgeInside = panelHit(103, 20, s);
    REQUIRE(nearEdgeInside.zone == PanelZone::SelectionEdgeLeft);
    REQUIRE(nearEdgeInside.onSelectionEdge);
    REQUIRE(nearEdgeInside.selectionEdgeIsLeft);
    REQUIRE(nearEdgeInside.insideSelection);

    // Just outside the boundary: edge zone, but NOT inside the rectangle.
    const auto nearEdgeOutside = panelHit(97, 20, s);
    REQUIRE(nearEdgeOutside.zone == PanelZone::SelectionEdgeLeft);
    REQUIRE_FALSE(nearEdgeOutside.insideSelection);

    const auto body = panelHit(200, 20, s);
    REQUIRE(body.laneIndex == 0);
    REQUIRE(body.inUpperZone);
    REQUIRE(body.selectable);
    REQUIRE_FALSE(body.onSelectionEdge);
    REQUIRE(body.insideSelection);

    const auto lowerLane1 = panelHit(400, 180, makePanel());
    REQUIRE(lowerLane1.laneIndex == 1);
    REQUIRE_FALSE(lowerLane1.inUpperZone);

    const auto outside = panelHit(400, 250, makePanel());
    REQUIRE(outside.laneIndex == -1);
    REQUIRE_FALSE(outside.selectable);
}

TEST_CASE("Panel: a scrolled panel hits the selection where it is drawn", "[hit-tester]") {
    auto s = makePanelWithSelection(1100.0, 1300.0);
    s.scrollX = 1000.0;

    REQUIRE(panelZone(200, 20, s) == PanelZone::SelectionBody);
    REQUIRE(panelZone(103, 20, s) == PanelZone::SelectionEdgeLeft);
    REQUIRE(panelZone(500, 20, s) == PanelZone::EmptyLaneUpper);
}

TEST_CASE("Panel: selection needs a lane hit band, automation gaps miss", "[hit-tester]") {
    // Lane hit band is the track's own height only; y below it (e.g. an
    // automation lane) must not report the selection.
    PanelSnapshot s;
    s.pixelsPerBeat = 1.0;
    s.leftPadding = 0;
    // 60px hit band inside a 100px lane area (40px of automation below).
    s.lanes.push_back({0, 60, juce::Rectangle<int>(0, 0, 800, 100)});
    s.selectionActive = true;
    s.selStartBeats = 100.0;
    s.selEndBeats = 300.0;

    REQUIRE(panelZone(200, 30, s) == PanelZone::SelectionBody);
    REQUIRE(laneIndexAtY(80, s) == -1);
    REQUIRE(panelZone(200, 80, s) != PanelZone::SelectionBody);
}

// ============================================================================
// Clip surface
// ============================================================================

TEST_CASE("Clip: resize edges and the lower-half band", "[hit-tester]") {
    const auto s = makeAudioClip();

    REQUIRE(clipHit(3, 10, s).zone == ClipZone::EdgeLeft);
    REQUIRE(clipHit(197, 10, s).zone == ClipZone::EdgeRight);

    // Lower half away from the edges is the time-selection band...
    const auto lower = clipHit(100, 45, s);
    REQUIRE(lower.zone == ClipZone::LowerHalf);
    REQUIRE(lower.lowerHalf);
    // ...but the edges keep priority over it.
    const auto lowerEdge = clipHit(3, 45, s);
    REQUIRE_FALSE(lowerEdge.lowerHalf);
    REQUIRE(lowerEdge.zone == ClipZone::EdgeLeft);

    // Edge cursors: resize, stretch with Shift, whether or not the clip is selected (#3869).
    REQUIRE(clipCursor(lowerEdge, true, NO_MODS) == CursorKind::LeftRightResize);
    REQUIRE(clipCursor(lowerEdge, true, SHIFT) == CursorKind::UpDownLeftRightResize);
    REQUIRE(clipCursor(lowerEdge, false, NO_MODS) == CursorKind::LeftRightResize);
    REQUIRE(clipCursor(lowerEdge, false, SHIFT) == CursorKind::UpDownLeftRightResize);
    // The lower band is an I-beam regardless of selection.
    REQUIRE(clipCursor(lower, true, NO_MODS) == CursorKind::IBeam);
    REQUIRE(clipCursor(lower, false, NO_MODS) == CursorKind::IBeam);
}

TEST_CASE("Clip: a cut clip hits where its edges really are", "[hit-tester]") {
    // The component covers only the view; the clip runs 1e9 px past it both ways (#3569).
    auto s = makeAudioClip();
    s.left = -1000000000;
    s.width = 2000000000;
    s.fadeInSeconds = 0.0;

    REQUIRE(clipHit(3, 10, s).zone == ClipZone::Body);
    REQUIRE(clipHit(s.left + 3, 10, s).zone == ClipZone::EdgeLeft);
    REQUIRE(clipHit(s.left + s.width - 3, 10, s).zone == ClipZone::EdgeRight);
    // The volume handle sits at the clip's centre, which is x = 0 here.
    REQUIRE(clipHit(0, 30, s).zone == ClipZone::Volume);
}

TEST_CASE("Clip: body is grab-when-selected, inert otherwise", "[hit-tester]") {
    const auto s = makeAudioClip();
    const auto body = clipHit(100, 10, s);
    REQUIRE(body.zone == ClipZone::Body);

    REQUIRE(clipCursor(body, true, NO_MODS) == CursorKind::DraggingHand);
    REQUIRE(clipCursor(body, false, NO_MODS) == CursorKind::Normal);
}

TEST_CASE("Clip: fade handles exist on selected audio clips only", "[hit-tester]") {
    auto s = makeAudioClip();

    // Fade-in handle at x=51, in the top band of the waveform area.
    const auto onHandle = clipHit(51, 20, s);
    REQUIRE(onHandle.zone == ClipZone::FadeIn);
    REQUIRE(clipCursor(onHandle, true, NO_MODS) == CursorKind::PointingHand);

    // Fade-out handle at the waveform right edge; it also overlaps the
    // resize edge - the fade handle wins (historical cursor priority).
    const auto onFadeOut = clipHit(197, 20, s);
    REQUIRE(onFadeOut.onFadeOut);
    REQUIRE(onFadeOut.onRightEdge);
    REQUIRE(onFadeOut.zone == ClipZone::FadeOut);

    // Below the top band, or away from the handle: no fade zone.
    REQUIRE_FALSE(clipHit(51, 40, s).onFadeIn);
    REQUIRE_FALSE(clipHit(100, 20, s).onFadeIn);

    // Unselected or MIDI clips have no fade handles.
    s.selected = false;
    REQUIRE_FALSE(clipHit(51, 20, s).onFadeIn);
    s.selected = true;
    s.isAudio = false;
    REQUIRE_FALSE(clipHit(51, 20, s).onFadeIn);
}

TEST_CASE("Clip: only the handle on the volume line takes a volume drag", "[hit-tester]") {
    auto s = makeAudioClip();

    REQUIRE(clipVolumeHandleBounds(s) == juce::Rectangle<float>(96.0f, 26.0f, 8.0f, 8.0f));
    const auto onHandle = clipHit(100, 30, s);
    REQUIRE(onHandle.zone == ClipZone::Volume);
    REQUIRE(clipCursor(onHandle, true, NO_MODS) == CursorKind::UpDownResize);
    // The hit square reaches 3px past the drawn one.
    REQUIRE(clipHit(106, 36, s).onVolume);
    REQUIRE_FALSE(clipHit(108, 30, s).onVolume);

    // The rest of the line is not a target (#3340).
    REQUIRE_FALSE(clipHit(150, 30, s).onVolume);

    // At 0 dB the handle stays inside the waveform area, below the header, and
    // the top of the body away from it moves the clip.
    s.volumeGainLinear = 1.0f;
    REQUIRE(clipVolumeHandleBounds(s).getY() == 18.0f);
    REQUIRE(clipHit(100, 20, s).zone == ClipZone::Volume);
    REQUIRE(clipHit(150, 18, s).zone == ClipZone::Body);
    REQUIRE(clipHit(100, 12, s).zone == ClipZone::Body);

    // At silence it sits on the bottom edge and wins over the lower-half band.
    s.volumeGainLinear = 0.0f;
    REQUIRE(clipVolumeHandleBounds(s).getBottom() == 42.0f);
    REQUIRE(clipHit(100, 40, s).zone == ClipZone::Volume);

    // Unselected clips and clips under a shown gain envelope have no handle.
    s.selected = false;
    REQUIRE_FALSE(clipHit(100, 40, s).onVolume);
    s.selected = true;
    s.volumeLineShown = false;
    REQUIRE(clipVolumeHandleBounds(s).isEmpty());
}

TEST_CASE("Clip: volume handle yields to edges and fade handles", "[hit-tester]") {
    auto s = makeAudioClip();

    // A fade-in handle at the clip's centre wins over the volume handle.
    s.fadeInSeconds = 1.0;  // x = 2 + 98 = 100
    const auto onBoth = clipHit(100, 30, s);
    REQUIRE(onBoth.onFadeIn);
    REQUIRE_FALSE(onBoth.onVolume);

    // On a narrow clip the handle's hit square reaches the resize edges, which win
    // (y=35 is below the fade band).
    s.fadeInSeconds = 0.0;
    s.width = 20;
    REQUIRE(clipHit(10, 35, s).onVolume);
    const auto onEdge = clipHit(4, 35, s);
    REQUIRE(onEdge.onLeftEdge);
    REQUIRE_FALSE(onEdge.onFadeIn);
    REQUIRE_FALSE(onEdge.onVolume);
}

TEST_CASE("Clip: raw handle hits ignore selection but respect audio", "[hit-tester]") {
    auto s = makeAudioClip();
    s.selected = false;

    // Gesture code gates on selection itself, so the raw predicates hit
    // even on unselected clips (unlike clipHit's gated flags)...
    REQUIRE(clipFadeInHandleHit(51, 20, s));
    REQUIRE(clipFadeOutHandleHit(197, 20, s));
    REQUIRE_FALSE(clipVolumeHandleBounds(s).isEmpty());
    REQUIRE_FALSE(clipHit(51, 20, s).onFadeIn);

    // ...but never on MIDI clips.
    s.isAudio = false;
    REQUIRE_FALSE(clipFadeInHandleHit(51, 20, s));
    REQUIRE(clipVolumeHandleBounds(s).isEmpty());
}

TEST_CASE("Clip: modifier tools override every zone", "[hit-tester]") {
    const auto s = makeAudioClip();
    const auto body = clipHit(100, 10, s);

    constexpr ModifierSnapshot ERASE{true, true, false, false};  // Shift+Ctrl
    constexpr ModifierSnapshot COPY{false, false, true, false};  // Alt
    constexpr ModifierSnapshot BLADE{false, false, true, true};  // Cmd+Alt
    constexpr ModifierSnapshot SHIFT_ALT{true, false, true, false};

    REQUIRE(clipCursor(body, true, ERASE) == CursorKind::Erase);
    REQUIRE(clipCursor(body, false, ERASE) == CursorKind::Erase);
    REQUIRE(clipCursor(body, true, COPY) == CursorKind::Copying);
    REQUIRE(clipCursor(body, true, BLADE) == CursorKind::Blade);
    // Shift+Alt = ghost-copy drag (link cursor).
    REQUIRE(clipCursor(body, true, SHIFT_ALT) == CursorKind::GhostCopy);
    REQUIRE(clipCursor(body, false, SHIFT_ALT) == CursorKind::GhostCopy);

    // Tools also override the handles.
    const auto onHandle = clipHit(51, 20, s);
    REQUIRE(clipCursor(onHandle, true, ERASE) == CursorKind::Erase);
}

TEST_CASE("Clip: Cmd shows the overlap cursor before the press (#3664)", "[hit-tester]") {
    const auto s = makeAudioClip();
    constexpr ModifierSnapshot CMD{false, false, false, true};

    REQUIRE(clipCursor(clipHit(100, 10, s), true, CMD) == CursorKind::Overlap);
    REQUIRE(clipCursor(clipHit(100, 10, s), false, CMD) == CursorKind::Overlap);
    REQUIRE(clipCursor(clipHit(3, 10, s), true, CMD) == CursorKind::Overlap);
    // The lower band stays a time selection.
    REQUIRE(clipCursor(clipHit(100, 45, s), true, CMD) == CursorKind::IBeam);
}

// ============================================================================
// Move and Range tools (#3869)
// ============================================================================

TEST_CASE("Move tool: a whole lane and a whole clip act as the upper half", "[hit-tester][3869]") {
    auto panel = makePanelWithSelection(100.0, 300.0);
    panel.zones = ZoneMode::Move;
    CHECK(panelZone(400, 80, panel) == PanelZone::EmptyLaneUpper);
    CHECK(panelHit(400, 80, panel).inUpperZone);
    // Over a clip in the selection, the clip keeps the press.
    panel.clipAtPoint = true;
    CHECK(panelZone(200, 80, panel) == PanelZone::OverClip);

    auto clip = makeAudioClip();
    clip.zones = ZoneMode::Move;
    clip.selected = false;
    const auto body = clipHit(60, 55, clip);
    CHECK(body.zone == ClipZone::Body);
    CHECK(clipCursor(body, false, NO_MODS) == CursorKind::DraggingHand);
    CHECK(clipHit(1, 55, clip).zone == ClipZone::EdgeLeft);
    CHECK(clipCursor(clipHit(1, 55, clip), false, NO_MODS) == CursorKind::LeftRightResize);
}

TEST_CASE("Range tool: every point of a lane and a clip selects time", "[hit-tester][3869]") {
    auto panel = makePanelWithSelection(100.0, 300.0);
    panel.zones = ZoneMode::Range;
    for (const int x : {100, 200, 300, 400})
        for (const int y : {20, 80}) {
            CHECK(panelZone(x, y, panel) == PanelZone::EmptyLaneLower);
            CHECK_FALSE(panelHit(x, y, panel).inUpperZone);
        }
    CHECK(panelZone(400, 250, panel) == PanelZone::None);
    // Still reported, for the selection's menu.
    CHECK(panelHit(200, 20, panel).insideSelection);

    auto clip = makeAudioClip();
    clip.zones = ZoneMode::Range;
    // Body, both edges, the fade-in handle and the volume handle.
    for (const auto point : {juce::Point<int>(60, 5), {1, 30}, {199, 30}, {51, 20}, {100, 30}}) {
        const auto hit = clipHit(point.x, point.y, clip);
        CHECK(hit.zone == ClipZone::LowerHalf);
        CHECK(clipCursor(hit, true, NO_MODS) == CursorKind::IBeam);
    }
}
