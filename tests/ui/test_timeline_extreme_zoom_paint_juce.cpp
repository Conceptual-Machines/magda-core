// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "magda/daw/ui/components/timeline/TimelineComponent.hpp"
#include "magda/daw/ui/layout/LayoutConfig.hpp"

namespace {

int getTimelinePaintHeight() {
    const auto& layout = magda::LayoutConfig::getInstance();
    return layout.chordRowHeight + layout.arrangementBarHeight + layout.timeRulerHeight + 48;
}

constexpr int kViewportWidth = 1280;

void paintAtScroll(magda::TimelineComponent& timeline, double scrollX) {
    timeline.setScrollX(scrollX);
    juce::Image image{juce::Image::ARGB, kViewportWidth, timeline.getHeight(), true};
    juce::Graphics graphics{image};
    timeline.paint(graphics);
}

}  // namespace

class TimelineExtremeZoomPaintTest final : public juce::UnitTest {
  public:
    TimelineExtremeZoomPaintTest() : juce::UnitTest("Timeline Extreme Zoom Paint Tests", "magda") {}

    void runTest() override {
        beginTest("Paint a viewport-wide ruler scrolled deep into a zoomed timeline");

        magda::TimelineComponent timeline;
        timeline.setTempo(120.0);
        timeline.setTimelineLengthBeats(1200.0);
        timeline.setZoom(10000.0);
        timeline.setSize(kViewportWidth, getTimelinePaintHeight());
        timeline.addSectionBeats("Long section", 0.0, 1200.0, juce::Colours::blue);
        timeline.setLoopRegionBeats(0.0, 1200.0);
        timeline.setTimeSelectionBeats(120.0, 1080.0);

        // The whole timeline is 12M px; the ruler stays one viewport wide at any scroll.
        paintAtScroll(timeline, 0.0);
        paintAtScroll(timeline, 5000000.0);
        paintAtScroll(timeline, 12000000.0 - kViewportWidth);

        expectEquals(timeline.getWidth(), kViewportWidth);

        beginTest("Paint the ruler at the deepest zoom, in bars and in seconds (#3569)");

        // 1200 beats at 1e6 ppb is 1.2e9 px, past float's whole pixels and near int's range.
        timeline.setZoom(1.0e6);
        for (const auto mode :
             {magda::TimeDisplayMode::BarsBeats, magda::TimeDisplayMode::Seconds}) {
            timeline.setTimeDisplayMode(mode);
            paintAtScroll(timeline, 0.0);
            paintAtScroll(timeline, 600000000.0);
            paintAtScroll(timeline, 1200000000.0 - kViewportWidth);
        }
        expectEquals(timeline.getWidth(), kViewportWidth);
    }
};

static TimelineExtremeZoomPaintTest timelineExtremeZoomPaintTest;
