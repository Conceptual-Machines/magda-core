// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests for restoring a persisted panel tab layout (#2103). The panel's tab
// order and front tab are saved as stable content-type ids, so the restore has
// to survive a config written by a build whose tab set differs from this one.
// State manipulation, no UI. The AI console's cases at the end go through Config.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <set>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/ui/panels/state/PanelController.hpp"

using magda::daw::ui::addSideTab;
using magda::daw::ui::allContentTypes;
using magda::daw::ui::applyPersistedActiveTab;
using magda::daw::ui::applyPersistedSideLayout;
using magda::daw::ui::applyPersistedTabOrder;
using magda::daw::ui::contentTypeFromId;
using magda::daw::ui::getContentTypeId;
using magda::daw::ui::getDefaultPanelStates;
using magda::daw::ui::moveTab;
using magda::daw::ui::PanelContentType;
using magda::daw::ui::PanelController;
using magda::daw::ui::PanelLocation;
using magda::daw::ui::PanelState;
using magda::daw::ui::removeSideTab;

namespace {

// The shipped left panel: Plugins then Samples, Plugins in front.
PanelState leftPanelDefaults() {
    PanelState panel;
    panel.location = magda::daw::ui::PanelLocation::Left;
    panel.tabs = {PanelContentType::PluginBrowser, PanelContentType::MediaExplorer};
    panel.activeTabIndex = 0;
    return panel;
}

// The shipped bottom panel: Empty in front, then the clip editors. Its front
// tab is deliberately never persisted, so a reorder must not shift it.
PanelState bottomPanelDefaults() {
    PanelState panel;
    panel.location = magda::daw::ui::PanelLocation::Bottom;
    panel.tabs = {PanelContentType::Empty, PanelContentType::PianoRoll,
                  PanelContentType::DrumGridClipView, PanelContentType::TrackChain};
    panel.activeTabIndex = 0;
    return panel;
}

std::vector<std::string> idsOf(const PanelState& panel) {
    std::vector<std::string> ids;
    for (auto type : panel.tabs)
        ids.push_back(getContentTypeId(type).toStdString());
    return ids;
}

}  // namespace

TEST_CASE("Every content type has a unique id that round-trips", "[panels]") {
    // The ids go to config.json, so a type that serialises to nothing, or two
    // that collide, would silently lose a tab's saved position.
    std::set<std::string> seen;

    for (auto type : allContentTypes()) {
        const auto id = getContentTypeId(type);
        INFO("content type id: " << id);
        CHECK(id.isNotEmpty());
        CHECK(seen.insert(id.toStdString()).second);
        CHECK(contentTypeFromId(id) == type);
    }
}

TEST_CASE("An id no build ever wrote resolves to nothing", "[panels]") {
    CHECK(contentTypeFromId("") == std::nullopt);
    CHECK(contentTypeFromId("somethingFromAnotherBuild") == std::nullopt);
}

TEST_CASE("An empty saved layout leaves the panel defaults alone", "[panels]") {
    auto panel = leftPanelDefaults();

    applyPersistedTabOrder(panel, {});
    applyPersistedActiveTab(panel, "");

    CHECK(idsOf(panel) == std::vector<std::string>{"pluginBrowser", "mediaExplorer"});
    CHECK(panel.activeTabIndex == 0);
}

TEST_CASE("A saved order reorders the panel's tabs", "[panels]") {
    auto panel = leftPanelDefaults();

    applyPersistedTabOrder(panel, {"mediaExplorer", "pluginBrowser"});

    CHECK(idsOf(panel) == std::vector<std::string>{"mediaExplorer", "pluginBrowser"});
}

TEST_CASE("A saved front tab is brought forward", "[panels]") {
    auto panel = leftPanelDefaults();

    applyPersistedActiveTab(panel, "mediaExplorer");

    CHECK(panel.getActiveContentType() == PanelContentType::MediaExplorer);
}

TEST_CASE("The front tab follows the tab it names, not the index it had", "[panels]") {
    auto panel = leftPanelDefaults();

    // Saved with Samples in front, and the order reversed since. The front tab
    // has to end up on Samples, which is now index 0, not on whatever index 1
    // holds.
    applyPersistedTabOrder(panel, {"mediaExplorer", "pluginBrowser"});
    applyPersistedActiveTab(panel, "mediaExplorer");

    CHECK(panel.activeTabIndex == 0);
    CHECK(panel.getActiveContentType() == PanelContentType::MediaExplorer);
}

TEST_CASE("Reordering carries the front tab with it, not the index it sat at", "[panels]") {
    auto panel = leftPanelDefaults();
    panel.activeTabIndex = 1;  // Samples in front

    // No saved front tab to fall back on, so the reorder alone has to keep
    // Samples in front rather than leaving index 1 pointing at Plugins.
    applyPersistedTabOrder(panel, {"mediaExplorer", "pluginBrowser"});

    CHECK(panel.getActiveContentType() == PanelContentType::MediaExplorer);
    CHECK(panel.activeTabIndex == 0);
}

