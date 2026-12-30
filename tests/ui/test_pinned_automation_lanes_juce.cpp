// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/ui/components/automation/AutomationLaneComponent.hpp"
#include "magda/daw/ui/components/automation/AutomationMenu.hpp"
#include "magda/daw/ui/components/automation/PinnedAutomationLanes.hpp"

/** The tempo lane under the ruler, the master's lanes above its row, and a control's lane menu. */

using namespace magda;

namespace {

ControlTarget masterVolume() {
    ControlTarget target;
    target.kind = ControlTarget::Kind::TrackVolume;
    target.devicePath = ChainNodePath::trackLevel(MASTER_TRACK_ID);
    return target;
}

juce::MouseEvent mouseAt(juce::Component& component, float y, float pressedY) {
    const auto now = juce::Time::getCurrentTime();
    return {juce::Desktop::getInstance().getMainMouseSource(),
            {5.0f, y},
            juce::ModifierKeys::leftButtonModifier,
            juce::MouseInputSource::defaultPressure,
            juce::MouseInputSource::defaultOrientation,
            juce::MouseInputSource::defaultRotation,
            juce::MouseInputSource::defaultTiltX,
            juce::MouseInputSource::defaultTiltY,
            &component,
            &component,
            now,
            {5.0f, pressedY},
            now,
            1,
            y != pressedY};
}

AutomationLaneId showLane(const ControlTarget& target) {
    auto& manager = AutomationManager::getInstance();
    const auto id = manager.getOrCreateLane(target, AutomationLaneType::Absolute);
    manager.setLaneVisible(id, true);
    return id;
}

juce::StringArray itemNames(const juce::PopupMenu& menu) {
    juce::StringArray names;
    for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
        if (!it.getItem().isSeparator)
            names.add(it.getItem().text);
    return names;
}

bool isTicked(const juce::PopupMenu& menu, const juce::String& name) {
    for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
        if (it.getItem().text == name)
            return it.getItem().isTicked;
    return false;
}

class PinnedAutomationLanesTest final : public juce::UnitTest {
  public:
    PinnedAutomationLanesTest() : juce::UnitTest("Pinned automation lanes", "magda") {}

    void runTest() override {
        run("Tempo is in the project's band and master volume in the master's",
            [this] { testEachLaneHasOneBand(); });
        run("A band has no height until a lane shows", [this] { testHeight(); });
        run("The tempo lane resizes at its bottom, a master lane at its top",
            [this] { testResizeEdge(); });
        run("Only a change of its own height moves the tracks", [this] { testHeightReports(); });
        run("A lane taller than its room keeps its resize handle inside", [this] { testLimit(); });
        run("A lane resizes from its header", [this] { testHeaderResize(); });
        run("Undoing a delete replaces a lane shown since", [this] { testUndoAfterShow(); });
        run("A control's menu shows, hides, bypasses and deletes its lane",
            [this] { testLaneMenu(); });
        run("Showing one lane ends Hide All", [this] { testShowEndsHideAll(); });
    }

  private:
    void run(const juce::String& name, const std::function<void()>& body) {
        beginTest(name);
        test::runWithCleanJuceState([&] {
            AutomationManager::getInstance().setGlobalLaneVisibility(true);
            body();
            AutomationManager::getInstance().setGlobalLaneVisibility(true);
        });
    }

    void choose(const ControlTarget& target, const juce::String& name) {
        const auto menu = automationLaneMenu(target);
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
            if (it.getItem().text == name) {
                it.getItem().action();
                return;
            }
        expect(false, "no item " + name);
    }

    void testEachLaneHasOneBand() {
        const auto volume = showLane(masterVolume());
        const auto tempo = showLane(ControlTarget::tempo());
        expect(visiblePinnedLanes(PinnedBand::Project) == std::vector{tempo});
        expect(visiblePinnedLanes(PinnedBand::Master) == std::vector{volume});
    }

