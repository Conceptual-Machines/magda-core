// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PluginBrowserContent.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

#include "../../../../agents/sound_design_agent.hpp"
#include "../../components/common/AiSoundDesignerIcon.hpp"
#include "../../dialogs/ParameterConfigDialog.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "../../themes/SmallComboBoxLookAndFeel.hpp"
#include "PluginBrowserIcons.hpp"
#include "PluginBrowserMetadataMerge.hpp"
#include "PluginBrowserOrder.hpp"
#include "audio/plugins/ArpeggiatorPlugin.hpp"
#include "audio/plugins/FaustPlugin.hpp"
#include "audio/plugins/InternalPluginRegistry.hpp"
#include "audio/plugins/MagdaSamplerPlugin.hpp"
#include "audio/plugins/MidiChordEnginePlugin.hpp"
#include "audio/plugins/OscilloscopePlugin.hpp"
#include "audio/plugins/SpectrumAnalyzerPlugin.hpp"
#include "audio/plugins/StepSequencerPlugin.hpp"
#include "audio/plugins/compiled/CompiledPluginRegistry.hpp"
#include "audio/plugins/engine/EngineDeviceFactory.hpp"
#include "core/AppPaths.hpp"
#include "core/Config.hpp"
#include "core/DeviceInfo.hpp"
#include "core/PluginAlias.hpp"
#include "core/PluginParameterConfigStore.hpp"
#include "core/PluginPreferences.hpp"
#include "core/PresetManager.hpp"
#include "core/RackDevices.hpp"
#include "core/TrackManager.hpp"
#include "engine/PluginMetadataStore.hpp"
#include "engine/PluginService.hpp"
#include "ui/components/chain/PluginDrop.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"

namespace magda::daw::ui {

namespace {

/// First "Add as <format>" item id in an entry's menu; folder items take 100 and up.
constexpr int kAddAsFormatItemBase = 10000;

juce::String preferenceIdentifierForPlugin(const PluginBrowserInfo& plugin) {
    return plugin.uniqueId.isNotEmpty() ? plugin.uniqueId : plugin.name;
}

void addSearchKeyword(juce::StringArray& keywords, const char* keyword) {
    if (keyword != nullptr) {
        const juce::String value(keyword);
        if (value.isNotEmpty())
            keywords.addIfNotAlreadyThere(value);
    }
}

juce::String joinSearchKeywords(juce::StringArray keywords) {
    keywords.removeEmptyStrings();
    keywords.removeDuplicates(false);
    return keywords.joinIntoString(" ");
}

void addOriginalMutableNameKeywords(juce::StringArray& keywords,
                                    const audio::InternalPluginSpec& spec) {
    if (audio::internalPluginHasTag(spec, "mutable-elements"))
        keywords.addIfNotAlreadyThere("Elements");
    else if (audio::internalPluginHasTag(spec, "mutable-rings"))
        keywords.addIfNotAlreadyThere("Rings");
    else if (audio::internalPluginHasTag(spec, "mutable-clouds"))
        keywords.addIfNotAlreadyThere("Clouds");
}

juce::String searchKeywordsForInternalSpec(const audio::InternalPluginSpec& spec) {
    juce::StringArray keywords;
    addSearchKeyword(keywords, spec.pluginId);
    for (int i = 0; i < spec.loadAliasCount; ++i)
        addSearchKeyword(keywords, spec.loadAliases[i]);
    addOriginalMutableNameKeywords(keywords, spec);
    return joinSearchKeywords(keywords);
}

juce::String searchKeywordsForCompiledSpec(const audio::compiled::CompiledPluginSpec& spec) {
    juce::StringArray keywords;
    addSearchKeyword(keywords, spec.pluginId);
    addSearchKeyword(keywords, spec.aliasKey);
    return joinSearchKeywords(keywords);
}

void applyRawPluginFieldsToDevice(const PluginBrowserInfo& plugin, magda::DeviceInfo& device) {
    device.name = plugin.name;
    device.manufacturer = plugin.manufacturer;
    device.pluginId =
        plugin.uniqueId.isEmpty() ? (plugin.name + "_" + plugin.format) : plugin.uniqueId;
    device.isInstrument = plugin.category == "Instrument";
    if (plugin.subcategory == "MIDI")
        device.deviceType = magda::DeviceType::MIDI;
    else if (device.isInstrument)
        device.deviceType = magda::DeviceType::Instrument;
    else
        device.deviceType = magda::DeviceType::Effect;
    device.browserCategoryOverride = plugin.categoryOverride;
}

/// The short format name an entry shows: JUCE names AU "AudioUnit".
juce::String formatLabel(const juce::String& pluginFormatName) {
    switch (magda::maybePluginFormatFromName(pluginFormatName)
                .value_or(magda::PluginFormat::Internal)) {
        case magda::PluginFormat::VST3:
            return "VST3";
        case magda::PluginFormat::AU:
            return "AU";
        case magda::PluginFormat::LV2:
            return "LV2";
        case magda::PluginFormat::Internal:
            break;
    }
    return pluginFormatName;
}

/// The scanned formats of @p plugin that the Prefer format setting leaves out of the list.
juce::Array<juce::PluginDescription> hiddenFormatsOf(const PluginBrowserInfo& plugin) {
    if (!plugin.isExternal)
        return {};
    const auto known = PluginService::getInstance().knownTypes();
    for (const auto& description : known)
        if (description.createIdentifierString() == plugin.uniqueId)
            return magda::PluginPreferences::getInstance().hiddenFormatsOf(description, known);
    return {};
}

PluginBrowserInfo rackEntry(const juce::String& name, const juce::String& deviceId,
                            const juce::String& searchKeywords) {
    auto entry = PluginBrowserInfo::createInternal(name, deviceId, false, kRackBrowserCategory,
                                                   searchKeywords);
    entry.category = kRackBrowserCategory;
    entry.alias.clear();  // a rack is not a device the DSL can load by alias
    return entry;
}

/// Rack and Multiband Rack, then each saved rack preset under the one it holds.
std::vector<PluginBrowserInfo> rackEntries() {
    std::vector<PluginBrowserInfo> entries{
        rackEntry("Rack", magda::kRackDeviceId, "chains"),
        rackEntry("Multiband Rack", magda::kMultibandRackDeviceId, "bands crossover split")};
    auto& presets = magda::PresetManager::getInstance();
    for (const auto& presetName : presets.getRackPresets()) {
        auto entry = rackEntry(presetName, magda::rackPresetDeviceId(presetName), "rack preset");
        entry.parentId = presets.isMultibandRackPreset(presetName) ? magda::kMultibandRackDeviceId
                                                                   : magda::kRackDeviceId;
        entries.push_back(std::move(entry));
    }
    return entries;
}

/// The preferred scanned plugins, with their stored metadata where the store answers.
std::vector<PluginBrowserInfo> externalEntries() {
    const auto pluginTypes = PluginService::getInstance().preferredTypes();
    if (pluginTypes.isEmpty())
        return {};

    try {
        const auto records = magda::PluginMetadataStore::defaultForCurrentThread().query();
        return mergeExternalPluginMetadata(pluginTypes, records);
    } catch (const std::exception& e) {
        DBG("Failed to query plugin metadata for browser: " << e.what()
                                                            << "; using KnownPluginList");
    }

    std::vector<PluginBrowserInfo> entries;
    for (const auto& description : pluginTypes)
        entries.push_back(PluginBrowserInfo::fromPluginDescription(description));
    return entries;
}

}  // namespace

magda::DeviceInfo deviceForPlugin(const PluginBrowserInfo& plugin) {
    magda::DeviceInfo device;
    applyRawPluginFieldsToDevice(plugin, device);
    device.uniqueId = plugin.uniqueId;
    device.fileOrIdentifier = plugin.fileOrIdentifier;

    if (plugin.format == "VST3") {
        device.format = magda::PluginFormat::VST3;
    } else if (plugin.format == "AU" || plugin.format == "AudioUnit") {
        device.format = magda::PluginFormat::AU;
    } else if (plugin.format == "LV2") {
        device.format = magda::PluginFormat::LV2;
    } else if (plugin.format == "Internal") {
        device.format = magda::PluginFormat::Internal;
    }
    return device;
}

// =============================================================================
// PluginBrowserInfo
// =============================================================================

PluginBrowserInfo PluginBrowserInfo::fromPluginDescription(const juce::PluginDescription& desc) {
    PluginBrowserInfo info;
    info.name = desc.name;
    info.manufacturer = desc.manufacturerName;
    info.category = desc.isInstrument ? "Instrument" : "Effect";
    info.format = desc.pluginFormatName;
    info.subcategory = desc.category.isNotEmpty() ? desc.category : "Other";
    info.isExternal = true;
    info.uniqueId = desc.createIdentifierString();
    info.fileOrIdentifier = desc.fileOrIdentifier;
    info.alias = generateAlias(desc.name);
    return info;
}

PluginBrowserInfo PluginBrowserInfo::createInternal(const juce::String& name,
                                                    const juce::String& pluginId, bool isInstrument,
                                                    const juce::String& subcategory,
                                                    const juce::String& searchKeywords) {
    PluginBrowserInfo info;
    info.name = name;
    info.manufacturer = "MAGDA";
    info.category = isInstrument ? "Instrument" : "Effect";
    info.format = "Internal";
    if (subcategory.isNotEmpty())
        info.subcategory = subcategory;
    else
        info.subcategory = isInstrument ? "Synth" : "Utility";
    info.isExternal = false;
    info.uniqueId = pluginId;
    info.fileOrIdentifier = pluginId;
    info.alias = generateAlias(name);
    info.searchKeywords = searchKeywords;
    return info;
}

juce::String PluginBrowserInfo::generateAlias(const juce::String& pluginName) {
    return magda::pluginNameToAlias(pluginName);
}

//==============================================================================
// PluginTreeItem - Leaf item representing a single plugin
//==============================================================================
class PluginBrowserContent::PluginTreeItem : public juce::TreeViewItem {
  public:
    /// A picker opens an entry's presets from its arrow; a click elsewhere picks the entry.
    static constexpr int kDisclosureWidth = 16;

