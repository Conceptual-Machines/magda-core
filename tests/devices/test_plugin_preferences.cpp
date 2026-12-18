// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <optional>
#include <vector>

#include "magda/daw/api/device_api_live.hpp"
#include "magda/daw/core/AppPaths.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/PluginPreferences.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/engine/PluginService.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

namespace {

void setEnv(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void unsetEnv(const char* name) {
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

struct DataDirScope {
    DataDirScope() {
        if (const char* value = std::getenv("MAGDA_DATA_DIR"); value != nullptr)
            previousDataDir = juce::String::fromUTF8(value);

        tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("magda-plugin-preferences-test")
                      .getNonexistentChildFile("data", "");
        tempDir.createDirectory();
        setEnv("MAGDA_DATA_DIR", tempDir.getFullPathName().toRawUTF8());
        magda::Config::getInstance().setDataDir({});
        magda::paths::resolve();
        magda::paths::pluginPreferencesFile().deleteFile();
    }

    ~DataDirScope() {
        if (previousDataDir.isEmpty())
            unsetEnv("MAGDA_DATA_DIR");
        else
            setEnv("MAGDA_DATA_DIR", previousDataDir.toRawUTF8());
        magda::Config::getInstance().setDataDir({});
        magda::paths::resolve();
        tempDir.deleteRecursively();
    }

    juce::String previousDataDir;
    juce::File tempDir;
};

juce::PluginDescription scanned(const juce::String& name, const juce::String& format, int uid) {
    juce::PluginDescription description;
    description.name = name;
    description.manufacturerName = "Maker";
    description.pluginFormatName = format;
    description.fileOrIdentifier = "/plugins/" + name + "." + format;
    description.uniqueId = uid;
    description.deprecatedUid = uid;
    return description;
}

juce::StringArray identifiers(const juce::Array<juce::PluginDescription>& descriptions) {
    juce::StringArray ids;
    for (const auto& description : descriptions)
        ids.add(description.createIdentifierString());
    return ids;
}

/// The preference and the plugin list are app-wide; each test puts back what it found.
struct FormatPreferenceScope {
    juce::ScopedJuceInitialiser_GUI gui;  // the plugin list's listeners are message-thread only

    ~FormatPreferenceScope() {
        magda::PluginPreferences::getInstance().setExternalPluginFormatPreference(previous);
        magda::PluginService::getInstance().testAttachList(previousList);
    }

    std::optional<magda::PluginFormat> previous =
        magda::PluginPreferences::getInstance().externalPluginFormatPreference();
    juce::KnownPluginList* previousList = magda::PluginService::getInstance().knownList();
};

}  // namespace

TEST_CASE("PluginPreferences uses model device identity", "[plugin_preferences]") {
    magda::DeviceInfo external;
    external.pluginId = "FallbackPluginId";
    external.uniqueId = "VST3-Addictive Drums 2-9023849b-5bcaaf9b";
    REQUIRE(magda::PluginPreferences::identifierForDevice(external) == external.uniqueId);

    magda::DeviceInfo internal;
    internal.pluginId = "4osc";
    REQUIRE(magda::PluginPreferences::identifierForDevice(internal) == "4osc");
}

TEST_CASE("PluginPreferences ignores Tracktion instrument wrapper id", "[plugin_preferences]") {
    DataDirScope dataDir;
    auto& prefs = magda::PluginPreferences::getInstance();

    REQUIRE_FALSE(prefs.prefersDrumGrid("rack"));
    REQUIRE(prefs.prefersDrumGrid("drumgrid"));
    REQUIRE_FALSE(prefs.treatsAsMidiFx("rack"));

    prefs.setTreatsAsMidiFx("VST3-Stochas-9e4b6434-3fb7fec3", true);
    REQUIRE(prefs.treatsAsMidiFx("VST3-Stochas-9e4b6434-3fb7fec3"));

    prefs.setTreatsAsMidiFx("VST3-Stochas-9e4b6434-3fb7fec3", false);
    REQUIRE_FALSE(prefs.treatsAsMidiFx("VST3-Stochas-9e4b6434-3fb7fec3"));
}

TEST_CASE("PluginPreferences stores browser category overrides separately",
          "[plugin_preferences]") {
    DataDirScope dataDir;
    auto& prefs = magda::PluginPreferences::getInstance();
    const juce::String pluginId = "VST3-Stochas-category-override-test";

    prefs.setBrowserCategoryOverride(pluginId, " MIDI FX ");
    REQUIRE(prefs.browserCategoryOverride(pluginId) == "MIDI FX");
    REQUIRE(prefs.treatsAsMidiFx(pluginId));

    prefs.setBrowserCategoryOverride(pluginId, "Analyzer");
    REQUIRE(prefs.browserCategoryOverride(pluginId) == "Analyzer");
    REQUIRE_FALSE(prefs.treatsAsMidiFx(pluginId));

    prefs.setBrowserCategoryOverride(pluginId, {});
    REQUIRE(prefs.browserCategoryOverride(pluginId).isEmpty());
}

TEST_CASE("Plugin drag conversion preserves raw category facts with browser override",
          "[plugin_preferences]") {
    auto* obj = new juce::DynamicObject();
    juce::var payload(obj);
    obj->setProperty("name", "Stochas");
    obj->setProperty("manufacturer", "Surge Synth Team");
    obj->setProperty("uniqueId", "VST3-Stochas-drag-category-test");
    obj->setProperty("fileOrIdentifier", "/Library/Audio/Plug-Ins/VST3/Stochas.vst3");
    obj->setProperty("format", "VST3");
    obj->setProperty("category", "Effect");
    obj->setProperty("subcategory", "MIDI");
    obj->setProperty("rawCategory", "Instrument");
    obj->setProperty("rawSubcategory", "Synth");
    obj->setProperty("categoryOverride", "MIDI FX");

    auto device = magda::TrackManager::deviceInfoFromPluginObject(*obj);

    REQUIRE(device.isInstrument);
    REQUIRE(device.deviceType == magda::DeviceType::Instrument);
    REQUIRE(device.browserCategoryOverride == "MIDI FX");
}

TEST_CASE("Device serialization keeps browser category override separate from technical type",
          "[plugin_preferences]") {
    magda::DeviceInfo device;
    device.id = 42;
    device.name = "Stochas";
    device.pluginId = "VST3-Stochas-serialization-category-test";
    device.uniqueId = device.pluginId;
    device.isInstrument = true;
    device.deviceType = magda::DeviceType::Instrument;
    device.browserCategoryOverride = "MIDI FX";

    auto json = magda::ProjectSerializer::serializeDeviceInfo(device);
    magda::DeviceInfo restored;
    REQUIRE(magda::ProjectSerializer::deserializeDeviceInfo(json, restored));

    REQUIRE(restored.isInstrument);
    REQUIRE(restored.deviceType == magda::DeviceType::Instrument);
    REQUIRE(restored.browserCategoryOverride == "MIDI FX");
}

TEST_CASE("No format preference lists every scanned format", "[plugin_preferences][3629]") {
    DataDirScope dataDir;
    FormatPreferenceScope scope;
    auto& prefs = magda::PluginPreferences::getInstance();

    const auto surgeVst3 = scanned("Surge", "VST3", 1);
    const auto surgeAu = scanned("Surge", "AudioUnit", 2);
    const auto vst3Only = scanned("Dexed", "VST3", 3);
    const auto auOnly = scanned("Valhalla", "AudioUnit", 4);
    const juce::Array<juce::PluginDescription> plugins{surgeVst3, surgeAu, vst3Only, auOnly};

    prefs.setExternalPluginFormatPreference(magda::PluginFormat::VST3);
    REQUIRE(identifiers(prefs.preferredExternalPlugins(plugins)) ==
            identifiers({surgeVst3, vst3Only, auOnly}));
    REQUIRE(identifiers(prefs.hiddenFormatsOf(surgeVst3, plugins)) == identifiers({surgeAu}));
    REQUIRE(prefs.hiddenFormatsOf(auOnly, plugins).isEmpty());

    prefs.setExternalPluginFormatPreference(magda::PluginFormat::AU);
    REQUIRE(identifiers(prefs.hiddenFormatsOf(surgeAu, plugins)) == identifiers({surgeVst3}));

    prefs.setExternalPluginFormatPreference(std::nullopt);
    REQUIRE_FALSE(prefs.externalPluginFormatPreference().has_value());
    REQUIRE(identifiers(prefs.preferredExternalPlugins(plugins)) == identifiers(plugins));
    REQUIRE(prefs.hiddenFormatsOf(surgeVst3, plugins).isEmpty());

    const auto saved = juce::JSON::parse(magda::paths::pluginPreferencesFile());
    REQUIRE(saved["payload"]["externalPluginFormatPreference"].toString() == "None");

    // LV2 is offered in Settings, so it stays chosen rather than turning into VST3.
    prefs.setExternalPluginFormatPreference(magda::PluginFormat::LV2);
    REQUIRE(prefs.externalPluginFormatPreference() == magda::PluginFormat::LV2);
}

TEST_CASE("A format the preference hides can still be added by its catalogue id",
          "[plugin_preferences][device-api][3629]") {
    DataDirScope dataDir;
    juce::KnownPluginList list;  // outlives the scope, which detaches it
    FormatPreferenceScope scope;
    magda::PluginPreferences::getInstance().setExternalPluginFormatPreference(
        magda::PluginFormat::VST3);

    const auto surgeVst3 = scanned("Surge", "VST3", 1);
    const auto surgeAu = scanned("Surge", "AudioUnit", 2);
    list.addType(surgeVst3);
    list.addType(surgeAu);
    magda::PluginService::getInstance().testAttachList(&list);

    const auto vst3Id = surgeVst3.createIdentifierString();
    const auto auId = surgeAu.createIdentifierString();
    const auto listed = [](const std::vector<magda::DeviceCatalogEntry>& catalog,
                           const juce::String& id) {
        return std::ranges::contains(catalog, id, &magda::DeviceCatalogEntry::catalogId);
    };

    const magda::DeviceApiLive devices;
    REQUIRE(listed(devices.getCatalog(), vst3Id));
    REQUIRE_FALSE(listed(devices.getCatalog(), auId));
    REQUIRE(listed(devices.getCatalog(magda::CatalogFormats::Every), auId));

    const auto entry = devices.findCatalogEntry(auId);
    REQUIRE(entry.has_value());
    REQUIRE(entry->format == magda::PluginFormat::AU);

    auto& tracks = magda::TrackManager::getInstance();
    magda::AutomationManager::getInstance().clearAll();
    tracks.clearAllTracks();
    magda::UndoManager::getInstance().clearHistory();
    const auto trackId = tracks.createTrack("Synth", magda::TrackType::Media);

    magda::DeviceApiLive api;
    const auto deviceId = api.addDevice(magda::ChainNodePath::trackLevel(trackId), auId, -1);
    REQUIRE(deviceId != magda::INVALID_DEVICE_ID);
    const auto* device = api.getDevice(magda::ChainNodePath::topLevelDevice(trackId, deviceId));
    REQUIRE(device != nullptr);
    REQUIRE(device->format == magda::PluginFormat::AU);
    REQUIRE(device->uniqueId == auId);

    tracks.clearAllTracks();
}
