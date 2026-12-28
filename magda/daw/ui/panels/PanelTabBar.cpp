// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PanelTabBar.hpp"

#include "../themes/ActiveTheme.hpp"
#include "BinaryData.h"
#include "core/StringTable.hpp"
#include "state/PanelController.hpp"

namespace magda::daw::ui {

namespace {

const juce::String kTabDragPrefix = "magda.panelTab:";

PanelLocation otherSidePanel(PanelLocation location) {
    return location == PanelLocation::Left ? PanelLocation::Right : PanelLocation::Left;
}

// PanelLocation::Right is the panel on the left of the window, and Left the one on the right.
juce::String screenSideLabel(PanelLocation location, PanelContentType type) {
    const auto key =
        location == PanelLocation::Right ? "panels.tab_in_left_panel" : "panels.tab_in_right_panel";
    return tr(key).replace("{0}", getContentTypeName(type));
}

std::optional<PanelContentType> draggedTab(const juce::DragAndDropTarget::SourceDetails& details) {
    const auto description = details.description.toString();
    if (!description.startsWith(kTabDragPrefix))
        return std::nullopt;
    return contentTypeFromId(description.fromFirstOccurrenceOf(kTabDragPrefix, false, false));
}

// Helper to get SVG data for content type
struct SvgIconData {
    const char* data = nullptr;
    int size = 0;
};

SvgIconData getSvgForContentType(PanelContentType type) {
    switch (type) {
        case PanelContentType::PluginBrowser:
            return {BinaryData::iconpluginsboldm_svg, BinaryData::iconpluginsboldm_svgSize};
        case PanelContentType::MediaExplorer:
            return {BinaryData::iconbrowserboldm_svg, BinaryData::iconbrowserboldm_svgSize};
        case PanelContentType::PresetBrowser:
            return {BinaryData::iconpresetboldm_svg, BinaryData::iconpresetboldm_svgSize};
        case PanelContentType::Inspector:
            return {BinaryData::iconinspectorboldm_svg, BinaryData::iconinspectorboldm_svgSize};
        case PanelContentType::AIChatConsole:
            return {BinaryData::iconconsoleboldm_svg, BinaryData::iconconsoleboldm_svgSize};
        case PanelContentType::ScriptingConsole:
            return {BinaryData::script_svg, BinaryData::script_svgSize};
        case PanelContentType::TrackChain:
            return {BinaryData::plug_svg, BinaryData::plug_svgSize};
        case PanelContentType::PianoRoll:
            return {BinaryData::script_svg, BinaryData::script_svgSize};
        case PanelContentType::WaveformEditor:
            return {BinaryData::sinewave_svg, BinaryData::sinewave_svgSize};
        case PanelContentType::DrumGridClipView:
            return {BinaryData::script_svg, BinaryData::script_svgSize};
        case PanelContentType::ChordClipView:
            return {BinaryData::iconchordtrackboldm_svg, BinaryData::iconchordtrackboldm_svgSize};
        case PanelContentType::AudioClipProperties:
            return {BinaryData::knob_svg, BinaryData::knob_svgSize};
        case PanelContentType::Versions:
            return {BinaryData::iconversionsboldm_svg, BinaryData::iconversionsboldm_svgSize};
        case PanelContentType::Empty:
            break;
    }
    return {};
}
}  // namespace

PanelTabBar::PanelTabBar(PanelLocation location) : location_(location) {
    setName("Panel Tab Bar");
    setupCollapseButton();
    setupUnlockButtons();
}

void PanelTabBar::paint(juce::Graphics& g) {
    // Draw background
    g.fillAll(ActiveTheme::getPanelBackgroundColour().darker(0.1f));

    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_INFO);
    if (unlocked_) {
        g.setColour(accent.withAlpha(0.12f));
        g.fillRect(getLocalBounds());
        g.setColour(accent.withAlpha(0.6f));
        g.drawRect(getLocalBounds().reduced(2), 1);
    }

    // Draw top border
    g.setColour(ActiveTheme::getBorderColour());
    g.fillRect(0, 0, getWidth(), 1);

    if (dropIndex_ >= 0) {
        g.setColour(accent);
        g.fillRect(dropMarkerX() - 1, (getHeight() - BUTTON_SIZE) / 2, 2, BUTTON_SIZE);
    }
}