    PluginTreeItem(PluginBrowserInfo plugin, PluginBrowserContent& owner)
        : plugin_(std::move(plugin)), owner_(owner) {}

    // A rack entry holds its saved presets.
    bool mightContainSubItems() override {
        return getNumSubItems() > 0;
    }

    void paintItem(juce::Graphics& g, int width, int height) override {
        auto bounds = juce::Rectangle<int>(0, 0, width, height);

        // Highlight if selected
        if (isSelected()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.3f));
            g.fillRect(bounds);
        }

        // Disclosure arrow for an entry with presets under it, else the favorite star
        if (getNumSubItems() > 0) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
            g.setFont(FontManager::getInstance().getUIFont(10.0f));
            g.drawText(isOpen() ? juce::String::fromUTF8("▼") : juce::String::fromUTF8("▶"),
                       bounds.removeFromLeft(kDisclosureWidth), juce::Justification::centred);
        } else if (plugin_.isFavorite) {
            g.setColour(juce::Colours::gold);
            g.setFont(FontManager::getInstance().getUIFont(10.0f));
            g.drawText(juce::String::fromUTF8("★"), bounds.removeFromLeft(16),
                       juce::Justification::centred);
        } else {
            bounds.removeFromLeft(16);
        }

        // Plugin type icon (capped to a small square so the glyphs don't
        // dominate the row height)
        auto iconArea = bounds.removeFromLeft(18);
        auto iconBounds = iconArea.toFloat().withSizeKeepingCentre(12.0f, 12.0f);
        if (const auto& icon = owner_.icons_[static_cast<std::size_t>(browserIconFor(plugin_))])
            icon->drawWithin(g, iconBounds, juce::RectanglePlacement::centred, 1.0f);
        bounds.removeFromLeft(2);

        // Format badge on the right (reserve space before drawing name)
        auto formatBounds = bounds.removeFromRight(40);

        // Plugin name
        g.setColour(ActiveTheme::getTextColour());
        g.setFont(FontManager::getInstance().getUIFont(12.0f));
        auto nameBounds = bounds.reduced(4, 0);
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(FontManager::getInstance().getUIFont(12.0f), plugin_.name, 0.0f, 0.0f);
        auto nameWidth =
            static_cast<int>(std::ceil(glyphs.getBoundingBox(0, -1, false).getWidth()));
        g.drawText(plugin_.name, nameBounds, juce::Justification::centredLeft);

        // Alias after the name (dimmed)
        if (plugin_.alias.isNotEmpty()) {
            auto aliasBounds = nameBounds.withLeft(nameBounds.getX() + nameWidth + 6);
            g.setColour(ActiveTheme::getSecondaryTextColour().withAlpha(0.5f));
            g.setFont(FontManager::getInstance().getUIFont(10.0f));
            g.drawText("@" + plugin_.alias, aliasBounds, juce::Justification::centredLeft);
        }
        g.setColour(ActiveTheme::getSecondaryTextColour());
        g.setFont(FontManager::getInstance().getUIFont(9.0f));
        g.drawText(plugin_.parentId.isNotEmpty() ? juce::String("Preset")
                                                 : formatLabel(plugin_.format),
                   formatBounds, juce::Justification::centredRight);
    }

    void itemClicked(const juce::MouseEvent& e) override {
        if (e.mods.isRightButtonDown()) {
            if (!owner_.picker_)
                owner_.showPluginContextMenu(plugin_, e.getScreenPosition());
        } else if (getNumSubItems() > 0 && (!owner_.picker_ || e.x < kDisclosureWidth)) {
            setOpen(!isOpen());
        } else if (owner_.picker_) {
            owner_.pick(plugin_);
        }
    }

    void itemDoubleClicked(const juce::MouseEvent&) override {
        if (owner_.picker_)
            owner_.pick(plugin_);
        else
            owner_.addToSelectedTrack(plugin_);
    }

    int getItemHeight() const override {
        return 24;
    }

    juce::String getTooltip() override {
        if (owner_.picker_)
            return "Click to choose " + plugin_.name + ".";
        const juce::String open = getNumSubItems() > 0 ? "Click to show or hide its presets. " : "";
        return open + "Double-click to add it to the selected track. Drag it to a track to add it "
                      "there. Right-click for its menu.";
    }

    juce::String getUniqueName() const override {
        return plugin_.name + "_" + plugin_.format;
    }

    // Enable drag-and-drop from plugin browser
    juce::var getDragSourceDescription() override {
        if (owner_.picker_)
            return {};
        // Encode plugin info as a DynamicObject for drop targets
        auto* obj = new juce::DynamicObject();
        obj->setProperty("type", "plugin");
        obj->setProperty("name", plugin_.name);
        obj->setProperty("manufacturer", plugin_.manufacturer);
        obj->setProperty("category", effectiveCategoryForPlugin(plugin_));
        obj->setProperty("rawCategory", plugin_.category);
        obj->setProperty("format", plugin_.format);
        obj->setProperty("subcategory", effectiveSubcategoryForPlugin(plugin_));
        obj->setProperty("rawSubcategory", plugin_.subcategory);
        obj->setProperty("categoryOverride", plugin_.categoryOverride);
        obj->setProperty("isInstrument", plugin_.category == "Instrument");
        obj->setProperty("browserIsInstrument", effectiveIsInstrument(plugin_));
        obj->setProperty("isExternal", plugin_.isExternal);
        // External plugin identification
        obj->setProperty("uniqueId", plugin_.uniqueId);
        obj->setProperty("fileOrIdentifier", plugin_.fileOrIdentifier);
        return {obj};
    }

    bool isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails&) override {
        return false;  // Plugin items don't accept drops
    }

  private:
    PluginBrowserInfo plugin_;
    PluginBrowserContent& owner_;
};