    void testHeight() {
        auto& manager = AutomationManager::getInstance();
        expectEquals(pinnedBandHeight(PinnedBand::Project, 1.0), 0);
        const auto tempo = showLane(ControlTarget::tempo());
        expect(pinnedBandHeight(PinnedBand::Project, 1.0) > 0);
        expectEquals(pinnedBandHeight(PinnedBand::Master, 1.0), 0);
        manager.setGlobalLaneVisibility(false);
        expectEquals(pinnedBandHeight(PinnedBand::Project, 1.0), 0, "Hide All covers it");
        manager.setGlobalLaneVisibility(true);
        manager.setLaneVisible(tempo, false);
        expectEquals(pinnedBandHeight(PinnedBand::Project, 1.0), 0);
    }

    void testResizeEdge() {
        showLane(ControlTarget::tempo());
        showLane(masterVolume());
        for (const auto band : {PinnedBand::Project, PinnedBand::Master}) {
            PinnedAutomationContentPanel panel(band);
            panel.setTimelineWidth(400);
            auto* lane = dynamic_cast<AutomationLaneComponent*>(panel.getChildComponent(0));
            expect(lane != nullptr);
            if (lane == nullptr)
                continue;
            const auto handle = lane->getResizeHandleArea();
            if (band == PinnedBand::Project)
                expectEquals(handle.getBottom(), lane->getHeight());
            else
                expectEquals(handle.getY(), 0);
        }
    }

    void testHeightReports() {
        auto& manager = AutomationManager::getInstance();
        const auto early = showLane(ControlTarget::tempo());
        {
            PinnedAutomationContentPanel shown(PinnedBand::Project);
            int hides = 0;
            shown.onBandHeightChanged = [&] { ++hides; };
            manager.setLaneVisible(early, false);
            expectEquals(hides, 1, "a lane already there when the panel was made");
        }
        manager.deleteLane(early);

        PinnedAutomationContentPanel panel(PinnedBand::Project);
        panel.setTimelineWidth(400);
        int reports = 0;
        panel.onBandHeightChanged = [&] { ++reports; };

        const auto tempo = showLane(ControlTarget::tempo());
        expect(reports > 0, "it appeared");
        reports = 0;
        manager.setLaneHeight(tempo, 120);
        expectEquals(reports, 1, "it grew");
        showLane(masterVolume());
        manager.setLaneSnapValue(tempo, true);
        expectEquals(reports, 1, "neither changes its height");
        manager.deleteLane(tempo);
        expectEquals(reports, 2, "it went");
        expectEquals(panel.getHeight(), 0);
    }

    void testLimit() {
        const auto tempo = showLane(ControlTarget::tempo());
        AutomationManager::getInstance().setLaneHeight(tempo, 300);
        PinnedAutomationContentPanel panel(PinnedBand::Project);
        panel.setTimelineWidth(400);
        panel.setHeightLimit(120);
        expectEquals(panel.getHeight(), 120);
        expectEquals(panel.getChildComponent(0)->getHeight(), 120);
        panel.setHeightLimit(1000);
        expectEquals(panel.getHeight(), pinnedBandHeight(PinnedBand::Project, 1.0));
    }

