// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// The ruler and the arrangement grid across time signature changes (#3858).

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/api/project_api_live.hpp"
#include "magda/daw/api/remote_project_commands.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/ui/components/automation/AutomationCurveEditor.hpp"
#include "magda/daw/ui/components/common/BarsBeatsTicksLabel.hpp"
#include "magda/daw/ui/components/common/GridOverlayComponent.hpp"
#include "magda/daw/ui/components/timeline/TimelineComponent.hpp"
#include "magda/daw/ui/layout/LayoutConfig.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/themes/ActiveTheme.hpp"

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

/// The ruler with its edits going to the project as the window sends them.
struct EditableRuler {
    static constexpr double kZoom = 20.0;
    static constexpr int kLabelY = 38;

    Arrangement view{4, 4, {}};
    ProjectApiLive project;

    explicit EditableRuler(const TimeSignatureChanges& changes) {
        project.setMeterDispatchers({}, {}, [this](TimeSignatureChanges after) {
            view.controller.dispatch(SetTimeSignatureChangesEvent{std::move(after)});
        });
        view.ruler.onTimeSignatureChangesEdited = [this](TimeSignatureChanges after) {
            UndoManager::getInstance().executeCommand(
                std::make_unique<remote::SetTimeSignatureChangesCommand>(project,
                                                                         std::move(after)));
        };
        view.controller.dispatch(SetTimeSignatureChangesEvent{changes});
        view.scrollToBar(1, kZoom);
    }

    static TimeSignatureChanges saved() {
        return ProjectManager::getInstance().getCurrentProjectInfo().timeSignatureChanges;
    }

    /// The left mouse button at @p toBeat, pressed at @p fromBeat, on the bar numbers' row.
    juce::MouseEvent mouse(double fromBeat, double toBeat, int clicks = 1) {
        const auto at = [](double beat) {
            return juce::Point<float>(
                static_cast<float>(LayoutConfig::TIMELINE_LEFT_PADDING + beat * kZoom),
                static_cast<float>(kLabelY));
        };
        const auto now = juce::Time::getCurrentTime();
        return {juce::Desktop::getInstance().getMainMouseSource(),
                at(toBeat),
                juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                0.0f,
                0.0f,
                0.0f,
                0.0f,
                0.0f,
                &view.ruler,
                &view.ruler,
                now,
                at(fromBeat),
                now,
                clicks,
                fromBeat != toBeat};
    }

    juce::TextEditor& openEditor(double beat) {
        view.ruler.mouseDoubleClick(mouse(beat, beat, 2));
        return editor();
    }

    juce::TextEditor& editor() {
        return *dynamic_cast<juce::TextEditor*>(view.ruler.findChildWithID("timeSignatureEditor"));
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
        testPunchLine();
        magda::test::runWithCleanJuceState([this] { testDraggingPunch(); });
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

        magda::test::runWithCleanJuceState([this] { testEditingInTheRuler(); });

        ProjectManager::getInstance().setTimeSignatureChanges({});
    }

    void testPunchLine() {
        beginTest("The ruler marks each punch end that is on, with a line between two");
        Arrangement view(4, 4, {});
        constexpr double kZoom = 20.0;
        view.scrollToBar(1, kZoom);
        const auto purple = ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION);
        const auto& layout = LayoutConfig::getInstance();
        const int y = view.ruler.getHeight() - layout.playheadRowHeight -
                      LayoutConfig::arrangementLoopRowHeight + 7;
        const auto purpleAt = [&](double beat, int dx, int dy) {
            const auto image = rendered(view.ruler, kStrip);
            const int x = LayoutConfig::TIMELINE_LEFT_PADDING + juce::roundToInt(beat * kZoom) + dx;
            return image.getPixelAt(x, y + dy) == purple;
        };

        expect(!purpleAt(12.0, 0, 0), "drawn with no punch range");
        view.controller.dispatch(SetPunchRegionBeatsEvent{8.0, 20.0});
        expect(purpleAt(12.0, 0, 0), "no line between the ends");
        expect(!purpleAt(7.0, 0, 0) && !purpleAt(21.0, 0, 0), "the line runs past an end");
        expect(purpleAt(8.0, -2, 0) && purpleAt(20.0, 1, 0), "a diamond is missing");