//==============================================================================
// CategoryTreeItem - Folder item for grouping plugins
//==============================================================================
class PluginBrowserContent::CategoryTreeItem : public juce::TreeViewItem {
  public:
    CategoryTreeItem(juce::String name, juce::String icon = "")
        : name_(std::move(name)), icon_(std::move(icon)) {}

    bool mightContainSubItems() override {
        return true;
    }

    void paintItem(juce::Graphics& g, int width, int height) override {
        auto bounds = juce::Rectangle<int>(0, 0, width, height);

        // Highlight if selected
        if (isSelected()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
            g.fillRect(bounds);
        }

        // Folder icon
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        g.setFont(FontManager::getInstance().getUIFont(12.0f));
        juce::String folderIcon =
            isOpen() ? juce::String::fromUTF8("▼ ") : juce::String::fromUTF8("▶ ");
        g.drawText(folderIcon, bounds.removeFromLeft(20), juce::Justification::centred);

        // Category icon if provided
        if (icon_.isNotEmpty()) {
            g.drawText(icon_, bounds.removeFromLeft(20), juce::Justification::centred);
        }

        // Category name
        g.setColour(ActiveTheme::getTextColour());
        g.setFont(FontManager::getInstance().getUIFontBold(12.0f));
        g.drawText(name_, bounds.reduced(4, 0), juce::Justification::centredLeft);

        // Item count
        auto countBounds = bounds.removeFromRight(40);
        g.setColour(ActiveTheme::getSecondaryTextColour());
        g.setFont(FontManager::getInstance().getUIFont(10.0f));
        g.drawText("(" + juce::String(getNumSubItems()) + ")", countBounds,
                   juce::Justification::centredRight);
    }

    void itemClicked(const juce::MouseEvent&) override {
        // Toggle open/closed state when clicked (since we hide JUCE's built-in buttons)
        setOpen(!isOpen());
    }

    int getItemHeight() const override {
        return 26;
    }

    juce::String getTooltip() override {
        return "Click to open or close this group.";
    }

    juce::String getUniqueName() const override {
        return name_;
    }

  private:
    juce::String name_;
    juce::String icon_;
};

//==============================================================================
// FolderTreeItem - user-defined folder (Folders view): accepts plugin drops
// and carries the folder context menu. The "Unfiled" bucket is a FolderTreeItem
// with isUserFolder = false — dropping there removes the folder assignment.
//==============================================================================
class PluginBrowserContent::FolderTreeItem : public CategoryTreeItem {
  public:
    FolderTreeItem(const juce::String& name, PluginBrowserContent& owner, bool isUserFolder)
        : CategoryTreeItem(name), owner_(owner), isUserFolder_(isUserFolder) {}

    bool isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& details) override {
        if (auto* obj = details.description.getDynamicObject())
            return obj->getProperty("type").toString() == "plugin";
        return false;
    }

    void itemDropped(const juce::DragAndDropTarget::SourceDetails& details,
                     int /*insertIndex*/) override {
        auto* obj = details.description.getDynamicObject();
        if (obj == nullptr)
            return;
        auto key = obj->getProperty("uniqueId").toString();
        if (key.isEmpty())
            key = obj->getProperty("name").toString();
        owner_.assignPluginToFolder(key, isUserFolder_ ? getUniqueName() : juce::String());
    }

    juce::String getTooltip() override {
        if (owner_.picker_)
            return CategoryTreeItem::getTooltip();
        return "Click to open or close the folder. Drag plug-ins here to file them. Right-click "
               "for "
               "the folder menu.";
    }

    void itemClicked(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu()) {
            if (owner_.picker_)
                return;
            owner_.showFolderContextMenu(isUserFolder_ ? getUniqueName() : juce::String(),
                                         e.getScreenPosition());
            return;
        }
        CategoryTreeItem::itemClicked(e);
    }

  private:
    PluginBrowserContent& owner_;
    bool isUserFolder_;
};

//==============================================================================
// PluginBrowserContent
//==============================================================================
std::string PluginBrowserContent::viewModeId(ViewMode mode) {
    switch (mode) {
        case ViewMode::ByCategory:
            return "category";
        case ViewMode::ByManufacturer:
            return "manufacturer";
        case ViewMode::ByFormat:
            return "format";
        case ViewMode::Favorites:
            return "favorites";
        case ViewMode::Folders:
            return "folders";
    }
    return "category";
}

PluginBrowserContent::ViewMode PluginBrowserContent::viewModeFromId(const std::string& id) {
    for (auto mode : {ViewMode::ByCategory, ViewMode::ByManufacturer, ViewMode::ByFormat,
                      ViewMode::Favorites, ViewMode::Folders}) {
        if (viewModeId(mode) == id)
            return mode;
    }
    return ViewMode::ByCategory;  // Unknown id (older or newer config)
}

void PluginBrowserContent::saveViewMode() const {
    auto& config = magda::Config::getInstance();
    const auto id = viewModeId(currentViewMode_);
    if (config.getPluginBrowserViewMode() != id) {
        config.setPluginBrowserViewMode(id);
        config.save();
    }
}

