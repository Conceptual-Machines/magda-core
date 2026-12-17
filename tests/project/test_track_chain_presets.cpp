// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>

#include "magda/daw/core/AppPaths.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/PresetManager.hpp"
#include "tests/ScopedPresetEnvironment.hpp"

namespace {

using namespace magda;

struct PresetDirectoryScope {
    PresetDirectoryScope()
        : previous(Config::getInstance().getPresetsDir()),
          directory(juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getNonexistentChildFile("magda-track-presets", {})) {
        REQUIRE(directory.createDirectory());
        Config::getInstance().setPresetsDir(directory.getFullPathName().toStdString());
        paths::resolve();
    }

    ~PresetDirectoryScope() {
        Config::getInstance().setPresetsDir(previous);
        paths::resolve();
        directory.deleteRecursively();
    }

    magda::test::ScopedPresetEnvironment environment;
    std::string previous;
    juce::File directory;
};

void setFactoryDir(const juce::File& directory) {
#if defined(_WIN32)
    _putenv_s("MAGDA_FACTORY_PRESETS_DIR", directory.getFullPathName().toRawUTF8());
#else
    setenv("MAGDA_FACTORY_PRESETS_DIR", directory.getFullPathName().toRawUTF8(), 1);
#endif
}

void clearFactoryDir() {
#if defined(_WIN32)
    _putenv_s("MAGDA_FACTORY_PRESETS_DIR", "");
#else
    unsetenv("MAGDA_FACTORY_PRESETS_DIR");
#endif
}

// Points MAGDA_FACTORY_PRESETS_DIR at an empty folder for the test's life.
struct FactoryDirectoryScope {
    FactoryDirectoryScope()
        : directory(juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getNonexistentChildFile("magda-factory-presets", {})) {
        REQUIRE(directory.createDirectory());
        setFactoryDir(directory);
    }

    ~FactoryDirectoryScope() {
        clearFactoryDir();
        directory.deleteRecursively();
    }

    /** Moves a saved user preset to the same place among the factory presets. */
    void ship(const juce::File& userPreset) const {
        const auto target =
            directory.getChildFile(userPreset.getRelativePathFrom(paths::presetsDir()));
        REQUIRE(target.getParentDirectory().createDirectory());
        REQUIRE(userPreset.moveFileTo(target));
    }

    juce::File directory;
};

DeviceInfo device(DeviceId id, const char* name, const char* state) {
    DeviceInfo result;
    result.id = id;
    result.name = name;
    result.pluginId = juce::String(name).toLowerCase();
    result.format = PluginFormat::VST3;
    result.pluginState = state;
    return result;
}

}  // namespace

TEST_CASE("Track-chain presets expose stable path-free metadata and retain full track state",
          "[presets][track][remote]") {
    PresetDirectoryScope scope;
    auto& presets = PresetManager::getInstance();

    TrackInfo source;
    source.id = 87;
    source.name = "Source Track";
    source.volume = 0.42f;
    source.pan = -0.25f;
    source.audioOutputDevice = "master";
    source.chain.enabled = false;
    source.chain.postFxPostFader = false;
    source.chain.fxChainElements.push_back(makeDeviceElement(device(10, "Kontakt", "opaque-fx")));
    source.chain.postFxChainElements.push_back({device(20, "Limiter", "opaque-post")});

    REQUIRE(presets.saveChainPreset(source, "Strings/Emotional Violin"));
    auto listed = presets.getTrackPresetMetadata();
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id.startsWith("track-preset:"));
    CHECK(listed[0].name == "Emotional Violin");
    CHECK(listed[0].category == "Strings");
    CHECK_FALSE(listed[0].id.contains(scope.directory.getFullPathName()));
    const auto stableId = listed[0].id;

    PresetManager::TrackPreset loaded;
    REQUIRE(presets.loadTrackPresetById(stableId, loaded));
    REQUIRE(loaded.hasTrackSettings);
    CHECK(loaded.track.chainPresetName == "Strings/Emotional Violin");
    CHECK(loaded.track.name == "Source Track");
    CHECK(loaded.track.volume == source.volume);
    CHECK(loaded.track.pan == source.pan);
    CHECK_FALSE(loaded.track.chain.enabled);
    CHECK_FALSE(loaded.track.chain.postFxPostFader);
    REQUIRE(loaded.track.chain.fxChainElements.size() == 1);
    REQUIRE(loaded.track.chain.postFxChainElements.size() == 1);
    CHECK(getDevice(loaded.track.chain.fxChainElements.front()).pluginState == "opaque-fx");
    CHECK(loaded.track.chain.postFxChainElements.front().device.pluginState == "opaque-post");

    // Overwrite and rename both keep the opaque identity.
    source.volume = 0.75f;
    REQUIRE(presets.saveChainPreset(source, "Strings/Emotional Violin"));
    REQUIRE(presets.renameChainPreset("Strings/Emotional Violin", "Orchestral/Violin"));
    listed = presets.getTrackPresetMetadata();
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id == stableId);
    CHECK(listed[0].name == "Violin");
    CHECK(listed[0].category == "Orchestral");
}

