// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <climits>
#include <cmath>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/ui/layout/LayoutConfig.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"

namespace {

constexpr int kPad = magda::LayoutConfig::TIMELINE_LEFT_PADDING;

// 120 BPM at 48 kHz: one beat is 24000 samples.
constexpr double kSamplesPerBeat = 24000.0;

}  // namespace

TEST_CASE("Horizontal mapping resolves single samples far into the timeline", "[timeline][zoom]") {
    // Bar 2501 at a million pixels per beat: content x is 1e10, far past float precision.
    const magda::HorizontalMapping mapping{1.0e6, 1.0e10, kPad};
    constexpr double firstBeat = 10000.0;
    constexpr int width = 1500;

    REQUIRE(mapping.beatToPixel(firstBeat, width) == kPad);

    for (int sample = 0; sample < 30; ++sample) {
        const double beat = firstBeat + sample / kSamplesPerBeat;
        const double next = firstBeat + (sample + 1) / kSamplesPerBeat;
        const int step = mapping.beatToPixel(next, width) - mapping.beatToPixel(beat, width);
        REQUIRE((step == 41 || step == 42));
        REQUIRE(mapping.xToBeat(mapping.beatToX(beat)) == Catch::Approx(beat).epsilon(1e-15));
    }
}

TEST_CASE("Horizontal mapping clamps far off-screen beats to the margin", "[timeline][zoom]") {
    const magda::HorizontalMapping mapping{1.0e6, 1.0e10, kPad};
    constexpr int width = 1000;
    constexpr int margin = magda::HorizontalMapping::offscreenMargin;

    REQUIRE(mapping.beatToPixel(0.0, width) == -margin);
    REQUIRE(mapping.beatToPixel(1.0e9, width) == width + margin);
}

TEST_CASE("Horizontal mapping keeps a child's true extent off screen", "[timeline][zoom]") {
    const magda::HorizontalMapping mapping{100.0, 50000.0, kPad};

    const int left = mapping.beatToBoundsX(100.0);
    const int right = mapping.beatToBoundsX(600.0);
    REQUIRE(left == 100 * 100 + kPad - 50000);
    REQUIRE(right - left == 50000);
    REQUIRE(mapping.beatToBoundsX(1.0e12) - mapping.beatToBoundsX(-1.0e12) > 0);
}

TEST_CASE("Horizontal mapping columns move by exactly the scroll", "[timeline][zoom]") {
    const magda::HorizontalMapping before{37.3, 5000.0, kPad};
    const magda::HorizontalMapping after{37.3, 5123.0, kPad};

    for (double beat = 120.0; beat < 160.0; beat += 0.37)
        REQUIRE(before.beatToPixel(beat, 2000) - after.beatToPixel(beat, 2000) == 123);
}

TEST_CASE("Horizontal mapping content edge keeps one and a half viewports when zoomed out",
          "[timeline][zoom]") {
    const magda::HorizontalMapping zoomedOut{1.0, 0.0, kPad};
    REQUIRE(zoomedOut.contentRightX(100.0, 1000) == Catch::Approx(1500.0));

    const magda::HorizontalMapping zoomedIn{100.0, 2000.0, kPad};
    REQUIRE(zoomedIn.contentRightX(100.0, 1000) == Catch::Approx(10000.0 + kPad - 2000.0));
}

TEST_CASE("Timeline scroll stays on whole pixels", "[timeline][zoom][scroll]") {
    magda::TimelineController controller;
    controller.dispatch(magda::SetTimelineLengthBeatsEvent{512.0});
    controller.dispatch(magda::ViewportResizedEvent{1000, 600});
    controller.dispatch(magda::SetZoomEvent{20.0});

    controller.dispatch(magda::SetScrollPositionEvent{1234.6, 0});
    REQUIRE(controller.getState().zoom.scrollX == 1235.0);

    controller.dispatch(magda::ZoomStepEvent{1.37});
    const double scrollX = controller.getState().zoom.scrollX;
    REQUIRE(scrollX == std::round(scrollX));
}

TEST_CASE("Timeline scroll reaches beyond the int range", "[timeline][zoom][scroll]") {
    magda::TimelineController controller;
    controller.dispatch(magda::SetTimelineLengthBeatsEvent{400000.0});
    controller.dispatch(magda::ViewportResizedEvent{1000, 600});
    const double maxZoom = magda::Config::getInstance().getMaxZoomLevel();
    controller.dispatch(magda::SetZoomEvent{maxZoom});

    constexpr double beat = 300000.0;
    controller.dispatch(magda::ScrollToBeatEvent{beat, false});

    const auto& state = controller.getState();
    REQUIRE(state.zoom.horizontalZoom == Catch::Approx(maxZoom));
    REQUIRE(state.getMaxScrollX() > static_cast<double>(INT_MAX));
    REQUIRE(state.zoom.scrollX == beat * maxZoom + kPad);
    REQUIRE(state.horizontalMapping().beatToPixel(beat, 1000) == 0);
}
