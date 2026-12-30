// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Bars, grid lines and snapping across time signature changes (#3858).

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>

#include "magda/daw/api/project_api_live.hpp"
#include "magda/daw/core/TimeSignatureEdits.hpp"
#include "magda/daw/core/TimeSignatureMap.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/state/TimelineState.hpp"

using namespace magda;

namespace {

/// 4/4, then 7/8 from bar 3 (beat 8), then 3/4 from bar 6 (beat 18.5).
const std::vector<ProjectTimeSignatureChange> kChanges{{3, 7, 8}, {6, 3, 4}};

double snapped(const TimeSignatureMap& map, const GridQuantize& grid, double zoom, double beat) {
    return GridConstants::nearestGridLine(map, grid, zoom, 50, beat);
}

GridQuantize fixedGrid(int numerator, int denominator) {
    GridQuantize grid;
    grid.autoGrid = false;
    grid.numerator = numerator;
    grid.denominator = denominator;
    return grid;
}

struct ProjectSignatureGuard {
    ProjectSignatureGuard() {
        ProjectManager::getInstance().setTimeSignatureChanges({});
    }
    ~ProjectSignatureGuard() {
        ProjectManager::getInstance().setTimeSignatureChanges({});
    }
};

}  // namespace

TEST_CASE("Bars start where the time signatures before them put them", "[time_signature]") {
    const TimeSignatureMap map(4, 4, kChanges);
    REQUIRE(map.sections().size() == 3);
    CHECK(map.barStart(-1) == -4.0);
    CHECK(map.barStart(2) == 8.0);
    CHECK(map.barStart(3) == 11.5);
    CHECK(map.barStart(5) == 18.5);
    CHECK(map.barStart(7) == 24.5);

    CHECK(map.barAt(-0.5) == -1);
    CHECK(map.barAt(7.99) == 1);
    CHECK(map.barAt(8.0) == 2);
    CHECK(map.barAt(18.4) == 4);
    CHECK(map.barAt(18.5) == 5);
    CHECK(map.firstBarFrom(8.0) == 2);
    CHECK(map.firstBarFrom(8.1) == 3);
    CHECK(map.firstBarFrom(18.0) == 5);

    CHECK(map.at(7.9).numerator == 4);
    CHECK(map.at(8.0).numerator == 7);
    CHECK(map.at(100.0).numerator == 3);
}

TEST_CASE("Bar positions convert both ways across changes", "[time_signature]") {
    const TimeSignatureMap map(4, 4, kChanges);
    const auto position = map.toBarsBeatsTicks(12.25);  // half an eighth into bar 4's second eighth
    CHECK(position.bars == 3);
    CHECK(position.beats == 1);
    CHECK(position.ticks == 240);
    for (double beat = 0.0; beat < 40.0; beat += 0.125)
        CHECK(map.fromBarsBeatsTicks(map.toBarsBeatsTicks(beat)) == Catch::Approx(beat));
}

TEST_CASE("Bars after odd bar lengths keep their number", "[time_signature]") {
    // A bar of 7/12 has no exact length in beats.
    const TimeSignatureMap map(7, 12, {{20, 5, 6}, {47, 4, 4}});
    for (int bar = 0; bar < 200; ++bar) {
        CAPTURE(bar);
        CHECK(map.barAt(map.barStart(bar)) == bar);
        CHECK(map.firstBarFrom(map.barStart(bar)) == bar);
    }
}

TEST_CASE("Snapping lands on the bars of each time signature", "[time_signature][grid]") {
    const TimeSignatureMap map(4, 4, kChanges);
    const auto bars = GridQuantize{};
    // Far enough out that the grid is whole bars.
    CHECK(snapped(map, bars, 17.0, 9.0) == 8.0);
    CHECK(snapped(map, bars, 17.0, 10.0) == 11.5);
    CHECK(snapped(map, bars, 17.0, 17.5) == 18.5);
    CHECK(snapped(map, bars, 17.0, 20.5) == 21.5);
    CHECK(snapped(map, bars, 17.0, 6.5) == 8.0);
    CHECK(snapped(map, bars, 17.0, -3.0) == -4.0);
}

