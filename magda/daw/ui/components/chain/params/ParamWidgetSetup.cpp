// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "params/ParamWidgetSetup.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/ParameterUtils.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/SmallButtonLookAndFeel.hpp"
#include "ui/themes/SmallComboBoxLookAndFeel.hpp"

namespace magda::daw::ui {

void configureSliderFormatting(TextSlider& slider, const magda::ParameterInfo& info) {
    slider.clearValueFormatter();
    slider.setParameterInfo(info);

    // DisplayTextProvider::format takes a plugin-native (raw) value. For
    // text entry, project from MAGDA-normalized samples back to raw so typed
    // plugin display values can be matched by probing.
    if (info.displayText) {
        auto provider = info.displayText;
        const magda::ParameterInfo& infoCopy = info;
        auto projectToTe = [infoCopy](double normalized) -> float {
            const auto model = magda::ParameterUtils::normalizedToModelValue(
                magda::ParameterNormalizedValue::clamped(static_cast<float>(normalized)), infoCopy);
            return magda::ParameterUtils::modelToTeValue(model, infoCopy);
        };
        // Reverse-lookup parser: strip unit suffix, parse number, find closest
        // normalized value by querying the plugin at sample points.
        slider.setValueParser([provider, projectToTe,
                               infoCopy](const juce::String& text) -> double {
            auto stripped = text.trim().retainCharacters("0123456789.-+eE");
            double target = stripped.getDoubleValue();
            int bestIdx = 0;
            double bestDist = std::numeric_limits<double>::max();
            constexpr int kSteps = 128;
            for (int i = 0; i <= kSteps; ++i) {
                float norm = static_cast<float>(i) / kSteps;
                float teRaw = projectToTe(static_cast<double>(norm));
                auto numPart = provider->format(teRaw).trim().retainCharacters("0123456789.-+eE");
                if (numPart.isEmpty())
                    continue;
                double dist = std::abs(numPart.getDoubleValue() - target);
                if (dist < bestDist) {
                    bestDist = dist;
                    bestIdx = i;
                }
            }
            const float normalized = static_cast<float>(bestIdx) / kSteps;
            return static_cast<double>(
                magda::ParameterUtils::normalizedToReal(normalized, infoCopy));
        });
        return;
    }

    // If we have a full value table from the plugin, use it for text entry.
    if (!info.valueTable.empty()) {
        // Reverse-lookup parser: strip any unit suffix, parse the number,
        // then find the closest value table entry by numeric distance.
        slider.setValueParser(
            [vt = info.valueTable, infoCopy = info](const juce::String& text) -> double {
                auto stripped = text.trim().retainCharacters("0123456789.-+eE");
                double target = stripped.getDoubleValue();
                int bestIdx = 0;
                double bestDist = std::numeric_limits<double>::max();
                for (int i = 0; i < static_cast<int>(vt.size()); ++i) {
                    auto numPart =
                        vt[static_cast<size_t>(i)].trim().retainCharacters("0123456789.-+eE");
                    if (numPart.isEmpty())
                        continue;
                    double dist = std::abs(numPart.getDoubleValue() - target);
                    if (dist < bestDist) {
                        bestDist = dist;
                        bestIdx = i;
                    }
                }
                const float normalized =
                    static_cast<float>(bestIdx) / juce::jmax(1, static_cast<int>(vt.size()) - 1);
                return static_cast<double>(
                    magda::ParameterUtils::normalizedToReal(normalized, infoCopy));
            });
        return;
    }
}

void configureBoolToggle(juce::ToggleButton& toggle, const magda::ParameterInfo& info,
                         std::function<void(double)> onValueChanged) {
    toggle.setColour(juce::ToggleButton::textColourId, ActiveTheme::getTextColour());
    toggle.setColour(juce::ToggleButton::tickColourId,
                     ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    toggle.onClick = [&toggle, cb = std::move(onValueChanged)]() {
        if (cb) {
            cb(toggle.getToggleState() ? 1.0 : 0.0);
        }
    };
    toggle.setToggleState(info.currentValue >= 0.5, juce::dontSendNotification);
    toggle.setButtonText("");
}

void configureMomentaryButton(MomentaryParamButton& button,
                              std::function<void(double)> onValueChanged) {
    button.release();
    button.setValueChangedCallback(std::move(onValueChanged));
    button.setButtonText("PUSH");
    button.setLookAndFeel(&SmallButtonLookAndFeel::getInstance());
    button.setColour(juce::TextButton::buttonColourId,
                     ActiveTheme::getColour(ActiveTheme::SURFACE));
    button.setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
}

void configureDiscreteCombo(juce::ComboBox& combo, const magda::ParameterInfo& info,
                            std::function<void(double)> onValueChanged) {
    combo.setLookAndFeel(&SmallComboBoxLookAndFeel::getInstance());
    combo.setColour(juce::ComboBox::backgroundColourId, juce::Colours::transparentBlack);
    combo.setColour(juce::ComboBox::textColourId, ActiveTheme::getTextColour());
    combo.setColour(juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
    combo.setJustificationType(juce::Justification::centred);

    combo.onChange = [&combo, cb = std::move(onValueChanged)]() {
        if (cb) {
            int selected = combo.getSelectedItemIndex();
            cb(static_cast<double>(selected));
        }
    };

    // ComboBox::clear() defaults to sendNotificationAsync. A slot is reused
    // across rebuilds, so from the second configure on the combo already holds
    // a selection and clearing it queues an onChange that lands AFTER the
    // items below are re-added and the current choice re-selected: the
    // callback then reads that selection and writes it back to the parameter
    // as if the user had picked it. That is how a Serum loaded with a saved
    // discrete config came back transposed after a view switch.
    combo.clear(juce::dontSendNotification);
    int id = 1;
    for (const auto& choice : info.choices) {
        combo.addItem(choice, id++);
    }

    combo.setSelectedItemIndex(magda::ParameterUtils::choiceIndexForModelValue(
                                   magda::ParameterModelValue{info.currentValue}, info),
                               juce::dontSendNotification);
}

bool isOffOnChoice(const magda::ParameterInfo& info) {
    return info.choices.size() == 2 && juce::String(info.choices[0]).equalsIgnoreCase("Off") &&
           juce::String(info.choices[1]).equalsIgnoreCase("On");
}

bool wantsSegmentedChoices(const magda::ParameterInfo& info) {
    return info.radioChoices && !info.choices.empty() &&
           static_cast<int>(info.choices.size()) <= kMaxSegmentedChoices;
}

void applyChoiceButtonColours(juce::TextButton& button) {
    button.setColour(juce::TextButton::buttonColourId,
                     ActiveTheme::getColour(ActiveTheme::BACKGROUND).brighter(0.10f));
    button.setColour(juce::TextButton::buttonOnColourId,
                     ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    button.setColour(juce::TextButton::textColourOffId, ActiveTheme::getSecondaryTextColour());
    button.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
}

void configureChoiceButton(juce::TextButton& button, const juce::String& text, int index, int count,
                           bool selected) {
    button.setButtonText(text);
    button.setLookAndFeel(&FlatTabButtonLookAndFeel::getInstance());
    // Selection is driven explicitly below, not by click-toggle or a radio
    // group: JUCE's radio handling leaves the previous segment lit as well.
    button.setClickingTogglesState(false);
    setChoiceButtonEdges(button, index, count, false);
    applyChoiceButtonColours(button);
    button.setToggleState(selected, juce::dontSendNotification);
}

bool choicesFitAcross(const std::vector<juce::String>& choices, int width) {
    if (choices.empty())
        return true;
    // FlatTabButtonLookAndFeel draws in this font across the whole button, with no inset.
    const auto font = FontManager::getInstance().getUIFontBold(9.0f);
    const int segment = width / static_cast<int>(choices.size());
    return std::ranges::all_of(choices, [&](const juce::String& label) {
        return juce::GlyphArrangement::getStringWidthInt(font, label) <= segment;
    });
}

std::vector<juce::Rectangle<int>> choiceButtonBounds(juce::Rectangle<int> area, int count,
                                                     bool column) {
    std::vector<juce::Rectangle<int>> bounds;
    // Each edge from the whole span, so rounding cannot leave a gap at the far end.
    const int span = column ? area.getHeight() : area.getWidth();
    const int origin = column ? area.getY() : area.getX();
    for (int i = 0; i < count; ++i) {
        const int start = origin + (span * i) / count;
        const int end = origin + (span * (i + 1)) / count;
        bounds.push_back(
            column ? juce::Rectangle<int>(area.getX(), start, area.getWidth(), end - start)
                   : juce::Rectangle<int>(start, area.getY(), end - start, area.getHeight()));
    }
    return bounds;
}

void setChoiceButtonEdges(juce::TextButton& button, int index, int count, bool column) {
    const int before = column ? juce::Button::ConnectedOnTop : juce::Button::ConnectedOnLeft;
    const int after = column ? juce::Button::ConnectedOnBottom : juce::Button::ConnectedOnRight;
    button.setConnectedEdges((index > 0 ? before : 0) | (index < count - 1 ? after : 0));
}

}  // namespace magda::daw::ui