TEST_CASE("Legacy chain-only presets are addressable and promoted for track creation",
          "[presets][track][legacy]") {
    PresetDirectoryScope scope;
    auto& presets = PresetManager::getInstance();

    std::vector<ChainElement> elements;
    elements.push_back(makeDeviceElement(device(3, "Legacy Synth", "opaque-legacy")));
    REQUIRE(presets.saveChainPreset(elements, "Legacy/Synth"));

    const auto listed = presets.getTrackPresetMetadata();
    REQUIRE(listed.size() == 1);
    PresetManager::TrackPreset loaded;
    REQUIRE(presets.loadTrackPresetById(listed[0].id, loaded));
    CHECK_FALSE(loaded.hasTrackSettings);
    CHECK(loaded.track.name == "Synth");
    CHECK(loaded.track.audioOutputDevice == "master");
    CHECK(loaded.track.midiInputDevice == "all");
    REQUIRE(loaded.track.chain.fxChainElements.size() == 1);
    CHECK(getDevice(loaded.track.chain.fxChainElements.front()).pluginState == "opaque-legacy");
}

TEST_CASE("Device presets expose stable path-free metadata", "[presets][device][remote]") {
    PresetDirectoryScope scope;
    auto& presets = PresetManager::getInstance();
    auto source = device(3, "Serum", "opaque-state");

    REQUIRE(presets.saveDevicePreset(source, "Bass/Reese 808"));
    auto listed = presets.getDevicePresetMetadata(source.name);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id.startsWith("device-preset:"));
    CHECK(listed[0].name == "Reese 808");
    CHECK(listed[0].category == "Bass");
    CHECK_FALSE(listed[0].id.contains(scope.directory.getFullPathName()));
    const auto stableId = listed[0].id;

    REQUIRE(presets.renameDevicePreset(source.name, "Bass/Reese 808", "Factory/Reese"));
    listed = presets.getDevicePresetMetadata(source.name);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id == stableId);
    CHECK(listed[0].name == "Reese");
    CHECK(listed[0].category == "Factory");

    DeviceInfo loaded;
    REQUIRE(presets.loadDevicePresetById(source.name, listed[0].id, loaded));
    CHECK(loaded.pluginId == source.pluginId);
    CHECK(loaded.pluginState == source.pluginState);
    CHECK_FALSE(presets.loadDevicePresetById(source.name, "device-preset:not-listed", loaded));
}

TEST_CASE("A loaded device preset is named by its path", "[presets][device]") {
    PresetDirectoryScope scope;
    auto& presets = PresetManager::getInstance();
    auto source = device(3, "Serum", "opaque-state");
    source.presetName = "the name it had when saved";

    REQUIRE(presets.saveDevicePreset(source, "Bass/Reese 808"));

    DeviceInfo loaded;
    REQUIRE(presets.loadDevicePreset(source.name, "Bass/Reese 808", loaded));
    CHECK(loaded.presetName == "Bass/Reese 808");
}

TEST_CASE("A default device preset is unnamed and stays out of the preset list",
          "[presets][device][default]") {
    PresetDirectoryScope scope;
    auto& presets = PresetManager::getInstance();
    auto source = device(3, "Serum", "opening-state");
    source.presetName = "Bass/Reese 808";

    CHECK_FALSE(presets.hasDefaultDevicePreset(source.name));
    REQUIRE(presets.saveDefaultDevicePreset(source));
    CHECK(presets.hasDefaultDevicePreset(source.name));
    CHECK(presets.getDevicePresets(source.name).isEmpty());
    CHECK_FALSE(presets.classifyPresetFile(presets.getDefaultDevicePresetFile(source.name)));

    DeviceInfo loaded;
    REQUIRE(presets.loadDefaultDevicePreset(source.name, loaded));
    CHECK(loaded.pluginId == source.pluginId);
    CHECK(loaded.pluginState == "opening-state");
    CHECK(loaded.presetName.isEmpty());

    source.pluginState = "replaced";
    REQUIRE(presets.saveDefaultDevicePreset(source));
    REQUIRE(presets.loadDefaultDevicePreset(source.name, loaded));
    CHECK(loaded.pluginState == "replaced");
}