void PanelTabBar::resized() {
    // Reserve space for collapse button at the appropriate edge
    auto availableBounds = getLocalBounds();
    constexpr int collapseMargin = COLLAPSE_BUTTON_SIZE + 8;

    if (collapseButton_) {
        int btnY = (getHeight() - COLLAPSE_BUTTON_SIZE) / 2;

        if (location_ == PanelLocation::Left) {
            // PanelLocation::Left is used by RightPanel: collapse button on the LEFT edge
            collapseButton_->setBounds(4, btnY, COLLAPSE_BUTTON_SIZE, COLLAPSE_BUTTON_SIZE);
            availableBounds.removeFromLeft(collapseMargin);
        } else {
            // PanelLocation::Right is used by LeftPanel: collapse button on the RIGHT edge
            collapseButton_->setBounds(getWidth() - COLLAPSE_BUTTON_SIZE - 4, btnY,
                                       COLLAPSE_BUTTON_SIZE, COLLAPSE_BUTTON_SIZE);
            availableBounds.removeFromRight(collapseMargin);
        }
    }

    // Center the tab buttons in the remaining space
    if (currentTabs_.empty())
        return;

    auto numTabs = juce::jmin(static_cast<int>(currentTabs_.size()), MAX_TABS);
    const int numButtons = numTabs + (unlocked_ ? 2 : 0);
    const int spacing = unlocked_ ? UNLOCKED_BUTTON_SPACING : BUTTON_SPACING;
    int totalWidth = numButtons * BUTTON_SIZE + (numButtons - 1) * spacing;
    int startX = availableBounds.getX() + (availableBounds.getWidth() - totalWidth) / 2;
    int buttonY = (getHeight() - BUTTON_SIZE) / 2;
    const auto slot = [&](int i) {
        return juce::Rectangle<int>(startX + i * (BUTTON_SIZE + spacing), buttonY, BUTTON_SIZE,
                                    BUTTON_SIZE);
    };

    for (size_t i = 0; i < currentTabs_.size() && i < MAX_TABS; ++i) {
        if (tabButtons_[i])
            tabButtons_[i]->setBounds(slot(static_cast<int>(i)));
    }

    if (unlocked_ && addButton_ && doneButton_) {
        addButton_->setBounds(slot(numTabs));
        doneButton_->setBounds(slot(numTabs + 1));
    }
}

void PanelTabBar::setupUnlockButtons() {
    if (location_ == PanelLocation::Bottom)
        return;

    addButton_ = std::make_unique<SvgButton>("AddTab", BinaryData::add_svg,
                                             static_cast<size_t>(BinaryData::add_svgSize));
    addButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    addButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    addButton_->setTooltip(tr("panels.add_tab"));
    addButton_->onClick = [this]() { showAddMenu(); };
    addChildComponent(*addButton_);

    doneButton_ = std::make_unique<SvgButton>("LockTabs", BinaryData::check_svg,
                                              static_cast<size_t>(BinaryData::check_svgSize));
    doneButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::ACCENT_INFO));
    doneButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    doneButton_->setTooltip(tr("panels.lock_tabs"));
    doneButton_->onClick = [this]() { setUnlocked(false); };
    addChildComponent(*doneButton_);
}

void PanelTabBar::setUnlocked(bool unlocked) {
    if (location_ == PanelLocation::Bottom || unlocked_ == unlocked)
        return;

    unlocked_ = unlocked;
    addButton_->setVisible(unlocked);
    doneButton_->setVisible(unlocked);
    setWantsKeyboardFocus(unlocked);
    if (unlocked)
        grabKeyboardFocus();

    resized();
    repaint();
}

void PanelTabBar::showAddMenu() {
    auto& controller = PanelController::getInstance();
    const auto other = otherSidePanel(location_);
    const auto& here = controller.getPanelState(location_);
    const auto& there = controller.getPanelState(other);

    juce::PopupMenu menu;
    std::vector<PanelContentType> offered;
    for (auto type : here.tabs) {
        offered.push_back(type);
        menu.addItem(static_cast<int>(offered.size()), getContentTypeName(type), false, true);
    }

    const bool canMove =
        static_cast<int>(here.tabs.size()) < kMaxPanelTabs && there.tabs.size() > 1;
    for (auto type : there.tabs) {
        offered.push_back(type);
        menu.addItem(static_cast<int>(offered.size()), screenSideLabel(other, type), canMove);
    }

    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(addButton_.get()),
        [safeThis = juce::Component::SafePointer(this), offered, other](int result) {
            if (safeThis == nullptr || result <= 0 || result > static_cast<int>(offered.size()))
                return;
            PanelController::getInstance().moveTab(other, safeThis->location_,
                                                   offered[static_cast<size_t>(result - 1)]);
        });
}

