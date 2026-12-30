// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AIConsoleWindow.hpp"

#include "core/Config.hpp"
#include "core/StringTable.hpp"
#include "ui/panels/content/PanelContentFactory.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kDefaultWidth = 460;
constexpr int kDefaultHeight = 560;
constexpr int kMinWidth = 320;
constexpr int kMinHeight = 360;
constexpr int kMinOnScreen = 80;  // of a remembered window, each way, to put it back there
}  // namespace

AIConsoleWindow::AIConsoleWindow()
    : FloatingHostWindow(tr("ai_console.title"), juce::DocumentWindow::closeButton) {
    setResizable(true, true);
    setResizeLimits(kMinWidth, kMinHeight, 2000, 2000);
    restoreBounds();
    floatOverMainWindow(*this);
}

AIConsoleWindow::~AIConsoleWindow() {
    onVisibilityChanged = nullptr;
    rememberBounds();
    clearContentComponent();
}

void AIConsoleWindow::open() {
#if JUCE_LINUX
    // Hiding an X11 window drops its "above" state, which JUCE sets only on a new native window.
    if (!isVisible()) {
        setAlwaysOnTop(false);
        floatOverMainWindow(*this);
    }
#endif
    ensureContent();
    setVisible(true);
    toFront(true);
    if (content_ != nullptr)
        content_->onActivated();
}

void AIConsoleWindow::closeButtonPressed() {
    setVisible(false);
}

bool AIConsoleWindow::keyPressed(const juce::KeyPress& key) {
    if (key == juce::KeyPress::escapeKey) {
        setVisible(false);
        return true;
    }
    return FloatingHostWindow::keyPressed(key);
}

void AIConsoleWindow::visibilityChanged() {
    FloatingHostWindow::visibilityChanged();
    if (!isVisible())
        rememberBounds();
    if (onVisibilityChanged)
        onVisibilityChanged();
}

void AIConsoleWindow::ensureContent() {
    if (content_ != nullptr)
        return;
    content_ = takeContentFromOtherHost(PanelContentType::AIChatConsole);
    if (content_ == nullptr)
        content_ =
            PanelContentFactory::getInstance().createContent(PanelContentType::AIChatConsole);
    if (content_ == nullptr)
        return;
    content_->onUnusedEscape = [this] {
        setVisible(false);
        return true;
    };
    content_->setVisible(true);
    setContentNonOwned(content_.get(), false);
}

std::unique_ptr<PanelContent> AIConsoleWindow::releaseContent(PanelContentType type) {
    if (content_ == nullptr || content_->getContentType() != type)
        return nullptr;
    clearContentComponent();
    content_->onUnusedEscape = nullptr;
    return std::move(content_);
}

void AIConsoleWindow::restoreBounds() {
    const auto saved =
        juce::Rectangle<int>::fromString(juce::String(Config::getInstance().getAIConsoleBounds()));
    const auto& displays = juce::Desktop::getInstance().getDisplays();
    const auto visible = saved.getIntersection(displays.getTotalBounds(true));
    if (visible.getWidth() >= kMinOnScreen && visible.getHeight() >= kMinOnScreen)
        setBoundsConstrained(saved);
    else
        centreWithSize(kDefaultWidth, kDefaultHeight);
}

void AIConsoleWindow::rememberBounds() const {
    Config::getInstance().setAIConsoleBounds(getBounds().toString().toStdString());
}

}  // namespace magda::daw::ui
