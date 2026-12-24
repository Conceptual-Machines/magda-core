// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Devices running the same Faust source share one compile, counted rather than timed.

#include <catch2/catch_test_macros.hpp>
#include <string>

#include "magda/daw/audio/plugins/FaustFactoryCache.hpp"
#include "magda/daw/audio/plugins/FaustInstrumentPlugin.hpp"
#include "magda/daw/audio/plugins/FaustPlugin.hpp"
#include "magda/daw/audio/plugins/engine/EngineDeviceFactory.hpp"
#include "magda/daw/core/AppPaths.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/DeviceState.hpp"
#include "magda/daw/core/PresetManager.hpp"
#include "tests/ScopedPresetEnvironment.hpp"

// After the plugin headers: it defines FAUSTFLOAT as a macro, which they declare as a type.
#include "faust/dsp/dsp.h"

using namespace magda;
using magda::daw::audio::FaustInstrumentPlugin;
using magda::daw::audio::FaustPlugin;
using magda::faust::factoryCompileCount;
using magda::faust::sharedFactory;

namespace {

// Each names "stdfaust.lib" so the compile does not import the library.
constexpr const char* kInstrument = R"FAUST(// stdfaust.lib, factory cache test
process = hslider("freq", 440, 20, 20000, 1) * hslider("gain", 0.5, 0, 1, 0.01) * button("gate")
          * hslider("Level[idx:0]", 0.5, 0, 1, 0.01) <: _, _;
)FAUST";

constexpr const char* kStereoEffect = R"FAUST(// stdfaust.lib, factory cache test
gain = hslider("Gain[idx:0]", 0.5, 0, 2, 0.01);
process = *(gain), *(gain);
)FAUST";

constexpr const char* kMonoEffect = R"FAUST(// stdfaust.lib, factory cache test
process = *(hslider("Gain[idx:0]", 0.25, 0, 2, 0.01));
)FAUST";

/** @brief Points the presets folder at a fresh temporary one for the test's duration. */
struct ScratchPresets {
    ScratchPresets()
        : previous(Config::getInstance().getPresetsDir()),
          directory(juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getNonexistentChildFile("magda-faust-cache", {})) {
        REQUIRE(directory.createDirectory());
        Config::getInstance().setPresetsDir(directory.getFullPathName().toStdString());
        paths::resolve();
    }

    ~ScratchPresets() {
        Config::getInstance().setPresetsDir(previous);
        paths::resolve();
        directory.deleteRecursively();
    }

    magda::test::ScopedPresetEnvironment environment;
    std::string previous;
    juce::File directory;
};

DeviceInfo faustDevice(const char* pluginId, const char* source) {
    device_state::Doc doc;
    doc.deviceType = pluginId;
    doc.root.props.set("dspSource", source);
    doc.root.props.set("dspName", "Patch");

    DeviceInfo device;
    device.name = "Faust";
    device.pluginId = pluginId;
    device.format = PluginFormat::Internal;
    device.pluginState = device_state::encode(doc);
    return device;
}

/// Loads a rack preset holding @p device and builds the engine's device from it, as the app does.
int compilesToLoad(const DeviceInfo& device) {
    RackInfo rack;
    rack.name = "Faust rack";
    ChainInfo chain;
    chain.elements.push_back(makeDeviceElement(device));
    rack.chains.push_back(std::move(chain));

    const ScratchPresets scratch;
    auto& presets = PresetManager::getInstance();
    REQUIRE(presets.saveRackPreset(rack, "Faust"));

    const auto before = factoryCompileCount();
    RackInfo loaded;
    REQUIRE(presets.loadRackPreset("Faust", loaded));
    const auto& hydrated = getDevice(loaded.chains.front().elements.front());
    REQUIRE_FALSE(hydrated.parameters.empty());
    const auto engineDevice = daw::audio::engine_adapter::createEngineDevice(hydrated);
    REQUIRE(engineDevice != nullptr);
    return factoryCompileCount() - before;
}

}  // namespace

TEST_CASE("Loading a rack preset compiles each Faust source once", "[faust][factory_cache]") {
    CHECK(compilesToLoad(faustDevice(FaustInstrumentPlugin::xmlTypeName, kInstrument)) == 1);
    CHECK(compilesToLoad(faustDevice(FaustPlugin::xmlTypeName, kStereoEffect)) == 1);
    // A one-output effect is two sources: its own, then the dual-mono wrap around it.
    CHECK(compilesToLoad(faustDevice(FaustPlugin::xmlTypeName, kMonoEffect)) == 2);

    // Nothing holds these devices any more, and a second load still compiles nothing.
    CHECK(compilesToLoad(faustDevice(FaustInstrumentPlugin::xmlTypeName, kInstrument)) == 0);
}

