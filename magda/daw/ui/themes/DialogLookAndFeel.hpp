// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "ActiveTheme.hpp"
#include "FontManager.hpp"
#include "LocalizedText.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"

namespace magda::daw::ui {

/**
 * @brief LookAndFeel for dialog windows — dark colour scheme, Inter font everywhere
 */
class DialogLookAndFeel : public juce::LookAndFeel_V4 {
  public:
    DialogLookAndFeel() : juce::LookAndFeel_V4(getDarkColourScheme()) {
        ActiveTheme::applyToLookAndFeel(*this);
    }
    ~DialogLookAndFeel() override = default;

    // ── TableHeaderComponent ────────────────────────────────────────────

    // LookAndFeel_V4's column, in the dialog font rather than JUCE's default. The
    // header's "highlightedColumn" property names a column drawn in the accent.
    void drawTableHeaderColumn(juce::Graphics& g, juce::TableHeaderComponent& header,
                               const juce::String& columnName, int columnId, int width, int height,
                               bool isMouseOver, bool isMouseDown, int columnFlags) override {
        const auto highlight = header.findColour(juce::TableHeaderComponent::highlightColourId);
        if (isMouseDown)
            g.fillAll(highlight);
        else if (isMouseOver)
            g.fillAll(highlight.withMultipliedAlpha(0.625f));

        const bool highlighted =
            static_cast<int>(header.getProperties()["highlightedColumn"]) == columnId;
        if (highlighted) {
            const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
            g.setColour(accent.withAlpha(0.15f));
            g.fillAll();
            g.setColour(accent);
            g.fillRect(0, height - 2, width, 2);
        }

        auto area = juce::Rectangle<int>(width, height).reduced(4, 0);
        g.setColour(highlighted ? ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY)
                                : header.findColour(juce::TableHeaderComponent::textColourId));

        if ((columnFlags & (juce::TableHeaderComponent::sortedForwards |
                            juce::TableHeaderComponent::sortedBackwards)) != 0) {
            const auto up = (columnFlags & juce::TableHeaderComponent::sortedForwards) != 0;
            const auto arrow = area.removeFromRight(height / 2).reduced(2).toFloat();
            juce::Path path;
            path.addTriangle(0.0f, 0.0f, 0.5f, up ? -0.8f : 0.8f, 1.0f, 0.0f);
            g.fillPath(
                path,
                path.getTransformToScaleToFit(
                    arrow.withSizeKeepingCentre(arrow.getWidth(), arrow.getWidth() * 0.6f), true));
        }

        g.setFont(FontManager::getInstance().getUIFontMedium(13.0f));
        g.drawFittedText(columnName, area, juce::Justification::centredLeft, 1);
    }

    // ── TextButton ──────────────────────────────────────────────────────

    void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& bgColour,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
        float cornerRadius = 3.0f;

        auto baseColour = bgColour;
        if (shouldDrawButtonAsDown)
            baseColour = baseColour.darker(0.2f);
        else if (shouldDrawButtonAsHighlighted)
            baseColour = baseColour.brighter(0.1f);

        g.setColour(baseColour);
        g.fillRoundedRectangle(bounds, cornerRadius);

