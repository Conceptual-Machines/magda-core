// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <vector>

#include "core/AutomationInfo.hpp"
#include "core/AutomationManager.hpp"
#include "core/AutomationTypes.hpp"
#include "core/SelectionManager.hpp"
#include "ui/components/common/curve/CurveEditorBase.hpp"

namespace magda {

/**
 * @brief Curve editing surface for automation data
 *
 * Renders automation curves (linear, bezier, step) and manages
 * point components. Supports drawing tools: Select, Pencil, Line.
 * Double-click to add point, Delete to remove.
 *
 * Extends CurveEditorBase with automation-specific functionality:
 * - Beat-based X coordinate
 * - Integration with AutomationManager for data persistence
 * - SelectionManager integration for multi-point selection
 */
class AutomationCurveEditor : public CurveEditorBase,
                              public AutomationManagerListener,
                              public SelectionManagerListener {
  public:
    explicit AutomationCurveEditor(AutomationLaneId laneId);
    ~AutomationCurveEditor() override;

    // Component
    void mouseDown(const juce::MouseEvent& e) override;
    juce::String getTooltip() override;
    juce::String pointTooltip() const override;
    void mouseUp(const juce::MouseEvent& e) override;
    void paintOverChildren(juce::Graphics& g) override;

    // AutomationManagerListener
    void automationLanesChanged() override;
    void automationLanePropertyChanged(AutomationLaneId laneId) override;
    void automationPointsChanged(AutomationLaneId laneId) override;
    // Clip-mode editors: point edits inside a clip notify clips-changed,
    // not points-changed.
    void automationClipsChanged(AutomationLaneId laneId) override;
    void automationPointDragPreview(AutomationLaneId laneId, AutomationPointId pointId,
                                    double previewTime, double previewValue) override;

    // SelectionManagerListener
    void selectionTypeChanged(SelectionType newType) override;
    void automationPointSelectionChanged(const AutomationPointSelection& selection) override;

    /** @brief Select every point from @p startBeat to @p endBeat, or the lane if there are none. */
    void selectPointsInRange(double startBeat, double endBeat);

    /** @brief Draw the lasso over the full height from @p startBeat to @p endBeat. */
    void showRangeLasso(double startBeat, double endBeat);
    void hideRangeLasso();

    // Syncs the curve colour with lane state (purple when active, grey when
    // explicitly disabled). Called from listener callbacks — no polling.
    void refreshCurveColour();

    // Configuration
    void setLaneId(AutomationLaneId laneId);
    AutomationLaneId getLaneId() const {
        return laneId_;
    }

    // Draw mode using automation-specific type (delegates to base)
    void setDrawMode(AutomationDrawMode mode);
    AutomationDrawMode getAutomationDrawMode() const;

    // Coordinate conversion
    void setPixelsPerBeat(double ppb);
    void setTempoBPM(double bpm) {
        tempoBPM_ = bpm;
    }

    // Horizontal inset (pixels) between the component edges and the beat
    // range, so edge points (the clip's first/last beat) render fully inside
    // the component instead of being cut in half. Zero for timeline lanes,
    // which must stay pixel-aligned with the arrangement grid.
    void setEdgeInsetPx(int px) {
        if (edgeInsetPx_ == px)
            return;
        edgeInsetPx_ = px;
        updatePointPositions();
        repaint();
    }

    /** @brief Scroll the view by @p px whole pixels, for a lane that follows the arrangement. */
    void setViewScrollPx(double px) {
        if (viewScrollPx_ == px)
            return;
        viewScrollPx_ = px;
        updatePointPositions();
        repaint();
    }

    // Vertical markers on the clip's start/end (loop-cycle end when looped).
    // Enabled by the bottom-panel clip editor; timeline lanes show clip
    // bounds as the clip component itself, so they keep this off.
    void setShowClipBorders(bool show) {
        if (showClipBorders_ == show)
            return;
        showClipBorders_ = show;
        repaint();
    }

    // Vertical beat gridlines at getGridSpacingBeats' resolution. Enabled by
    // the bottom-panel clip editor; timeline lanes sit over the
    // arrangement's own grid.
    void setShowBeatGrid(bool show) {
        if (showBeatGrid_ == show)
            return;
        showBeatGrid_ = show;
        repaint();
    }

    // Playback position in editor x-domain beats; < 0 hides it. Drawn as a
    // dot riding the curve at the playing value. Driven by the bottom-panel
    // clip editor (timeline lanes sit under the arrangement's global
    // playhead already).
    void setPlayheadBeat(double editorBeat) {
        if (playheadBeat_ == editorBeat)
            return;
        playheadBeat_ = editorBeat;
        repaint();
    }

    // CurveEditorBase coordinate interface
    double getPixelsPerX() const override {
        return pixelsPerBeat_;
    }
    double pixelToX(int px) const override;
    int xToPixel(double x) const override;
    double xToPixelF(double x) const override;

    // Snapping (uses base class snapXToGrid)
    std::function<double(double)> snapBeatToGrid;
    std::function<double(double atBeat)> getGridSpacingBeats;  // Length of the grid cell at atBeat
    // Optional value-snap override (the clip editor's Y grid); when unset,
    // Y snap falls back to the lane's parameter-natural ticks (snapValue).
    std::function<double(double)> snapValueToGrid;

    // Optional background painter drawn beneath the grid and curve — the
    // bottom-panel clip editor uses it for the track's MIDI/audio ghost.
    std::function<void(juce::Graphics&)> paintUnderlay;

    // Clip mode (for clip-based automation)
    void setClipId(AutomationClipId clipId) {
        if (clipId_ == clipId)
            return;
        clipId_ = clipId;
        // The points cache was built for the previous source (lane or other
        // clip) — typically in the constructor, before setClipId ran.
        pointsCacheDirty_ = true;
        rebuildPointComponents();
        repaint();
    }
    AutomationClipId getClipId() const {
        return clipId_;
    }
    void setClipOffset(double offset) {
        if (clipOffset_ == offset)
            return;
        clipOffset_ = offset;
        // Cached editor-space positions bake the offset in.
        pointsCacheDirty_ = true;
        rebuildPointComponents();
        repaint();
    }

    // CurveEditorBase data access
    const std::vector<CurvePoint>& getPoints() const override;
    juce::String formatValueLabel(double y) const override;

  protected:
    // CurveEditorBase data mutation callbacks
    void onSelectedPointsMoved(
        const std::map<uint32_t, std::pair<double, double>>& finalPositions) override;
    void onPointAdded(double x, double y, CurveType curveType) override;
    void onPointMoved(uint32_t pointId, double newX, double newY) override;
    void onPointDragPreview(uint32_t pointId, double newX, double newY) override;
    void onPointDeleted(uint32_t pointId) override;
    void onPointSelected(uint32_t pointId) override;
    void onPointsSelected(const std::vector<uint32_t>& pointIds) override;
    void onTensionChanged(uint32_t pointId, double tension) override;
    void onHandlesChanged(uint32_t pointId, const CurveHandleData& inHandle,
                          const CurveHandleData& outHandle) override;
    void onSegmentShaperChanged(uint32_t leftPointId, const CurveHandleData& leftInHandle,
                                const CurveHandleData& leftOutHandle, uint32_t rightPointId,
                                const CurveHandleData& rightInHandle,
                                const CurveHandleData& rightOutHandle, bool isPreview) override;

    void onPointCurveTypeChanged(uint32_t pointId, CurveType newType) override;
    void onDeleteSelectedPoints(const std::set<uint32_t>& pointIds) override;
    void onStepStamped(double gridStart, double gridEnd, double y, uint32_t prevPointId,
                       double prevValue) override;
    void paintGrid(juce::Graphics& g) override;
    // With an edge inset, the base's hold-line extension to the component
    // edges would overhang the clip borders into the pads — clip it out.
    void paintCurve(juce::Graphics& g) override;
    void syncSelectionState() override;
    void rebuildPointComponents() final;

  private:
    AutomationLaneId laneId_;
    AutomationClipId clipId_ = INVALID_AUTOMATION_CLIP_ID;
    double clipOffset_ = 0.0;
    double pixelsPerBeat_ = 10.0;
    double tempoBPM_ = 120.0;
    int edgeInsetPx_ = 0;
    double viewScrollPx_ = 0.0;
    bool showClipBorders_ = false;
    bool showBeatGrid_ = false;
    double playheadBeat_ = -1.0;

    // Cached curve points (converted from AutomationPoints)
    mutable std::vector<CurvePoint> cachedPoints_;
    mutable bool pointsCacheDirty_ = true;
    // Note: right-click pending is tracked via CurveEditorBase::isRightClickPending_

    void updatePointsCache() const;
    // Shown on right-click anywhere in the curve body, or forwarded from a
    // CurvePointComponent right-click so the menu isn't swallowed by points.
    void showContextMenu();
    void paintOverrideOverlay(juce::Graphics& g);
    void paintClipBorders(juce::Graphics& g);

    // Right-click a point to type its value inline (real units).
    uint32_t pointIdAt(int x, int y) const;
    void showPointValueEditor(uint32_t pointId);
    void commitPointValueEdit();
    void hidePointValueEditor();
    std::unique_ptr<juce::TextEditor> valueEditor_;
    uint32_t valueEditPointId_ = INVALID_CURVE_POINT_ID;

    // Quantize a normalized value to the parameter's natural grid when
    // the lane's snapValue flag is enabled.
    double applyValueSnap(double normalized) const;

    // Convert between AutomationCurveType and CurveType
    static CurveType toCurveType(AutomationCurveType type);
    static AutomationCurveType toAutomationCurveType(CurveType type);
};

}  // namespace magda
