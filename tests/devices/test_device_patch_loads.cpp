// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Loading a device whose patch compiles on another thread: what the model holds meanwhile, and
// what lands on it when the compile ends. Each test decides when that is.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <deque>
#include <functional>
#include <thread>
#include <vector>

#include "StructuralRoundTrip.hpp"
#include "magda/daw/audio/faust/FaustModelEdits.hpp"
#include "magda/daw/audio/plugins/DevicePatchCompiler.hpp"
#include "magda/daw/audio/plugins/DeviceStateHydration.hpp"
#include "magda/daw/audio/plugins/FaustFactoryCache.hpp"
#include "magda/daw/audio/plugins/FaustInstrumentPlugin.hpp"
#include "magda/daw/audio/plugins/FaustPlugin.hpp"
#include "magda/daw/audio/plugins/IFaustEditorModel.hpp"
#include "magda/daw/core/AppPaths.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/DeviceState.hpp"
#include "magda/daw/core/PresetManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/engine/host/DevicePatchLoads.hpp"
#include "magda/daw/engine/host/EngineRuntimeFactory.hpp"
#include "tests/ScopedPresetEnvironment.hpp"

using namespace magda;
using Catch::Approx;
using magda::daw::audio::DevicePatchCompiler;
using magda::daw::audio::FaustInstrumentPlugin;
using magda::daw::audio::FaustPlugin;
using magda::faust::factoryCompileCount;
using magda::faust::factoryCompilesOnThisThread;

namespace {

/// A source no other test has compiled. "stdfaust.lib" is named so the library is not imported.
juce::String gainPatch(const juce::String& control = "Gain") {
    static int unique = 0;
    return "// stdfaust.lib, patch load " + juce::String(++unique) + "\ngain = hslider(\"" +
           control + "[idx:0]\", 0.5, 0, 2, 0.01);\nprocess = *(gain), *(gain);\n";
}

/// Holds the compiles until the test runs them, each on a thread of its own.
struct HeldCompiler {
    std::deque<DevicePatchCompiler::Job> jobs;
    DevicePatchCompiler compiler{
        [] { daw::engine_host::reconcilePatchLoads(); },
        [this](DevicePatchCompiler::Job job) { jobs.push_back(std::move(job)); }};

    void runNext() {
        REQUIRE_FALSE(jobs.empty());
        std::thread worker(std::move(jobs.front()));
        jobs.pop_front();
        worker.join();
        compiler.deliverFinished();
    }

    void runAll() {
        while (!jobs.empty())
            runNext();
    }
};

struct ScratchPresets {
    juce::ScopedJuceInitialiser_GUI juce;  // finished compiles are posted to the message thread

    ScratchPresets()
        : previous(Config::getInstance().getPresetsDir()),
          directory(juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getNonexistentChildFile("magda-patch-loads", {})) {
        REQUIRE(directory.createDirectory());
        Config::getInstance().setPresetsDir(directory.getFullPathName().toStdString());
        paths::resolve();
        structural_test::resetState();
    }

    ~ScratchPresets() {
        structural_test::resetState();
        Config::getInstance().setPresetsDir(previous);
        paths::resolve();
        directory.deleteRecursively();
    }