        view.controller.dispatch(SetPunchOutEnabledEvent{false});
        expect(purpleAt(8.0, -2, 0), "punch in lost its mark");
        expect(!purpleAt(12.0, 0, 0), "a line to an end that is off");
        expect(!purpleAt(20.0, 1, 0), "punch out is off but keeps its diamond");

        view.controller.dispatch(SetPunchInEnabledEvent{false});
        expect(!purpleAt(8.0, 0, 0) && !purpleAt(12.0, 0, 0), "drawn with punch off");
    }

    void testDraggingPunch() {
        beginTest("Punch drags by its diamonds and its line, and the loop above keeps its own");
        EditableRuler ruler({});
        auto& controller = ruler.view.controller;
        const auto punch = [&] { return controller.getState().punch; };
        const auto& layout = LayoutConfig::getInstance();
        const int loopTop = ruler.view.ruler.getHeight() - layout.playheadRowHeight -
                            LayoutConfig::arrangementLoopRowHeight;
        std::pair<double, double> loop{-1.0, -1.0};
        ruler.view.ruler.onLoopRegionBeatsChanged = [&](double start, double end) {
            loop = {start, end};
        };
        const auto drag = [&](double from, double to, int dy) {
            const auto press =
                ruler.mouse(from, from)
                    .withNewPosition(juce::Point<float>(ruler.mouse(from, from).position.x,
                                                        static_cast<float>(loopTop + dy)));
            const auto move = ruler.mouse(from, to);
            ruler.view.ruler.mouseDown(press);
            ruler.view.ruler.mouseDrag(move);
            ruler.view.ruler.mouseUp(move);
        };
        const auto expectPunch = [&](double start, double end, const juce::String& what) {
            expectWithinAbsoluteError(punch().startBeats, start, 1e-6, what + ": start");
            expectWithinAbsoluteError(punch().endBeats, end, 1e-6, what + ": end");
        };
        constexpr int kOnPunch = 7;
        constexpr int kOnLoop = 1;
        // The loop shares both ends, where the handles meet.
        controller.dispatch(SetLoopRegionBeatsEvent{8.0, 20.0});
        controller.dispatch(SetPunchRegionBeatsEvent{8.0, 20.0});

        drag(8.0, 8.0, kOnPunch);
        expectPunch(8.0, 20.0, "a click");
        drag(8.0, 12.0, kOnPunch);
        expectPunch(12.0, 20.0, "the in diamond");
        drag(20.0, 16.0, kOnPunch);
        expectPunch(12.0, 16.0, "the out diamond");
        drag(12.0, 28.0, kOnPunch);
        expectPunch(12.0, 16.0, "in past out");
        drag(14.0, 18.0, kOnPunch);
        expectPunch(16.0, 20.0, "the line");
        expect(loop.first < 0.0, "a punch drag moved the loop");

        drag(20.0, 24.0, kOnLoop);
        expectPunch(16.0, 20.0, "a loop drag");
        expectWithinAbsoluteError(loop.second, 24.0, 1e-6, "the loop's end stayed");

        controller.dispatch(SetPunchOutEnabledEvent{false});
        drag(16.0, 28.0, kOnPunch);
        expectPunch(28.0, 32.0, "in past an out that is off");

        // 100 px a beat from here, with snap off.
        controller.dispatch(SetPunchOutEnabledEvent{true});
        controller.dispatch(SetSnapEnabledEvent{false});
        controller.dispatch(SetZoomAnchoredBeatsEvent{100.0, 0.0, 0});
        const auto dragPixels = [&](float from, float to) {
            const auto y = static_cast<float>(loopTop + kOnPunch);
            const auto at = [&](float x) {
                return ruler.mouse(0.0, 0.0).withNewPosition(juce::Point<float>(x, y));
            };
            ruler.view.ruler.mouseDown(at(from));
            ruler.view.ruler.mouseDrag(at(to));
            ruler.view.ruler.mouseUp(at(to));
        };
        constexpr auto kPadding = static_cast<float>(LayoutConfig::TIMELINE_LEFT_PADDING);

        controller.dispatch(SetScrollPositionEvent{0.0, 0});
        controller.dispatch(SetPunchRegionBeatsEvent{2.0, 2.2});
        dragPixels(kPadding + 200.0f, kPadding + 219.0f);
        expectWithinAbsoluteError(punch().endBeats, 2.2, 1e-6, "punch in pushed punch out");

        controller.dispatch(SetPunchRegionBeatsEvent{8.0, 128.0});
        controller.dispatch(SetScrollPositionEvent{8000.0, 0});
        dragPixels(300.0f, 400.0f);
        expectPunch(9.0, 129.0, "the line with punch in far off screen");

        controller.dispatch(SetScrollPositionEvent{0.0, 0});
        controller.dispatch(SetPunchRegionBeatsEvent{2.0, 6.0});
        controller.dispatch(SetTimelineLengthBeatsEvent{4.0});
        controller.dispatch(SetTimelineLengthBeatsEvent{400.0});
        expectPunch(2.0, 4.0, "a shorter song");
        // The short song zoomed in.
        controller.dispatch(SetZoomAnchoredBeatsEvent{100.0, 0.0, 0});
        controller.dispatch(SetScrollPositionEvent{0.0, 0});
        const auto kept = punch();
        dragPixels(kPadding + 600.0f, kPadding + 700.0f);
        expect(punch() == kept, "punch out can still be grabbed where it was");
    }

    // 7/8 on bar 3 (beat 8), 4/4 again on bar 5 (beat 15).
    void testEditingInTheRuler() {
        const TimeSignatureChanges changes{{3, 7, 8}, {5, 4, 4}};
        auto& undo = UndoManager::getInstance();

        beginTest("Double-clicking a change edits its signature as one undo step");
        {
            EditableRuler ruler(changes);
            auto& editor = ruler.openEditor(8.0);
            expect(editor.isVisible(), "the editor opens");
            expectEquals(editor.getText(), juce::String("7/8"));
            editor.setText("5/");
            editor.onReturnKey();
            expect(editor.isVisible(), "half a signature keeps the editor open");
            expect(EditableRuler::saved() == changes, "and changes nothing");
            editor.setText("5/4");
            editor.onReturnKey();
            expect(!editor.isVisible(), "the editor closes");
            expect(EditableRuler::saved() == TimeSignatureChanges{{3, 5, 4}, {5, 4, 4}});
            expect(undo.undo());
            expect(EditableRuler::saved() == changes, "one undo brings it back");
            expect(ruler.view.controller.getState().tempo.timeSignatureChanges == changes);

            auto& again = ruler.openEditor(8.0);
            again.setText("3/4");
            again.onEscapeKey();
            expect(!again.isVisible(), "escape closes it");
            expect(EditableRuler::saved() == changes, "and keeps the signature");
        }

        beginTest("A new change starts as a copy of the signature in force on its bar");
        {
            EditableRuler ruler(changes);
            ruler.view.ruler.editTimeSignatureAt(4);
            auto& editor = ruler.editor();
            expectEquals(editor.getText(), juce::String("7/8"));
            expect(EditableRuler::saved() == changes, "nothing is added until it is confirmed");
            editor.setText("2/4");
            editor.onReturnKey();
            expect(EditableRuler::saved() == TimeSignatureChanges{{3, 7, 8}, {4, 2, 4}, {5, 4, 4}});
            expect(undo.undo());
            expect(EditableRuler::saved() == changes);

            ruler.view.ruler.editTimeSignatureAt(4);
            ProjectInfo other;
            other.timeSignatureChanges = changes;
            ruler.view.controller.restoreProjectState(other);
            expect(!editor.isVisible(), "opening a project closes the editor");
        }

        beginTest("The editor stays in view when its bar starts off screen");
        {
            EditableRuler ruler(changes);
            ruler.view.scrollToBar(5, 200.0);
            ruler.view.ruler.editTimeSignatureAt(4);
            expect(ruler.view.ruler.getLocalBounds().contains(ruler.editor().getBounds()));
        }

        beginTest("Undoing during a drag ends it");
        {
            EditableRuler ruler(changes);
            auto& view = ruler.view;
            // Bar 4 is at beat 12. Dragged to beat 8 it shows what undoing brings back.
            view.ruler.onTimeSignatureChangesEdited({{4, 7, 8}, {5, 4, 4}});
            view.ruler.mouseDown(ruler.mouse(12.0, 12.0));
            view.ruler.mouseDrag(ruler.mouse(12.0, 8.0));
            expect(undo.undo());
            view.ruler.mouseDrag(ruler.mouse(12.0, 4.0));
            view.ruler.mouseUp(ruler.mouse(12.0, 4.0));
            expect(EditableRuler::saved() == changes, "the changes stay as undo left them");
            expect(view.controller.getState().tempo.timeSignatureChanges == changes);
            expect(undo.canRedo(), "and can be redone");
        }

        beginTest("A change cannot be dragged past the last bar");
        {
            // The long bars make the timeline longer than it is without them.
            EditableRuler ruler({{2, 16, 4}});
            auto& view = ruler.view;
            const int bars =
                ProjectManager::getInstance().getCurrentProjectInfo().timelineLengthBars;
            const double end = view.controller.getState().timelineLengthBeats;
            view.ruler.mouseDown(ruler.mouse(4.0, 4.0));
            view.ruler.mouseDrag(ruler.mouse(4.0, end));
            view.ruler.mouseUp(ruler.mouse(4.0, end));
            expect(EditableRuler::saved() == TimeSignatureChanges{{bars, 16, 4}});
        }

        beginTest("Where two changes nearly touch, the number that shows is the one clicked");
        {
            EditableRuler ruler({{3, 1, 16}, {4, 4, 4}});
            constexpr double kFarOut = 4.0;
            ruler.view.scrollToBar(1, kFarOut);
            expectEquals(ruler.openEditor(8.0 * kFarOut / EditableRuler::kZoom).getText(),
                         juce::String("1/16"));
        }

        beginTest("Dragging a change moves it to another bar when it is dropped");
        {
            EditableRuler ruler(changes);
            auto& view = ruler.view;
            view.ruler.mouseDown(ruler.mouse(8.0, 8.0));
            view.ruler.mouseDrag(ruler.mouse(8.0, 4.4));
            const auto& tempo = view.controller.getState().tempo;
            const TimeSignatureChanges moved{{2, 7, 8}, {5, 4, 4}};
            expect(tempo.timeSignatureChanges == moved, "the ruler and grid follow the drag");
            expectEquals(tempo.movingChangeBar, 2);
            expect(EditableRuler::saved() == changes, "the project waits for the drop");
            view.ruler.mouseUp(ruler.mouse(8.0, 4.4));
            expect(EditableRuler::saved() == moved);
            expectEquals(tempo.movingChangeBar, 0);
            expect(undo.undo());
            expect(EditableRuler::saved() == changes, "one undo brings it back");
        }

        beginTest("A click on a change, or a drag back to its bar, is no edit");
        {
            EditableRuler ruler(changes);
            auto& view = ruler.view;
            undo.clearHistory();
            view.ruler.mouseDown(ruler.mouse(8.0, 8.0));
            view.ruler.mouseUp(ruler.mouse(8.0, 8.0));
            view.ruler.mouseDown(ruler.mouse(8.0, 8.0));
            view.ruler.mouseDrag(ruler.mouse(8.0, 4.4));
            view.ruler.mouseDrag(ruler.mouse(8.0, 8.4));
            view.ruler.mouseUp(ruler.mouse(8.0, 8.4));
            expect(EditableRuler::saved() == changes);
            expect(view.controller.getState().tempo.timeSignatureChanges == changes);
            expect(!undo.canUndo(), "nothing to undo");
        }
    }
};

static TimeSignatureGridTests timeSignatureGridTests;

}  // namespace magda