TEST_CASE("A multi-bar grid counts its bars from bar 1", "[time_signature][grid]") {
    // Four pixels a beat: four bars of 4/4 and eight of 3/4 a line. Bar 9 is at beat 8 + 6 * 3.
    const TimeSignatureMap map(4, 4, {{3, 3, 4}});
    const auto& later = map.sections().back();
    const double step = GridConstants::computeGridInterval({}, 4.0, later, 50);
    const int bars = static_cast<int>(std::round(step / 3.0));
    REQUIRE(bars > 1);
    CHECK((map.barAt(later.gridOrigin(step))) % bars == 0);
    for (double beat = 9.0; beat < 200.0; beat += 1.3) {
        const double line = snapped(map, {}, 4.0, beat);
        CAPTURE(beat, line);
        CHECK((line == 0.0 || map.barAt(line) % bars == 0));
    }
}

TEST_CASE("A fixed grid restarts at a change", "[time_signature][grid]") {
    const TimeSignatureMap map(4, 4, {{2, 7, 8}, {3, 4, 4}});  // beats 4 and 7.5
    const auto quarters = fixedGrid(1, 4);
    CHECK(snapped(map, quarters, 50.0, 7.1) == 7.0);
    CHECK(snapped(map, quarters, 50.0, 7.3) == 7.5);
    CHECK(snapped(map, quarters, 50.0, 8.4) == 8.5);
}

TEST_CASE("Snapping passes a time signature shorter than its grid step", "[time_signature][grid]") {
    // One bar of 2/4 between 4/4 bars, on a grid many bars wide.
    const TimeSignatureMap map(4, 4, {{2, 2, 4}, {3, 4, 4}});
    const double step = GridConstants::computeGridInterval({}, 2.0, map.sections().back(), 50);
    const int bars = static_cast<int>(std::round(step / 4.0));
    REQUIRE(bars > 2);
    CHECK(snapped(map, {}, 2.0, 5.0) == 0.0);
    CHECK(snapped(map, {}, 2.0, map.barStart(bars) - 1.0) == map.barStart(bars));
}

TEST_CASE("One time signature snaps as it always has", "[time_signature][grid]") {
    const auto grid = GENERATE(GridQuantize{}, fixedGrid(1, 4), fixedGrid(1, 12), fixedGrid(3, 8));
    const double zoom = GENERATE(0.7, 6.0, 20.0, 333.0);
    const auto [numerator, denominator] =
        GENERATE(std::pair{4, 4}, std::pair{7, 8}, std::pair{6, 8}, std::pair{5, 4});
    const TimeSignatureMap map(numerator, denominator);
    const double step = GridConstants::computeGridInterval(grid, zoom, map.sections().front(), 50);
    for (double beat = -9.7; beat < 90.0; beat += 0.37) {
        CAPTURE(beat, step);
        CHECK(snapped(map, grid, zoom, beat) == Catch::Approx(std::round(beat / step) * step));
    }
}

TEST_CASE("The timeline state follows the project's time signature changes",
          "[time_signature][timeline]") {
    const ProjectSignatureGuard guard;
    TimelineController controller;
    ProjectInfo info;
    info.timelineLengthBars = 10;
    info.timeSignatureChanges = kChanges;
    controller.restoreProjectState(info);
    CHECK(controller.getState().tempo.timeSignatureChanges == kChanges);
    CHECK(controller.getState().timelineLengthBeats == 33.5);  // 8 + 3 * 3.5 + 5 * 3
    CHECK(controller.getState().tempo.barLengthAt(9.0) == 3.5);

    controller.dispatch(SetTimeSignatureChangesEvent{{{6, 3, 4}, {1, 5, 4}, {3, 7, 8}}});
    CHECK(controller.getState().tempo.timeSignatureChanges == kChanges);

    controller.dispatch(SetTimeSignatureChangesEvent{{{4, 6, 8}}});
    const std::vector<ProjectTimeSignatureChange> moved{{4, 6, 8}};
    CHECK(controller.getState().tempo.timeSignatureChanges == moved);
    CHECK(ProjectManager::getInstance().getCurrentProjectInfo().timeSignatureChanges == moved);

    controller.restoreProjectState(ProjectInfo{});
    CHECK(controller.getState().tempo.timeSignatureChanges.empty());
}