PluginBrowserContent::PluginBrowserContent(std::optional<Picker> picker)
    : picker_(std::move(picker)) {
    setName("Plugin Browser");

    // Setup search box
    searchBox_.onTextChange = [this]() { filterBySearch(searchBox_.getText()); };
    if (!picker_)
        searchBox_.shareSearchTerm();
    addAndMakeVisible(searchBox_);

    // Setup view mode selector, opening on the grouping the user last chose
    viewModeSelector_.addItem("By Category", 1);
    viewModeSelector_.addItem("By Manufacturer", 2);
    viewModeSelector_.addItem("By Format", 3);
    viewModeSelector_.addItem("Favorites", 4);
    viewModeSelector_.addItem("Folders", 5);
    currentViewMode_ = viewModeFromId(magda::Config::getInstance().getPluginBrowserViewMode());
    viewModeSelector_.setSelectedId(static_cast<int>(currentViewMode_) + 1,
                                    juce::dontSendNotification);
    viewModeSelector_.setLookAndFeel(&SmallComboBoxLookAndFeel::getInstance());
    viewModeSelector_.setTooltip("How the list groups the plug-ins.");
    viewModeSelector_.onChange = [this]() {
        currentViewMode_ = static_cast<ViewMode>(viewModeSelector_.getSelectedId() - 1);
        saveViewMode();
        rebuildTree();
    };
    addAndMakeVisible(viewModeSelector_);

    // Setup tree view
    pluginTree_.setDefaultOpenness(false);
    pluginTree_.setMultiSelectEnabled(false);
    pluginTree_.setOpenCloseButtonsVisible(false);  // We draw our own
    addAndMakeVisible(pluginTree_);

    applyThemeColours();

    // Build internal plugins and tree (external plugins are loaded when engine is set)
    magda::PluginPreferences::getInstance().addListener(this);
    magda::PresetManager::getInstance().addListener(this);
    plugins_ = getInternalPlugins();
    std::ranges::move(rackEntries(), std::back_inserter(plugins_));
    std::ranges::stable_sort(plugins_, browserEntryBefore);
    loadFolders();
    rebuildTree();
    if (picker_)
        refreshPluginList();
}

void PluginBrowserContent::applyThemeColours() {
    viewModeSelector_.setColour(juce::ComboBox::backgroundColourId,
                                ActiveTheme::getColour(ActiveTheme::SURFACE));
    viewModeSelector_.setColour(juce::ComboBox::textColourId, ActiveTheme::getTextColour());
    viewModeSelector_.setColour(juce::ComboBox::outlineColourId, ActiveTheme::getBorderColour());

    pluginTree_.setColour(juce::TreeView::backgroundColourId,
                          ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND));
    pluginTree_.setColour(juce::TreeView::linesColourId, ActiveTheme::getBorderColour());

    loadCategoryIcons();
}

void PluginBrowserContent::loadCategoryIcons() {
    static_assert(std::tuple_size_v<decltype(icons_)> == kBrowserIconCount);
    for (std::size_t i = 0; i < icons_.size(); ++i)
        icons_[i] = loadBrowserIcon(static_cast<BrowserIcon>(i));
}

void PluginBrowserContent::lookAndFeelChanged() {
    applyThemeColours();
    searchBox_.repaint();
    viewModeSelector_.repaint();
    pluginTree_.repaint();
    repaint();
}

bool PluginBrowserContent::keyPressed(const juce::KeyPress& key) {
    return searchBox_.handleFocusShortcut(key);
}

void PluginBrowserContent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getPanelBackgroundColour());
}

void PluginBrowserContent::resized() {
    auto bounds = getLocalBounds().reduced(8);

    // The picker puts its view selector on top, the search under it.
    if (picker_) {
        viewModeSelector_.setBounds(bounds.removeFromTop(26));
        bounds.removeFromTop(6);
        searchBox_.setBounds(bounds.removeFromTop(28));
        bounds.removeFromTop(6);
        pluginTree_.setBounds(bounds);
        return;
    }

    // Top row: search box and view mode selector, stacked when the panel is narrow (#3117)
    constexpr int kSelectorWidth = 130;
    constexpr int kMinSearchWidth = 160;
    auto topRow = bounds.removeFromTop(SearchTextEditor::kHeight);
    if (topRow.getWidth() < kSelectorWidth + 6 + kMinSearchWidth) {
        searchBox_.setBounds(topRow);
        bounds.removeFromTop(6);
        viewModeSelector_.setBounds(bounds.removeFromTop(30));
    } else {
        viewModeSelector_.setBounds(
            topRow.removeFromRight(kSelectorWidth).withSizeKeepingCentre(kSelectorWidth, 30));
        topRow.removeFromRight(6);
        searchBox_.setBounds(topRow);
    }

    bounds.removeFromTop(6);

    // Tree view takes remaining space
    pluginTree_.setBounds(bounds);
}

void PluginBrowserContent::onActivated() {
    // The known list arrives with the engine, which need not have been up when this
    // panel was built.
    if (listening_ || PluginService::getInstance().knownList() == nullptr)
        return;

    PluginService::getInstance().addListChangeListener(this);
    listening_ = true;
    refreshPluginList();
}

void PluginBrowserContent::onDeactivated() {
    // Could save state here
}

void PluginBrowserContent::onPanelExpanded() {
    searchBox_.grabKeyboardFocus();
}

std::vector<PluginBrowserInfo> PluginBrowserContent::getInternalPlugins() {
    std::vector<PluginBrowserInfo> list;
    // Internal devices: the registry is the single source of truth.
    // A device appears here by setting showInBrowser on its InternalPluginSpec -
    // no separate hand-maintained list to keep in sync.
    // Under the MAGDA engine a device it cannot play would arrive silent, so it
    // is not offered (#2437).
    const auto listedInBrowser = [](const audio::InternalPluginSpec* spec) {
        return spec->showInBrowser && audio::engine_adapter::engineRendersDevice(spec->pluginId);
    };
    const auto asBrowserEntry = [](const audio::InternalPluginSpec* spec) {
        return PluginBrowserInfo::createInternal(spec->displayName, spec->pluginId,
                                                 spec->isInstrument, spec->browserCategory,
                                                 searchKeywordsForInternalSpec(*spec));
    };
    std::ranges::copy(audio::getAllInternalPluginSpecs() | std::views::filter(listedInBrowser) |
                          std::views::transform(asBrowserEntry),
                      std::back_inserter(list));

    // Compiled-Faust devices come from their own registry.
    const auto asCompiledBrowserEntry = [](const audio::compiled::CompiledPluginSpec* spec) {
        return PluginBrowserInfo::createInternal(spec->displayName, spec->pluginId,
                                                 spec->isInstrument, spec->browserCategory,
                                                 searchKeywordsForCompiledSpec(*spec));
    };
    std::ranges::transform(audio::compiled::getAllCompiledPluginSpecs(), std::back_inserter(list),
                           asCompiledBrowserEntry);
    // External hardware insert: one registry kind, surfaced as
    // two browser entries — External FX (audio send/return) and External
    // Instrument (MIDI send + audio return). The split is carried by isInstrument
    // on the created DeviceInfo; the send/return picker lives in the device slot.
    // (The registry spec keeps showInBrowser=false so it isn't also auto-listed.)
    if (const auto* insertSpec = audio::findInternalPluginSpecWithTag("external-insert")) {
        list.push_back(PluginBrowserInfo::createInternal("External FX", insertSpec->pluginId,
                                                         /*isInstrument*/ false, "External"));
        list.push_back(PluginBrowserInfo::createInternal(
            "External Instrument", insertSpec->pluginId, /*isInstrument*/ true, "External"));
    }
    // The + menus list it as is, so it comes in the browser's own order.
    std::ranges::stable_sort(list, browserEntryBefore);
    return list;
}

