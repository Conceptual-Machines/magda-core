// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/automation/AutomationCurveEditor.hpp"
#include "magda/daw/ui/components/automation/AutomationLaneComponent.hpp"
#include "magda/daw/ui/components/common/curve/CurvePointComponent.hpp"

/**
 * Releasing a dragged automation point commits the move, and the editor rebuilds its points
 * inside that point's own onPointMoved. The released component must outlive the rebuild.
 */

using namespace magda;

namespace {

std::vector<CurvePointComponent*> pointsOf(juce::Component& editor) {
    std::vector<CurvePointComponent*> points;
    for (auto* child : editor.getChildren())
        if (auto* point = dynamic_cast<CurvePointComponent*>(child))
            points.push_back(point);
    return points;
}

juce::MouseEvent mouseEventAt(juce::Component& component, juce::ModifierKeys mods,
                              juce::Point<float> position, juce::Point<float> pressed) {
    const auto now = juce::Time::getCurrentTime();
    return {juce::Desktop::getInstance().getMainMouseSource(),
            position,
            mods,
            juce::MouseInputSource::defaultPressure,
            juce::MouseInputSource::defaultOrientation,
            juce::MouseInputSource::defaultRotation,
            juce::MouseInputSource::defaultTiltX,
            juce::MouseInputSource::defaultTiltY,
            &component,
            &component,
            now,
            pressed,
            now,
            1,
            position != pressed};
}

juce::MouseEvent rightClickAt(juce::Component& component, juce::Point<float> position) {
    return mouseEventAt(component, juce::ModifierKeys::rightButtonModifier, position, position);
}

juce::MouseEvent leftDragAt(juce::Component& component, juce::Point<float> position,
                            juce::Point<float> pressed) {
    return mouseEventAt(component, juce::ModifierKeys::leftButtonModifier, position, pressed);
}

}  // namespace

class CurveEditorRebuildJuceTest final : public juce::UnitTest {
  public:
    CurveEditorRebuildJuceTest() : juce::UnitTest("Curve Editor Rebuild Tests", "magda") {}