TEST_CASE("Factory presets list and load beside the user's, and cannot be changed",
          "[presets][device][factory]") {
    PresetDirectoryScope scope;
    FactoryDirectoryScope factory;
    auto& presets = PresetManager::getInstance();
    auto shipped = device(3, "Serum", "factory-state");

    REQUIRE(presets.saveDevicePreset(shipped, "Bass/Reese"));
    const auto userFile =
        presets.getDevicePluginDirectory(shipped.name).getChildFile("Bass/Reese.mps");
    factory.ship(userFile);
    REQUIRE(presets.saveDevicePreset(device(3, "Serum", "user-state"), "Mine"));

    CHECK(presets.getDevicePresets(shipped.name) == juce::StringArray{"Bass/Reese", "Mine"});
    DeviceInfo loaded;
    REQUIRE(presets.loadDevicePreset(shipped.name, "Bass/Reese", loaded));
    CHECK(loaded.pluginState == "factory-state");
    CHECK(loaded.presetName == "Bass/Reese");

    CHECK_FALSE(presets.deleteDevicePreset(shipped.name, "Bass/Reese"));
    CHECK(presets.getLastError() == "Factory presets can't be deleted.");
    CHECK_FALSE(presets.renameDevicePreset(shipped.name, "Bass/Reese", "Bass/Other"));
    CHECK(presets.getLastError() == "Factory presets can't be renamed.");

    const auto shippedFile =
        presets.getFactoryDevicePluginDirectory(shipped.name).getChildFile("Bass/Reese.mps");
    const auto ref = presets.classifyPresetFile(shippedFile);
    REQUIRE(ref.has_value());
    CHECK(ref->kind == PresetManager::PresetRef::Kind::Device);
    CHECK(ref->pluginFolder == "Serum");
    CHECK(ref->name == "Bass/Reese");
}

TEST_CASE("A user preset takes the place of the factory preset at its path",
          "[presets][device][factory]") {
    PresetDirectoryScope scope;
    FactoryDirectoryScope factory;
    auto& presets = PresetManager::getInstance();

    REQUIRE(presets.saveDevicePreset(device(3, "Serum", "factory-state"), "Bass/Reese"));
    factory.ship(presets.getDevicePluginDirectory("Serum").getChildFile("Bass/Reese.mps"));
    REQUIRE(presets.saveDevicePreset(device(3, "Serum", "user-state"), "Bass/Reese"));

    CHECK(presets.getDevicePresets("Serum") == juce::StringArray{"Bass/Reese"});
    DeviceInfo loaded;
    REQUIRE(presets.loadDevicePreset("Serum", "Bass/Reese", loaded));
    CHECK(loaded.pluginState == "user-state");

    REQUIRE(presets.deleteDevicePreset("Serum", "Bass/Reese"));
    REQUIRE(presets.loadDevicePreset("Serum", "Bass/Reese", loaded));
    CHECK(loaded.pluginState == "factory-state");
}

TEST_CASE("Factory chain presets list and load", "[presets][track][factory]") {
    PresetDirectoryScope scope;
    FactoryDirectoryScope factory;
    auto& presets = PresetManager::getInstance();

    std::vector<ChainElement> elements;
    elements.push_back(makeDeviceElement(device(3, "Serum", "factory-state")));
    REQUIRE(presets.saveChainPreset(elements, "Leads/Stack"));
    factory.ship(presets.getChainsDirectory().getChildFile("Leads/Stack.mps"));

    CHECK(presets.getChainPresets() == juce::StringArray{"Leads/Stack"});
    std::vector<ChainElement> loaded;
    REQUIRE(presets.loadChainPreset("Leads/Stack", loaded));
    REQUIRE(loaded.size() == 1);
    CHECK(getDevice(loaded.front()).pluginState == "factory-state");
}

TEST_CASE("A user preset classifies as one when the factory folder holds the user's",
          "[presets][factory]") {
    PresetDirectoryScope scope;
    setFactoryDir(scope.directory.getParentDirectory());
    auto& presets = PresetManager::getInstance();

    std::vector<ChainElement> elements;
    elements.push_back(makeDeviceElement(device(3, "Serum", "state")));
    REQUIRE(presets.saveChainPreset(elements, "Stack"));
    const auto ref =
        presets.classifyPresetFile(presets.getChainsDirectory().getChildFile("Stack.mps"));
    clearFactoryDir();

    REQUIRE(ref.has_value());
    CHECK(ref->kind == PresetManager::PresetRef::Kind::Chain);
    CHECK(ref->name == "Stack");
}

TEST_CASE("A preset name never climbs out of its folder", "[presets][device]") {
    PresetDirectoryScope scope;
    auto& presets = PresetManager::getInstance();

    REQUIRE(presets.saveDevicePreset(device(3, "Serum", "state"), "../../Chains/Escaped"));
    CHECK_FALSE(presets.getChainsDirectory().getChildFile("Escaped.mps").exists());
    CHECK(presets.getDevicePresets("Serum") == juce::StringArray{"Chains/Escaped"});
}