PluginBrowserContent::~PluginBrowserContent() {
    magda::PluginPreferences::getInstance().removeListener(this);
    magda::PresetManager::getInstance().removeListener(this);
    if (listening_)
        PluginService::getInstance().removeListChangeListener(this);
    // Clear root item before TreeView destructor runs
    pluginTree_.setRootItem(nullptr);
}

void PluginBrowserContent::changeListenerCallback(juce::ChangeBroadcaster* /*source*/) {
    // KnownPluginList changed (e.g. scan completed) — refresh the browser
    refreshPluginList();
}

void PluginBrowserContent::externalPluginFormatPreferenceChanged(
    std::optional<magda::PluginFormat> preference) {
    juce::ignoreUnused(preference);
    refreshPluginList();
}

void PluginBrowserContent::rackPresetsChanged() {
    refreshPluginList();
}

std::vector<PluginBrowserInfo> PluginBrowserContent::listEntries() {
    auto entries = getInternalPlugins();
    std::ranges::move(rackEntries(), std::back_inserter(entries));
    std::ranges::move(externalEntries(), std::back_inserter(entries));
    std::ranges::stable_sort(entries, browserEntryBefore);
    auto& prefs = magda::PluginPreferences::getInstance();
    for (auto& plugin : entries)
        plugin.categoryOverride =
            prefs.browserCategoryOverride(preferenceIdentifierForPlugin(plugin));
    return entries;
}

void PluginBrowserContent::refreshPluginList() {
    plugins_ = listEntries();
    if (picker_ && picker_->keep)
        std::erase_if(plugins_, [this](const auto& plugin) { return !picker_->keep(plugin); });
    loadFavorites();
    loadAliases();
    loadFolders();
    // The shared term may have been typed in the media browser before this list arrived.
    filterBySearch(searchBox_.getText());
}

void PluginBrowserContent::rebuildTree() {
    pluginTree_.setRootItem(nullptr);
    rootItem_.reset();

    auto root = std::make_unique<CategoryTreeItem>("Plugins");

    // plugins_ is in name order, so each folder lists its entries in the order they are added.
    // A rack preset goes under its rack, unless the view or the user put it somewhere of its own.
    std::map<juce::String, PluginTreeItem*> rackItems;
    std::vector<const PluginBrowserInfo*> nestedPresets;
    const auto addEntry = [&](juce::TreeViewItem& folder, const PluginBrowserInfo& plugin) {
        auto* item = new PluginTreeItem(plugin, *this);
        folder.addSubItem(item);
        if (isRackBrowserEntry(plugin) && plugin.parentId.isEmpty())
            rackItems[plugin.uniqueId] = item;
    };

    if (currentViewMode_ == ViewMode::Folders) {
        // Folders in creation order, empty ones included so a new folder is a visible drop
        // target, then everything unassigned under "Unfiled".
        std::map<juce::String, FolderTreeItem*> folderItems;
        for (const auto& folderName : folderNames_) {
            auto* item = new FolderTreeItem(folderName, *this, true);
            root->addSubItem(item);
            folderItems[folderName] = item;
        }
        auto* unfiled = new FolderTreeItem("Unfiled", *this, false);
        for (const auto& plugin : plugins_) {
            auto it = pluginFolderByKey_.find(preferenceIdentifierForPlugin(plugin));
            if (it != pluginFolderByKey_.end() && folderItems.count(it->second) > 0)
                addEntry(*folderItems[it->second], plugin);
            else if (plugin.parentId.isNotEmpty())
                nestedPresets.push_back(&plugin);
            else
                addEntry(*unfiled, plugin);
        }
        root->addSubItem(unfiled);
    } else if (currentViewMode_ == ViewMode::Favorites) {
        auto favorites = std::make_unique<CategoryTreeItem>("Favorites");
        for (const auto& plugin : plugins_ | std::views::filter(&PluginBrowserInfo::isFavorite))
            addEntry(*favorites, plugin);
        if (favorites->getNumSubItems() > 0)
            root->addSubItem(favorites.release());
    } else {
        const bool byCategory = currentViewMode_ == ViewMode::ByCategory;
        const auto folderOf = [this](const PluginBrowserInfo& plugin) {
            if (currentViewMode_ == ViewMode::ByCategory)
                return std::pair{categoryFolderFor(plugin), categorySubfolderFor(plugin)};
            return std::pair{currentViewMode_ == ViewMode::ByManufacturer ? plugin.manufacturer
                                                                          : plugin.format,
                             juce::String()};
        };
        const auto listedOnItsOwn = [](const PluginBrowserInfo& plugin) {
            return plugin.parentId.isEmpty();
        };

        juce::StringArray topFolders;
        std::map<juce::String, juce::StringArray> subfolders;
        for (const auto& plugin : plugins_ | std::views::filter(listedOnItsOwn)) {
            const auto [top, sub] = folderOf(plugin);
            topFolders.addIfNotAlreadyThere(top);
            if (sub.isNotEmpty())
                subfolders[top].addIfNotAlreadyThere(sub);
        }
        std::sort(topFolders.begin(), topFolders.end(), [byCategory](const auto& a, const auto& b) {
            return compareBrowserFolders(a, b, byCategory) < 0;
        });

        // Subfolders come before the entries a folder holds directly.
        std::map<std::pair<juce::String, juce::String>, CategoryTreeItem*> folderItems;
        for (const auto& top : topFolders) {
            auto* topItem = new CategoryTreeItem(top);
            root->addSubItem(topItem);
            folderItems[{top, {}}] = topItem;
            auto& subs = subfolders[top];
            std::sort(subs.begin(), subs.end(),
                      [](const auto& a, const auto& b) { return compareBrowserNames(a, b) < 0; });
            for (const auto& sub : subs) {
                auto* subItem = new CategoryTreeItem(sub);
                topItem->addSubItem(subItem);
                folderItems[{top, sub}] = subItem;
            }
        }

        for (const auto& plugin : plugins_) {
            if (listedOnItsOwn(plugin))
                addEntry(*folderItems[folderOf(plugin)], plugin);
            else
                nestedPresets.push_back(&plugin);
        }
    }

    for (const auto* preset : nestedPresets) {
        if (const auto rack = rackItems.find(preset->parentId); rack != rackItems.end())
            rack->second->addSubItem(new PluginTreeItem(*preset, *this));
    }

    rootItem_ = std::move(root);
    pluginTree_.setRootItem(rootItem_.get());
    pluginTree_.setRootItemVisible(false);

    // Open first level
    for (int i = 0; i < rootItem_->getNumSubItems(); ++i)
        rootItem_->getSubItem(i)->setOpen(true);
}

