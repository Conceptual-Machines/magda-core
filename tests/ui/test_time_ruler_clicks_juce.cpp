// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <utility>
#include <vector>

#include "magda/daw/ui/components/timeline/TimeRuler.hpp"

/**
 * The piano roll's ruler: the lens area above the time ticks zooms, and a double-click there
 * fits the view to the loop or the clip. A click on the ticks moves the playhead and a
 * double-click on them places the edit cursor. Leaving the ticks upward keeps the tick zone
 * for a moment before the lens takes over (#3341).
 */

namespace {

juce::MouseEvent eventAt(juce::Component& c, int x, int y, juce::ModifierKeys mods, int clicks) {
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                            juce::Point<float>(static_cast<float>(x), static_cast<float>(y)), mods,
                            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, juce::Time::getCurrentTime(),
                            juce::Point<float>(static_cast<float>(x), static_cast<float>(y)),
                            juce::Time::getCurrentTime(), clicks, false);
}

class TimeRulerClicksTest final : public juce::UnitTest {
  public:
    TimeRulerClicksTest() : juce::UnitTest("Time ruler clicks", "magda") {}

    void runTest() override {
        magda::TimeRuler ruler;
        ruler.setSize(400, 40);
        ruler.setTempo(120.0);
        ruler.setTimelineLength(60.0);
        ruler.setZoom(50.0);

        int playheadClicks = 0;
        int editCursorRequests = 0;
        ruler.onPlayheadPositionClicked = [&](double, bool) { ++playheadClicks; };
        ruler.onEditCursorRequested = [&](double, bool) { ++editCursorRequests; };
        std::vector<std::pair<double, double>> fits;
        ruler.onZoomToLoopRequested = [&](double start, double end) {
            fits.emplace_back(start, end);
        };

        const auto pressed = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
        const int lens = 4;
        const int ticks = ruler.getHeight() - 2;
        const auto click = [&](int y, int clicks) {
            ruler.mouseDown(eventAt(ruler, 120, y, pressed, clicks));
            ruler.mouseUp(eventAt(ruler, 120, y, pressed, clicks));
        };

        beginTest("A click in the lens area places nothing");
        click(lens, 1);
        expectEquals(playheadClicks, 0);
        expectEquals(editCursorRequests, 0);

        beginTest("A double-click in the lens area fits nothing without a clip");
        click(lens, 2);
        ruler.mouseDoubleClick(eventAt(ruler, 120, lens, pressed, 2));
        expectEquals(editCursorRequests, 0);
        expect(fits.empty());

        beginTest("A double-click in the lens area fits the clip, or its loop");
        ruler.setRelativeMode(true);
        ruler.setClipLength(8.0);
        ruler.mouseDoubleClick(eventAt(ruler, 300, lens, pressed, 2));
        ruler.setLoopRegion(1.0, 2.0, true, true);
        ruler.mouseDoubleClick(eventAt(ruler, 300, lens, pressed, 2));
        expectEquals(static_cast<int>(fits.size()), 2);
        if (fits.size() == 2) {
            expectWithinAbsoluteError(fits[0].second, 8.0, 1e-9);
            expectWithinAbsoluteError(fits[1].first, 1.0, 1e-9);
            expectWithinAbsoluteError(fits[1].second, 3.0, 1e-9);
        }
        expectEquals(editCursorRequests, 0);

        beginTest("A click on the time ticks moves the playhead");
        click(ticks, 1);
        expectEquals(playheadClicks, 1);
        expectEquals(editCursorRequests, 0);

        beginTest("A double-click on the time ticks places the edit cursor");
        click(ticks, 2);
        ruler.mouseDoubleClick(eventAt(ruler, 120, ticks, pressed, 2));
        expectEquals(editCursorRequests, 1);

        const auto move = [&](int y) {
            ruler.mouseMove(eventAt(ruler, 120, y, juce::ModifierKeys(), 0));
        };
        const auto iBeam = juce::MouseCursor(juce::MouseCursor::IBeamCursor);

        beginTest("Just after leaving the ticks, the area above still acts as the ticks");
        int placed = playheadClicks;
        move(ticks);
        move(lens);
        expect(ruler.getMouseCursor() == iBeam);
        click(lens, 1);
        expectEquals(playheadClicks, placed + 1);

        beginTest("Once the lens delay passes, a click above the ticks places nothing");
        placed = playheadClicks;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(1000);
        click(lens, 1);
        expectEquals(playheadClicks, placed);

        beginTest("Coming in from above, the lens shows at once");
        ruler.mouseExit(eventAt(ruler, 120, lens, juce::ModifierKeys(), 0));
        move(lens);
        expect(ruler.getMouseCursor() != iBeam);
        click(lens, 1);
        expectEquals(playheadClicks, placed);
    }
};