    magda::test::ScopedPresetEnvironment environment;
    std::string previous;
    juce::File directory;
};

DeviceInfo faustDevice(const juce::String& source,
                       const char* pluginId = FaustPlugin::xmlTypeName) {
    device_state::Doc doc;
    doc.deviceType = pluginId;
    doc.root.props.set(daw::audio::kFaustDspSourceProperty, source);
    doc.root.props.set(daw::audio::kFaustDspNameProperty, "Patch");

    DeviceInfo device;
    device.id = 1;
    device.name = "Faust";
    device.pluginId = pluginId;
    device.format = PluginFormat::Internal;
    device.pluginState = device_state::encode(doc);
    return device;
}

/// The gain as a preset saved it, with a macro on it.
DeviceInfo savedGain(const juce::String& source, float value) {
    auto device = faustDevice(source);
    ParameterInfo gain;
    gain.paramIndex = 0;
    gain.name = "Gain";
    gain.stableId = "param_01";
    gain.maxValue = 2.0f;
    gain.currentValue = value;
    device.parameters.push_back(gain);

    MacroInfo macro(0);
    MacroLink link;
    link.target.kind = ControlTarget::Kind::PluginParam;
    link.target.devicePath = ChainNodePath::topLevelDevice(1, 1);
    link.target.paramIndex = 0;
    link.amount = 0.25f;
    macro.links.push_back(link);
    device.macros = {macro};
    return device;
}

ChainNodePath addLoaded(DeviceInfo device) {
    auto& tracks = TrackManager::getInstance();
    daw::audio::device_state_hydration::completeDeviceParameters(device);
    const auto trackId = tracks.createTrack("Faust", TrackType::Media);
    const auto deviceId = tracks.addDeviceToTrack(trackId, device);
    REQUIRE(deviceId != INVALID_DEVICE_ID);
    return ChainNodePath::topLevelDevice(trackId, deviceId);
}

DeviceInfo& modelDevice(const ChainNodePath& path) {
    auto* device = TrackManager::getInstance().getDeviceInChainByPath(path);
    REQUIRE(device != nullptr);
    return *device;
}

juce::String sourceOf(const DeviceInfo& device) {
    const auto doc = device_state::decode(device.pluginState);
    REQUIRE(doc.has_value());
    return doc->root.props[daw::audio::kFaustDspSourceProperty].toString();
}

}  // namespace

TEST_CASE("A rack preset loads at once and its Faust device completes later",
          "[faust][patch_loads]") {
    const ScratchPresets scratch;
    RackInfo rack;
    rack.name = "Rack";
    ChainInfo chain;
    chain.elements.push_back(makeDeviceElement(savedGain(gainPatch(), 1.5f)));
    rack.chains.push_back(std::move(chain));
    auto& presets = PresetManager::getInstance();
    REQUIRE(presets.saveRackPreset(rack, "Rack"));

    HeldCompiler held;
    const auto here = factoryCompilesOnThisThread();
    const auto anywhere = factoryCompileCount();

    RackInfo loaded;
    REQUIRE(presets.loadRackPreset("Rack", loaded));
    auto& tracks = TrackManager::getInstance();
    const auto trackId = tracks.createTrack("Faust", TrackType::Media);
    tracks.getTrack(trackId)->chain.fxChainElements.push_back(makeRackElement(std::move(loaded)));

    const auto device = [&]() -> const DeviceInfo& {
        const auto& placed = getRack(tracks.getTrack(trackId)->chain.fxChainElements.front());
        return getDevice(placed.chains.front().elements.front());
    };
    CHECK(device().loadState == DeviceLoadState::Loading);
    REQUIRE(device().findParameterByIndex(0) != nullptr);
    CHECK(device().findParameterByIndex(0)->currentValue == Approx(1.5f));
    CHECK(factoryCompileCount() == anywhere);

    held.runAll();
    CHECK(device().loadState == DeviceLoadState::Loaded);
    REQUIRE(device().findParameterByIndex(0) != nullptr);
    CHECK(device().findParameterByIndex(0)->currentValue == Approx(1.5f));
    REQUIRE(device().macros.size() >= 1);
    REQUIRE(device().macros.front().links.size() == 1);
    CHECK(device().macros.front().links.front().target.paramIndex == 0);

    CHECK(factoryCompileCount() == anywhere + 1);
    CHECK(factoryCompilesOnThisThread() == here);
}

