// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/automation/AutomationCurveEditor.hpp"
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
    }
};

static CurveEditorRebuildJuceTest curveEditorRebuildJuceTest;
