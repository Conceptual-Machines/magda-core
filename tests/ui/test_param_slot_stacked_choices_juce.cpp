// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Choice buttons stack top to bottom when their labels don't fit across the cell (#3643).

#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

#include "magda/daw/ui/components/chain/params/ParamSlotComponent.hpp"
#include "magda/daw/ui/components/chain/params/ParamWidgetSetup.hpp"
#include "magda/daw/ui/themes/FontManager.hpp"

namespace {

using magda::daw::ui::ParamControlStyle;
using Slot = magda::daw::ui::ParamSlotComponent;

magda::ParameterInfo radioParam(std::vector<juce::String> choices, bool stack = false) {
    magda::ParameterInfo param;
    param.name = "Topology";
    param.scale = magda::ParameterScale::Discrete;
    param.choices = std::move(choices);
    param.radioChoices = true;
    param.stackChoices = stack;
    param.minValue = 0.0f;
    param.maxValue = static_cast<float>(param.choices.size() - 1);
    param.teMinValue = param.minValue;
    param.teMaxValue = param.maxValue;
    return param;
}

std::vector<juce::Rectangle<int>> choiceBounds(juce::Component& slot) {
    std::vector<juce::Rectangle<int>> bounds;
    for (int i = 0; i < slot.getNumChildComponents(); ++i)
        if (auto* button = dynamic_cast<juce::TextButton*>(slot.getChildComponent(i)))
            if (button->isVisible())
                bounds.push_back(button->getBounds());
    return bounds;
}

}  // namespace

class ParamSlotStackedChoicesTest final : public juce::UnitTest {
  public:
    ParamSlotStackedChoicesTest() : juce::UnitTest("Param Slot Stacked Choices Tests", "magda") {}

    void runTest() override {
        using namespace magda::daw::ui;

        beginTest("Bounds tile a row or a column with no gap at the far end");
        {
            const juce::Rectangle<int> area{10, 20, 101, 61};
            const auto row = choiceButtonBounds(area, 3, false);
            expectEquals(row.front().getX(), 10);
            expectEquals(row.back().getRight(), area.getRight());
            expectEquals(row[1].getX(), row[0].getRight());
            const auto column = choiceButtonBounds(area, 3, true);
            expectEquals(column.front().getY(), 20);
            expectEquals(column.back().getBottom(), area.getBottom());
            for (const auto& button : column)
                expectEquals(button.getWidth(), area.getWidth());
        }

        beginTest("A row fits when its widest label fits its segment, in the font it is drawn in");
        {
            // Measured, not assumed: the font differs between platforms.
            const auto font = magda::FontManager::getInstance().getUIFontBold(9.0f);
            const int widest = juce::GlyphArrangement::getStringWidthInt(font, "External");
            expect(choicesFitAcross({"Internal", "External"}, 2 * widest));
            expect(!choicesFitAcross({"Internal", "External"}, 2 * widest - 2));
        }

        for (const auto style :
             {ParamControlStyle::Knobs, ParamControlStyle::Sliders, ParamControlStyle::Text}) {
            beginTest(juce::String(controlStyleKey(style)) +
                      ": A clipped row becomes a column, each button the cell's width");
            {
                Slot slot{0};
                slot.setControlStyle(style);
                slot.setSize(120, 110);
                slot.setParameterInfo(
                    radioParam({"Feed-forward compression", "Feedback compression"}));
                const auto bounds = choiceBounds(slot);
                expectEquals(static_cast<int>(bounds.size()), 2);
                if (bounds.size() == 2) {
                    expectEquals(bounds[0].getX(), bounds[1].getX());
                    expectEquals(bounds[0].getWidth(), bounds[1].getWidth());
                    expectEquals(bounds[1].getY(), bounds[0].getBottom());
                }
            }

            beginTest(juce::String(controlStyleKey(style)) + ": Choices that fit stay a row");
            {
                Slot slot{0};
                slot.setControlStyle(style);
                slot.setSize(120, 110);
                slot.setParameterInfo(radioParam({"A", "B"}));
                const auto bounds = choiceBounds(slot);
                expectEquals(static_cast<int>(bounds.size()), 2);
                if (bounds.size() == 2) {
                    expectEquals(bounds[0].getY(), bounds[1].getY());
                    expectEquals(bounds[1].getX(), bounds[0].getRight());
                }
            }

            beginTest(juce::String(controlStyleKey(style)) +
                      ": A descriptor can ask for the column outright");
            {
                Slot slot{0};
                slot.setControlStyle(style);
                slot.setSize(120, 110);
                slot.setParameterInfo(radioParam({"A", "B"}, true));
                const auto bounds = choiceBounds(slot);
                expectEquals(static_cast<int>(bounds.size()), 2);
                if (bounds.size() == 2)
                    expectEquals(bounds[1].getY(), bounds[0].getBottom());
            }
        }
    }
};

static ParamSlotStackedChoicesTest paramSlotStackedChoicesTest;
