// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>

namespace magda::daw::ui {

/** @brief What the console shows while the chat has no model: how to get one, or hide it (#3924).
 */
class ChatSetupLine : public juce::Component {
  public:
    ChatSetupLine();

    int getIdealHeight(int width) {
        return flow(width, false);
    }

    void resized() override;
    void lookAndFeelChanged() override;

  private:
    /// Places the text and links in rows; returns the height they take.
    int flow(int width, bool place);
    void applyColours();
    void showSettings(const char* page);

    juce::Label text_;
    std::array<juce::HyperlinkButton, 3> links_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChatSetupLine)
};

}  // namespace magda::daw::ui