int PanelTabBar::tabIndexOf(const juce::Component* component) const {
    for (size_t i = 0; i < tabButtons_.size(); ++i) {
        if (component != nullptr && tabButtons_[i].get() == component)
            return static_cast<int>(i);
    }
    return -1;
}

void PanelTabBar::mouseDown(const juce::MouseEvent& event) {
    if (location_ == PanelLocation::Bottom || !event.mods.isPopupMenu())
        return;

    suppressNextClick_ = tabIndexOf(event.eventComponent) >= 0;
    setUnlocked(!unlocked_);
}

void PanelTabBar::mouseDrag(const juce::MouseEvent& event) {
    const int index = tabIndexOf(event.eventComponent);
    if (!unlocked_ || index < 0 || !event.mouseWasDraggedSinceMouseDown())
        return;

    auto* container = juce::DragAndDropContainer::findParentDragContainerFor(this);
    if (container == nullptr || container->isDragAndDropActive())
        return;

    const auto id = getContentTypeId(currentTabs_[static_cast<size_t>(index)]);
    container->startDragging(kTabDragPrefix + id, tabButtons_[static_cast<size_t>(index)].get());
}

bool PanelTabBar::keyPressed(const juce::KeyPress& key) {
    if (unlocked_ && key == juce::KeyPress::escapeKey) {
        setUnlocked(false);
        return true;
    }
    return false;
}

bool PanelTabBar::isInterestedInDragSource(const SourceDetails& details) {
    return location_ != PanelLocation::Bottom && draggedTab(details).has_value();
}

int PanelTabBar::dropIndexAt(int x) const {
    for (size_t i = 0; i < currentTabs_.size() && i < MAX_TABS; ++i) {
        if (tabButtons_[i] && x < tabButtons_[i]->getBounds().getCentreX())
            return static_cast<int>(i);
    }
    return static_cast<int>(currentTabs_.size());
}

int PanelTabBar::dropMarkerX() const {
    const int gap = (unlocked_ ? UNLOCKED_BUTTON_SPACING : BUTTON_SPACING) / 2;
    const auto index = static_cast<size_t>(dropIndex_);
    if (index < currentTabs_.size() && index < MAX_TABS && tabButtons_[index])
        return tabButtons_[index]->getX() - gap;
    for (auto i = std::min(currentTabs_.size(), static_cast<size_t>(MAX_TABS)); i-- > 0;) {
        if (tabButtons_[i])
            return tabButtons_[i]->getRight() + gap;
    }
    return getWidth() / 2;
}

void PanelTabBar::itemDragMove(const SourceDetails& details) {
    const int index = dropIndexAt(details.localPosition.x);
    if (index != dropIndex_) {
        dropIndex_ = index;
        repaint();
    }
}

void PanelTabBar::itemDragExit(const SourceDetails& /*details*/) {
    dropIndex_ = -1;
    repaint();
}

void PanelTabBar::itemDropped(const SourceDetails& details) {
    const auto type = draggedTab(details);
    int index = dropIndexAt(details.localPosition.x);
    dropIndex_ = -1;
    repaint();
    if (!type)
        return;

    const auto& controller = PanelController::getInstance();
    const auto from = controller.getPanelState(location_).hasContentType(*type)
                          ? location_
                          : otherSidePanel(location_);

    // Deferred: the change rebuilds the tab buttons, and the dragged one is still
    // inside its own mouse-up dispatch.
    const auto to = location_;
    juce::MessageManager::callAsync([from, to, type = *type, index]() mutable {
        auto& panels = PanelController::getInstance();
        if (from != to) {
            panels.moveTab(from, to, type, index);
            return;
        }
        auto order = panels.getPanelState(to).tabs;
        const auto current = std::ranges::find(order, type);
        if (current == order.end())
            return;
        if (std::distance(order.begin(), current) < index)
            --index;
        order.erase(current);
        order.insert(order.begin() + std::clamp(index, 0, static_cast<int>(order.size())), type);
        panels.dispatch(ReorderTabsEvent{to, std::move(order)});
    });
}