void PluginBrowserContent::filterBySearch(const juce::String& searchText) {
    // For now just rebuild - a real implementation would filter the tree
    if (searchText.isEmpty()) {
        rebuildTree();
        return;
    }

    pluginTree_.setRootItem(nullptr);
    rootItem_.reset();

    auto root = std::make_unique<CategoryTreeItem>("Search Results");

    for (const auto& plugin : plugins_) {
        const auto effectiveCategory = effectiveCategoryForPlugin(plugin);
        const auto effectiveSubcategory = effectiveSubcategoryForPlugin(plugin);
        if (plugin.name.containsIgnoreCase(searchText) ||
            plugin.manufacturer.containsIgnoreCase(searchText) ||
            plugin.category.containsIgnoreCase(searchText) ||
            plugin.subcategory.containsIgnoreCase(searchText) ||
            plugin.categoryOverride.containsIgnoreCase(searchText) ||
            plugin.alias.containsIgnoreCase(searchText) ||
            plugin.uniqueId.containsIgnoreCase(searchText) ||
            plugin.fileOrIdentifier.containsIgnoreCase(searchText) ||
            plugin.searchKeywords.containsIgnoreCase(searchText) ||
            effectiveCategory.containsIgnoreCase(searchText) ||
            effectiveSubcategory.containsIgnoreCase(searchText)) {
            root->addSubItem(new PluginTreeItem(plugin, *this));
        }
    }

    rootItem_ = std::move(root);
    pluginTree_.setRootItem(rootItem_.get());
    pluginTree_.setRootItemVisible(false);
    rootItem_->setOpen(true);
}

void PluginBrowserContent::pick(const PluginBrowserInfo& plugin) {
    const auto onPick = picker_->onPick;
    if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
        box->dismiss();
    if (onPick)
        onPick(deviceForPlugin(plugin));
}

void PluginBrowserContent::addToSelectedTrack(const PluginBrowserInfo& plugin) {
    auto& tm = magda::TrackManager::getInstance();
    const auto selectedTrack = tm.getSelectedTrack();
    // TODO: make the insertion point configurable; track devices display before racks.
    const auto device = deviceForPlugin(plugin);
    if (selectedTrack != magda::INVALID_TRACK_ID &&
        !warnIfDeviceRefused(magda::ChainNodePath::trackLevel(selectedTrack), device))
        tm.addDeviceToTrack(selectedTrack, device);
}

void PluginBrowserContent::showPluginContextMenu(const PluginBrowserInfo& plugin,
                                                 juce::Point<int> position) {
    juce::PopupMenu menu;

    auto& trackManager = magda::TrackManager::getInstance();
    bool hasTrack = trackManager.getSelectedTrack() != magda::INVALID_TRACK_ID;
    bool hasChain = trackManager.hasSelectedChain();

    // Only show add options when selection exists
    if (hasTrack) {
        menu.addItem(1, "Add to Selected Track");
    }
    if (hasChain) {
        menu.addItem(2, "Add to Selected Chain");
    }
    // The formats the Prefer format setting hides stay addable from here (#3629).
    const auto hiddenFormats = hiddenFormatsOf(plugin);
    for (int i = 0; i < hiddenFormats.size(); ++i)
        menu.addItem(kAddAsFormatItemBase + i,
                     "Add as " + formatLabel(hiddenFormats[i].pluginFormatName), hasTrack);
    if (hasTrack || hasChain || !hiddenFormats.isEmpty()) {
        menu.addSeparator();
    }

    // A rack has no parameters of its own and no alias to load it by.
    const bool isRack = isRackBrowserEntry(plugin);
    if (!isRack) {
        menu.addItem(3, "Configure Parameters...");
        if (plugin.isExternal)
            menu.addItem(13, "Configure AI Sound Designer...");
        menu.addItem(7, "Edit Alias...");
        menu.addSeparator();
    }

    const auto pluginIdentifier = preferenceIdentifierForPlugin(plugin);

    // Internal devices with a registered agent and external plugins with an
    // explicit AI parameter selection can expose/hide the Sound Designer.
    if (magda::isSoundDesignSupported(plugin.uniqueId) ||
        magda::PluginParameterConfigStore::hasAiSoundDesignerParameters(plugin.uniqueId)) {
        juce::PopupMenu::Item item("AI Sound Designer");
        item.itemID = 12;
        item.isTicked =
            magda::PluginPreferences::getInstance().aiSoundDesignerEnabled(pluginIdentifier);
        item.image = magda::makeAiSoundDesignerIcon(
            magda::ActiveTheme::getColour(magda::ActiveTheme::ACCENT_PRIMARY));
        menu.addItem(std::move(item));
        menu.addSeparator();
    }

    // Instrument-form plugins can be manually routed as MIDI FX when their
    // runtime metadata is too synth-like to classify automatically.
    if (plugin.category == "Instrument") {
        auto& prefs = magda::PluginPreferences::getInstance();
        const bool prefersGrid = prefs.prefersDrumGrid(pluginIdentifier);
        const bool treatsAsMidiFx = plugin.categoryOverride == "MIDI FX";
        menu.addItem(10, "Prefer Drum Grid", true, prefersGrid);
        menu.addItem(11, "Treat as MIDI FX", true, treatsAsMidiFx);
        menu.addSeparator();
    }

    menu.addItem(5, plugin.isFavorite ? "Remove from Favorites" : "Add to Favorites");

    // User folders — assign from any view; the Folders view shows the result.
    {
        const auto currentFolderIt = pluginFolderByKey_.find(pluginIdentifier);
        const juce::String currentFolder =
            currentFolderIt != pluginFolderByKey_.end() ? currentFolderIt->second : juce::String();
        juce::PopupMenu folderMenu;
        for (int i = 0; i < folderNames_.size(); ++i)
            folderMenu.addItem(100 + i, folderNames_[i], true, folderNames_[i] == currentFolder);
        if (!folderNames_.isEmpty())
            folderMenu.addSeparator();
        folderMenu.addItem(99, "New Folder...");
        if (currentFolder.isNotEmpty())
            folderMenu.addItem(98, "Remove from Folder");
        menu.addSubMenu("Add to Folder", folderMenu);
    }

    if (!isRack) {
        menu.addSeparator();
        menu.addItem(6, "Show in Finder", !plugin.fileOrIdentifier.isEmpty());
    }

    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetScreenArea({position.x, position.y, 1, 1}),
        [this, plugin, hiddenFormats](int result) {
            auto& tm = magda::TrackManager::getInstance();
            if (const int format = result - kAddAsFormatItemBase;
                format >= 0 && format < hiddenFormats.size()) {
                addToSelectedTrack(PluginBrowserInfo::fromPluginDescription(hiddenFormats[format]));
                return;
            }

            switch (result) {
                case 1:
                    addToSelectedTrack(plugin);
                    break;
                case 2: {
                    // Add to selected chain
                    const auto device = deviceForPlugin(plugin);
                    const auto chainPath = magda::ChainNodePath::chain(tm.getSelectedChainTrackId(),
                                                                       tm.getSelectedChainRackId(),
                                                                       tm.getSelectedChainId());
                    if (tm.hasSelectedChain() && !warnIfDeviceRefused(chainPath, device)) {
                        tm.addDeviceToChain(chainPath.trackId, tm.getSelectedChainRackId(),
                                            tm.getSelectedChainId(), device);
                        DBG("Added device: " + plugin.name + " to selected chain");
                    }
                    break;
                }
                case 3:
                    showParameterConfigDialog(plugin);
                    break;
                case 13:
                    // External sound design uses the same parameter metadata
                    // panel, with its dedicated "AI Agent" selection column.
                    showParameterConfigDialog(plugin);
                    break;
                case 5:
                    toggleFavorite(plugin);
                    break;
                case 6: {
                    // LV2 identifies a plugin by URI, not by path, and juce::File
                    // asserts on anything that is not an absolute path.
                    if (!juce::File::isAbsolutePath(plugin.fileOrIdentifier)) {
                        DBG("Cannot reveal plugin - not a file path: " + plugin.fileOrIdentifier);
                        break;
                    }
                    juce::File pluginFile(plugin.fileOrIdentifier);
                    if (pluginFile.exists()) {
                        pluginFile.revealToUser();
                    } else {
                        DBG("Cannot reveal plugin - file missing: " + plugin.fileOrIdentifier);
                    }
                    break;
                }
                case 7:
                    showEditAliasDialog(plugin);
                    break;
                case 10: {
                    auto& prefs = magda::PluginPreferences::getInstance();
                    const auto pluginIdentifier = preferenceIdentifierForPlugin(plugin);
                    prefs.setPrefersDrumGrid(pluginIdentifier,
                                             !prefs.prefersDrumGrid(pluginIdentifier));
                    rebuildTree();
                    break;
                }
                case 11: {
                    auto& prefs = magda::PluginPreferences::getInstance();
                    const auto pluginIdentifier = preferenceIdentifierForPlugin(plugin);
                    const auto currentOverride = prefs.browserCategoryOverride(pluginIdentifier);
                    prefs.setBrowserCategoryOverride(
                        pluginIdentifier,
                        currentOverride == "MIDI FX" ? juce::String() : juce::String("MIDI FX"));
                    const auto sameIdentifier = [&pluginIdentifier](const auto& p) {
                        return preferenceIdentifierForPlugin(p) == pluginIdentifier;
                    };
                    for (auto& p : plugins_ | std::views::filter(sameIdentifier))
                        p.categoryOverride = prefs.browserCategoryOverride(pluginIdentifier);
                    rebuildTree();
                    break;
                }
                case 12: {
                    auto& prefs = magda::PluginPreferences::getInstance();
                    const auto pluginIdentifier = preferenceIdentifierForPlugin(plugin);
                    prefs.setAiSoundDesignerEnabled(
                        pluginIdentifier, !prefs.aiSoundDesignerEnabled(pluginIdentifier));
                    break;
                }
                case 98:
                    assignPluginToFolder(preferenceIdentifierForPlugin(plugin), {});
                    break;
                case 99:
                    showNewFolderDialog(preferenceIdentifierForPlugin(plugin));
                    break;
                default:
                    if (result >= 100 && result - 100 < folderNames_.size())
                        assignPluginToFolder(preferenceIdentifierForPlugin(plugin),
                                             folderNames_[result - 100]);
                    break;
            }
        });
}

