// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/ui/themes/FontManager.hpp"
#include "magda/daw/ui/themes/MainLookAndFeel.hpp"

class UIFontTest final : public juce::UnitTest {
  public:
    UIFontTest() : juce::UnitTest("UI Font Tests", "magda") {}

    void runTest() override {
        FontState restore;
        auto& fonts = magda::FontManager::getInstance();
        auto& config = magda::Config::getInstance();
        fonts.initialize();
        config.setUIFontFamily({});
        config.setUIFontScale(1.0);
        magda::MainLookAndFeel look;

        beginTest("Text that names no font gets the UI typeface (#3847)");
        const auto plain = look.getTypefaceForFont(juce::Font(juce::FontOptions(12.0f)));
        const auto bold =
            look.getTypefaceForFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        expect(plain != nullptr && plain == fonts.getDefaultTypeface(false));
        expect(bold != nullptr && bold == fonts.getDefaultTypeface(true));
        expect(plain != bold);
        expect(plain->getName().startsWith("Inter"));

        beginTest("Tooltips follow the font scale (#3847)");
        const juce::Rectangle<int> screen(0, 0, 2000, 1000);
        const auto boundsAt = [&](double scale) {
            config.setUIFontScale(scale);
            return look.getTooltipBounds("Loop the selection", {10, 10}, screen);
        };
        const auto normal = boundsAt(1.0);
        const auto large = boundsAt(1.5);
        expect(large.getWidth() > normal.getWidth());
        expect(large.getHeight() > normal.getHeight());
        expect(screen.contains(large));
    }

  private:
    struct FontState {
        ~FontState() {
            auto& config = magda::Config::getInstance();
            config.setUIFontFamily(family);
            config.setUIFontScale(scale);
            if (!wasInitialized)
                magda::FontManager::getInstance().shutdown();
        }
        std::string family = magda::Config::getInstance().getUIFontFamily();
        double scale = magda::Config::getInstance().getUIFontScale();
        bool wasInitialized = magda::FontManager::getInstance().isInitialized();
    };
};

static UIFontTest uiFontTest;
