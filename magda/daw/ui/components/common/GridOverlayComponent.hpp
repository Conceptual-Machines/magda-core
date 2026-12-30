// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "../../../utils/ScopedListener.hpp"
#include "../../layout/LayoutConfig.hpp"
#include "../../state/TimelineController.hpp"
#include "core/TempoUtils.hpp"

namespace magda {

/**
 * GridOverlayComponent - Draws vertical time grid lines
 *
 * This component is designed to be used as a background layer that draws
 * vertical grid lines based on time/beat positions. It's transparent to
 * mouse events and can be reused across different views (arrangement,
 * piano roll, automation, etc.).
 *
 * The grid automatically adapts to:
 * - Zoom level (shows more/fewer subdivisions)
 * - Display mode (seconds vs bars/beats)
 * - Tempo and time signature
 */
class GridOverlayComponent : public juce::Component, public TimelineStateListener {
  public:
    GridOverlayComponent();
    ~GridOverlayComponent() override;

    void paint(juce::Graphics& g) override;

    // Transparent to mouse events - clicks pass through
    bool hitTest(int /*x*/, int /*y*/) override {
        return false;
    }

    // Areas the grid leaves bare (the clips) within the given area, in this component's
    // coordinates.
    std::function<juce::RectangleList<int>(juce::Rectangle<int>)> getOccludedAreas;

    // Connect to timeline controller for state updates
    void setController(TimelineController* controller);

    // Manual state setters (for use without controller)
    void setZoom(double zoom);
    void setTimelineLengthBeats(double lengthBeats);
    void setTimeDisplayMode(TimeDisplayMode mode);
    void setTempo(double bpm);

    // Left padding to align with timeline markers
    void setLeftPadding(int padding) {
        leftPadding = padding;
        repaint();
    }
    int getLeftPadding() const {
        return leftPadding;
    }

    // TimelineStateListener implementation
    void timelineStateChanged(const TimelineState& state, ChangeFlags changes) override;

  private:
    // RAII listener guard — destroyed before cached state below
    ScopedListener<TimelineController, TimelineStateListener> timelineListener_{this};

    // Cached state
    double currentZoom = 1.0;
    double timelineLengthBeats = 300.0 * DEFAULT_BPM / 60.0;
    TimeDisplayMode displayMode = TimeDisplayMode::BarsBeats;
    double tempoBPM = DEFAULT_BPM;
    TimeSignatureMap timeSignatures_;
    int movingChangeBar_ = 0;  // The time signature change being dragged, by bar; 0 for none
    GridQuantize gridQuantize;
    int leftPadding = LayoutConfig::TIMELINE_LEFT_PADDING;  // Default to match timeline
    double scrollX_ = 0.0;  // From the controller: the overlay is viewport-wide

    HorizontalMapping mapping() const;

    // Grid drawing methods
    void drawTimeGrid(juce::Graphics& g, juce::Rectangle<int> area);
    void drawSecondsGrid(juce::Graphics& g, juce::Rectangle<int> area);
    void drawBarsBeatsGrid(juce::Graphics& g, juce::Rectangle<int> area,
                           const TimeSignatureSection& section);
    void drawBeatOverlay(juce::Graphics& g, juce::Rectangle<int> area);
    void drawMovingChange(juce::Graphics& g) const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GridOverlayComponent)
};

}  // namespace magda