void PanelTabBar::setupCollapseButton() {
    // Bottom panel collapse is handled by FooterBar
    if (location_ == PanelLocation::Bottom)
        return;

    // Initial state is expanded, so show "close" icon
    const char* svgData = (location_ == PanelLocation::Right)
                              ? BinaryData::iconpanelleftcloseboldm_svg
                              : BinaryData::iconpanelrightcloseboldm_svg;
    size_t svgSize = (location_ == PanelLocation::Right)
                         ? BinaryData::iconpanelleftcloseboldm_svgSize
                         : BinaryData::iconpanelrightcloseboldm_svgSize;

    collapseButton_ = std::make_unique<magda::SvgButton>("Collapse", svgData, svgSize);
    collapseButton_->setNormalColor(ActiveTheme::DEVICE_ICON);
    collapseButton_->setHoverColor(ActiveTheme::DEVICE_ICON_HOVER);
    collapseButton_->onClick = [this]() {
        if (onCollapseClicked)
            onCollapseClicked();
    };
    addAndMakeVisible(*collapseButton_);
}

void PanelTabBar::setCollapseState(bool collapsed) {
    collapsed_ = collapsed;
    updateCollapseIcon();
}

void PanelTabBar::updateCollapseIcon() {
    if (!collapseButton_)
        return;

    const char* svgData = nullptr;
    size_t svgSize = 0;

    if (location_ == PanelLocation::Right) {
        // LeftPanel: collapsed → "open", expanded → "close"
        svgData = collapsed_ ? BinaryData::iconpanelleftopenboldm_svg
                             : BinaryData::iconpanelleftcloseboldm_svg;
        svgSize = collapsed_ ? BinaryData::iconpanelleftopenboldm_svgSize
                             : BinaryData::iconpanelleftcloseboldm_svgSize;
    } else if (location_ == PanelLocation::Left) {
        // RightPanel: collapsed → "open", expanded → "close"
        svgData = collapsed_ ? BinaryData::iconpanelrightopenboldm_svg
                             : BinaryData::iconpanelrightcloseboldm_svg;
        svgSize = collapsed_ ? BinaryData::iconpanelrightopenboldm_svgSize
                             : BinaryData::iconpanelrightcloseboldm_svgSize;
    }

    if (svgData)
        collapseButton_->updateSvgData(svgData, svgSize);
}

void PanelTabBar::setTabs(const std::vector<PanelContentType>& tabs) {
    // Remove old buttons
    for (auto& btn : tabButtons_) {
        if (btn) {
            removeChildComponent(btn.get());
            btn.reset();
        }
    }

    currentTabs_ = tabs;

    // Create new buttons
    for (size_t i = 0; i < tabs.size() && i < MAX_TABS; ++i) {
        setupButton(i, tabs[i]);
    }

    updateButtonStates();
    resized();
}

void PanelTabBar::setActiveTab(int index) {
    if (index != activeTabIndex_ && index >= 0 && index < static_cast<int>(currentTabs_.size())) {
        activeTabIndex_ = index;
        updateButtonStates();
    }
}

void PanelTabBar::setupButton(size_t index, PanelContentType type) {
    auto svgData = getSvgForContentType(type);
    if (svgData.data == nullptr || svgData.size <= 0)
        return;

    auto name = getContentTypeName(type);

    tabButtons_[index] =
        std::make_unique<SvgButton>(name, svgData.data, static_cast<size_t>(svgData.size));

    auto* btn = tabButtons_[index].get();
    btn->setClickingTogglesState(false);
    btn->setTooltip(name);

    // Set colors
    btn->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    btn->setHoverColor(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    btn->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_INFO));
    btn->setActiveBackgroundColor(
        ActiveTheme::getColour(ActiveTheme::ACCENT_INFO).withAlpha(0.35f));

    // Click handler
    btn->onClick = [this, index]() {
        if (std::exchange(suppressNextClick_, false) || unlocked_)
            return;
        if (onTabClicked) {
            onTabClicked(static_cast<int>(index));
        }
    };

    // Right-click and drag on the icons reach mouseDown/mouseDrag here.
    btn->addMouseListener(this, false);
    addAndMakeVisible(*btn);
}

void PanelTabBar::updateButtonStates() {
    for (size_t i = 0; i < currentTabs_.size() && i < MAX_TABS; ++i) {
        if (tabButtons_[i]) {
            tabButtons_[i]->setActive(static_cast<int>(i) == activeTabIndex_);
        }
    }
    repaint();
}

}  // namespace magda::daw::ui