void PluginBrowserContent::showParameterConfigDialog(const PluginBrowserInfo& plugin) {
    // If it's an external plugin with a unique ID, load real parameters
    if (!plugin.uniqueId.isEmpty()) {
        ParameterConfigDialog::showForPlugin(plugin.uniqueId, plugin.name, this);
    } else {
        // Fall back to mock data for internal plugins or plugins without IDs
        ParameterConfigDialog::show(plugin.name, this);
    }
}

void PluginBrowserContent::toggleFavorite(const PluginBrowserInfo& plugin) {
    const auto match = std::ranges::find(plugins_, preferenceIdentifierForPlugin(plugin),
                                         preferenceIdentifierForPlugin);
    if (match != plugins_.end()) {
        match->isFavorite = !match->isFavorite;
        DBG("Toggled favorite: " + match->name + " -> " + (match->isFavorite ? "true" : "false"));
    }

    saveFavorites();
    rebuildTree();
}

void PluginBrowserContent::saveFavorites() {
    if (!favoritesLoaded_) {
        DBG("Skipping plugin favorite save because the last load failed");
        return;
    }
    try {
        auto& store = magda::PluginMetadataStore::defaultForCurrentThread();
        std::vector<magda::PluginFavoriteUpdate> updates;
        updates.reserve(plugins_.size());
        for (const auto& plugin : plugins_) {
            const auto key = preferenceIdentifierForPlugin(plugin);
            updates.push_back({key, plugin.name, plugin.isFavorite});
        }
        store.saveFavorites(updates);
    } catch (const std::exception& e) {
        DBG("Failed to save plugin favorites: " << e.what());
    }
}

void PluginBrowserContent::loadFavorites() {
    favoritesLoaded_ = false;
    try {
        const auto favoriteKeys =
            magda::PluginMetadataStore::defaultForCurrentThread().favoriteKeys();
        for (auto& plugin : plugins_) {
            const auto key = preferenceIdentifierForPlugin(plugin);
            plugin.isFavorite = favoriteKeys.contains(key);
        }
        favoritesLoaded_ = true;
    } catch (const std::exception& e) {
        DBG("Failed to load plugin favorites: " << e.what());
    }
}

void PluginBrowserContent::saveAliases() {
    if (!aliasesLoaded_) {
        DBG("Skipping plugin alias save because the last load failed");
        return;
    }
    try {
        auto& store = magda::PluginMetadataStore::defaultForCurrentThread();
        std::map<juce::String, juce::String> aliases;
        for (const auto& plugin : plugins_) {
            const auto key = preferenceIdentifierForPlugin(plugin);
            const auto defaultAlias = PluginBrowserInfo::generateAlias(plugin.name);
            aliases[key] = plugin.alias == defaultAlias ? juce::String() : plugin.alias;
        }
        store.saveAliases(aliases);
    } catch (const std::exception& e) {
        DBG("Failed to save plugin aliases: " << e.what());
    }
}

void PluginBrowserContent::loadAliases() {
    aliasesLoaded_ = false;
    try {
        const auto aliasMap = magda::PluginMetadataStore::defaultForCurrentThread().aliases();
        for (auto& plugin : plugins_) {
            const auto key = preferenceIdentifierForPlugin(plugin);
            if (const auto it = aliasMap.find(key); it != aliasMap.end())
                plugin.alias = it->second;
        }
        aliasesLoaded_ = true;
    } catch (const std::exception& e) {
        DBG("Failed to load plugin aliases: " << e.what());
    }
}

