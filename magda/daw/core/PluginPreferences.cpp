// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PluginPreferences.hpp"

#include <algorithm>

#include "AppPaths.hpp"
#include "version.hpp"

namespace magda {

namespace {
constexpr const char* kKind = "plugin_preferences";
constexpr const char* kDrumGridBuiltinId = "drumgrid";
constexpr const char* kInstrumentRackWrapperId = "rack";
constexpr const char* kMidiFxCategoryOverride = "MIDI FX";
constexpr const char* kFormatVST3 = "VST3";
constexpr const char* kFormatAU = "AU";
constexpr const char* kFormatLV2 = "LV2";
constexpr const char* kNoFormatPreference = "None";

// Plugins whose per-instance kit should NOT be mirrored to a user-global
// default. Internal DrumGrid is the canonical case: its kit is built
// dynamically per instance from whatever samples the user drops on each
// chain — no transferable default exists between instances.
bool hasGlobalKitDefault(const juce::String& pluginIdentifier) {
    return pluginIdentifier != kDrumGridBuiltinId;
}

juce::String formatPreferenceToString(std::optional<PluginFormat> preference) {
    if (!preference)
        return kNoFormatPreference;
    switch (*preference) {
        case PluginFormat::AU:
            return kFormatAU;
        case PluginFormat::LV2:
            return kFormatLV2;
        default:
            return kFormatVST3;
    }
}

std::optional<PluginFormat> formatPreferenceFromString(const juce::String& value) {
    if (value == kNoFormatPreference)
        return std::nullopt;
    // Only the external formats are valid preferences; anything else (including
    // Internal, and any stored value from a future build) falls back to VST3.
    switch (pluginFormatFromName(value)) {
        case PluginFormat::AU:
            return PluginFormat::AU;
        case PluginFormat::LV2:
            return PluginFormat::LV2;
        default:
            return PluginFormat::VST3;
    }
}

juce::String duplicateGroupKey(const juce::PluginDescription& desc) {
    return desc.name.trim().toLowerCase() + "|" + desc.manufacturerName.trim().toLowerCase();
}
}  // namespace

PluginPreferences& PluginPreferences::getInstance() {
    static PluginPreferences instance;
    return instance;
}

PluginPreferences::PluginPreferences() {
    loadUnlocked();
}

bool PluginPreferences::prefersDrumGrid(const juce::String& pluginIdentifier) const {
    if (pluginIdentifier.isEmpty() || pluginIdentifier == kInstrumentRackWrapperId)
        return false;
    std::scoped_lock lock(mutex_);
    if (drumGridPlugins_.find(pluginIdentifier) != drumGridPlugins_.end())
        return true;
    // Built-in default: MAGDA's DrumGrid plugin opens in the drum-grid view
    // even when nothing is recorded.
    return pluginIdentifier == kDrumGridBuiltinId;
}

void PluginPreferences::setPrefersDrumGrid(const juce::String& pluginIdentifier, bool prefer) {
    if (pluginIdentifier.isEmpty() || pluginIdentifier == kInstrumentRackWrapperId)
        return;

    bool changed = false;
    {
        std::scoped_lock lock(mutex_);
        changed = prefer ? drumGridPlugins_.insert(pluginIdentifier).second
                         : drumGridPlugins_.erase(pluginIdentifier) > 0;
        if (changed)
            saveUnlocked();
    }

    if (changed)
        notifyDrumGridPreferenceChanged(pluginIdentifier);
}

bool PluginPreferences::treatsAsMidiFx(const juce::String& pluginIdentifier) const {
    return browserCategoryOverride(pluginIdentifier) == kMidiFxCategoryOverride;
}

void PluginPreferences::setTreatsAsMidiFx(const juce::String& pluginIdentifier,
                                          bool treatAsMidiFx) {
    setBrowserCategoryOverride(
        pluginIdentifier, treatAsMidiFx ? juce::String(kMidiFxCategoryOverride) : juce::String());
}

bool PluginPreferences::aiSoundDesignerEnabled(const juce::String& pluginIdentifier) const {
    if (pluginIdentifier.isEmpty() || pluginIdentifier == kInstrumentRackWrapperId)
        return true;
    std::scoped_lock lock(mutex_);
    return aiSoundDesignerHidden_.find(pluginIdentifier) == aiSoundDesignerHidden_.end();
}

void PluginPreferences::setAiSoundDesignerEnabled(const juce::String& pluginIdentifier,
                                                  bool enabled) {
    if (pluginIdentifier.isEmpty() || pluginIdentifier == kInstrumentRackWrapperId)
        return;

    bool changed = false;
    {
        std::scoped_lock lock(mutex_);
        changed = enabled ? aiSoundDesignerHidden_.erase(pluginIdentifier) > 0
                          : aiSoundDesignerHidden_.insert(pluginIdentifier).second;
        if (changed)
            saveUnlocked();
    }

    if (changed)
        notifyAiSoundDesignerPreferenceChanged(pluginIdentifier);
}

juce::String PluginPreferences::browserCategoryOverride(
    const juce::String& pluginIdentifier) const {
    if (pluginIdentifier.isEmpty() || pluginIdentifier == kInstrumentRackWrapperId)
        return {};

    std::scoped_lock lock(mutex_);
    auto it = categoryOverrides_.find(pluginIdentifier);
    return it == categoryOverrides_.end() ? juce::String() : it->second;
}

void PluginPreferences::setBrowserCategoryOverride(const juce::String& pluginIdentifier,
                                                   const juce::String& categoryOverride) {
    if (pluginIdentifier.isEmpty() || pluginIdentifier == kInstrumentRackWrapperId)
        return;

    std::scoped_lock lock(mutex_);
    const auto normalized = categoryOverride.trim();
    bool changed = false;
    if (normalized.isEmpty()) {
        changed = categoryOverrides_.erase(pluginIdentifier) > 0;
    } else {
        auto it = categoryOverrides_.find(pluginIdentifier);
        changed = it == categoryOverrides_.end() || it->second != normalized;
        if (changed)
            categoryOverrides_[pluginIdentifier] = normalized;
    }
    if (changed)
        saveUnlocked();
}

std::optional<PluginFormat> PluginPreferences::externalPluginFormatPreference() const {
    std::scoped_lock lock(mutex_);
    return externalFormatPreference_;
}

void PluginPreferences::setExternalPluginFormatPreference(std::optional<PluginFormat> preference) {
    if (preference == PluginFormat::Internal)
        preference = PluginFormat::VST3;
    bool changed = false;
    {
        std::scoped_lock lock(mutex_);
        if (externalFormatPreference_ == preference)
            return;
        externalFormatPreference_ = preference;
        saveUnlocked();
        changed = true;
    }
    if (changed)
        notifyExternalPluginFormatPreferenceChanged(preference);
}

juce::Array<juce::PluginDescription> PluginPreferences::preferredExternalPlugins(
    const juce::Array<juce::PluginDescription>& plugins) const {
    const auto preferred = externalPluginFormatPreference();
    if (!preferred)
        return plugins;

    // Which plugins ship in the preferred format at all. A plugin only gets
    // filtered when the user's choice is actually available for it, so a
    // duplicate set that lacks the preferred format is left intact rather than
    // disappearing from the browser.
    std::unordered_map<juce::String, bool> hasPreferredFormat;
    for (const auto& desc : plugins) {
        const auto format = maybePluginFormatFromName(desc.pluginFormatName);
        auto& present = hasPreferredFormat[duplicateGroupKey(desc)];
        present = present || format == preferred;
    }

    juce::Array<juce::PluginDescription> result;

    for (const auto& desc : plugins) {
        const auto format = maybePluginFormatFromName(desc.pluginFormatName);

        // Unrecognised formats are never deduplicated against anything.
        if (!format.has_value()) {
            result.add(desc);
            continue;
        }

        if (!hasPreferredFormat[duplicateGroupKey(desc)] || *format == preferred)
            result.add(desc);
    }

    return result;
}

juce::Array<juce::PluginDescription> PluginPreferences::hiddenFormatsOf(
    const juce::PluginDescription& listed,
    const juce::Array<juce::PluginDescription>& plugins) const {
    const auto preferred = preferredExternalPlugins(plugins);
    const auto isListed = [&preferred](const juce::PluginDescription& desc) {
        return std::ranges::any_of(preferred, [&desc](const juce::PluginDescription& other) {
            return other.createIdentifierString() == desc.createIdentifierString();
        });
    };

    juce::Array<juce::PluginDescription> hidden;
    for (const auto& desc : plugins)
        if (duplicateGroupKey(desc) == duplicateGroupKey(listed) && !isListed(desc))
            hidden.add(desc);
    return hidden;
}

juce::String PluginPreferences::identifierForDevice(const DeviceInfo& device) {
    return device.uniqueId.isNotEmpty() ? device.uniqueId : device.pluginId;
}

void PluginPreferences::addListener(Listener* listener) {
    listeners_.add(listener);
}

void PluginPreferences::removeListener(Listener* listener) {
    listeners_.remove(listener);
}

void PluginPreferences::notifyDrumGridPreferenceChanged(const juce::String& pluginIdentifier) {
    listeners_.call([&pluginIdentifier](Listener& listener) {
        listener.drumGridPreferenceChanged(pluginIdentifier);
    });
}

void PluginPreferences::notifyExternalPluginFormatPreferenceChanged(
    std::optional<PluginFormat> preference) {
    listeners_.call([preference](Listener& listener) {
        listener.externalPluginFormatPreferenceChanged(preference);
    });
}

void PluginPreferences::notifyAiSoundDesignerPreferenceChanged(
    const juce::String& pluginIdentifier) {
    listeners_.call([&pluginIdentifier](Listener& listener) {
        listener.aiSoundDesignerPreferenceChanged(pluginIdentifier);
    });
}

std::vector<magda::KitRow> PluginPreferences::defaultKitRows(
    const juce::String& pluginIdentifier) const {
    if (pluginIdentifier.isEmpty() || !hasGlobalKitDefault(pluginIdentifier))
        return {};
    std::scoped_lock lock(mutex_);
    auto it = defaultKits_.find(pluginIdentifier);
    if (it == defaultKits_.end())
        return {};
    return it->second;
}

void PluginPreferences::setDefaultKitRows(const juce::String& pluginIdentifier,
                                          const std::vector<KitRow>& rows) {
    if (pluginIdentifier.isEmpty() || !hasGlobalKitDefault(pluginIdentifier))
        return;
    std::scoped_lock lock(mutex_);
    if (rows.empty())
        defaultKits_.erase(pluginIdentifier);
    else
        defaultKits_[pluginIdentifier] = rows;
    saveUnlocked();
}

void PluginPreferences::loadUnlocked() {
    drumGridPlugins_.clear();
    aiSoundDesignerHidden_.clear();
    categoryOverrides_.clear();
    defaultKits_.clear();
    externalFormatPreference_ = PluginFormat::VST3;
    auto file = magda::paths::pluginPreferencesFile();
    if (!file.existsAsFile())
        return;

    auto root = juce::JSON::parse(file.loadFileAsString());
    auto* obj = root.getDynamicObject();
    if (obj == nullptr || obj->getProperty("kind").toString() != kKind)
        return;

    auto* payload = obj->getProperty("payload").getDynamicObject();
    if (payload == nullptr)
        return;

    externalFormatPreference_ = formatPreferenceFromString(
        payload->getProperty("externalPluginFormatPreference").toString());

    auto prefersVar = payload->getProperty("prefersDrumGrid");
    if (prefersVar.isArray()) {
        for (const auto& entry : *prefersVar.getArray()) {
            auto id = entry.toString();
            if (id.isNotEmpty() && id != kInstrumentRackWrapperId)
                drumGridPlugins_.insert(id);
        }
    }

    auto aiHiddenVar = payload->getProperty("aiSoundDesignerHidden");
    if (aiHiddenVar.isArray()) {
        for (const auto& entry : *aiHiddenVar.getArray()) {
            auto id = entry.toString();
            if (id.isNotEmpty() && id != kInstrumentRackWrapperId)
                aiSoundDesignerHidden_.insert(id);
        }
    }

    auto midiFxVar = payload->getProperty("treatAsMidiFx");
    if (midiFxVar.isArray()) {
        for (const auto& entry : *midiFxVar.getArray()) {
            auto id = entry.toString();
            if (id.isNotEmpty() && id != kInstrumentRackWrapperId)
                categoryOverrides_[id] = kMidiFxCategoryOverride;
        }
    }

    auto categoryOverridesVar = payload->getProperty("categoryOverrides");
    if (categoryOverridesVar.isArray()) {
        for (const auto& entry : *categoryOverridesVar.getArray()) {
            auto* categoryObj = entry.getDynamicObject();
            if (categoryObj == nullptr)
                continue;
            auto id = categoryObj->getProperty("plugin").toString();
            auto category = categoryObj->getProperty("category").toString().trim();
            if (id.isNotEmpty() && id != kInstrumentRackWrapperId && category.isNotEmpty())
                categoryOverrides_[id] = category;
        }
    }

    auto kitsVar = payload->getProperty("defaultKits");
    if (kitsVar.isArray()) {
        for (const auto& kitEntry : *kitsVar.getArray()) {
            auto* kitObj = kitEntry.getDynamicObject();
            if (kitObj == nullptr)
                continue;
            auto pluginId = kitObj->getProperty("plugin").toString();
            if (pluginId.isEmpty())
                continue;
            auto rowsVar = kitObj->getProperty("rows");
            if (!rowsVar.isArray())
                continue;
            std::vector<KitRow> rows;
            for (const auto& rowVar : *rowsVar.getArray()) {
                auto* rowObj = rowVar.getDynamicObject();
                if (rowObj == nullptr || !rowObj->hasProperty("note"))
                    continue;
                KitRow r;
                r.noteNumber = juce::jlimit(0, 127, static_cast<int>(rowObj->getProperty("note")));
                r.label = rowObj->getProperty("label").toString();
                r.role = rowObj->getProperty("role").toString();
                rows.push_back(std::move(r));
            }
            if (!rows.empty())
                defaultKits_[pluginId] = std::move(rows);
        }
    }
}

void PluginPreferences::saveUnlocked() const {
    juce::Array<juce::var> prefersList;
    for (const auto& id : drumGridPlugins_)
        prefersList.add(juce::var(id));

    juce::Array<juce::var> aiHiddenList;
    for (const auto& id : aiSoundDesignerHidden_)
        aiHiddenList.add(juce::var(id));

    juce::Array<juce::var> categoryOverrideList;
    for (const auto& [pluginId, category] : categoryOverrides_) {
        auto* categoryObj = new juce::DynamicObject();
        categoryObj->setProperty("plugin", pluginId);
        categoryObj->setProperty("category", category);
        categoryOverrideList.add(juce::var(categoryObj));
    }

    juce::Array<juce::var> kitsList;
    for (const auto& [pluginId, rows] : defaultKits_) {
        if (rows.empty())
            continue;
        juce::Array<juce::var> rowArray;
        for (const auto& r : rows) {
            auto* rowObj = new juce::DynamicObject();
            rowObj->setProperty("note", r.noteNumber);
            if (r.label.isNotEmpty())
                rowObj->setProperty("label", r.label);
            if (r.role.isNotEmpty())
                rowObj->setProperty("role", r.role);
            rowArray.add(juce::var(rowObj));
        }
        auto* kitObj = new juce::DynamicObject();
        kitObj->setProperty("plugin", pluginId);
        kitObj->setProperty("rows", rowArray);
        kitsList.add(juce::var(kitObj));
    }

    auto* payload = new juce::DynamicObject();
    payload->setProperty("prefersDrumGrid", prefersList);
    payload->setProperty("aiSoundDesignerHidden", aiHiddenList);
    payload->setProperty("categoryOverrides", categoryOverrideList);
    payload->setProperty("defaultKits", kitsList);
    payload->setProperty("externalPluginFormatPreference",
                         formatPreferenceToString(externalFormatPreference_));

    auto* envelope = new juce::DynamicObject();
    envelope->setProperty("magdaVersion", juce::String(MAGDA_VERSION));
    envelope->setProperty("kind", juce::String(kKind));
    envelope->setProperty("payload", juce::var(payload));

    auto file = magda::paths::pluginPreferencesFile();
    file.getParentDirectory().createDirectory();
    file.replaceWithText(juce::JSON::toString(juce::var(envelope), false));
}

}  // namespace magda
