// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <memory>

#include "core/Config.hpp"
#include "ui/panels/state/PanelController.hpp"

namespace magda::daw::ui {

class AIChatConsoleContent;
class AIConsoleWindow;
class TabbedPanel;

/**
 * @brief Puts the AI console where Config says it lives, and opens and closes it there (#3834).
 *
 * There is one console: moving it between its window and a side panel hands over the live one.
 */
class AIConsoleHost : private ConfigListener, private PanelStateListener {
  public:
    /// The side panels, as the main window shows them.
    struct SidePanels {
        std::function<TabbedPanel&(PanelLocation)> at;
        std::function<bool(PanelLocation)> isShown;
        std::function<void(PanelLocation)> show;
    };

    explicit AIConsoleHost(SidePanels panels);
    ~AIConsoleHost() override;

    /** @brief Show or hide the floating console, or bring the docked one to the front. */
    void toggle();

    /**
     * @brief Open the console and listen while @p stillHeld says the key is down, or start and
     * stop listening when it is empty (#3944).
     */
    void talk(std::function<bool()> stillHeld);

    /** @brief Report again whether the console is open, after its panel was shown or hidden. */
    void refresh();

    std::function<void(AIConsoleMode)> onModeChanged;
    std::function<void(bool)> onOpenChanged;

  private:
    void configChanged() override;
    void panelStateChanged(PanelLocation location, const PanelState& state) override;

    bool isOpen() const;
    void open();
    void openWindow();
    void openPanel();
    AIChatConsoleContent* console() const;

    SidePanels panels_;
    AIConsoleMode mode_;
    bool reportedOpen_ = false;
    std::unique_ptr<AIConsoleWindow> window_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AIConsoleHost)
};

}  // namespace magda::daw::ui
