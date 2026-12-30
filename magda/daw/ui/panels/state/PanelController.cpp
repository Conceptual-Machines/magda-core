// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PanelController.hpp"

#include <algorithm>
#include <string>

#include "core/Config.hpp"

namespace magda::daw::ui {

namespace {

std::vector<std::string> toContentTypeIds(const std::vector<PanelContentType>& tabs) {
    std::vector<std::string> ids;
    ids.reserve(tabs.size());
    for (auto type : tabs)
        ids.push_back(getContentTypeId(type).toStdString());
    return ids;
}

}  // namespace

void applyPersistedTabOrder(PanelState& panel, const std::vector<std::string>& savedOrder) {
    if (savedOrder.empty())
        return;

    // activeTabIndex is a position, so it means something different once the
    // tabs move under it. Remember what is actually in front and resolve the
    // index again afterwards, the same way handleReorderTabs does.
    const auto activeType = panel.getActiveContentType();

    std::vector<PanelContentType> ordered;
    ordered.reserve(panel.tabs.size());

    for (const auto& id : savedOrder) {
        auto type = contentTypeFromId(juce::String(id));
        if (!type.has_value() || !panel.hasContentType(*type))
            continue;
        if (!std::ranges::contains(ordered, *type))
            ordered.push_back(*type);
    }

    for (auto type : panel.tabs) {
        if (!std::ranges::contains(ordered, type))
            ordered.push_back(type);
    }

    panel.tabs = std::move(ordered);

    panel.activeTabIndex = panel.getTabIndex(activeType);
    panel.activeTabIndex = std::max(panel.activeTabIndex, 0);
}

void applyPersistedSideLayout(PanelState& left, PanelState& right,
                              const std::vector<std::string>& savedLeft,
                              const std::vector<std::string>& savedRight) {
    if (savedLeft.empty() && savedRight.empty())
        return;

    const auto activeLeft = left.getActiveContentType();
    const auto activeRight = right.getActiveContentType();

    std::vector<PanelContentType> sideTabs = left.tabs;
    sideTabs.insert(sideTabs.end(), right.tabs.begin(), right.tabs.end());

    std::vector<PanelContentType> newLeft;
    std::vector<PanelContentType> newRight;
    const auto placed = [&](PanelContentType type) {
        return std::ranges::contains(newLeft, type) || std::ranges::contains(newRight, type);
    };
    const auto hasRoom = [](const std::vector<PanelContentType>& tabs) {
        return static_cast<int>(tabs.size()) < kMaxPanelTabs;
    };

    const auto place = [&](std::vector<PanelContentType>& tabs,
                           const std::vector<std::string>& saved) {
        for (const auto& id : saved) {
            const auto type = contentTypeFromId(juce::String(id));
            if (type && std::ranges::contains(sideTabs, *type) && !placed(*type) && hasRoom(tabs))
                tabs.push_back(*type);
        }
    };
    place(newLeft, savedLeft);
    place(newRight, savedRight);

    const auto returnHome = [&](const std::vector<PanelContentType>& defaults,
                                std::vector<PanelContentType>& home,
                                std::vector<PanelContentType>& away) {
        for (auto type : defaults) {
            if (!placed(type))
                (hasRoom(home) ? home : away).push_back(type);
        }
    };
    returnHome(left.tabs, newLeft, newRight);
    returnHome(right.tabs, newRight, newLeft);

    if (newLeft.empty() || newRight.empty())
        return;

    left.tabs = std::move(newLeft);
    right.tabs = std::move(newRight);
    left.activeTabIndex = std::max(left.getTabIndex(activeLeft), 0);
    right.activeTabIndex = std::max(right.getTabIndex(activeRight), 0);
}

bool moveTab(PanelState& from, PanelState& to, PanelContentType type, int insertIndex) {
    const int sourceIndex = from.getTabIndex(type);
    if (sourceIndex < 0 || from.tabs.size() <= 1 ||
        static_cast<int>(to.tabs.size()) >= kMaxPanelTabs || to.hasContentType(type))
        return false;

    const auto sourceActive = from.getActiveContentType();
    from.tabs.erase(from.tabs.begin() + sourceIndex);
    from.activeTabIndex =
        sourceActive == type ? std::min(from.activeTabIndex, static_cast<int>(from.tabs.size()) - 1)
                             : from.getTabIndex(sourceActive);

    const int size = static_cast<int>(to.tabs.size());
    const int at = insertIndex >= 0 && insertIndex < size ? insertIndex : size;
    to.tabs.insert(to.tabs.begin() + at, type);
    to.activeTabIndex = at;
    return true;
}

namespace {

/// Keeps the front tab in front; when that is the one erased, a neighbour takes its place.
void eraseTab(PanelState& panel, PanelContentType type) {
    const auto front = panel.getActiveContentType();
    std::erase(panel.tabs, type);
    const int last = std::max(static_cast<int>(panel.tabs.size()) - 1, 0);
    panel.activeTabIndex =
        front == type ? std::min(panel.activeTabIndex, last) : panel.getTabIndex(front);
}

/// Refill an emptied side panel with a tab whose default place it is, or any the other can spare.
void refillSidePanel(PanelState& empty, PanelState& other) {
    const auto defaults = getDefaultPanelStates();
    const auto& home = defaults.getPanel(empty.location).tabs;
    const auto wanted = std::ranges::find_if(
        home, [&other](PanelContentType type) { return other.hasContentType(type); });
    if (other.tabs.size() > 1)
        moveTab(other, empty, wanted != home.end() ? *wanted : other.tabs.back());
}

}  // namespace

std::optional<PanelLocation> removeSideTab(AllPanelStates& states, PanelContentType type) {
    for (const auto location : {PanelLocation::Left, PanelLocation::Right}) {
        auto& panel = states.getPanel(location);
        if (!panel.hasContentType(type))
            continue;
        eraseTab(panel, type);
        if (panel.tabs.empty())
            refillSidePanel(panel,
                            states.getPanel(location == PanelLocation::Left ? PanelLocation::Right
                                                                            : PanelLocation::Left));
        return location;
    }
    return std::nullopt;
}

void addSideTab(AllPanelStates& states, PanelContentType type, PanelLocation preferred) {
    auto& left = states.leftPanel;
    auto& right = states.rightPanel;
    if (left.hasContentType(type) || right.hasContentType(type))
        return;
    auto& first = preferred == PanelLocation::Left ? left : right;
    auto& second = preferred == PanelLocation::Left ? right : left;
    for (auto* panel : {&first, &second}) {
        if (static_cast<int>(panel->tabs.size()) < kMaxPanelTabs) {
            panel->tabs.push_back(type);
            return;
        }
    }
}

void applyPersistedActiveTab(PanelState& panel, const std::string& savedActiveTab) {
    if (savedActiveTab.empty())
        return;

    auto type = contentTypeFromId(juce::String(savedActiveTab));
    if (!type.has_value())
        return;

    const int index = panel.getTabIndex(*type);
    if (index >= 0)
        panel.activeTabIndex = index;
}

PanelController& PanelController::getInstance() {
    static PanelController instance;
    return instance;
}

PanelController::PanelController() : state_(getDefaultPanelStates()) {
    restoreFromConfig();
}

void PanelController::restoreFromConfig() {
    const auto& config = magda::Config::getInstance();

    applyPersistedSideLayout(state_.leftPanel, state_.rightPanel,
                             config.getLeftPanelTabs().tabOrder,
                             config.getRightPanelTabs().tabOrder);
    applyPersistedTabOrder(state_.bottomPanel, config.getBottomPanelTabs().tabOrder);

    // Only the side panels restore a front tab. The bottom panel's active tab
    // is derived from the selection (BottomPanel::updateEditorContent), so
    // restoring one would put a clip editor in front with no clip behind it
    // until the user next selects something.
    applyPersistedActiveTab(state_.leftPanel, config.getLeftPanelTabs().activeTab);
    applyPersistedActiveTab(state_.rightPanel, config.getRightPanelTabs().activeTab);

    applyAIConsoleMode();
}

void PanelController::applyAIConsoleMode() {
    auto& config = magda::Config::getInstance();
    if (config.getAIConsoleMode() == magda::AIConsoleMode::Docked) {
        addSideTab(state_, PanelContentType::AIChatConsole,
                   config.getAIConsoleDock() == "left" ? PanelLocation::Left
                                                       : PanelLocation::Right);
        return;
    }
    // The saved layout names its last panel only while the console is docked.
    const auto consoleId = getContentTypeId(PanelContentType::AIChatConsole).toStdString();
    if (std::ranges::contains(config.getLeftPanelTabs().tabOrder, consoleId))
        config.setAIConsoleDock("left");
    else if (std::ranges::contains(config.getRightPanelTabs().tabOrder, consoleId))
        config.setAIConsoleDock("right");
    removeSideTab(state_, PanelContentType::AIChatConsole);
}

void PanelController::syncAIConsoleTab() {
    applyAIConsoleMode();
    notifyPanelChanged(PanelLocation::Left);
    notifyPanelChanged(PanelLocation::Right);
}

std::optional<PanelLocation> PanelController::sidePanelWith(PanelContentType type) const {
    for (const auto location : {PanelLocation::Left, PanelLocation::Right})
        if (state_.getPanel(location).hasContentType(type))
            return location;
    return std::nullopt;
}

void PanelController::persistToConfig(PanelLocation location) {
    auto& config = magda::Config::getInstance();
    const auto& panel = state_.getPanel(location);

    magda::Config::PanelTabsConfig tabs;
    tabs.tabOrder = toContentTypeIds(panel.tabs);
    // See restoreFromConfig: the bottom panel's front tab is not restored, so
    // there is nothing worth writing for it either.
    if (location != PanelLocation::Bottom)
        tabs.activeTab = getContentTypeId(panel.getActiveContentType()).toStdString();

    const auto& stored = [&]() -> const magda::Config::PanelTabsConfig& {
        switch (location) {
            case PanelLocation::Left:
                return config.getLeftPanelTabs();
            case PanelLocation::Right:
                return config.getRightPanelTabs();
            case PanelLocation::Bottom:
                return config.getBottomPanelTabs();
        }
        return config.getLeftPanelTabs();  // Fallback
    }();

    // Collapse and resize also land here, and the bottom panel retargets its
    // editor on every clip click. None of those change what is stored, and
    // save() writes the whole settings file, so bail before touching disk.
    if (stored.activeTab == tabs.activeTab && stored.tabOrder == tabs.tabOrder)
        return;

    switch (location) {
        case PanelLocation::Left:
            config.setLeftPanelTabs(std::move(tabs));
            break;
        case PanelLocation::Right:
            config.setRightPanelTabs(std::move(tabs));
            break;
        case PanelLocation::Bottom:
            config.setBottomPanelTabs(std::move(tabs));
            break;
    }

    config.save();
}

void PanelController::dispatch(const PanelEvent& event) {
    std::visit(
        [this](auto&& e) {
            using T = std::decay_t<decltype(e)>;

            if constexpr (std::is_same_v<T, SetActiveTabEvent>) {
                handleSetActiveTab(e);
            } else if constexpr (std::is_same_v<T, SetActiveTabByTypeEvent>) {
                handleSetActiveTabByType(e);
            } else if constexpr (std::is_same_v<T, TogglePanelCollapsedEvent>) {
                handleToggleCollapsed(e);
            } else if constexpr (std::is_same_v<T, SetPanelCollapsedEvent>) {
                handleSetCollapsed(e);
            } else if constexpr (std::is_same_v<T, SetPanelSizeEvent>) {
                handleSetSize(e);
            } else if constexpr (std::is_same_v<T, AddTabEvent>) {
                handleAddTab(e);
            } else if constexpr (std::is_same_v<T, RemoveTabEvent>) {
                handleRemoveTab(e);
            } else if constexpr (std::is_same_v<T, ReorderTabsEvent>) {
                handleReorderTabs(e);
            } else if constexpr (std::is_same_v<T, MoveTabEvent>) {
                handleMoveTab(e);
            } else if constexpr (std::is_same_v<T, ResetPanelsToDefaultEvent>) {
                handleResetToDefaults(e);
            }
        },
        event);
}

void PanelController::setActiveTab(PanelLocation panel, int tabIndex) {
    dispatch(SetActiveTabEvent{panel, tabIndex});
}

void PanelController::setActiveTabByType(PanelLocation panel, PanelContentType contentType) {
    dispatch(SetActiveTabByTypeEvent{panel, contentType});
}

void PanelController::toggleCollapsed(PanelLocation panel) {
    dispatch(TogglePanelCollapsedEvent{panel});
}

void PanelController::setCollapsed(PanelLocation panel, bool collapsed) {
    dispatch(SetPanelCollapsedEvent{panel, collapsed});
}

void PanelController::moveTab(PanelLocation from, PanelLocation to, PanelContentType contentType,
                              int insertIndex) {
    dispatch(MoveTabEvent{from, to, contentType, insertIndex});
}

void PanelController::resetToDefaults() {
    dispatch(ResetPanelsToDefaultEvent{});
}

void PanelController::addListener(PanelStateListener* listener) {
    if (listener && !std::ranges::contains(listeners_, listener)) {
        listeners_.push_back(listener);
    }
}

void PanelController::removeListener(PanelStateListener* listener) {
    std::erase(listeners_, listener);
}

void PanelController::notifyPanelChanged(PanelLocation location) {
    // Every mutation funnels through here, so this is the one place that has
    // to remember to write the layout back. persistToConfig ignores the calls
    // that did not touch the tab order or the front tab.
    persistToConfig(location);

    const auto& panelState = state_.getPanel(location);
    for (auto* listener : listeners_) {
        listener->panelStateChanged(location, panelState);
    }
}

void PanelController::notifyActiveTabChanged(PanelLocation location) {
    const auto& panelState = state_.getPanel(location);
    for (auto* listener : listeners_) {
        listener->activeTabChanged(location, panelState.activeTabIndex,
                                   panelState.getActiveContentType());
    }
}

void PanelController::notifyCollapsedChanged(PanelLocation location) {
    const auto& panelState = state_.getPanel(location);
    for (auto* listener : listeners_) {
        listener->panelCollapsedChanged(location, panelState.collapsed);
    }
}

void PanelController::handleSetActiveTab(const SetActiveTabEvent& event) {
    auto& panel = state_.getPanel(event.panel);
    if (event.tabIndex >= 0 && event.tabIndex < static_cast<int>(panel.tabs.size())) {
        if (panel.activeTabIndex != event.tabIndex) {
            panel.activeTabIndex = event.tabIndex;
            notifyActiveTabChanged(event.panel);
            notifyPanelChanged(event.panel);
        }
    }
}

void PanelController::handleSetActiveTabByType(const SetActiveTabByTypeEvent& event) {
    auto& panel = state_.getPanel(event.panel);
    int index = panel.getTabIndex(event.contentType);
    if (index >= 0 && panel.activeTabIndex != index) {
        panel.activeTabIndex = index;
        notifyActiveTabChanged(event.panel);
        notifyPanelChanged(event.panel);
    }
}

void PanelController::handleToggleCollapsed(const TogglePanelCollapsedEvent& event) {
    auto& panel = state_.getPanel(event.panel);
    panel.collapsed = !panel.collapsed;
    notifyCollapsedChanged(event.panel);
    notifyPanelChanged(event.panel);
}

void PanelController::handleSetCollapsed(const SetPanelCollapsedEvent& event) {
    auto& panel = state_.getPanel(event.panel);
    if (panel.collapsed != event.collapsed) {
        panel.collapsed = event.collapsed;
        notifyCollapsedChanged(event.panel);
        notifyPanelChanged(event.panel);
    }
}

void PanelController::handleSetSize(const SetPanelSizeEvent& event) {
    auto& panel = state_.getPanel(event.panel);
    if (panel.size != event.size) {
        panel.size = event.size;
        notifyPanelChanged(event.panel);
    }
}

void PanelController::handleAddTab(const AddTabEvent& event) {
    auto& panel = state_.getPanel(event.panel);

    if (static_cast<int>(panel.tabs.size()) >= kMaxPanelTabs)
        return;

    // Don't add duplicate
    if (panel.hasContentType(event.contentType))
        return;

    if (event.insertIndex >= 0 && event.insertIndex < static_cast<int>(panel.tabs.size())) {
        panel.tabs.insert(panel.tabs.begin() + event.insertIndex, event.contentType);
    } else {
        panel.tabs.push_back(event.contentType);
    }

    notifyPanelChanged(event.panel);
}

void PanelController::handleRemoveTab(const RemoveTabEvent& event) {
    auto& panel = state_.getPanel(event.panel);

    // Must have at least 1 tab
    if (panel.tabs.size() <= 1)
        return;

    if (event.tabIndex >= 0 && event.tabIndex < static_cast<int>(panel.tabs.size())) {
        panel.tabs.erase(panel.tabs.begin() + event.tabIndex);

        // Adjust active tab if needed
        if (panel.activeTabIndex >= static_cast<int>(panel.tabs.size())) {
            panel.activeTabIndex = static_cast<int>(panel.tabs.size()) - 1;
        }

        notifyPanelChanged(event.panel);
    }
}

void PanelController::handleReorderTabs(const ReorderTabsEvent& event) {
    auto& panel = state_.getPanel(event.panel);

    // Validate: must have same content types, just reordered
    if (event.newOrder.size() != panel.tabs.size())
        return;

    const auto inNewOrder = [&event](const auto& type) {
        return std::ranges::contains(event.newOrder, type);
    };
    if (!std::ranges::all_of(panel.tabs, inNewOrder))
        return;

    // Remember current active type
    auto activeType = panel.getActiveContentType();

    // Apply new order
    panel.tabs = event.newOrder;

    // Restore active tab by type
    panel.activeTabIndex = panel.getTabIndex(activeType);
    panel.activeTabIndex = std::max(panel.activeTabIndex, 0);

    notifyPanelChanged(event.panel);
}

void PanelController::handleMoveTab(const MoveTabEvent& event) {
    if (event.from == event.to || event.from == PanelLocation::Bottom ||
        event.to == PanelLocation::Bottom)
        return;

    if (!magda::daw::ui::moveTab(state_.getPanel(event.from), state_.getPanel(event.to),
                                 event.contentType, event.insertIndex))
        return;

    notifyPanelChanged(event.from);
    notifyPanelChanged(event.to);
}

void PanelController::handleResetToDefaults(const ResetPanelsToDefaultEvent& /*event*/) {
    state_ = getDefaultPanelStates();
    applyAIConsoleMode();
    notifyPanelChanged(PanelLocation::Left);
    notifyPanelChanged(PanelLocation::Right);
    notifyPanelChanged(PanelLocation::Bottom);
}

}  // namespace magda::daw::ui
