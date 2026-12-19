// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "magda/daw/core/ChainNodePath.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/engine/PluginService.hpp"

namespace {

class RecordingStateProvider final : public magda::PluginStateProvider {
  public:
    void captureAllPluginStates() override {
        ++captureAllCalls;
    }

    void capturePluginStateAt(const magda::ChainNodePath& devicePath) override {
        ++captureOneCalls;
        lastCaptured = devicePath;
        captured.push_back(devicePath);
    }

    void applyPluginStateAt(const magda::ChainNodePath& devicePath) override {
        ++applyOneCalls;
        lastApplied = devicePath;
    }

    void projectAuthoredStateAt(const magda::ChainNodePath& devicePath) override {
        ++projectOneCalls;
        lastProjected = devicePath;
    }

    int captureAllCalls = 0;
    int captureOneCalls = 0;
    int applyOneCalls = 0;
    int projectOneCalls = 0;
    magda::ChainNodePath lastCaptured;
    magda::ChainNodePath lastApplied;
    magda::ChainNodePath lastProjected;
    std::vector<magda::ChainNodePath> captured;
};

class ScopedStateProvider {
  public:
    explicit ScopedStateProvider(RecordingStateProvider& provider) : provider_(provider) {
        REQUIRE(magda::PluginService::getInstance().useStateProvider(provider_) == nullptr);
    }

    ~ScopedStateProvider() {
        magda::PluginService::getInstance().forgetStateProvider(provider_);
    }

    ScopedStateProvider(const ScopedStateProvider&) = delete;
    ScopedStateProvider& operator=(const ScopedStateProvider&) = delete;

  private:
    RecordingStateProvider& provider_;
};

}  // namespace

TEST_CASE("PluginService sends state operations to the current renderer",
          "[plugin][state-service]") {
    auto& service = magda::PluginService::getInstance();
    RecordingStateProvider first;
    ScopedStateProvider firstRegistration(first);

    const auto firstPath = magda::ChainNodePath::topLevelDevice(2, 7);
    service.captureAllPluginStates();
    service.capturePluginStateAt(firstPath);

    CHECK(first.captureAllCalls == 1);
    CHECK(first.captureOneCalls == 1);
    CHECK(first.lastCaptured == firstPath);

    const auto appliedPath = magda::ChainNodePath::topLevelDevice(4, 11);
    service.applyPluginStateAt(appliedPath);

    CHECK(first.applyOneCalls == 1);
    CHECK(first.lastApplied == appliedPath);
}

TEST_CASE("PluginService state operations are silent without a renderer",
          "[plugin][state-service]") {
    auto& service = magda::PluginService::getInstance();
    RecordingStateProvider placeholder;
    ScopedStateProvider registration(placeholder);
    service.forgetStateProvider(placeholder);

    const auto path = magda::ChainNodePath::topLevelDevice(5, 13);
    service.captureAllPluginStates();
    service.capturePluginStateAt(path);
    service.applyPluginStateAt(path);

    CHECK(placeholder.captureAllCalls == 0);
    CHECK(placeholder.captureOneCalls == 0);
    CHECK(placeholder.applyOneCalls == 0);
}

TEST_CASE("PluginService never falls back to a replaced renderer", "[plugin][state-service]") {
    auto& service = magda::PluginService::getInstance();
    RecordingStateProvider first;
    ScopedStateProvider firstRegistration(first);
    RecordingStateProvider second;

    CHECK(service.useStateProvider(second) == &first);
    service.forgetStateProvider(second);
    service.captureAllPluginStates();

    CHECK(first.captureAllCalls == 0);
    CHECK(second.captureAllCalls == 0);

    // A provider also clears itself if its owner is destroyed without an explicit shutdown.
    auto temporary = std::make_unique<RecordingStateProvider>();
    CHECK(service.useStateProvider(*temporary) == nullptr);
    temporary.reset();
    service.captureAllPluginStates();
    CHECK(first.captureAllCalls == 0);
}

TEST_CASE("Duplicating a track reads back only that track's plugins",
          "[plugin][state-service][3735]") {
    using namespace magda;
    auto& tm = TrackManager::getInstance();
    tm.clearAllTracks();
    DeviceInfo effect;
    effect.name = "Delay";
    effect.pluginId = "delay";
    effect.format = PluginFormat::Internal;

    const auto source = tm.createTrack("Source");
    const auto top = tm.addDeviceToTrack(source, effect);
    const auto rack = tm.addRackToTrack(source, "Rack");
    const auto chain = tm.addChainToRack(ChainNodePath::rack(source, rack));
    const auto nested =
        tm.addDeviceToChainByPath(ChainNodePath::chain(source, rack, chain), effect);
    const auto other = tm.createTrack("Other");
    tm.addDeviceToTrack(other, effect);

    RecordingStateProvider provider;
    ScopedStateProvider registration(provider);
    DuplicateTrackCommand duplicate(source);
    duplicate.execute();

    CHECK(provider.captureAllCalls == 0);
    REQUIRE(provider.captured.size() == 2);
    for (const auto& path : provider.captured)
        CHECK(path.trackId == source);
    CHECK(provider.captured[0].getDeviceId() == top);
    CHECK(provider.captured[1].getDeviceId() == nested);
    tm.clearAllTracks();
}