void PluginBrowserContent::showEditAliasDialog(const PluginBrowserInfo& plugin) {
    auto* alertWindow = new magda::MagdaAlertWindow("Edit Plugin Alias",
                                                    "Set a custom alias for " + plugin.name + ":",
                                                    juce::MessageBoxIconType::NoIcon);
    alertWindow->addTextEditor("alias", plugin.alias, "Alias:");
    alertWindow->addButton("OK", 1);
    alertWindow->addButton("Cancel", 0);
    alertWindow->addButton("Reset", 2);

    juce::String pluginKey = preferenceIdentifierForPlugin(plugin);
    juce::String pluginName = plugin.name;

    alertWindow->enterModalState(
        true,
        juce::ModalCallbackFunction::create([this, alertWindow, pluginKey, pluginName](int result) {
            if (result == 1) {
                // OK — apply custom alias
                auto newAlias = alertWindow->getTextEditorContents("alias").trim();
                if (newAlias.isNotEmpty()) {
                    const auto match =
                        std::ranges::find(plugins_, pluginKey, preferenceIdentifierForPlugin);
                    if (match != plugins_.end())
                        match->alias = std::move(newAlias);
                    saveAliases();
                    rebuildTree();
                }
            } else if (result == 2) {
                // Reset to auto-generated
                const auto match =
                    std::ranges::find(plugins_, pluginKey, preferenceIdentifierForPlugin);
                if (match != plugins_.end())
                    match->alias = PluginBrowserInfo::generateAlias(pluginName);
                saveAliases();
                rebuildTree();
            }
            delete alertWindow;
        }),
        true);
}

//==============================================================================
// User folders (issue #1700)
//==============================================================================

void PluginBrowserContent::assignPluginToFolder(const juce::String& pluginKey,
                                                const juce::String& folderName) {
    if (pluginKey.isEmpty())
        return;
    if (folderName.isEmpty())
        pluginFolderByKey_.erase(pluginKey);
    else
        pluginFolderByKey_[pluginKey] = folderName;
    saveFolders();
    rebuildTree();
}

void PluginBrowserContent::createFolder(const juce::String& name) {
    // "Unfiled" is the reserved bucket for unassigned plugins.
    if (name.isEmpty() || name == "Unfiled" || folderNames_.contains(name))
        return;
    folderNames_.add(name);
    saveFolders();
    rebuildTree();
}

void PluginBrowserContent::renameFolder(const juce::String& oldName, const juce::String& newName) {
    if (newName.isEmpty() || newName == "Unfiled" || folderNames_.contains(newName) ||
        !folderNames_.contains(oldName))
        return;
    folderNames_.set(folderNames_.indexOf(oldName), newName);
    for (auto& [key, folder] : pluginFolderByKey_) {
        if (folder == oldName)
            folder = newName;
    }
    saveFolders();
    rebuildTree();
}

void PluginBrowserContent::deleteFolder(const juce::String& name) {
    folderNames_.removeString(name);
    // Its plugins fall back to Unfiled.
    std::erase_if(pluginFolderByKey_, [&](const auto& entry) { return entry.second == name; });
    saveFolders();
    rebuildTree();
}

void PluginBrowserContent::showFolderContextMenu(const juce::String& folderName,
                                                 juce::Point<int> position) {
    juce::PopupMenu menu;
    menu.addItem(1, "New Folder...");
    if (folderName.isNotEmpty()) {
        menu.addItem(2, "Rename...");
        menu.addItem(3, "Delete Folder");
    }
    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetScreenArea({position.x, position.y, 1, 1}),
        [this, folderName](int result) {
            switch (result) {
                case 1:
                    showNewFolderDialog();
                    break;
                case 2:
                    showRenameFolderDialog(folderName);
                    break;
                case 3:
                    deleteFolder(folderName);
                    break;
                default:  // menu dismissed
                    break;
            }
        });
}

void PluginBrowserContent::showNewFolderDialog(const juce::String& pluginKeyToAssign) {
    auto* alertWindow = new magda::MagdaAlertWindow(
        "New Plugin Folder", "Folder name:", juce::MessageBoxIconType::NoIcon);
    alertWindow->addTextEditor("name", "", "Name:");
    alertWindow->addButton("OK", 1);
    alertWindow->addButton("Cancel", 0);

    alertWindow->enterModalState(
        true,
        juce::ModalCallbackFunction::create([this, alertWindow, pluginKeyToAssign](int result) {
            if (result == 1) {
                const auto name = alertWindow->getTextEditorContents("name").trim();
                createFolder(name);
                if (pluginKeyToAssign.isNotEmpty() && folderNames_.contains(name))
                    assignPluginToFolder(pluginKeyToAssign, name);
            }
            delete alertWindow;
        }),
        true);
}

void PluginBrowserContent::showRenameFolderDialog(const juce::String& folderName) {
    auto* alertWindow = new magda::MagdaAlertWindow(
        "Rename Folder", "New name for " + folderName + ":", juce::MessageBoxIconType::NoIcon);
    alertWindow->addTextEditor("name", folderName, "Name:");
    alertWindow->addButton("OK", 1);
    alertWindow->addButton("Cancel", 0);

    alertWindow->enterModalState(
        true, juce::ModalCallbackFunction::create([this, alertWindow, folderName](int result) {
            if (result == 1)
                renameFolder(folderName, alertWindow->getTextEditorContents("name").trim());
            delete alertWindow;
        }),
        true);
}

juce::File PluginBrowserContent::getFoldersFile() {
    return magda::paths::pluginFoldersFile();
}

void PluginBrowserContent::saveFolders() {
    juce::XmlElement root("PluginFolders");

    for (const auto& name : folderNames_) {
        auto* folderElem = root.createNewChildElement("Folder");
        folderElem->setAttribute("name", name);
        for (const auto& [key, folder] : pluginFolderByKey_) {
            if (folder == name)
                folderElem->createNewChildElement("Plugin")->setAttribute("key", key);
        }
    }

    auto file = getFoldersFile();
    file.getParentDirectory().createDirectory();
    root.writeTo(file);
}

void PluginBrowserContent::loadFolders() {
    folderNames_.clear();
    pluginFolderByKey_.clear();

    auto file = getFoldersFile();
    if (!file.existsAsFile())
        return;

    auto xml = juce::parseXML(file);
    if (!xml)
        return;

    for (auto* folderElem : xml->getChildWithTagNameIterator("Folder")) {
        const auto name = folderElem->getStringAttribute("name");
        if (name.isEmpty() || folderNames_.contains(name))
            continue;
        folderNames_.add(name);
        for (auto* pluginElem : folderElem->getChildWithTagNameIterator("Plugin")) {
            const auto key = pluginElem->getStringAttribute("key");
            if (key.isNotEmpty())
                pluginFolderByKey_[key] = name;
        }
    }
}

}  // namespace magda::daw::ui
