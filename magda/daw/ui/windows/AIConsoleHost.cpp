// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AIConsoleHost.hpp"

#include <utility>

#include "AIConsoleWindow.hpp"
#include "ui/panels/TabbedPanel.hpp"

namespace magda::daw::ui {

namespace {
constexpr auto kConsole = PanelContentType::AIChatConsole;
}

AIConsoleHost::AIConsoleHost(SidePanels panels)
    : panels_(std::move(panels)), mode_(Config::getInstance().getAIConsoleMode()) {
    Config::getInstance().addListener(this);
    PanelController::getInstance().addListener(this);
}

AIConsoleHost::~AIConsoleHost() {
    PanelController::getInstance().removeListener(this);
    Config::getInstance().removeListener(this);
}

void AIConsoleHost::toggle() {
    if (mode_ == AIConsoleMode::Floating && isOpen())
        window_->setVisible(false);
    else
        open();
}

void AIConsoleHost::refresh() {
    const bool open = isOpen();
    if (std::exchange(reportedOpen_, open) != open && onOpenChanged)
        onOpenChanged(open);
}

void AIConsoleHost::configChanged() {
    const auto mode = Config::getInstance().getAIConsoleMode();
    if (mode == mode_)
        return;

    const bool wasOpen = isOpen();
    // Set first: moving the tab saves Config, which calls back here.
    mode_ = mode;
    if (window_ != nullptr)
        window_->setVisible(false);
    PanelController::getInstance().syncAIConsoleTab();
    if (wasOpen)
        open();
    if (onModeChanged)
        onModeChanged(mode);
    refresh();
}

void AIConsoleHost::panelStateChanged(PanelLocation, const PanelState&) {
    refresh();
}

bool AIConsoleHost::isOpen() const {
    if (mode_ == AIConsoleMode::Floating)
        return window_ != nullptr && window_->isVisible();
    if (mode_ == AIConsoleMode::Off)
        return false;
    const auto& controller = PanelController::getInstance();
    const auto location = controller.sidePanelWith(kConsole);
    if (!location)
        return false;
    const auto& panel = controller.getPanelState(*location);
    return !panel.collapsed && panel.getActiveContentType() == kConsole &&
           panels_.isShown(*location);
}

void AIConsoleHost::open() {
    if (mode_ == AIConsoleMode::Floating)
        openWindow();
    else if (mode_ == AIConsoleMode::Docked)
        openPanel();
}

void AIConsoleHost::openWindow() {
    if (window_ == nullptr) {
        window_ = std::make_unique<AIConsoleWindow>();
        window_->onVisibilityChanged = [this] { refresh(); };
    }
    window_->open();
}

void AIConsoleHost::openPanel() {
    auto& controller = PanelController::getInstance();
    const auto location = controller.sidePanelWith(kConsole);
    if (!location)
        return;
    panels_.show(*location);
    controller.setCollapsed(*location, false);
    controller.setActiveTabByType(*location, kConsole);
    // Puts the keyboard focus in the input box, now that the panel shows it.
    if (auto* console = panels_.at(*location).getActiveContent())
        console->onActivated();
    refresh();
}

}  // namespace magda::daw::ui
