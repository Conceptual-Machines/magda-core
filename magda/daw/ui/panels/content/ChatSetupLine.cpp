// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ChatSetupLine.hpp"

#include "../../../core/Config.hpp"
#include "../../../core/StringTable.hpp"
#include "../../components/common/FloatingHostWindow.hpp"
#include "../../dialogs/settings/SettingsLink.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kRowHeight = 22;
constexpr int kGap = 14;
}  // namespace

ChatSetupLine::ChatSetupLine() {
    const auto font = FontManager::getInstance().getUIFont(13.0f);
    text_.setFont(font);
    text_.setText(tr("ai_chat.setup"), juce::dontSendNotification);
    text_.setBorderSize({});
    addAndMakeVisible(text_);

    const std::array<const char*, 3> names{"ai_chat.setup.key", "ai_chat.setup.server",
                                           "ai_chat.setup.off"};
    for (std::size_t i = 0; i < links_.size(); ++i) {
        links_[i].setButtonText(tr(names[i]));
        links_[i].setFont(font, false, juce::Justification::centredLeft);
        links_[i].setTooltip({});
        addAndMakeVisible(links_[i]);
    }
    links_[0].onClick = [this] { showSettings("Providers"); };
    links_[1].onClick = [this] { showSettings("Assistant"); };
    links_[2].onClick = [] {
        // Later, since turning the console off deletes this button.
        juce::MessageManager::callAsync([] {
            auto& config = Config::getInstance();
            config.setAIConsoleMode(AIConsoleMode::Off);
            config.save();
        });
    };
    applyColours();
}

void ChatSetupLine::showSettings(const char* page) {
    // The floating console stays above every window and would cover the page it opens.
    if (auto* console = findParentComponentOfClass<FloatingHostWindow>())
        console->setVisible(false);
    openSettings(SettingsSectionId::AI, page);
}

void ChatSetupLine::applyColours() {
    text_.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
    for (auto& link : links_)
        link.setColour(juce::HyperlinkButton::textColourId, ActiveTheme::getAccentColour());
}

void ChatSetupLine::lookAndFeelChanged() {
    applyColours();
}

int ChatSetupLine::flow(int width, bool place) {
    const auto font = text_.getFont();
    int x = 0, y = 0;
    const auto add = [&](juce::Component& part, const juce::String& words) {
        const int needed =
            juce::jmin(width, juce::GlyphArrangement::getStringWidthInt(font, words) + 4);
        if (x > 0 && x + needed > width) {
            x = 0;
            y += kRowHeight;
        }
        if (place)
            part.setBounds(x, y, needed, kRowHeight);
        x += needed + kGap;
    };
    add(text_, text_.getText());
    for (auto& link : links_)
        add(link, link.getButtonText());
    return y + kRowHeight;
}

void ChatSetupLine::resized() {
    flow(getWidth(), true);
}

}  // namespace magda::daw::ui