TimeRulerClicksTest timeRulerClicksTest;

class TimeRulerClipMarkersTest final : public juce::UnitTest {
  public:
    TimeRulerClipMarkersTest() : juce::UnitTest("Time ruler clip markers", "magda") {}

    void runTest() override {
        // 120 BPM at 50 px per beat: 100 px per second. The clip runs from 1 s to 3 s.
        magda::TimeRuler ruler;
        ruler.setSize(600, 40);
        ruler.setTempo(120.0);
        ruler.setTimelineLength(60.0);
        ruler.setZoom(50.0);
        ruler.setLeftPadding(0);
        ruler.setTimeOffset(1.0);
        ruler.setClipLength(2.0);

        struct Step {
            bool startEdge;
            double time;
            bool finished;
        };
        std::vector<Step> steps;
        ruler.onClipEdgeDragged = [&](bool startEdge, double time, bool finished) {
            steps.push_back({startEdge, time, finished});
        };
        int playheadClicks = 0;
        ruler.onPlayheadPositionClicked = [&](double, bool) { ++playheadClicks; };

        const auto pressed = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
        const int strip = ruler.getHeight() - 3;
        const auto drag = [&](int fromX, std::initializer_list<int> path) {
            steps.clear();
            ruler.mouseDown(eventAt(ruler, fromX, strip, pressed, 1));
            int lastX = fromX;
            for (const int x : path) {
                ruler.mouseDrag(eventAt(ruler, x, strip, pressed, 1));
                lastX = x;
            }
            ruler.mouseUp(eventAt(ruler, lastX, strip, pressed, 1));
        };

        beginTest("Without markers, the clip's start on the strip is a playhead click");
        drag(100, {});
        expectEquals(playheadClicks, 1);
        expect(steps.empty());

        ruler.setClipMarkersEnabled(true);

        beginTest("Dragging the start reports each move, then the drop");
        drag(100, {120, 150});
        expectEquals(static_cast<int>(steps.size()), 3);
        if (steps.size() == 3) {
            expect(steps[0].startEdge && !steps[0].finished);
            expectWithinAbsoluteError(steps[0].time, 1.2, 1e-9);
            expectWithinAbsoluteError(steps[1].time, 1.5, 1e-9);
            expect(steps[2].startEdge && steps[2].finished);
            expectWithinAbsoluteError(steps[2].time, 1.5, 1e-9);
        }

        beginTest("Dragging the end moves the end only");
        drag(300, {400});
        expectEquals(static_cast<int>(steps.size()), 2);
        if (steps.size() == 2) {
            expect(!steps[1].startEdge && steps[1].finished);
            expectWithinAbsoluteError(steps[1].time, 4.0, 1e-9);
        }

        beginTest("The start cannot pass the end");
        drag(100, {500});
        expect(!steps.empty());
        if (!steps.empty())
            expect(steps.back().time < 3.0);

        beginTest("A drag that comes back to where it began still finishes");
        drag(300, {400, 300});
        expect(!steps.empty());
        if (!steps.empty()) {
            expect(steps.back().finished);
            expectWithinAbsoluteError(steps.back().time, 3.0, 1e-9);
        }

        beginTest("A flag clicked without moving changes nothing");
        drag(300, {});
        expect(steps.empty());
        expectEquals(playheadClicks, 1);

        beginTest("Another clip's markers are shown but not dragged");
        ruler.setOtherClipSpans({{4.0, 5.0}});
        drag(400, {450});
        expect(steps.empty());
    }
};

TimeRulerClipMarkersTest timeRulerClipMarkersTest;

}  // namespace
