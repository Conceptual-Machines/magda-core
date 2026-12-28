// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <utility>

#include "ActiveTheme.hpp"
#include "FontManager.hpp"
#include "LocalizedText.hpp"
#include "ThemedComboBox.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"

namespace magda {

class MainLookAndFeel : public juce::LookAndFeel_V4 {
  public:
    static constexpr int kTitleBarHeight = 22;

    MainLookAndFeel() = default;
    ~MainLookAndFeel() override = default;

    /// JUCE asks the default look for every typeface, so text that names no font gets the UI one.
    juce::Typeface::Ptr getTypefaceForFont(const juce::Font& font) override {
        if (font.getTypefaceName() == juce::Font::getDefaultSansSerifFontName())
            if (auto typeface = FontManager::getInstance().getDefaultTypeface(font.isBold()))
                return typeface;
        return juce::LookAndFeel_V4::getTypefaceForFont(font);
    }

    // JUCE lays tooltips out in a font of its own, so both the size and the drawing are replaced.
    juce::Rectangle<int> getTooltipBounds(const juce::String& text, juce::Point<int> screenPos,
                                          juce::Rectangle<int> parentArea) override {
        const auto layout = layoutTooltip(text, juce::Colours::black);
        const int w = static_cast<int>(std::ceil(layout.getWidth())) + 14;
        const int h = static_cast<int>(std::ceil(layout.getHeight())) + 6;
        const bool leftOf = screenPos.x > parentArea.getCentreX();
        const bool above = screenPos.y > parentArea.getCentreY();
        return juce::Rectangle<int>(leftOf ? screenPos.x - (w + 12) : screenPos.x + 24,
                                    above ? screenPos.y - (h + 6) : screenPos.y + 6, w, h)
            .constrainedWithin(parentArea);
    }

    void drawTooltip(juce::Graphics& g, const juce::String& text, int width, int height) override {
        constexpr float kCornerSize = 5.0f;
        const auto bounds = juce::Rectangle<int>(width, height).toFloat();
        g.setColour(findColour(juce::TooltipWindow::backgroundColourId));
        g.fillRoundedRectangle(bounds, kCornerSize);
        g.setColour(findColour(juce::TooltipWindow::outlineColourId));
        g.drawRoundedRectangle(bounds.reduced(0.5f), kCornerSize, 1.0f);
        layoutTooltip(text, findColour(juce::TooltipWindow::textColourId)).draw(g, bounds);
    }

    juce::Font getPopupMenuFont() override {
        return FontManager::getInstance().getUIFont(13.0f);
    }

    // Every dropdown without a look of its own, alert windows' included, is drawn in the theme.
    void drawComboBox(juce::Graphics& g, int width, int height, bool /*isButtonDown*/,
                      int /*buttonX*/, int /*buttonY*/, int /*buttonW*/, int /*buttonH*/,
                      juce::ComboBox& box) override {
        themed_combo_box::draw(g, width, height, box);
    }

    void positionComboBoxText(juce::ComboBox& box, juce::Label& label) override {
        themed_combo_box::positionText(box, label);
    }

    juce::Font getComboBoxFont(juce::ComboBox& /*box*/) override {
        return themed_combo_box::font();
    }

    void drawDocumentWindowTitleBar(juce::DocumentWindow& window, juce::Graphics& g, int w, int h,
                                    int titleSpaceX, int titleSpaceW, const juce::Image* icon,
                                    bool drawTitleTextOnLeft) override {
        if (w * h == 0)
            return;

        const bool isActive = window.isActiveWindow();

        g.setColour(getCurrentColourScheme().getUIColour(
            juce::LookAndFeel_V4::ColourScheme::widgetBackground));
        g.fillAll();

        auto font = FontManager::getInstance().getUIFontMedium(static_cast<float>(h) * 0.55f);
        g.setFont(font);

        auto textW = juce::GlyphArrangement::getStringWidthInt(font, window.getName());
        int iconW = 0;
        int iconH = 0;
        if (icon != nullptr) {
            iconH = static_cast<int>(font.getHeight());
            iconW = icon->getWidth() * iconH / icon->getHeight() + 4;
        }

        textW = juce::jmin(titleSpaceW, textW + iconW);
        int textX = drawTitleTextOnLeft ? titleSpaceX : juce::jmax(titleSpaceX, (w - textW) / 2);
        if (textX + textW > titleSpaceX + titleSpaceW)
            textX = titleSpaceX + titleSpaceW - textW;

        if (icon != nullptr) {
            const auto drawnIconW = juce::jmin(iconW, textW);
            if (drawnIconW > 0) {
                g.setOpacity(isActive ? 1.0f : 0.6f);
                g.drawImageWithin(*icon, textX, (h - iconH) / 2, drawnIconW, iconH,
                                  juce::RectanglePlacement::centred, false);
                textX += drawnIconW;
            }
            textW = juce::jmax(0, textW - drawnIconW);
        }

        g.setOpacity(isActive ? 1.0f : 0.6f);
        if (window.isColourSpecified(juce::DocumentWindow::textColourId) ||
            isColourSpecified(juce::DocumentWindow::textColourId))
            g.setColour(window.findColour(juce::DocumentWindow::textColourId));
        else
            g.setColour(getCurrentColourScheme().getUIColour(
                juce::LookAndFeel_V4::ColourScheme::defaultText));

        g.drawText(window.getName(), textX, 0, textW, h, juce::Justification::centredLeft, true);
    }