        g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
        g.drawRoundedRectangle(bounds, cornerRadius, 1.0f);
    }

    juce::Font getTextButtonFont(juce::TextButton&, int /*buttonHeight*/) override {
        return FontManager::getInstance().getButtonFont(13.0f);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button, bool /*isMouseOverButton*/,
                        bool /*isButtonDown*/) override {
        auto font = FontManager::getInstance().getButtonFont(13.0f);
        g.setFont(font);
        const auto textColour =
            button
                .findColour(button.getToggleState() ? juce::TextButton::textColourOnId
                                                    : juce::TextButton::textColourOffId)
                .withMultipliedAlpha(button.isEnabled() ? 1.0f : 0.5f);
        g.setColour(textColour);

        auto bounds = button.getLocalBounds().toFloat();
        drawLocalizedText(g, button.getButtonText(), bounds, juce::Justification::centred,
                          textColour, false);
    }

    // ── ToggleButton ────────────────────────────────────────────────────

    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                          bool shouldDrawButtonAsHighlighted,
                          bool shouldDrawButtonAsDown) override {
        float fontSize = juce::jmin(15.0f, static_cast<float>(button.getHeight()) * 0.75f);
        float tickWidth = fontSize * 1.1f;

        drawTickBox(g, button, 4.0f, (static_cast<float>(button.getHeight()) - tickWidth) * 0.5f,
                    tickWidth, tickWidth, button.getToggleState(), button.isEnabled(),
                    shouldDrawButtonAsHighlighted, shouldDrawButtonAsDown);

        auto textColour = button.findColour(juce::ToggleButton::textColourId);
        g.setFont(FontManager::getInstance().getUIFont(fontSize));

        if (!button.isEnabled())
            textColour = textColour.withMultipliedAlpha(0.5f);

        drawLocalizedFittedText(g, button.getButtonText(),
                                button.getLocalBounds()
                                    .withTrimmedLeft(juce::roundToInt(tickWidth) + 10)
                                    .withTrimmedRight(2),
                                juce::Justification::centredLeft, 10, textColour);
    }

    // ── ComboBox ────────────────────────────────────────────────────────

    void drawComboBox(juce::Graphics& g, int width, int height, bool /*isButtonDown*/,
                      int /*buttonX*/, int /*buttonY*/, int /*buttonW*/, int /*buttonH*/,
                      juce::ComboBox& box) override {
        auto bounds = juce::Rectangle<int>(0, 0, width, height).toFloat();
        float cornerRadius = 2.0f;

        g.setColour(box.findColour(juce::ComboBox::backgroundColourId));
        g.fillRoundedRectangle(bounds, cornerRadius);

        g.setColour(box.findColour(juce::ComboBox::outlineColourId));
        g.drawRoundedRectangle(bounds.reduced(0.5f), cornerRadius, 1.0f);

        // Chevron arrow
        const float arrowHeight = 4.0f;
        const float arrowWidth = 6.0f;
        const float arrowX = width - arrowWidth - 8.0f;
        const float arrowY = height / 2.0f;

        juce::Path arrow;
        arrow.startNewSubPath(arrowX, arrowY - arrowHeight / 2.0f);
        arrow.lineTo(arrowX + arrowWidth / 2.0f, arrowY + arrowHeight / 2.0f);
        arrow.lineTo(arrowX + arrowWidth, arrowY - arrowHeight / 2.0f);

        g.setColour(ActiveTheme::getSecondaryTextColour());
        g.strokePath(arrow, juce::PathStrokeType(1.2f));
    }

    void positionComboBoxText(juce::ComboBox& box, juce::Label& label) override {
        const int arrowSpace = 18;
        label.setBounds(6, 0, box.getWidth() - arrowSpace, box.getHeight());
        label.setFont(FontManager::getInstance().getUIFont(13.0f));
    }

    juce::Font getComboBoxFont(juce::ComboBox& /*box*/) override {
        return FontManager::getInstance().getUIFont(13.0f);
    }

    // ── PopupMenu ───────────────────────────────────────────────────────

    juce::Font getPopupMenuFont() override {
        return FontManager::getInstance().getUIFont(13.0f);
    }

    void drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area, bool isSeparator,
                           bool isActive, bool isHighlighted, bool isTicked, bool hasSubMenu,
                           const juce::String& text, const juce::String& shortcutKeyText,
                           const juce::Drawable* icon, const juce::Colour* textColour) override {
        if (isSeparator) {
            auto separatorArea = area.reduced(5, 0).withHeight(1);
            g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
            g.fillRect(separatorArea);
            return;
        }

        auto textArea = area.reduced(8, 0);

        if (isHighlighted && isActive) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION).withAlpha(0.3f));
            g.fillRect(area);
        }

        const auto popupTextColour =
            textColour != nullptr
                ? *textColour
                : (isActive ? ActiveTheme::getTextColour() : ActiveTheme::getSecondaryTextColour());
        g.setColour(popupTextColour);
        g.setFont(getPopupMenuFont());
        drawLocalizedFittedText(g, text, textArea, juce::Justification::centredLeft, 1,
                                popupTextColour);

        juce::ignoreUnused(isTicked, hasSubMenu, shortcutKeyText, icon);
    }

    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override {
        g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
        g.fillRect(0, 0, width, height);
        g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
        g.drawRect(0, 0, width, height);
    }

    // ── Label ───────────────────────────────────────────────────────────

    juce::Font getLabelFont(juce::Label& label) override {
        // Respect fonts set directly via setFont(); fall back to Inter
        if (label.getFont() != juce::Font(juce::FontOptions()))
            return label.getFont();
        return FontManager::getInstance().getUIFont(14.0f);
    }

    void drawLabel(juce::Graphics& g, juce::Label& label) override {
        g.fillAll(label.findColour(juce::Label::backgroundColourId));

        if (!label.isBeingEdited()) {
            auto alpha = label.isEnabled() ? 1.0f : 0.5f;
            const auto font = getLabelFont(label);
            g.setFont(font);
            const auto textColour =
                label.findColour(juce::Label::textColourId).withMultipliedAlpha(alpha);
            g.setColour(textColour);

            auto textArea = getLabelBorderSize(label).subtractedFrom(label.getLocalBounds());
            drawLocalizedFittedText(
                g, label.getText(), textArea, label.getJustificationType(),
                juce::jmax(1, textArea.getHeight() / juce::roundToInt(font.getHeight())),
                textColour);
        }

        const auto outlineColourId = label.isBeingEdited() ? juce::Label::outlineWhenEditingColourId
                                                           : juce::Label::outlineColourId;
        if (label.isColourSpecified(outlineColourId)) {
            const auto outlineColour = label.findColour(outlineColourId);
            if (!outlineColour.isTransparent()) {
                g.setColour(outlineColour);
                g.drawRect(label.getLocalBounds());
            }
        }
    }

    // ── Slider ──────────────────────────────────────────────────────────

    juce::Label* createSliderTextBox(juce::Slider& slider) override {
        auto* label = juce::LookAndFeel_V4::createSliderTextBox(slider);
        label->setFont(FontManager::getInstance().getUIFont(12.0f));
        return label;
    }

    // ── TabbedComponent ─────────────────────────────────────────────────

    void drawTabButton(juce::TabBarButton& button, juce::Graphics& g, bool isMouseOver,
                       bool isMouseDown) override {
        auto area = button.getActiveArea();
        auto o = button.getTabbedButtonBar().getOrientation();
        auto isFrontTab = button.isFrontTab();

        // Background
        if (isFrontTab) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
        } else if (isMouseOver) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE_HOVER));
        } else {
            g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND_ALT));
        }
        g.fillRect(area);

        // Bottom accent for front tab, subtle separator for others
        if (o == juce::TabbedButtonBar::TabsAtTop || o == juce::TabbedButtonBar::TabsAtBottom) {
            if (isFrontTab) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
                if (o == juce::TabbedButtonBar::TabsAtTop)
                    g.fillRect(area.getX(), area.getBottom() - 2, area.getWidth(), 2);
                else
                    g.fillRect(area.getX(), area.getY(), area.getWidth(), 2);
            } else {
                // Bottom border for non-selected tabs
                g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
                if (o == juce::TabbedButtonBar::TabsAtTop)
                    g.fillRect(area.getX(), area.getBottom() - 1, area.getWidth(), 1);
                else
                    g.fillRect(area.getX(), area.getY(), area.getWidth(), 1);
            }
        }

        // Text
        auto tabTextColour =
            isFrontTab ? ActiveTheme::getTextColour() : ActiveTheme::getSecondaryTextColour();
        if (isMouseDown)
            tabTextColour = tabTextColour.brighter(0.2f);

        g.setColour(tabTextColour);
        g.setFont(FontManager::getInstance().getUIFontMedium(13.0f));
        drawLocalizedFittedText(g, button.getButtonText(), button.getTextArea(),
                                juce::Justification::centred, 1, tabTextColour);
    }

    void drawTabAreaBehindFrontButton(juce::TabbedButtonBar&, juce::Graphics&, int, int) override {
        // Intentionally empty — tab backgrounds are fully handled by drawTabButton()
    }

    // ── Singleton ───────────────────────────────────────────────────────

    static DialogLookAndFeel& getInstance() {
        static DialogLookAndFeel instance;
        return instance;
    }

    std::unique_ptr<juce::AlertWindow> createAlertWindowForOptions(
        const juce::MessageBoxOptions& options) override {
        return createMagdaAlertWindow(options);
    }

    juce::Font getAlertWindowFont() override {
        return alertFieldLabelFont();
    }

    juce::Font getAlertWindowMessageFont() override {
        return alertTextFont();
    }

    void drawAlertBox(juce::Graphics& g, juce::AlertWindow& alert,
                      const juce::Rectangle<int>& textArea, juce::TextLayout& layout) override {
        if (auto* magdaAlert = dynamic_cast<MagdaAlertWindow*>(&alert))
            magdaAlert->paintShell(g);
        else
            juce::LookAndFeel_V4::drawAlertBox(g, alert, textArea, layout);
    }

  private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DialogLookAndFeel)
};

}  // namespace magda::daw::ui
