// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <limits>
#include <memory>
#include <vector>

#include "AutomationLaneHeader.hpp"
#include "core/AutomationManager.hpp"
#include "core/TypeIds.hpp"

namespace magda {

class AutomationLaneComponent;

/**
 * @brief The arrangement's two bands of lanes that do not scroll with the tracks:
 *        the project's own (tempo) under the ruler, the master's above the master row.
 */
enum class PinnedBand { Project, Master };

/** @brief The band's visible lanes, in order. */
std::vector<AutomationLaneId> visiblePinnedLanes(PinnedBand band);

/**
 * @brief Total pixel height of a band. 0 when it has no visible lanes, which
 *        collapses it in MainView's layout.
 */
int pinnedBandHeight(PinnedBand band, double verticalZoom);

/** @brief The least a band needs to show one lane with its header and resize handle. */
int minPinnedBandHeight();

/**
 * @brief Fixed header column of a pinned band: paints each lane's header (name +
 *        value ticks) and hosts its snap / bypass / delete buttons, through the
 *        AutomationLaneHeader helpers TrackHeadersPanel uses.
 */
class PinnedAutomationHeaderPanel : public juce::Component, public AutomationManagerListener {
  public:
    explicit PinnedAutomationHeaderPanel(PinnedBand band);
    ~PinnedAutomationHeaderPanel() override;

    void setVerticalZoom(double zoom);
    /// The room the layout gave the band: a taller lane is drawn to fit it.
    void setHeightLimit(int height);

    void paint(juce::Graphics& g) override;
    void resized() override;

    // A lane's edge resizes it from here as it does over the curve.
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

    // AutomationManagerListener
    void automationLanesChanged() override;
    void automationLanePropertyChanged(AutomationLaneId laneId) override;

  private:
    void rebuildButtons();
    void layoutButtons();
    /// The lane whose resize edge is at y, and how tall it is drawn.
    struct LaneEdge {
        AutomationLaneId laneId = INVALID_AUTOMATION_LANE_ID;
        int height = 0;
    };
    LaneEdge laneEdgeAt(int y) const;

    AutomationLaneId resizingLane_ = INVALID_AUTOMATION_LANE_ID;
    int resizeStartScreenY_ = 0;
    int resizeStartHeight_ = 0;

    PinnedBand band_;
    std::vector<std::unique_ptr<AutoLaneHeaderButtons>> buttons_;
    double verticalZoom_ = 1.0;
    int heightLimit_ = std::numeric_limits<int>::max();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PinnedAutomationHeaderPanel)
};

/**
 * @brief Content of a pinned band: an AutomationLaneComponent per lane, stacked
 *        vertically, as wide as the view and scrolled with the arrangement.
 */
class PinnedAutomationContentPanel : public juce::Component, public AutomationManagerListener {
  public:
    explicit PinnedAutomationContentPanel(PinnedBand band);
    ~PinnedAutomationContentPanel() override;

    void setPixelsPerBeat(double pixelsPerBeat);
    void setTempoBPM(double bpm);
    void setVerticalZoom(double zoom);
    /// The room the layout gave the band: a taller lane is drawn to fit it.
    void setHeightLimit(int height);
    void setTimelineWidth(int widthPx);
    void setScrollX(double scrollX);

    // Fired when the band's total height changes (lane added/removed/resized)
    // so MainView can re-run its arrangement layout.
    std::function<void()> onBandHeightChanged;

    // Beat-grid snapping, wired from MainView so these lanes snap their edits
    // to the grid like per-track lanes do.
    std::function<double(double)> snapBeatToGrid;
    std::function<double(double atBeat)> getGridSpacingBeats;

    void resized() override;

    // AutomationManagerListener
    void automationLanesChanged() override;
    void automationLanePropertyChanged(AutomationLaneId laneId) override;

  private:
    void rebuildLanes();
    void layoutLanes();
    void reportHeight();

    struct LaneEntry {
        AutomationLaneId laneId = INVALID_AUTOMATION_LANE_ID;
        std::unique_ptr<AutomationLaneComponent> component;
    };
    PinnedBand band_;
    std::vector<LaneEntry> lanes_;

    double pixelsPerBeat_ = 100.0;
    double tempoBPM_ = 120.0;
    double verticalZoom_ = 1.0;
    int heightLimit_ = std::numeric_limits<int>::max();
    int reportedHeight_;
    int timelineWidth_ = 0;
    double scrollX_ = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PinnedAutomationContentPanel)
};

}  // namespace magda