    void runTest() override {
        beginTest("A released point outlives the rebuild its own move commits");
        magda::test::runWithCleanJuceState([this] {
            const auto trackId = TrackManager::getInstance().createTrack("Lane", TrackType::Media);
            AutomationTarget target;
            target.kind = ControlTarget::Kind::TrackVolume;
            target.devicePath = ChainNodePath::trackLevel(trackId);
            auto& automation = AutomationManager::getInstance();
            const auto laneId = automation.createLane(target, AutomationLaneType::Absolute);
            automation.addPoint(laneId, 0.0, 0.2);
            automation.addPoint(laneId, 4.0, 0.8);
            automation.addPoint(laneId, 8.0, 0.4);

            AutomationCurveEditor editor(laneId);
            editor.setPixelsPerBeat(40.0);
            editor.setSize(800, 120);

            const auto before = pointsOf(editor);
            expect(before.size() >= 3, "the editor shows the lane's points");
            if (before.empty())
                return;
            auto* point = before.front();
            juce::Component::SafePointer<juce::Component> released(point);
            const auto pointId = point->getPointId();

            // What CurvePointComponent::mouseUp calls after a drag.
            point->onPointMoved(pointId, 2.0, 0.6);

            expect(released != nullptr, "the rebuild destroyed the component that started it");
            if (released != nullptr)
                expect(released->getParentComponent() == nullptr,
                       "the retired component still belongs to the editor");
            expectEquals(pointsOf(editor).size(), before.size(), "the rebuild lost points");

            const auto* lane = automation.getLane(laneId);
            expect(lane != nullptr);
            if (lane != nullptr) {
                const auto moved = std::ranges::find_if(lane->absolutePoints, [pointId](auto& p) {
                    return static_cast<uint32_t>(p.id) == pointId;
                });
                expect(moved != lane->absolutePoints.end());
                if (moved != lane->absolutePoints.end())
                    expectWithinAbsoluteError(moved->value, 0.6, 1e-6);
            }

            magda::test::drainJuceAsyncWork();
            expect(released == nullptr, "the retired component was never deleted");
        });

        beginTest("Right-clicking a lane with one point opens its menu");
        magda::test::runWithCleanJuceState([this] {
            const auto trackId = TrackManager::getInstance().createTrack("Lane", TrackType::Media);
            AutomationTarget target;
            target.kind = ControlTarget::Kind::TrackVolume;
            target.devicePath = ChainNodePath::trackLevel(trackId);
            auto& automation = AutomationManager::getInstance();
            const auto laneId = automation.createLane(target, AutomationLaneType::Absolute);
            if (automation.getLane(laneId)->absolutePoints.empty())
                automation.addPoint(laneId, 0.0, 0.2);

            AutomationCurveEditor editor(laneId);
            editor.setPixelsPerBeat(40.0);
            editor.setSize(800, 120);
            expectEquals(static_cast<int>(pointsOf(editor).size()), 1);

            editor.mouseDown(rightClickAt(editor, {400.0f, 60.0f}));
            expect(juce::PopupMenu::dismissAllActiveMenus(), "no menu opened");
            magda::test::drainJuceAsyncWork();
        });

        beginTest("Dragging along the lane header selects the points in the range");
        magda::test::runWithCleanJuceState([this] {
            auto& automation = AutomationManager::getInstance();
            const auto laneId =
                automation.createLane(ControlTarget::tempo(), AutomationLaneType::Absolute);
            for (const double beat : {4.0, 8.0, 12.0})
                automation.addPoint(laneId, beat, beat / 12.0);

            AutomationLaneComponent lane(laneId);
            lane.setPixelsPerBeat(40.0);
            lane.setSize(800, 120);

            const auto drag = [&lane](double fromBeat, double toBeat) {
                const auto at = [](double beat) {
                    return juce::Point<float>(
                        static_cast<float>(AutomationLaneComponent::SCALE_LABEL_WIDTH + beat * 40),
                        10.0f);
                };
                lane.mouseDown(leftDragAt(lane, at(fromBeat), at(fromBeat)));
                lane.mouseDrag(leftDragAt(lane, at(toBeat), at(fromBeat)));
                lane.mouseUp(leftDragAt(lane, at(toBeat), at(fromBeat)));
            };
            auto& selection = SelectionManager::getInstance();

            drag(3.0, 13.0);
            expectEquals(static_cast<int>(selection.getAutomationPointSelection().pointIds.size()),
                         3);
            drag(9.0, 7.0);
            expectEquals(static_cast<int>(selection.getAutomationPointSelection().pointIds.size()),
                         1, "a drag to the left selects too");
            drag(5.0, 7.0);
            expect(selection.getSelectionType() == SelectionType::AutomationLane,
                   "an empty range leaves only the lane selected");

            lane.snapBeatToGrid = [](double beat) { return std::round(beat / 4.0) * 4.0; };
            drag(3.0, 9.0);
            expectEquals(static_cast<int>(selection.getAutomationPointSelection().pointIds.size()),
                         2, "the range lands on the grid");
            drag(5.0, 6.5);
            expectEquals(static_cast<int>(selection.getAutomationPointSelection().pointIds.size()),
                         2, "both edges round out to the bar lines");
            lane.snapBeatToGrid = nullptr;

            // A pixel in the range, clear of the curve and the points.
            const auto pixel = [&lane] {
                return lane.createComponentSnapshot(lane.getLocalBounds())
                    .getPixelAt(AutomationLaneComponent::SCALE_LABEL_WIDTH + 90, 40);
            };
            const auto idle = pixel();
            const juce::Point<float> from(AutomationLaneComponent::SCALE_LABEL_WIDTH + 40.0f,
                                          10.0f);
            const auto to = from.translated(160.0f, 0.0f);
            lane.mouseDown(leftDragAt(lane, from, from));
            lane.mouseDrag(leftDragAt(lane, to, from));
            expect(pixel() != idle, "the drag draws the lasso over the curve");
            lane.mouseUp(leftDragAt(lane, to, from));
            expect(pixel() == idle, "the lasso goes when the drag ends");
        });
    }
};

static CurveEditorRebuildJuceTest curveEditorRebuildJuceTest;