TEST_CASE("A device saved without its parameters gets them when its patch is ready",
          "[faust][patch_loads]") {
    const ScratchPresets scratch;
    HeldCompiler held;
    const auto path = addLoaded(faustDevice(gainPatch()));
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loading);
    CHECK(modelDevice(path).parameters.empty());

    held.runAll();
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loaded);
    REQUIRE(modelDevice(path).findParameterByIndex(0) != nullptr);
    CHECK(modelDevice(path).findParameterByIndex(0)->name == "Gain");
    CHECK(modelDevice(path).findParameterByIndex(0)->currentValue == Approx(0.5f));
}

TEST_CASE("A device preset loaded in the background ends as one loaded at once",
          "[faust][patch_loads]") {
    const ScratchPresets scratch;
    auto& presets = PresetManager::getInstance();
    auto& tracks = TrackManager::getInstance();
    const auto preset = savedGain(gainPatch(), 1.25f);
    REQUIRE(presets.saveDevicePreset(preset, "Preset"));

    HeldCompiler held;
    const auto path = addLoaded(faustDevice(gainPatch("Other")));
    held.runAll();

    DeviceInfo loaded;
    REQUIRE(presets.loadDevicePreset("Faust", "Preset", loaded));
    CHECK(loaded.loadState == DeviceLoadState::Loading);

    SECTION("applied while it compiles") {
        REQUIRE(tracks.applyDevicePreset(path, loaded));
        CHECK(modelDevice(path).loadState == DeviceLoadState::Loading);
        held.runAll();
    }
    SECTION("applied once it has compiled") {
        held.runAll();
        REQUIRE(tracks.applyDevicePreset(path, loaded));
        daw::engine_host::reconcilePatchLoads();
    }

    const auto& device = modelDevice(path);
    CHECK(device.loadState == DeviceLoadState::Loaded);
    CHECK(sourceOf(device) == sourceOf(preset));
    REQUIRE(device.parameters.size() == 1);
    CHECK(device.parameters.front().name == "Gain");
    CHECK(device.parameters.front().currentValue == Approx(1.25f));
}

TEST_CASE("A new device starts loading when its default preset has to compile",
          "[faust][patch_loads]") {
    const ScratchPresets scratch;
    auto& presets = PresetManager::getInstance();
    REQUIRE(presets.saveDefaultDevicePreset(faustDevice(gainPatch())));

    HeldCompiler held;
    auto fresh = faustDevice({});
    fresh.pluginState = {};
    auto& tracks = TrackManager::getInstance();
    const auto trackId = tracks.createTrack("Faust", TrackType::Media);
    const auto path =
        ChainNodePath::topLevelDevice(trackId, tracks.addDeviceToTrack(trackId, fresh));
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loading);

    held.runAll();
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loaded);
    REQUIRE(modelDevice(path).parameters.size() == 1);
    CHECK(modelDevice(path).parameters.front().name == "Gain");
}

TEST_CASE("A compile that ends after its device is gone changes nothing", "[faust][patch_loads]") {
    const ScratchPresets scratch;
    HeldCompiler held;
    const auto path = addLoaded(faustDevice(gainPatch()));
    auto& tracks = TrackManager::getInstance();
    tracks.removeDeviceFromChainByPath(path);
    REQUIRE(tracks.getDeviceInChainByPath(path) == nullptr);

    // Another device takes the same place, holding a patch of its own.
    auto next = faustDevice(gainPatch("Next"));
    next.id = path.getDeviceId();
    next.loadState = DeviceLoadState::Loading;
    tracks.getTrack(path.trackId)->chain.fxChainElements.push_back(makeDeviceElement(next));

    held.runNext();
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loading);
    CHECK(modelDevice(path).parameters.empty());

    held.runAll();
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loaded);
    REQUIRE(modelDevice(path).findParameterByIndex(0) != nullptr);
    CHECK(modelDevice(path).findParameterByIndex(0)->name == "Next");
}