TEST_CASE("A failed Faust compile reports its error every time", "[faust][factory_cache]") {
    const auto before = factoryCompileCount();
    for (int attempt = 1; attempt <= 2; ++attempt) {
        std::string error;
        CHECK(sharedFactory("cache_test", "process = not valid faust;", {}, error) == nullptr);
        CHECK_FALSE(error.empty());
        CHECK(factoryCompileCount() == before + attempt);
    }
}

TEST_CASE("A known failure is answered without another compile when asked for",
          "[faust][factory_cache]") {
    const std::string source = "process = still not valid faust;";
    std::string error;
    CHECK(sharedFactory("cache_test", source, {}, error) == nullptr);

    const auto before = factoryCompileCount();
    std::string repeated;
    CHECK(sharedFactory("cache_test", source, {}, repeated, magda::faust::FailedCompile::Reuse) ==
          nullptr);
    CHECK(repeated == error);
    CHECK(factoryCompileCount() == before);
}

TEST_CASE("A changed imported file recompiles the source", "[faust][factory_cache]") {
    const juce::TemporaryFile library(".lib");
    REQUIRE(library.getFile().replaceWithText("channels = _, _;\n"));
    const auto source = ("import(\"" + library.getFile().getFullPathName().replace("\\", "/") +
                         "\");\nprocess = channels;\n")
                            .toStdString();
    const auto outputs = [&source] {
        std::string error;
        const auto factory = sharedFactory("cache_test", source, {}, error);
        INFO(error);
        REQUIRE(factory != nullptr);
        const std::unique_ptr<::dsp> instance(factory->createDSPInstance());
        return instance->getNumOutputs();
    };

    // Held by a device that is still running.
    std::string error;
    const auto inUse = sharedFactory("cache_test", source, {}, error);
    CHECK(outputs() == 2);
    REQUIRE(library.getFile().replaceWithText("channels = _, _, _;\n"));
    CHECK(outputs() == 3);
}

TEST_CASE("A change in a library that a library imports recompiles the source",
          "[faust][factory_cache]") {
    const juce::TemporaryFile inner(".lib");
    const juce::TemporaryFile outer(".lib");
    const auto import = [](const juce::File& file) {
        return "import(\"" + file.getFileName() + "\");\n";
    };
    const std::vector<std::string> arguments{
        "-I", inner.getFile().getParentDirectory().getFullPathName().toStdString()};
    const auto source = (import(outer.getFile()) + "process = channels;\n").toStdString();
    REQUIRE(outer.getFile().replaceWithText(import(inner.getFile())));

    // A failure is remembered only until the library that caused it changes. An undefined name,
    // because libfaust leaves a file with a syntax error open and Windows then won't replace it.
    REQUIRE(inner.getFile().replaceWithText("channels = undefinedName;\n"));
    std::string error;
    CHECK(sharedFactory("cache_test", source, arguments, error) == nullptr);

    REQUIRE(inner.getFile().replaceWithText("channels = _, _;\n"));
    error.clear();
    CHECK(sharedFactory("cache_test", source, arguments, error,
                        magda::faust::FailedCompile::Reuse) != nullptr);
    INFO(error);
    const auto before = factoryCompileCount();
    CHECK(sharedFactory("cache_test", source, arguments, error) != nullptr);
    CHECK(factoryCompileCount() == before);
}

TEST_CASE("A library's own folder is searched for what it imports", "[faust][factory_cache]") {
    const juce::TemporaryFile inner(".lib");
    const juce::TemporaryFile outer(".lib");
    REQUIRE(inner.getFile().replaceWithText("channels = _, _;\n"));
    REQUIRE(
        outer.getFile().replaceWithText("import(\"" + inner.getFile().getFileName() + "\");\n"));
    const auto source = ("import(\"" + outer.getFile().getFullPathName().replace("\\", "/") +
                         "\");\nprocess = channels;\n")
                            .toStdString();
    std::string error;
    REQUIRE(sharedFactory("cache_test", source, {}, error) != nullptr);

    const auto before = factoryCompileCount();
    REQUIRE(inner.getFile().replaceWithText("channels = _, _, _;\n"));
    CHECK(sharedFactory("cache_test", source, {}, error) != nullptr);
    CHECK(factoryCompileCount() == before + 1);
}

TEST_CASE("Only so many unused Faust factories stay cached", "[faust][factory_cache]") {
    const auto compile = [](const std::string& source) {
        std::string error;
        auto factory = sharedFactory("cache_test", source, {}, error);
        REQUIRE(factory != nullptr);
        return factory;
    };
    const auto gain = [](std::size_t value) {
        return "process = *(" + std::to_string(value) + ".5);";
    };

    const auto inUse = compile("process = *(0.125);");
    compile("process = *(0.0625);");
    for (std::size_t i = 0; i < magda::faust::kMaxIdleFactories; ++i)
        compile(gain(i));

    const auto before = factoryCompileCount();
    compile("process = *(0.125);");
    CHECK(factoryCompileCount() == before);  // held by a device, so never dropped
    compile("process = *(0.0625);");
    CHECK(factoryCompileCount() == before + 1);
}