TEST_CASE("The timeline keeps its length in bars when a time signature changes",
          "[time_signature][timeline]") {
    const ProjectSignatureGuard guard;
    const int bars = ProjectManager::getInstance().getCurrentProjectInfo().timelineLengthBars;
    TimelineController controller;
    ProjectInfo info;
    info.timelineLengthBars = bars;
    controller.restoreProjectState(info);
    controller.dispatch(SetLoopRegionBeatsEvent{0.0, bars * 4.0});

    controller.dispatch(SetTimeSignatureChangesEvent{{{3, 2, 4}}});
    const auto& state = controller.getState();
    CHECK(state.timelineLengthBeats == 8.0 + (bars - 2) * 2.0);
    CHECK(state.loop.endBeats == bars * 4.0);

    controller.dispatch(SetTimeSignatureChangesEvent{});
    CHECK(state.timelineLengthBeats == bars * 4.0);
}

TEST_CASE("A grid cell ends where a time signature change cuts it short",
          "[time_signature][grid]") {
    const ProjectSignatureGuard guard;
    TimelineController controller;
    ProjectInfo info;
    info.timeSignatureChanges = {{2, 7, 8}, {3, 4, 4}};
    controller.restoreProjectState(info);
    controller.dispatch(SetGridQuantizeEvent{false, 1, 4});
    controller.dispatch(SetGridQuantizeEvent{false, 1, 4});  // the first keeps the auto grid's size
    const auto& state = controller.getState();
    using Cell = juce::Range<double>;
    CHECK(state.gridCellAt(6.0) == Cell(6.0, 7.0));
    CHECK(state.gridCellAt(7.0) == Cell(7.0, 7.5));
    CHECK(state.gridCellAt(7.4) == Cell(7.0, 7.5));
    CHECK(state.gridCellAt(7.5) == Cell(7.5, 8.5));

    CHECK(state.gridCellAt(std::nextafter(7.5, 0.0)) == Cell(7.5, 8.5));

    // Just before a line is the cell before it, however fine the grid.
    controller.dispatch(SetZoomEvent{51200.0});
    controller.dispatch(SetGridQuantizeEvent{true, 1, 4});
    const double step = state.getSnapBeatFraction(1.0);
    CHECK(state.gridCellAt(1.0 - 1.0e-6 * step).getStart() == 1.0 - step);

    // One bar of 2/4 on a whole-bar grid: no line falls in it, so the cell runs past it.
    const TimeSignatureMap map(4, 4, {{2, 2, 4}, {3, 4, 4}});
    CHECK(GridConstants::gridCell(map, {}, 20.0, 50, 5.0) == Cell(0.0, 6.0));
}

TEST_CASE("The grid step is the one where it is asked for", "[time_signature][grid]") {
    const ProjectSignatureGuard guard;
    TimelineController controller;
    ProjectInfo info;
    info.timeSignatureChanges = {{2, 3, 4}};
    controller.restoreProjectState(info);
    controller.dispatch(SetZoomEvent{20.0});
    const auto& state = controller.getState();
    CHECK(state.getSnapBeatFraction(0.0) == 4.0);
    CHECK(state.getSnapBeatFraction(4.0) == 3.0);
}

TEST_CASE("A project write of the changes goes through the timeline",
          "[time_signature][timeline]") {
    const ProjectSignatureGuard guard;
    TimelineController controller;
    ProjectApiLive project;
    project.setMeterDispatchers({}, {}, [&](std::vector<ProjectTimeSignatureChange> changes) {
        controller.dispatch(SetTimeSignatureChangesEvent{std::move(changes)});
    });
    project.setTimeSignatureChanges(kChanges);
    CHECK(controller.getState().tempo.timeSignatureChanges == kChanges);
    CHECK(project.getCurrentProjectInfo().timeSignatureChanges == kChanges);
}