TEST_CASE("A reordered bottom panel still opens on Empty", "[panels]") {
    auto panel = bottomPanelDefaults();

    // The bottom panel's front tab is never persisted, so applyPersistedTabOrder
    // is the only thing that runs on it. Moving Empty off index 0 must not
    // leave an editor in front with nothing selected behind it.
    applyPersistedTabOrder(panel, {"trackChain", "pianoRoll", "drumGridClipView", "empty"});

    CHECK(idsOf(panel) ==
          std::vector<std::string>{"trackChain", "pianoRoll", "drumGridClipView", "empty"});
    CHECK(panel.getActiveContentType() == PanelContentType::Empty);
    CHECK(panel.activeTabIndex == 3);
}

TEST_CASE("An unknown saved id is ignored rather than opening an empty panel", "[panels]") {
    auto panel = leftPanelDefaults();

    // A tab from a build this one does not have, plus a tab that exists but
    // does not belong to this panel.
    applyPersistedTabOrder(panel, {"somethingFromAnotherBuild", "pianoRoll", "mediaExplorer"});
    applyPersistedActiveTab(panel, "somethingFromAnotherBuild");

    // Only the known, in-panel tab was honoured for the order. With no usable
    // front tab to restore, the default one stays in front -- at its new
    // position, not at the index it used to hold.
    CHECK(idsOf(panel) == std::vector<std::string>{"mediaExplorer", "pluginBrowser"});
    CHECK(panel.getActiveContentType() == PanelContentType::PluginBrowser);
    CHECK(panel.activeTabIndex == 1);
}

TEST_CASE("A tab the saved order never mentions is kept, not dropped", "[panels]") {
    auto panel = leftPanelDefaults();

    // A config from before Samples existed in this panel.
    applyPersistedTabOrder(panel, {"pluginBrowser"});

    CHECK(idsOf(panel) == std::vector<std::string>{"pluginBrowser", "mediaExplorer"});
}

TEST_CASE("A duplicated saved id does not duplicate the tab", "[panels]") {
    auto panel = leftPanelDefaults();

    applyPersistedTabOrder(panel, {"mediaExplorer", "mediaExplorer", "pluginBrowser"});

    CHECK(idsOf(panel) == std::vector<std::string>{"mediaExplorer", "pluginBrowser"});
}

TEST_CASE("A front tab the panel does not offer leaves the default in front", "[panels]") {
    auto panel = leftPanelDefaults();

    applyPersistedActiveTab(panel, "pianoRoll");

    CHECK(panel.getActiveContentType() == PanelContentType::PluginBrowser);
}

// Moving tabs between the side panels (#3550). In state terms leftPanel holds
// Plugins and Samples, rightPanel Inspector, AI Chat and Versions; on screen they swap.

TEST_CASE("A moved tab leaves its panel and is in front in the other", "[panels]") {
    auto states = getDefaultPanelStates();

    REQUIRE(moveTab(states.rightPanel, states.leftPanel, PanelContentType::AIChatConsole));

    CHECK(idsOf(states.leftPanel) ==
          std::vector<std::string>{"pluginBrowser", "mediaExplorer", "aiChatConsole"});
    CHECK(idsOf(states.rightPanel) == std::vector<std::string>{"inspector", "versions"});
    CHECK(states.leftPanel.getActiveContentType() == PanelContentType::AIChatConsole);
    CHECK(states.rightPanel.getActiveContentType() == PanelContentType::Inspector);
}

TEST_CASE("A move lands at the index it was dropped on", "[panels]") {
    auto states = getDefaultPanelStates();

    REQUIRE(moveTab(states.rightPanel, states.leftPanel, PanelContentType::Versions, 1));

    CHECK(idsOf(states.leftPanel) ==
          std::vector<std::string>{"pluginBrowser", "versions", "mediaExplorer"});
    CHECK(states.leftPanel.activeTabIndex == 1);
}

TEST_CASE("Moving the front tab away puts a neighbour in front", "[panels]") {
    auto states = getDefaultPanelStates();
    states.rightPanel.activeTabIndex = 2;  // Versions in front

    REQUIRE(moveTab(states.rightPanel, states.leftPanel, PanelContentType::Versions));

    CHECK(states.rightPanel.getActiveContentType() == PanelContentType::AIChatConsole);
}

TEST_CASE("The source keeps its front tab when another tab moves out", "[panels]") {
    auto states = getDefaultPanelStates();
    states.rightPanel.activeTabIndex = 2;  // Versions in front

    REQUIRE(moveTab(states.rightPanel, states.leftPanel, PanelContentType::Inspector));

    CHECK(states.rightPanel.getActiveContentType() == PanelContentType::Versions);
}

