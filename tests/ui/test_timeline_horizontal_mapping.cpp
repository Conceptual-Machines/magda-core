// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <climits>
#include <cmath>
#include <vector>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/ui/components/clips/ClipNotePainter.hpp"
#include "magda/daw/ui/components/common/curve/ClippedPen.hpp"
#include "magda/daw/ui/layout/LayoutConfig.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"

namespace {

constexpr int kPad = magda::LayoutConfig::TIMELINE_LEFT_PADDING;

// 120 BPM at 48 kHz: one beat is 24000 samples.
constexpr double kSamplesPerBeat = 24000.0;

std::vector<juce::Point<float>> verticesOf(const juce::Path& path) {
    std::vector<juce::Point<float>> out;
    for (juce::Path::Iterator it(path); it.next();)
        out.push_back({it.x1, it.y1});
    return out;
}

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

TEST_CASE("Clipped pen keeps a far-off line's visible part exact", "[timeline][zoom][curve]") {
    juce::Path path;
    magda::ClippedPen pen{path, -64.0, 1064.0};
    pen.moveTo(-1.0e9, 0.0);
    pen.lineTo(1.0e9, 100.0);

    const auto yAt = [](double x) { return static_cast<float>(100.0 * (x + 1.0e9) / 2.0e9); };
    const auto vertices = verticesOf(path);
    REQUIRE(vertices.size() == 4);
    for (const auto& v : vertices)
        REQUIRE((v.x >= -64.0f && v.x <= 1064.0f));
    REQUIRE(vertices[1].x == -64.0f);
    REQUIRE(vertices[1].y == Catch::Approx(yAt(-64.0)));
    REQUIRE(vertices[2].x == 1064.0f);
    REQUIRE(vertices[2].y == Catch::Approx(yAt(1064.0)));
    // Past the window it runs along the edge to the true end, out of sight.
    REQUIRE(vertices[3] == juce::Point<float>(1064.0f, 100.0f));
}

TEST_CASE("Clipped pen runs along the edge for a piece outside the window",
          "[timeline][zoom][curve]") {
    juce::Path path;
    magda::ClippedPen pen{path, -64.0, 1064.0};
    pen.moveTo(-3.0e9, 10.0);
    pen.lineTo(-2.0e9, 20.0);
    pen.lineTo(500.0, 30.0);

    const auto vertices = verticesOf(path);
    REQUIRE(vertices[1] == juce::Point<float>(-64.0f, 20.0f));
    REQUIRE(vertices.back() == juce::Point<float>(500.0f, 30.0f));
}

TEST_CASE("Clipped pen draws a piece inside the window untouched", "[timeline][zoom][curve]") {
    juce::Path path;
    magda::ClippedPen pen{path, -64.0, 1064.0};
    pen.moveTo(10.0, 10.0);
    pen.lineTo(900.0, 40.0);

    const auto vertices = verticesOf(path);
    REQUIRE(vertices.size() == 2);
    REQUIRE(vertices[1] == juce::Point<float>(900.0f, 40.0f));
}

TEST_CASE("A note far into a cut clip lands on its own pixels", "[timeline][zoom][clip]") {
    // A 2e9 px clip starting 1e9 px left of the view, 1000 beats long.
    const juce::Rectangle<int> area(-1000000000, 0, 2000000000, 60);
    const juce::Rectangle<int> visible(0, 0, 1200, 60);

    const auto span = magda::daw::ui::visibleSpan(area, 500.0, 500.0003, 1000.0, visible, 2.0);
    REQUIRE(span.getStart() == Catch::Approx(0.0));
    REQUIRE(span.getEnd() == Catch::Approx(600.0).margin(0.01));

    REQUIRE(magda::daw::ui::visibleSpan(area, 10.0, 11.0, 1000.0, visible, 2.0).isEmpty());
}

TEST_CASE("The grid keeps lines apart at the deepest zoom", "[timeline][zoom][grid]") {
    const double maxZoom = magda::Config::getInstance().getMaxZoomLevel();
    magda::GridQuantize autoGrid;
    autoGrid.autoGrid = true;
    const double interval =
        magda::GridConstants::computeGridInterval(autoGrid, maxZoom, 4.0, 1.0, 50);

    REQUIRE(interval * maxZoom >= 50.0);
    REQUIRE(interval * maxZoom < 100.0);

    // The tolerance stays under the step, so the line after a bar is not a bar.
    const double eps = magda::GridConstants::toleranceFor(interval);
    REQUIRE(magda::GridConstants::classifyBeatPosition(4.0, 4.0, 1.0, eps).isBar);
    REQUIRE_FALSE(magda::GridConstants::classifyBeatPosition(4.0 + interval, 4.0, 1.0, eps).isBeat);
}

TEST_CASE("Vertical zoom is kept in the timeline state", "[timeline][zoom]") {
    magda::TimelineController controller;
    const auto& zoom = controller.getState().zoom;
    const double horizontal = zoom.horizontalZoom;

    controller.dispatch(magda::SetVerticalZoomEvent{2.0});
    REQUIRE(zoom.verticalZoom == 2.0);
    REQUIRE(zoom.horizontalZoom == horizontal);

    controller.dispatch(magda::SetVerticalZoomEvent{10.0});
    REQUIRE(zoom.verticalZoom == magda::ZoomState::kMaxVerticalZoom);
    controller.dispatch(magda::SetVerticalZoomEvent{0.0});
    REQUIRE(zoom.verticalZoom == magda::ZoomState::kMinVerticalZoom);
}
