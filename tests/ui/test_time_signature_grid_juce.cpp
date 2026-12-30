// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// The ruler and the arrangement grid across time signature changes (#3858).

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/ui/components/automation/AutomationCurveEditor.hpp"
#include "magda/daw/ui/components/common/BarsBeatsTicksLabel.hpp"
#include "magda/daw/ui/components/common/GridOverlayComponent.hpp"
#include "magda/daw/ui/components/timeline/TimelineComponent.hpp"
#include "magda/daw/ui/layout/LayoutConfig.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"

namespace magda {

namespace {

constexpr int kWidth = 900;
constexpr int kStrip = 3;  // half a digit, so strips cut every label

struct Arrangement {
    TimelineController controller;
    TimelineComponent ruler;
    GridOverlayComponent grid;

    Arrangement(int numerator, int denominator, std::vector<ProjectTimeSignatureChange> changes) {
        ProjectInfo info;
        info.timeSignatureNumerator = numerator;
        info.timeSignatureDenominator = denominator;
        info.timeSignatureChanges = std::move(changes);
        info.timelineLengthBars = 2000;
        controller.restoreProjectState(info);
        controller.dispatch(ViewportResizedEvent{kWidth, 300});
        const auto& layout = LayoutConfig::getInstance();
        ruler.setSize(kWidth, layout.chordRowHeight + layout.arrangementBarHeight +
                                  layout.timeRulerHeight + 48);
        grid.setSize(kWidth, 40);
        grid.setLeftPadding(LayoutConfig::TIMELINE_LEFT_PADDING);
        ruler.setController(&controller);
        grid.setController(&controller);
    }

    /// Bar @p bar (from 1) at the left padding.
    void scrollToBar(int bar, double zoom) {
        controller.dispatch(SetZoomAnchoredBeatsEvent{zoom, 0.0, 0});
        const double beat = controller.getState().tempo.timeSignatures().barStart(bar - 1);
        controller.dispatch(SetScrollPositionEvent{std::round(beat * zoom), 0});
    }
};

juce::Image rendered(juce::Component& component, int stripWidth) {
    juce::Image image(juce::Image::ARGB, component.getWidth(), component.getHeight(), true,
                      juce::SoftwareImageType());
    for (int x = 0; x < component.getWidth(); x += stripWidth) {
        juce::Graphics g(image);
        g.reduceClipRegion(juce::Rectangle<int>(x, 0, stripWidth, component.getHeight()));
        component.paint(g);
    }
    return image;
}

/// Pixels more than a rounding step apart, from @p fromX on.
int differentPixels(const juce::Image& a, const juce::Image& b, int fromX = 0) {
    int count = 0;
    for (int y = 0; y < a.getHeight(); ++y)
        for (int x = fromX; x < a.getWidth(); ++x) {
            const auto p = a.getPixelAt(x, y);
            const auto q = b.getPixelAt(x, y);
            if (std::abs(p.getRed() - q.getRed()) > 4 ||
                std::abs(p.getGreen() - q.getGreen()) > 4 ||
                std::abs(p.getBlue() - q.getBlue()) > 4 ||
                std::abs(p.getAlpha() - q.getAlpha()) > 4)
                ++count;
        }
    return count;
}

}  // namespace

class TimeSignatureGridTests final : public juce::UnitTest {
  public:
    TimeSignatureGridTests() : juce::UnitTest("Time signature grid", "magda") {}