TEST_CASE("A move into a full panel is refused", "[panels]") {
    // Five side tabs cannot fill one panel and leave two in the other, so build the panels.
    PanelState full;
    full.tabs = {PanelContentType::PluginBrowser, PanelContentType::MediaExplorer,
                 PanelContentType::Inspector, PanelContentType::AIChatConsole};
    PanelState source;
    source.tabs = {PanelContentType::Versions, PanelContentType::PresetBrowser};

    CHECK_FALSE(moveTab(source, full, PanelContentType::Versions));
    CHECK(full.tabs.size() == 4);
    CHECK(source.tabs.size() == 2);
}

TEST_CASE("A move that would empty a panel is refused", "[panels]") {
    auto states = getDefaultPanelStates();
    REQUIRE(moveTab(states.leftPanel, states.rightPanel, PanelContentType::PluginBrowser));

    CHECK_FALSE(moveTab(states.leftPanel, states.rightPanel, PanelContentType::MediaExplorer));
    CHECK(idsOf(states.leftPanel) == std::vector<std::string>{"mediaExplorer"});
}

TEST_CASE("A tab the source panel does not have is not moved", "[panels]") {
    auto states = getDefaultPanelStates();

    CHECK_FALSE(moveTab(states.leftPanel, states.rightPanel, PanelContentType::Inspector));
    CHECK(idsOf(states.rightPanel) ==
          std::vector<std::string>{"inspector", "aiChatConsole", "versions"});
}

TEST_CASE("A saved side layout restores a moved tab in the other panel", "[panels]") {
    auto states = getDefaultPanelStates();

    applyPersistedSideLayout(states.leftPanel, states.rightPanel,
                             {"aiChatConsole", "pluginBrowser", "mediaExplorer"},
                             {"versions", "inspector"});

    CHECK(idsOf(states.leftPanel) ==
          std::vector<std::string>{"aiChatConsole", "pluginBrowser", "mediaExplorer"});
    CHECK(idsOf(states.rightPanel) == std::vector<std::string>{"versions", "inspector"});
}

TEST_CASE("A tab saved in both side panels stays in the first one only", "[panels]") {
    auto states = getDefaultPanelStates();

    applyPersistedSideLayout(states.leftPanel, states.rightPanel, {"pluginBrowser", "inspector"},
                             {"inspector", "aiChatConsole", "mediaExplorer", "versions"});

    CHECK(idsOf(states.leftPanel) == std::vector<std::string>{"pluginBrowser", "inspector"});
    CHECK(idsOf(states.rightPanel) ==
          std::vector<std::string>{"aiChatConsole", "mediaExplorer", "versions"});
}

TEST_CASE("A side tab neither saved list names goes back to its default panel", "[panels]") {
    auto states = getDefaultPanelStates();

    // Written before Versions existed, with Inspector moved left.
    applyPersistedSideLayout(states.leftPanel, states.rightPanel,
                             {"pluginBrowser", "mediaExplorer", "inspector"}, {"aiChatConsole"});

    CHECK(idsOf(states.leftPanel) ==
          std::vector<std::string>{"pluginBrowser", "mediaExplorer", "inspector"});
    CHECK(idsOf(states.rightPanel) == std::vector<std::string>{"aiChatConsole", "versions"});
}

TEST_CASE("Unknown and bottom-panel ids in a side layout are dropped", "[panels]") {
    auto states = getDefaultPanelStates();

    applyPersistedSideLayout(states.leftPanel, states.rightPanel,
                             {"somethingFromAnotherBuild", "pianoRoll", "mediaExplorer"},
                             {"versions", "trackChain"});

    CHECK(idsOf(states.leftPanel) == std::vector<std::string>{"mediaExplorer", "pluginBrowser"});
    CHECK(idsOf(states.rightPanel) ==
          std::vector<std::string>{"versions", "inspector", "aiChatConsole"});
}

TEST_CASE("A side layout never puts more than four tabs in a panel", "[panels]") {
    auto states = getDefaultPanelStates();

    applyPersistedSideLayout(
        states.leftPanel, states.rightPanel,
        {"pluginBrowser", "mediaExplorer", "inspector", "aiChatConsole", "versions"}, {});

    CHECK(idsOf(states.leftPanel) ==
          std::vector<std::string>{"pluginBrowser", "mediaExplorer", "inspector", "aiChatConsole"});
    CHECK(idsOf(states.rightPanel) == std::vector<std::string>{"versions"});
}

TEST_CASE("A side layout keeps each panel's front tab by type", "[panels]") {
    auto states = getDefaultPanelStates();
    states.rightPanel.activeTabIndex = 1;  // AI Chat in front

    applyPersistedSideLayout(states.leftPanel, states.rightPanel, {},
                             {"versions", "aiChatConsole", "inspector"});

    CHECK(states.rightPanel.getActiveContentType() == PanelContentType::AIChatConsole);
}