TEST_CASE("A device given another source while compiling waits for that one",
          "[faust][patch_loads]") {
    const ScratchPresets scratch;
    HeldCompiler held;
    const auto path = addLoaded(faustDevice(gainPatch("First")));
    const auto second = gainPatch("Second");
    modelDevice(path).pluginState = faustDevice(second).pluginState;

    held.runNext();
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loading);
    CHECK(modelDevice(path).parameters.empty());

    held.runAll();
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loaded);
    CHECK(sourceOf(modelDevice(path)) == second);
    REQUIRE(modelDevice(path).findParameterByIndex(0) != nullptr);
    CHECK(modelDevice(path).findParameterByIndex(0)->name == "Second");
}

TEST_CASE("A patch that fails to compile leaves its source and saved values on the device",
          "[faust][patch_loads]") {
    const ScratchPresets scratch;
    const juce::String broken = "process = this patch is broken;";

    HeldCompiler held;
    const auto path = addLoaded(savedGain(broken, 1.5f));
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loading);
    held.runAll();

    CHECK(modelDevice(path).loadState == DeviceLoadState::Loaded);
    CHECK(sourceOf(modelDevice(path)) == broken);
    REQUIRE(modelDevice(path).findParameterByIndex(0) != nullptr);
    CHECK(modelDevice(path).findParameterByIndex(0)->currentValue == Approx(1.5f));

    juce::String error;
    CHECK_FALSE(faust_edits::loadSource(path, "Patch", broken, error));
    CHECK(error.isNotEmpty());
}

TEST_CASE("The engine builds a Faust device once its patch is ready", "[faust][patch_loads]") {
    const ScratchPresets scratch;
    HeldCompiler held;
    const auto path = addLoaded(faustDevice(gainPatch(), FaustPlugin::xmlTypeName));
    auto& tracks = TrackManager::getInstance();
    const auto* master = tracks.getTrack(MASTER_TRACK_ID);
    REQUIRE(master != nullptr);

    daw::engine_host::EngineRuntimeFactory factory;
    factory.setModel(tracks.getTracks(), *master);
    const engine::DeviceKey slot{ChainSegment::Fx, path.getDeviceId()};
    CHECK(factory.createDevice(slot) == nullptr);

    held.runAll();
    const auto here = factoryCompilesOnThisThread();
    factory.setModel(tracks.getTracks(), *master);
    CHECK(factory.createDevice(slot) != nullptr);
    CHECK(factoryCompilesOnThisThread() == here);
}

TEST_CASE("Finishing the loads compiles what is still queued", "[faust][patch_loads]") {
    const ScratchPresets scratch;
    HeldCompiler held;
    const auto path = addLoaded(faustDevice(gainPatch()));

    daw::engine_host::finishPatchLoads();
    CHECK(modelDevice(path).loadState == DeviceLoadState::Loaded);
    CHECK_FALSE(modelDevice(path).parameters.empty());
    CHECK(held.compiler.pending() == 0);

    // The queued job finds the work done.
    const auto before = factoryCompileCount();
    held.runAll();
    CHECK(factoryCompileCount() == before);
}

TEST_CASE("Finishing more loads than the cache keeps completes every one", "[faust][patch_loads]") {
    const ScratchPresets scratch;
    HeldCompiler held;
    std::vector<ChainNodePath> paths;
    for (std::size_t i = 0; i < magda::faust::kMaxIdleFactories + 3; ++i)
        paths.push_back(addLoaded(faustDevice(gainPatch())));

    daw::engine_host::finishPatchLoads();
    for (const auto& path : paths) {
        CHECK(modelDevice(path).loadState == DeviceLoadState::Loaded);
        CHECK_FALSE(modelDevice(path).parameters.empty());
    }
}

TEST_CASE("The compiler can go while a compile is queued or running", "[faust][patch_loads]") {
    const ScratchPresets scratch;
    auto finished = 0;
    {
        DevicePatchCompiler compiler([&finished] { ++finished; });
        CHECK(compiler.mustWaitFor(faustDevice(gainPatch())));
        CHECK(compiler.mustWaitFor(faustDevice(gainPatch())));
    }
    CHECK(DevicePatchCompiler::active() == nullptr);
    CHECK(finished == 0);
}
