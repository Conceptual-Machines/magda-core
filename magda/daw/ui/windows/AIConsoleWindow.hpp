// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

#include "ui/components/common/FloatingHostWindow.hpp"
#include "ui/panels/content/PanelContentHost.hpp"

namespace magda::daw::ui {

/**
 * @brief The AI console floating over the main window (#3835).
 *
 * Shows the one console there is, taken live from the side panel that had it. Closing hides the
 * window, so the conversation and a running request go on.
 */
class AIConsoleWindow : public FloatingHostWindow, private PanelContentHost {
  public:
    AIConsoleWindow();
    ~AIConsoleWindow() override;

    /** @brief Show the console with the keyboard focus in its input box. */
    void open();

    /** @brief The console, or null while a side panel has it. */
    PanelContent* content() const {
        return content_.get();
    }

    std::function<void()> onVisibilityChanged;

    void closeButtonPressed() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void visibilityChanged() override;

  private:
    std::unique_ptr<PanelContent> releaseContent(PanelContentType type) override;
    void ensureContent();
    void restoreBounds();
    void rememberBounds() const;

    std::unique_ptr<PanelContent> content_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AIConsoleWindow)
};

}  // namespace magda::daw::ui