    juce::Button* createDocumentWindowButton(int buttonType) override {
        juce::Path shape;
        const float crossThickness = 0.15f;
        const auto glyph = ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);

        if (buttonType == juce::DocumentWindow::closeButton) {
            shape.addLineSegment({0.0f, 0.0f, 1.0f, 1.0f}, crossThickness);
            shape.addLineSegment({1.0f, 0.0f, 0.0f, 1.0f}, crossThickness);
            return new GlyphButton("close", glyph, shape, shape);
        }
        if (buttonType == juce::DocumentWindow::minimiseButton) {
            shape.addLineSegment({0.0f, 0.5f, 1.0f, 0.5f}, crossThickness);
            return new GlyphButton("minimise", glyph, shape, shape);
        }
        if (buttonType == juce::DocumentWindow::maximiseButton) {
            shape.addLineSegment({0.5f, 0.0f, 0.5f, 1.0f}, crossThickness);
            shape.addLineSegment({0.0f, 0.5f, 1.0f, 0.5f}, crossThickness);

            juce::Path fullscreenShape;
            fullscreenShape.startNewSubPath(45.0f, 100.0f);
            fullscreenShape.lineTo(0.0f, 100.0f);
            fullscreenShape.lineTo(0.0f, 0.0f);
            fullscreenShape.lineTo(100.0f, 0.0f);
            fullscreenShape.lineTo(100.0f, 45.0f);
            fullscreenShape.addRectangle(45.0f, 45.0f, 100.0f, 100.0f);
            juce::PathStrokeType(30.0f).createStrokedPath(fullscreenShape, fullscreenShape);

            return new GlyphButton("maximise", glyph, shape, fullscreenShape);
        }
        jassertfalse;
        return nullptr;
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
    static juce::TextLayout layoutTooltip(const juce::String& text, juce::Colour colour) {
        constexpr float kMaxWidth = 400.0f;
        juce::TextLayout layout;
        layout.createLayoutWithBalancedLineLengths(
            daw::ui::makeLocalizedTextRuns(text, FontManager::getInstance().getUIFontMedium(13.0f),
                                           colour, juce::Justification::centred,
                                           juce::AttributedString::WordWrap::byChar),
            kMaxWidth);
        return layout;
    }

    class GlyphButton : public juce::Button {
      public:
        GlyphButton(const juce::String& name, juce::Colour c, juce::Path normal, juce::Path toggled)
            : juce::Button(name),
              colour(c),
              normalShape(std::move(normal)),
              toggledShape(std::move(toggled)) {}

        void paintButton(juce::Graphics& g, bool isHighlighted, bool isDown) override {
            auto background = juce::Colours::grey;
            if (auto* rw = findParentComponentOfClass<juce::ResizableWindow>())
                if (auto* lf = dynamic_cast<juce::LookAndFeel_V4*>(&rw->getLookAndFeel()))
                    background = lf->getCurrentColourScheme().getUIColour(
                        juce::LookAndFeel_V4::ColourScheme::widgetBackground);

            g.fillAll(background);

            g.setColour((!isEnabled() || isDown) ? colour.withAlpha(0.6f) : colour);

            if (isHighlighted) {
                g.fillAll();
                g.setColour(background);
            }

            const auto& p = getToggleState() ? toggledShape : normalShape;
            auto rect = juce::Justification(juce::Justification::centred)
                            .appliedToRectangle(juce::Rectangle<int>(getHeight(), getHeight()),
                                                getLocalBounds())
                            .toFloat()
                            .reduced(static_cast<float>(getHeight()) * 0.3f);
            g.fillPath(p, p.getTransformToScaleToFit(rect, true));
        }

      private:
        juce::Colour colour;
        juce::Path normalShape, toggledShape;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GlyphButton)
    };
};

}  // namespace magda
