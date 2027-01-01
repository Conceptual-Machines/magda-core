// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArrangementHitTester.hpp"

#include <algorithm>
#include <cmath>

namespace magda::interaction {

// ============================================================================
// Panel surface
// ============================================================================

namespace {

// TrackContentPanel::pixelToBeats — <= 0 zoom degrades to beat 0.
double pixelToBeats(int pixel, const PanelSnapshot& s) {
    if (s.pixelsPerBeat > 0)
        return (pixel + s.scrollX - s.leftPadding) / s.pixelsPerBeat;
    return 0.0;
}

// TrackContentPanel::beatsToPixel (HorizontalMapping::beatToBoundsX), clamped the same way.
int beatsToPixel(double beats, const PanelSnapshot& s) {
    constexpr double limit = (1 << 30) - 1;
    const double column = std::floor(beats * s.pixelsPerBeat + 0.5) + s.leftPadding - s.scrollX;
    return static_cast<int>(std::clamp(column, -limit, limit));
}

bool selectionIncludesLane(int laneIndex, const PanelSnapshot& s) {
    // SelectionState::includesTrack: empty set means all tracks.
    return s.selectedTracks == nullptr || s.selectedTracks->empty() ||
           s.selectedTracks->count(laneIndex) > 0;
}

// TrackContentPanel::isInSelectableArea — inside any lane rectangle.
bool inSelectableArea(int x, int y, const PanelSnapshot& s) {
    const auto containsPoint = [x, y](const auto& lane) { return lane.area.contains(x, y); };
    return std::ranges::any_of(s.lanes, containsPoint);
}

// TrackContentPanel::isOnSelectionEdge — near a selection boundary on a
// selected track. Left edge wins ties, matching the historical order.
bool onSelectionEdge(int x, int y, const PanelSnapshot& s, bool& isLeftEdge) {
    if (!s.selectionActive)
        return false;

    const int laneIndex = laneIndexAtY(y, s);
    if (laneIndex < 0 || !selectionIncludesLane(laneIndex, s))
        return false;

    const int startX = beatsToPixel(s.selStartBeats, s);
    const int endX = beatsToPixel(s.selEndBeats, s);

    if (std::abs(x - startX) <= SELECTION_EDGE_THRESHOLD) {
        isLeftEdge = true;
        return true;
    }
    if (std::abs(x - endX) <= SELECTION_EDGE_THRESHOLD) {
        isLeftEdge = false;
        return true;
    }
    return false;
}

// TrackContentPanel::isOnExistingSelection — inside the selection's beat
// range on a selected track.
bool onExistingSelection(int x, int y, const PanelSnapshot& s) {
    if (!s.selectionActive)
        return false;

    const double clickBeats = pixelToBeats(x, s);
    if (clickBeats < s.selStartBeats || clickBeats > s.selEndBeats)
        return false;

    const int laneIndex = laneIndexAtY(y, s);
    return laneIndex >= 0 && selectionIncludesLane(laneIndex, s);
}

}  // namespace

int laneIndexAtY(int y, const PanelSnapshot& s) {
    for (size_t i = 0; i < s.lanes.size(); ++i) {
        const auto& lane = s.lanes[i];
        if (y >= lane.hitTop && y < lane.hitTop + lane.hitHeight)
            return static_cast<int>(i);
    }
    return -1;  // not in any track's own band (or in an automation lane)
}

PanelHit panelHit(int x, int y, const PanelSnapshot& s) {
    PanelHit hit;
    hit.laneIndex = laneIndexAtY(y, s);
    // Upper half of a lane = clip/marquee zone, lower half (and everything
    // below the last hit band, e.g. automation lanes) = time-selection zone.
    hit.inUpperZone = hit.laneIndex >= 0 && s.zones != ZoneMode::Range &&
                      (s.zones == ZoneMode::Move ||
                       y < s.lanes[static_cast<size_t>(hit.laneIndex)].area.getCentreY());
    hit.selectable = inSelectableArea(x, y, s);
    hit.onSelectionEdge = onSelectionEdge(x, y, s, hit.selectionEdgeIsLeft);
    hit.insideSelection = onExistingSelection(x, y, s);

    // Selection edges win across the lane. A selection body wins over empty
    // space and the lower time-selection zone, while an upper-zone clip keeps
    // ownership so it can be dragged normally.
    // The Range tool only ever starts a new selection.
    const bool grabsSelection = s.zones != ZoneMode::Range;
    if (grabsSelection && hit.onSelectionEdge)
        hit.zone =
            hit.selectionEdgeIsLeft ? PanelZone::SelectionEdgeLeft : PanelZone::SelectionEdgeRight;
    else if (grabsSelection && hit.insideSelection && (!s.clipAtPoint || !hit.inUpperZone))
        hit.zone = PanelZone::SelectionBody;
    else if (s.clipAtPoint)
        hit.zone = PanelZone::OverClip;
    else if (!hit.selectable)
        hit.zone = PanelZone::None;
    else
        hit.zone = hit.inUpperZone ? PanelZone::EmptyLaneUpper : PanelZone::EmptyLaneLower;
    return hit;
}

PanelZone panelZone(int x, int y, const PanelSnapshot& s) {
    return panelHit(x, y, s).zone;
}

CursorKind panelCursor(PanelZone zone) {
    switch (zone) {
        case PanelZone::SelectionEdgeLeft:
        case PanelZone::SelectionEdgeRight:
            return CursorKind::LeftRightResize;
        case PanelZone::SelectionBody:
            return CursorKind::DraggingHand;
        case PanelZone::OverClip:
            return CursorKind::Normal;
        case PanelZone::EmptyLaneUpper:
            return CursorKind::Crosshair;
        case PanelZone::EmptyLaneLower:
            return CursorKind::IBeam;
        case PanelZone::None:
            break;
    }
    return CursorKind::Normal;
}

CursorKind panelCursor(const PanelHit& hit, const ModifierSnapshot& mods) {
    const bool optionAlone = mods.alt && !mods.shift && !mods.command && !mods.ctrl;
    if (optionAlone && hit.insideSelection && !hit.onSelectionEdge)
        return CursorKind::Copying;
    return panelCursor(hit.zone);
}

// ============================================================================
// Clip surface
// ============================================================================

namespace {

// ClipComponent's waveform area: extentBounds().reduced(2, headerHeight() + 2).
juce::Rectangle<int> waveformArea(const ClipSnapshot& s) {
    return juce::Rectangle<int>(s.left, 0, s.width, s.height)
        .reduced(2, ClipMetrics::headerHeightFor(s.height) + 2);
}

// ClipComponent::isOnFadeInHandle / isOnFadeOutHandle.
bool onFadeHandle(int x, int y, const ClipSnapshot& s, bool fadeIn) {
    if (!s.isAudio || !s.mixHandles)
        return false;

    const auto area = waveformArea(s);
    if (area.getWidth() <= 0)
        return false;

    // Handle zone is the top band of the waveform area.
    if (y < area.getY() || y > area.getY() + ClipMetrics::FADE_HANDLE_HIT_WIDTH)
        return false;

    const double pps = (s.clipLengthSeconds > 0.0)
                           ? static_cast<double>(area.getWidth()) / s.clipLengthSeconds
                           : 0.0;
    if (pps <= 0.0)
        return false;

    const double handleX =
        fadeIn ? area.getX() + s.fadeInSeconds * pps : area.getRight() - s.fadeOutSeconds * pps;
    return std::abs(x - handleX) <= ClipMetrics::FADE_HANDLE_HIT_WIDTH * 0.5;
}

bool onVolumeHandle(int x, int y, const ClipSnapshot& s) {
    const auto handle = clipVolumeHandleBounds(s);
    if (handle.isEmpty())
        return false;
    return handle
        .withSizeKeepingCentre(ClipMetrics::VOLUME_HANDLE_HIT_SIZE,
                               ClipMetrics::VOLUME_HANDLE_HIT_SIZE)
        .contains(static_cast<float>(x), static_cast<float>(y));
}

}  // namespace

bool clipFadeInHandleHit(int x, int y, const ClipSnapshot& s) {
    return onFadeHandle(x, y, s, true);
}

bool clipFadeOutHandleHit(int x, int y, const ClipSnapshot& s) {
    return onFadeHandle(x, y, s, false);
}

juce::Rectangle<float> clipVolumeHandleBounds(const ClipSnapshot& s) {
    if (!s.isAudio || !s.volumeLineShown || !s.mixHandles)
        return {};

    const auto area = waveformArea(s);
    constexpr float size = ClipMetrics::VOLUME_HANDLE_SIZE;
    if (area.getWidth() < size || area.getHeight() < size)
        return {};

    // The centre in int: a cut clip's edges are too far apart for float.
    const auto centreX = static_cast<float>(area.getX() + area.getWidth() / 2);
    const auto top0 = static_cast<float>(area.getY());
    const auto height = static_cast<float>(area.getHeight());
    const float gain = juce::jlimit(0.0f, 1.0f, s.volumeGainLinear);
    const float lineY = top0 + (1.0f - gain) * height;
    const float top = juce::jlimit(top0, top0 + height - size, lineY - size * 0.5f);
    return {centreX - size * 0.5f, top, size, size};
}

ClipHit clipHit(int x, int y, const ClipSnapshot& s) {
    ClipHit hit;
    hit.zones = s.zones;
    if (s.zones == ZoneMode::Range) {
        hit.lowerHalf = true;
        hit.zone = ClipZone::LowerHalf;
        return hit;
    }

    hit.onLeftEdge = x < s.left + ClipMetrics::RESIZE_HANDLE_WIDTH;
    hit.onRightEdge = x > s.left + s.width - ClipMetrics::RESIZE_HANDLE_WIDTH;

    const bool onEdge = hit.onLeftEdge || hit.onRightEdge;

    // Lower half (away from the resize edges) is the time-selection band.
    hit.lowerHalf = s.zones == ZoneMode::Split && y >= s.height / 2 && !onEdge;

    // Fade + volume handles exist only on selected audio clips; the volume
    // handle additionally yields to edges and fade handles.
    if (s.selected) {
        hit.onFadeIn = onFadeHandle(x, y, s, true);
        hit.onFadeOut = onFadeHandle(x, y, s, false);
        hit.onVolume = !hit.onFadeIn && !hit.onFadeOut && !onEdge && onVolumeHandle(x, y, s);
    }

    // Winning zone, in the historical cursor-priority order.
    if (hit.onFadeIn)
        hit.zone = ClipZone::FadeIn;
    else if (hit.onFadeOut)
        hit.zone = ClipZone::FadeOut;
    else if (hit.onVolume)
        hit.zone = ClipZone::Volume;
    else if (hit.lowerHalf)
        hit.zone = ClipZone::LowerHalf;
    else if (hit.onLeftEdge)
        hit.zone = ClipZone::EdgeLeft;
    else if (hit.onRightEdge)
        hit.zone = ClipZone::EdgeRight;
    else
        hit.zone = ClipZone::Body;
    return hit;
}

CursorKind clipCursor(const ClipHit& hit, bool selected, const ModifierSnapshot& mods) {
    // Modifier tools first (ClipComponent::updateCursor order).
    if (mods.shift && mods.ctrl)
        return CursorKind::Erase;
    // Alt+Shift = ghost-copy drag (link cursor).
    if (mods.alt && mods.shift)
        return CursorKind::GhostCopy;
    // Cmd+Alt = blade (scissors), Alt alone = copy-drag.
    if (mods.alt && !mods.shift)
        return mods.command ? CursorKind::Blade : CursorKind::Copying;

    if (selected && (hit.onFadeIn || hit.onFadeOut))
        return CursorKind::PointingHand;
    if (selected && hit.onVolume)
        return CursorKind::UpDownResize;

    // Lower half is a time-selection band regardless of selection state.
    if (hit.lowerHalf)
        return CursorKind::IBeam;

    // Cmd: a drag from here keeps what the clip lands on (#3664).
    if (mods.command && !mods.shift && !mods.ctrl)
        return CursorKind::Overlap;

    // A press on an edge selects and resizes in one drag, so selection doesn't gate it.
    if (hit.onLeftEdge || hit.onRightEdge)
        return mods.shift ? CursorKind::UpDownLeftRightResize : CursorKind::LeftRightResize;
    if (selected || hit.zones == ZoneMode::Move)
        return CursorKind::DraggingHand;  // grab-to-move zone (policy: #1718)
    return CursorKind::Normal;
}

}  // namespace magda::interaction