// The AI console's tab comes and goes with its mode (#3837).

TEST_CASE("Taking a side tab out says which panel had it", "[panels][ai-console]") {
    auto states = getDefaultPanelStates();
    states.rightPanel.activeTabIndex = 2;  // Versions in front

    CHECK(removeSideTab(states, PanelContentType::AIChatConsole) == PanelLocation::Right);
    CHECK(idsOf(states.rightPanel) == std::vector<std::string>{"inspector", "versions"});
    CHECK(states.rightPanel.getActiveContentType() == PanelContentType::Versions);

    CHECK_FALSE(removeSideTab(states, PanelContentType::AIChatConsole).has_value());
}

TEST_CASE("Taking the front tab out puts a neighbour in front", "[panels][ai-console]") {
    auto states = getDefaultPanelStates();
    states.rightPanel.activeTabIndex = 1;

    removeSideTab(states, PanelContentType::AIChatConsole);

    CHECK(states.rightPanel.getActiveContentType() == PanelContentType::Versions);
}

TEST_CASE("A panel left empty gets a default tab back", "[panels][ai-console]") {
    auto states = getDefaultPanelStates();
    applyPersistedSideLayout(states.leftPanel, states.rightPanel,
                             {"pluginBrowser", "mediaExplorer", "inspector", "versions"},
                             {"aiChatConsole"});

    CHECK(removeSideTab(states, PanelContentType::AIChatConsole) == PanelLocation::Right);
    CHECK(idsOf(states.rightPanel) == std::vector<std::string>{"inspector"});
    CHECK(idsOf(states.leftPanel) ==
          std::vector<std::string>{"pluginBrowser", "mediaExplorer", "versions"});
}

TEST_CASE("A side tab put back goes to the panel asked for, behind its front tab",
          "[panels][ai-console]") {
    auto states = getDefaultPanelStates();
    removeSideTab(states, PanelContentType::AIChatConsole);

    addSideTab(states, PanelContentType::AIChatConsole, PanelLocation::Left);
    CHECK(idsOf(states.leftPanel) ==
          std::vector<std::string>{"pluginBrowser", "mediaExplorer", "aiChatConsole"});
    CHECK(states.leftPanel.getActiveContentType() == PanelContentType::PluginBrowser);

    addSideTab(states, PanelContentType::AIChatConsole, PanelLocation::Right);
    CHECK_FALSE(states.rightPanel.hasContentType(PanelContentType::AIChatConsole));
}

TEST_CASE("The AI console's mode and place are remembered", "[panels][ai-console][config]") {
    using magda::AIConsoleMode;
    auto saved = magda::Config::createDetached();
    CHECK(saved->getAIConsoleMode() == AIConsoleMode::Floating);
    CHECK(saved->getAIConsoleDock() == "right");

    for (const auto mode : {AIConsoleMode::Docked, AIConsoleMode::Off, AIConsoleMode::Floating}) {
        saved->setAIConsoleMode(mode);
        saved->setAIConsoleDock("left");
        saved->setAIConsoleBounds("10 20 460 560");
        saved->setVoiceInputChannel(3);
        const auto restored = saved->clone();
        CHECK(restored->getAIConsoleMode() == mode);
        CHECK(restored->getAIConsoleDock() == "left");
        CHECK(restored->getAIConsoleBounds() == "10 20 460 560");
        CHECK(restored->getVoiceInputChannel() == 3);
    }
}

TEST_CASE("The AI console has a tab only while docked, in the panel that last held it",
          "[panels][ai-console]") {
    using magda::AIConsoleMode;
    constexpr auto kConsole = PanelContentType::AIChatConsole;
    auto& config = magda::Config::getInstance();
    auto& controller = PanelController::getInstance();
    const auto setMode = [&](AIConsoleMode mode) {
        config.setAIConsoleMode(mode);
        controller.syncAIConsoleTab();
    };

    setMode(AIConsoleMode::Floating);
    CHECK_FALSE(controller.sidePanelWith(kConsole).has_value());

    setMode(AIConsoleMode::Docked);
    CHECK(controller.sidePanelWith(kConsole) == PanelLocation::Right);

    controller.moveTab(PanelLocation::Right, PanelLocation::Left, kConsole);
    setMode(AIConsoleMode::Off);
    CHECK_FALSE(controller.sidePanelWith(kConsole).has_value());

    setMode(AIConsoleMode::Docked);
    CHECK(controller.sidePanelWith(kConsole) == PanelLocation::Left);

    setMode(AIConsoleMode::Floating);
    controller.resetToDefaults();
    CHECK_FALSE(controller.sidePanelWith(kConsole).has_value());
}
