// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "PanelContent.hpp"
#include "SearchTextEditor.hpp"
#include "core/DeviceInfo.hpp"
#include "core/PluginPreferences.hpp"
#include "core/PresetManager.hpp"

namespace magda {}  // namespace magda

namespace magda::daw::ui {

/**
 * @brief Plugin info for browser display
 * Wraps either a real PluginDescription or mock data
 */
struct PluginBrowserInfo {
    juce::String name;
    juce::String manufacturer;
    juce::String category;          // Instrument, Effect, etc.
    juce::String format;            // VST3, AU, etc.
    juce::String subcategory;       // EQ, Compressor, Synth, etc.
    juce::String categoryOverride;  // User browser category override, e.g. "MIDI FX"
    juce::String alias;             // @alias for DSL/AI (e.g. "serum_2", "pro_q3")
    juce::String searchKeywords;    // hidden aliases / ids used only for browser search
    bool isFavorite = false;
    bool isExternal = false;  // true for VST3/AU, false for internal
    juce::String parentId;    // uniqueId of the rack entry a rack preset is listed under

    // For external plugins - used for loading
    juce::String uniqueId;          // PluginDescription::createIdentifierString()
    juce::String fileOrIdentifier;  // Path to plugin file

    // Create from PluginDescription
    static PluginBrowserInfo fromPluginDescription(const juce::PluginDescription& desc);

    // Create internal plugin entry
    static PluginBrowserInfo createInternal(const juce::String& name, const juce::String& pluginId,
                                            bool isInstrument, const juce::String& subcategory = "",
                                            const juce::String& searchKeywords = "");

    // Generate a default alias from plugin name (lowercase, underscore-separated)
    static juce::String generateAlias(const juce::String& pluginName);
};

/** @brief The device @p plugin adds to a chain. */
magda::DeviceInfo deviceForPlugin(const PluginBrowserInfo& plugin);

/**
 * @brief Plugin browser panel content
 *
 * Displays a tree view of available plugins organized by category,
 * with search functionality and right-click parameter configuration.
 */
class PluginBrowserContent : public PanelContent,
                             public juce::TreeViewItem,
                             public juce::ChangeListener,
                             public magda::PluginPreferences::Listener,
                             public magda::PresetManager::Listener {
  public:
    /**
     * @brief The browser as a chain's add popup: a click on an entry picks it (#3635).
     *
     * It keeps its own search term, offers no context menu and no drag.
     */
    struct Picker {
        std::function<bool(const PluginBrowserInfo&)> keep;
        std::function<void(const magda::DeviceInfo&)> onPick;
    };

    explicit PluginBrowserContent(std::optional<Picker> picker = std::nullopt);
    ~PluginBrowserContent() override;

    // ChangeListener — auto-refresh when KnownPluginList changes (e.g. after scan)
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void externalPluginFormatPreferenceChanged(
        std::optional<magda::PluginFormat> preference) override;
    void rackPresetsChanged() override;

    PanelContentType getContentType() const override {
        return PanelContentType::PluginBrowser;
    }

    PanelContentInfo getContentInfo() const override {
        return {PanelContentType::PluginBrowser, "Plugins", "Browse and insert plugins", "Plugin"};
    }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;
    /** @brief Cmd+F focuses the search box while the panel has focus. */
    bool keyPressed(const juce::KeyPress& key) override;

    void onActivated() override;
    void onDeactivated() override;
    void onPanelExpanded() override;

    /**
     * @brief Set the engine for plugin scanning
     */

    /**
     * @brief Refresh the plugin list from the engine's KnownPluginList
     */
    void refreshPluginList();

    /** Returns the canonical list of built-in internal plugins. */
    static std::vector<PluginBrowserInfo> getInternalPlugins();

    /**
     * @brief Every entry the browser lists, racks and rack presets included, in name order.
     *
     * Each carries its category override; favorites, aliases and folders are left out.
     */
    static std::vector<PluginBrowserInfo> listEntries();

    // TreeViewItem interface (for root item only)
    bool mightContainSubItems() override {
        return true;
    }

  private:
    // UI Components
    SearchTextEditor searchBox_{"Search plugins"};
    juce::TreeView pluginTree_;
    juce::ComboBox viewModeSelector_;

    // View modes
    enum class ViewMode {
        ByCategory,      // Instruments, Effects
        ByManufacturer,  // Grouped by vendor
        ByFormat,        // VST3, AU
        Favorites,
        Folders  // User-defined folders (drag plugins in, or use the context menu)
    };
    ViewMode currentViewMode_ = ViewMode::ByCategory;

    // View mode persistence (#2103). Config stores a stable id per mode, not
    // the combo box's item number, so reordering the menu later cannot
    // repoint an existing setting.
    static std::string viewModeId(ViewMode mode);
    static ViewMode viewModeFromId(const std::string& id);
    void saveViewMode() const;

    std::optional<Picker> picker_;
    void pick(const PluginBrowserInfo& plugin);

    // Plugin data
    std::vector<PluginBrowserInfo> plugins_;
    /// Registered on the plugin list, which only exists once an engine is up.
    bool listening_ = false;
    bool favoritesLoaded_ = false;
    bool aliasesLoaded_ = false;

    void applyThemeColours();
    void loadCategoryIcons();
    void rebuildTree();
    void filterBySearch(const juce::String& searchText);

    // Context menu
    void showPluginContextMenu(const PluginBrowserInfo& plugin, juce::Point<int> position);
    void showParameterConfigDialog(const PluginBrowserInfo& plugin);
    /** @brief Adds the plugin to the selected track's chain; no-op without a selected track. */
    static void addToSelectedTrack(const PluginBrowserInfo& plugin);

    // Favorites
    void toggleFavorite(const PluginBrowserInfo& plugin);
    void saveFavorites();
    void loadFavorites();

    // Aliases
    void showEditAliasDialog(const PluginBrowserInfo& plugin);
    void saveAliases();
    void loadAliases();

    // User folders (issue #1700) — user-defined browser folders, persisted
    // like favorites/aliases. A plugin lives in at most one folder; anything
    // unassigned shows under "Unfiled" in the Folders view.
    void assignPluginToFolder(const juce::String& pluginKey, const juce::String& folderName);
    void createFolder(const juce::String& name);
    void renameFolder(const juce::String& oldName, const juce::String& newName);
    void deleteFolder(const juce::String& name);
    void showFolderContextMenu(const juce::String& folderName, juce::Point<int> position);
    void showNewFolderDialog(const juce::String& pluginKeyToAssign = {});
    void showRenameFolderDialog(const juce::String& folderName);
    void saveFolders();
    void loadFolders();
    static juce::File getFoldersFile();

    juce::StringArray folderNames_;                           // in creation order
    std::map<juce::String, juce::String> pluginFolderByKey_;  // plugin key -> folder name

    class PluginTreeItem;
    class CategoryTreeItem;
    class FolderTreeItem;

    std::unique_ptr<juce::TreeViewItem> rootItem_;
    /// Indexed by BrowserIcon.
    std::array<std::unique_ptr<juce::Drawable>, 5> icons_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginBrowserContent)
};

}  // namespace magda::daw::ui