    void runTest() override {
        // Zoomed in on sixteenths, then beats, then bars, then lines several bars apart.
        for (const double zoom : {240.0, 60.0, 15.0, 4.0}) {
            beginTest("After a change to 3/4 the ruler and grid are a 3/4 project's, at zoom " +
                      juce::String(zoom));
            Arrangement mixed(4, 4, {{3, 3, 4}});
            Arrangement plain(3, 4, {});
            // Past the first label, which the bars before it can overlap.
            constexpr int fromX = 60;
            for (const int bar : {17, 33}) {
                mixed.scrollToBar(bar, zoom);
                plain.scrollToBar(bar, zoom);
                expectEquals(differentPixels(rendered(mixed.ruler, kWidth),
                                             rendered(plain.ruler, kWidth), fromX),
                             0);
                expectEquals(differentPixels(rendered(mixed.grid, kWidth),
                                             rendered(plain.grid, kWidth), fromX),
                             0);
            }

            beginTest("Repainting narrow strips keeps the labels at a change, at zoom " +
                      juce::String(zoom));
            Arrangement several(4, 4, {{3, 7, 8}, {5, 5, 4}, {6, 6, 8}, {9, 4, 4}});
            several.scrollToBar(1, zoom);
            expectEquals(
                differentPixels(rendered(several.ruler, kWidth), rendered(several.ruler, kStrip)),
                0);
            expectEquals(
                differentPixels(rendered(several.grid, kWidth), rendered(several.grid, kStrip)), 0);
        }

        beginTest("A change made while the arrangement is open redraws the ruler and grid");
        {
            Arrangement edited(4, 4, {});
            Arrangement expected(4, 4, {{2, 7, 8}});
            edited.scrollToBar(1, 60.0);
            expected.scrollToBar(1, 60.0);
            const auto before = rendered(edited.ruler, kWidth);
            edited.controller.dispatch(SetTimeSignatureChangesEvent{{{2, 7, 8}}});
            expect(differentPixels(before, rendered(edited.ruler, kWidth)) > 0);
            expectEquals(
                differentPixels(rendered(expected.ruler, kWidth), rendered(edited.ruler, kWidth)),
                0);
            expectEquals(
                differentPixels(rendered(expected.grid, kWidth), rendered(edited.grid, kWidth)), 0);
        }

        beginTest("A position reads in the time signature it falls in");
        {
            BarsBeatsTicksLabel label;
            label.setRange(0.0, 1000.0);
            label.setTimeSignatures(TimeSignatureMap(4, 4, {{3, 7, 8}, {4, 4, 4}}));
            label.setValue(8.0, juce::dontSendNotification);
            expectEquals(label.getDisplayText(), juce::String("3.1.000"));
            label.setValue(11.0, juce::dontSendNotification);
            expectEquals(label.getDisplayText(), juce::String("3.7.000"));
            label.setValue(11.5, juce::dontSendNotification);
            expectEquals(label.getDisplayText(), juce::String("4.1.000"));
        }

        beginTest("A shift-click fills the grid cell that a time signature change cuts short");
        // Pixel 324 at 43.2 a beat is a rounding error before beat 7.5.
        struct Click {
            double beat, zoom, start, end;
        };
        for (const auto& [clicked, zoom, start, end] :
             {Click{7.0, 40.0, 7.0, 7.5}, Click{7.1, 40.0, 7.0, 7.5}, Click{7.4, 40.0, 7.0, 7.5},
              Click{7.5, 43.2, 7.5, 8.5}}) {
            magda::test::runWithCleanJuceState([this, clicked, zoom, start, end] {
                // Quarters: the 7/8 bar has lines at 4, 5, 6 and 7, and the next bar is at 7.5.
                Arrangement mixed(4, 4, {{2, 7, 8}, {3, 4, 4}});
                // Leaving auto takes the auto grid's size, so the quarters are a second event.
                mixed.controller.dispatch(SetGridQuantizeEvent{false, 1, 4});
                mixed.controller.dispatch(SetGridQuantizeEvent{false, 1, 4});
                const auto& state = mixed.controller.getState();

                auto& automation = AutomationManager::getInstance();
                const auto laneId =
                    automation.createLane(ControlTarget::tempo(), AutomationLaneType::Absolute);
                AutomationCurveEditor editor(laneId);
                editor.setPixelsPerBeat(zoom);
                editor.snapBeatToGrid = [&state](double beat) {
                    return state.snapBeatsToGrid(beat);
                };
                editor.getGridSpacingBeats = [&state](double beat) {
                    return state.gridCellAt(beat).getLength();
                };
                editor.setSize(800, 100);

                const juce::Point<float> at(static_cast<float>(editor.xToPixel(clicked)), 20.0f);
                const auto now = juce::Time::getCurrentTime();
                editor.mouseDown({juce::Desktop::getInstance().getMainMouseSource(), at,
                                  juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier |
                                                     juce::ModifierKeys::shiftModifier),
                                  0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &editor, &editor, now, at, now, 1,
                                  false});

                const auto* lane = automation.getLane(laneId);
                const auto hasPointAt = [lane](double beat) {
                    return std::ranges::any_of(lane->absolutePoints, [beat](const auto& point) {
                        return std::abs(point.beatPosition - beat) < 1.0e-6;
                    });
                };
                expect(hasPointAt(start), "the cell starts on its line");
                expect(hasPointAt(end), "the cell ends on the next line");
            });
        }

        ProjectManager::getInstance().setTimeSignatureChanges({});
    }
};

static TimeSignatureGridTests timeSignatureGridTests;

}  // namespace magda
