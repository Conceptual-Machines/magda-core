// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <algorithm>
#include <iterator>
#include <vector>

#include "../content/PanelContent.hpp"
#include "unreleased_features.hpp"

namespace magda::daw::ui {

/**
 * @brief Identifies which panel location we're referring to
 */
enum class PanelLocation { Left, Right, Bottom };

/// A panel shows at most this many tabs; PanelTabBar has a button for each.
inline constexpr int kMaxPanelTabs = 4;

/**
 * @brief State for a single panel
 */
struct PanelState {
    PanelLocation location;
    std::vector<PanelContentType> tabs;  // Ordered list of tabs (max kMaxPanelTabs)
    int activeTabIndex = 0;              // Index of currently active tab
    bool collapsed = false;
    int size = 0;  // Width for left/right, height for bottom (0 = default)

    /**
     * @brief Get the currently active content type
     */
    PanelContentType getActiveContentType() const {
        if (tabs.empty() || activeTabIndex < 0 || activeTabIndex >= static_cast<int>(tabs.size())) {
            return PanelContentType::PluginBrowser;  // Fallback
        }
        return tabs[static_cast<size_t>(activeTabIndex)];
    }

    /**
     * @brief Check if this panel has a specific content type
     */
    bool hasContentType(PanelContentType type) const {
        return std::ranges::contains(tabs, type);
    }

    /**
     * @brief Get index of a content type, or -1 if not found
     */
    int getTabIndex(PanelContentType type) const {
        const auto it = std::ranges::find(tabs, type);
        return it == tabs.end() ? -1 : static_cast<int>(std::ranges::distance(tabs.begin(), it));
    }
};

/**
 * @brief Complete state for all panels
 */
struct AllPanelStates {
    PanelState leftPanel;
    PanelState rightPanel;
    PanelState bottomPanel;

    /**
     * @brief Get panel state by location
     */
    const PanelState& getPanel(PanelLocation location) const {
        switch (location) {
            case PanelLocation::Left:
                return leftPanel;
            case PanelLocation::Right:
                return rightPanel;
            case PanelLocation::Bottom:
                return bottomPanel;
        }
        return leftPanel;  // Fallback
    }

    /**
     * @brief Get mutable panel state by location
     */
    PanelState& getPanel(PanelLocation location) {
        switch (location) {
            case PanelLocation::Left:
                return leftPanel;
            case PanelLocation::Right:
                return rightPanel;
            case PanelLocation::Bottom:
                return bottomPanel;
        }
        return leftPanel;  // Fallback
    }
};

/**
 * @brief Default panel configuration
 */
inline AllPanelStates getDefaultPanelStates() {
    AllPanelStates states;

    // Left Panel: Plugin and Media Explorer browsers
    states.leftPanel.location = PanelLocation::Left;
    states.leftPanel.tabs = {PanelContentType::PluginBrowser, PanelContentType::MediaExplorer};
    states.leftPanel.activeTabIndex = 0;
    states.leftPanel.collapsed = false;

    // Right Panel: Inspector, AI Chat, Versions
    states.rightPanel.location = PanelLocation::Right;
    states.rightPanel.tabs = {PanelContentType::Inspector, PanelContentType::AIChatConsole};
    if (kUnreleasedFeatures)
        states.rightPanel.tabs.push_back(PanelContentType::Versions);
    states.rightPanel.activeTabIndex = 0;
    states.rightPanel.collapsed = false;

    // Bottom Panel: Empty (no selection), Piano Roll, Drum Grid, Chord editor, Waveform Editor,
    // Automation Clip editor, Track Chain
    states.bottomPanel.location = PanelLocation::Bottom;
    states.bottomPanel.tabs = {PanelContentType::Empty,
                               PanelContentType::PianoRoll,
                               PanelContentType::DrumGridClipView,
                               PanelContentType::ChordClipView,
                               PanelContentType::WaveformEditor,
                               PanelContentType::AutomationClipEditor,
                               PanelContentType::TrackChain};
    states.bottomPanel.activeTabIndex = 0;
    states.bottomPanel.collapsed = false;

    return states;
}

}  // namespace magda::daw::ui
