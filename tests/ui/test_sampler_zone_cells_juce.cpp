// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/ui/components/chain/custom_ui/SamplerZoneList.hpp"

/** The variation cells of the Sampler's zone list (#3916). */

using namespace magda;
using daw::ui::SamplerZoneList;
using daw::ui::SamplerZoneRow;

namespace {

/** @brief A zone list on its VAR tab, whose edits come back as they do from the device. */
struct Zones {
    explicit Zones(std::vector<int> variations) {
        for (const int variation : variations) {
            daw::audio::SamplerZoneSettings zone;
            zone.variation = variation;
            zones.push_back(zone);
        }
        // On the desktop and tall enough for every row, or a click lands outside it.
        list.setSize(236, 400);
        list.addToDesktop(juce::ComponentPeer::windowIsTemporary);
        list.setVisible(true);
        list.onEdit = [this](int index, const daw::audio::SamplerZoneSettings& zone) {
            ++edits;
            zones[static_cast<size_t>(index)] = zone;
            list.setZones(zones, 0);
        };
        list.setZones(zones, 0);
        list.mouseDown(at(list, {list.getWidth() * 7 / 8, 10}));
    }

    static juce::MouseEvent at(juce::Component& c, juce::Point<int> position) {
        const auto now = juce::Time::getCurrentTime();
        return {juce::Desktop::getInstance().getMainMouseSource(),
                position.toFloat(),
                juce::ModifierKeys::leftButtonModifier,
                0.0f,
                0.0f,
                0.0f,
                0.0f,
                0.0f,
                &c,
                &c,
                now,
                position.toFloat(),
                now,
                1,
                false};
    }

    static void collect(juce::Component& parent, std::vector<SamplerZoneRow*>& rows) {
        for (auto* child : parent.getChildren()) {
            if (auto* row = dynamic_cast<SamplerZoneRow*>(child))
                rows.push_back(row);
            collect(*child, rows);
        }
    }

    SamplerZoneRow& row(int index) {
        std::vector<SamplerZoneRow*> rows;
        collect(list, rows);
        return *rows[static_cast<size_t>(index)];
    }

    /// Clicks the cell @p cell places from the left; -1 is All.
    void click(int index, int cell) {
        auto& target = row(index);
        const auto area = target.variationCells().numbersArea();
        const int pitch = area.getWidth() / target.variationCells().visible();
        target.mouseUp(at(target, {area.getX() + cell * pitch + 8, area.getCentreY()}));
    }

    std::vector<daw::audio::SamplerZoneSettings> zones;
    SamplerZoneList list;
    int edits = 0;
};

class SamplerZoneCellsTest final : public juce::UnitTest {
  public:
    SamplerZoneCellsTest() : juce::UnitTest("Sampler Zone Cells Tests", "magda") {}

    void runTest() override {
        test::runWithCleanJuceState([this] {
            beginTest("A click on a number, All or + sets the variation");
            Zones ui({1, 2, 0});
            expectEquals(ui.row(0).variationCells().total(), 3);
            ui.click(0, 1);
            expectEquals(ui.zones[0].variation, 2);
            ui.click(0, 1);
            expectEquals(ui.zones[0].variation, 2);
            expectEquals(ui.edits, 1);
            ui.click(0, -1);
            expectEquals(ui.zones[0].variation, 0);
            ui.click(2, 2);
            expectEquals(ui.zones[2].variation, 3);
            expectEquals(ui.row(0).variationCells().total(), 4);
        });

        test::runWithCleanJuceState([this] {
            beginTest("Cells that do not fit scroll, and + stays in reach");
            Zones ui({1, 2, 3, 4, 5, 6, 7});
            expectEquals(ui.row(0).variationCells().total(), 8);
            expectEquals(ui.row(0).variationCells().visible(), 5);
            ui.click(6, 4);
            expectEquals(ui.zones[6].variation, 5);

            juce::MouseWheelDetails wheel{};
            wheel.deltaX = -2.0f;
            auto& row = ui.row(0);
            row.mouseWheelMove(Zones::at(row, {150, 10}), wheel);
            // Six variations now, so the window ends with 3, 4, 5, 6 and +.
            ui.click(1, 0);
            expectEquals(ui.zones[1].variation, 3);
            ui.click(0, 4);
            expectEquals(ui.zones[0].variation, 7);
            // The new + came into view.
            ui.click(0, 4);
            expectEquals(ui.zones[0].variation, 8);
        });

        test::runWithCleanJuceState([this] {
            beginTest("A row does not listen to itself, which would hear each click twice");
            Zones ui({1, 2});
            auto& row = ui.row(0);
            row.addToDesktop(juce::ComponentPeer::windowIsTemporary);
            row.setVisible(true);
            const auto position =
                row.variationCells().numbersArea().getTopLeft() + juce::Point<int>(27, 8);
            int selects = 0;
            row.onSelect = [&selects](int) { ++selects; };
            auto* peer = row.getPeer();
            const auto send = [&](juce::Point<int> where, juce::ModifierKeys mods) {
                peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse,
                                       where.toFloat(), mods, 0.0f, 0.0f,
                                       juce::Time::currentTimeMillis());
            };
            for (const auto where : {position, juce::Point<int>(20, 14)}) {
                send(where, {});
                send(where, juce::ModifierKeys::leftButtonModifier);
                send(where, {});
            }
            expectEquals(ui.edits, 1);
            expectEquals(ui.zones[0].variation, 2);
            expectEquals(selects, 1);
        });
    }
};

SamplerZoneCellsTest samplerZoneCellsTest;

}  // namespace