    void testHeaderResize() {
        auto& manager = AutomationManager::getInstance();
        const auto dragBy = [&](PinnedAutomationHeaderPanel& header, int from, int by) {
            const auto start = static_cast<float>(from);
            header.mouseDown(mouseAt(header, start, start));
            const auto drag = mouseAt(header, start + static_cast<float>(by), start);
            header.mouseDrag(drag);
            header.mouseUp(drag);
        };
        const auto tempo = showLane(ControlTarget::tempo());
        const auto volume = showLane(masterVolume());
        for (const auto id : {tempo, volume})
            manager.setLaneHeight(id, 100);

        PinnedAutomationHeaderPanel top(PinnedBand::Project);
        const int height = pinnedBandHeight(PinnedBand::Project, 1.0);
        top.setSize(200, height);
        top.setVisible(true);
        dragBy(top, height - 2, 30);
        expectEquals(manager.getLane(tempo)->height, 130, "its bottom edge, downwards");
        dragBy(top, 10, 30);
        expectEquals(manager.getLane(tempo)->height, 130, "not from its title");

        // The edge follows the pointer, and a short lane's buttons leave it free.
        manager.setLaneHeight(tempo, 40);
        top.setVerticalZoom(0.5);
        const int shortLane = pinnedBandHeight(PinnedBand::Project, 0.5);
        for (int x = 0; x < 200; ++x)
            expect(top.getComponentAt(x, shortLane - 4) == &top);
        dragBy(top, shortLane - 2, 30);
        expectEquals(manager.getLane(tempo)->height, 100, "twice the pixels at half the zoom");
        top.setVerticalZoom(1.0);
        manager.setLaneHeight(tempo, 130);

        // Drawn as if it were 100 tall, a drag starts from what shows.
        top.setHeightLimit(height);
        dragBy(top, height - 2, -20);
        expectEquals(manager.getLane(tempo)->height, 80);

        PinnedAutomationHeaderPanel master(PinnedBand::Master);
        master.setSize(200, pinnedBandHeight(PinnedBand::Master, 1.0));
        dragBy(master, 2, -30);
        expectEquals(manager.getLane(volume)->height, 130, "its top edge, upwards");

        // The lane below starts with its edge, which the short lane above leaves free.
        auto pan = masterVolume();
        pan.kind = ControlTarget::Kind::TrackPan;
        showLane(pan);
        manager.setLaneHeight(volume, 40);
        master.setVerticalZoom(0.5);
        master.setSize(200, pinnedBandHeight(PinnedBand::Master, 0.5));
        master.setVisible(true);
        const int second = AutomationLaneComponent::HEADER_HEIGHT + 20 +
                           AutomationLaneComponent::RESIZE_HANDLE_HEIGHT;
        for (int x = 0; x < 200; ++x)
            expect(master.getComponentAt(x, second + 2) == &master);
    }

    void testUndoAfterShow() {
        const auto target = ControlTarget::tempo();
        const auto id = showLane(target);
        choose(target, "Delete Automation Lane");
        choose(target, "Show Automation Lane");
        expect(UndoManager::getInstance().undo());
        expect(visiblePinnedLanes(PinnedBand::Project) == std::vector{id});
    }

    void testLaneMenu() {
        auto& manager = AutomationManager::getInstance();
        const auto target = ControlTarget::tempo();
        expect(itemNames(automationLaneMenu(target)) == juce::StringArray{"Show Automation Lane"});

        choose(target, "Show Automation Lane");
        const auto id = manager.getLaneForTarget(target);
        expect(manager.getLane(id) != nullptr && manager.getLane(id)->visible);
        expect(itemNames(automationLaneMenu(target)) ==
               juce::StringArray{"Hide Automation Lane", "Bypass Automation",
                                 "Delete Automation Lane"});

        choose(target, "Hide Automation Lane");
        expect(!manager.getLane(id)->visible);
        expect(itemNames(automationLaneMenu(target))[0] == "Show Automation Lane");

        expect(!isTicked(automationLaneMenu(target), "Bypass Automation"));
        choose(target, "Bypass Automation");
        expect(isTicked(automationLaneMenu(target), "Bypass Automation"));
        choose(target, "Bypass Automation");
        expect(!isTicked(automationLaneMenu(target), "Bypass Automation"));

        choose(target, "Delete Automation Lane");
        expect(manager.getLaneForTarget(target) == INVALID_AUTOMATION_LANE_ID);
        expect(UndoManager::getInstance().undo());
        expect(manager.getLaneForTarget(target) != INVALID_AUTOMATION_LANE_ID, "undo restores it");
    }

    void testShowEndsHideAll() {
        auto& manager = AutomationManager::getInstance();
        const auto target = ControlTarget::tempo();
        showLane(target);
        manager.setGlobalLaneVisibility(false);
        choose(target, "Show Automation Lane");
        expect(!visiblePinnedLanes(PinnedBand::Project).empty());
    }
};

PinnedAutomationLanesTest pinnedAutomationLanesTest;

}  // namespace