TEST_CASE("A loop switched on without a range is one bar where it starts",
          "[time_signature][timeline]") {
    const ProjectSignatureGuard guard;
    TimelineController controller;
    ProjectInfo info;
    info.timeSignatureChanges = kChanges;
    controller.restoreProjectState(info);
    controller.dispatch(SetPlayheadPositionBeatsEvent{8.0});
    controller.dispatch(SetLoopEnabledEvent{true});
    CHECK(controller.getState().loop.startBeats == 8.0);
    CHECK(controller.getState().loop.endBeats == 11.5);
}

TEST_CASE("A change replaces the one on its bar, and taking it out leaves the rest",
          "[time_signature][edit]") {
    CHECK(withChange(kChanges, {4, 5, 4}) == TimeSignatureChanges{{3, 7, 8}, {4, 5, 4}, {6, 3, 4}});
    CHECK(withChange(kChanges, {3, 5, 4}) == TimeSignatureChanges{{3, 5, 4}, {6, 3, 4}});
    CHECK(withoutChange(kChanges, 3) == TimeSignatureChanges{{6, 3, 4}});
    CHECK(withoutChange(kChanges, 4) == kChanges);
}

TEST_CASE("A dragged change lands on the nearest bar that is free", "[time_signature][edit]") {
    // 7/8 taken from bar 3: 4/4 bars to beat 20, then 3/4.
    const auto others = withoutChange(kChanges, 3);
    const auto landing = [&](double beat) { return nearestFreeBar(4, 4, others, beat, 40); };
    CHECK(landing(8.0) == 3);
    CHECK(landing(9.9) == 3);
    CHECK(landing(10.1) == 4);
    CHECK(landing(0.0) == 2);  // bar 1 is the project's own
    CHECK(landing(-50.0) == 2);
    CHECK(landing(19.0) == 5);  // bar 6 is taken; its near side is bar 5
    CHECK(landing(22.0) == 7);  // and its far side bar 7
    CHECK(landing(1000.0) == 40);
    CHECK(nearestFreeBar(4, 4, others, 80.0, 6) == 5);  // the timeline ends with bar 6
    CHECK(nearestFreeBar(4, 4, {}, 0.0, 1) == std::nullopt);
}

TEST_CASE("A typed time signature is read or refused", "[time_signature][edit]") {
    CHECK(parseTimeSignature("7/8") == TimeSignatureValue{7, 8});
    CHECK(parseTimeSignature(" 12 / 16 ") == TimeSignatureValue{12, 16});
    for (const auto* text :
         {"", "7", "7/", "/8", "0/4", "4/0", "17/4", "4/32", "7/6", "4/3", "7/8/9", "a/4"})
        CHECK(parseTimeSignature(text) == std::nullopt);
}

TEST_CASE("Previewing a dragged change leaves the project alone", "[time_signature][edit]") {
    const ProjectSignatureGuard guard;
    TimelineController controller;
    ProjectInfo info;
    info.timeSignatureChanges = kChanges;
    ProjectManager::getInstance().setTimeSignatureChanges(kChanges);
    controller.restoreProjectState(info);

    const TimeSignatureChanges moved{{4, 7, 8}, {6, 3, 4}};
    controller.dispatch(PreviewTimeSignatureChangesEvent{moved, 4});
    CHECK(controller.getState().tempo.timeSignatureChanges == moved);
    CHECK(controller.getState().tempo.movingChangeBar == 4);
    CHECK(ProjectManager::getInstance().getCurrentProjectInfo().timeSignatureChanges == kChanges);

    controller.dispatch(PreviewTimeSignatureChangesEvent{kChanges, 0});
    CHECK(controller.getState().tempo.timeSignatureChanges == kChanges);
    CHECK(controller.getState().tempo.movingChangeBar == 0);
}
