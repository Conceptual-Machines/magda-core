// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <memory>

#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

/**
 * @file test_monitor_correction_placement.cpp
 * @brief Monitor Correction stands in the master's post-FX, once, and nowhere else (#3831).
 */

using namespace magda;

namespace {

constexpr const char* kCorrectionId = "magda_monitor_correction";

DeviceInfo internalDevice(const juce::String& name, const juce::String& pluginId) {
    DeviceInfo device;
    device.name = name;
    device.pluginId = pluginId;
    device.format = PluginFormat::Internal;
    return device;
}

DeviceInfo correction() {
    return internalDevice("Monitor Correction", kCorrectionId);
}

struct CleanModel {
    CleanModel() {
        clear();
    }
    ~CleanModel() {
        clear();
    }
    static void clear() {
        UndoManager::getInstance().clearHistory();
        TrackManager::getInstance().clearAllTracks();
    }
};

}  // namespace

TEST_CASE("Monitor Correction is added to the master's post-FX and nowhere else",
          "[monitor-correction][placement][3831]") {
    using enum PlacementRefusal;
    const CleanModel clean;
    auto& tm = TrackManager::getInstance();
    const auto track = tm.createTrack("Track");
    const auto device = correction();

    CHECK(tm.checkNewDevice(ChainNodePath::trackLevel(track), device) == OnlyInMasterPostFx);
    CHECK(tm.checkNewDevice(ChainNodePath::postFxSection(track), device) == OnlyInMasterPostFx);
    CHECK(tm.checkNewDevice(ChainNodePath::trackLevel(MASTER_TRACK_ID), device) ==
          OnlyInMasterPostFx);
    CHECK(tm.checkNewDevice(ChainNodePath::mixerAnalysisSection(MASTER_TRACK_ID), device) ==
          OnlyInMasterPostFx);

    CHECK(tm.addDeviceToTrack(track, device) == INVALID_DEVICE_ID);
    CHECK(tm.addDeviceToTrack(track, device, 0) == INVALID_DEVICE_ID);
    CHECK(tm.addDeviceToTrack(MASTER_TRACK_ID, device) == INVALID_DEVICE_ID);
    CHECK(tm.addDeviceToPostFx(track, device) == INVALID_DEVICE_ID);
    CHECK(tm.addDeviceToMixerAnalysis(MASTER_TRACK_ID, device) == INVALID_DEVICE_ID);

    const auto rackId = tm.addRackToTrack(track, "Rack");
    const auto rackPath = ChainNodePath::rack(track, rackId);
    REQUIRE(tm.getRackByPath(rackPath) != nullptr);
    const auto chainId = tm.getRackByPath(rackPath)->chains.front().id;
    CHECK(tm.addDeviceToChainByPath(rackPath.withChain(chainId), device) == INVALID_DEVICE_ID);
    CHECK(tm.addDeviceToChain(track, rackId, chainId, device) == INVALID_DEVICE_ID);

    const auto grid = tm.addDeviceToTrack(track, internalDevice("Drum Grid", "drumgrid"));
    REQUIRE(grid != INVALID_DEVICE_ID);
    const auto gridPath = ChainNodePath::topLevelDevice(track, grid);
    const auto pad = tm.ensurePad(gridPath, 0);
    CHECK(tm.addDeviceToPad(gridPath, pad, device) == INVALID_DEVICE_ID);

    CHECK(tm.checkNewDevice(ChainNodePath::postFxSection(MASTER_TRACK_ID), device) == Allowed);
    const auto id = tm.addDeviceToPostFx(MASTER_TRACK_ID, device);
    REQUIRE(id != INVALID_DEVICE_ID);
    CHECK(tm.getDeviceInChainByPath(ChainNodePath::postFxDevice(MASTER_TRACK_ID, id))
              ->masterOutputStage);
    CHECK(tm.checkNewDevice(ChainNodePath::postFxSection(MASTER_TRACK_ID), device) ==
          AlreadyInMasterPostFx);
    CHECK(tm.addDeviceToPostFx(MASTER_TRACK_ID, device) == INVALID_DEVICE_ID);
}

TEST_CASE("Monitor Correction cannot be pasted, moved or swapped out of the master's post-FX",
          "[monitor-correction][placement][3831]") {
    const CleanModel clean;
    auto& tm = TrackManager::getInstance();
    const auto track = tm.createTrack("Track");
    const auto effect =
        tm.addDeviceToTrack(track, internalDevice("Convolution", "magda_convolution"));
    REQUIRE(effect != INVALID_DEVICE_ID);

    const auto holds = [&](const auto& elements) {
        return std::ranges::any_of(elements, [](const auto& element) {
            return isDevice(element) && getDevice(element).pluginId == kCorrectionId;
        });
    };

    std::vector<ChainElement> pasted;
    pasted.push_back(makeDeviceElement(correction()));
    CHECK_FALSE(
        tm.insertChainElementsByPath(ChainNodePath::trackLevel(track), std::move(pasted), 0, true));
    RackInfo rack;
    rack.chains.emplace_back();
    rack.chains.front().elements.push_back(makeDeviceElement(correction()));
    std::vector<ChainElement> pastedRack;
    pastedRack.push_back(makeRackElement(std::move(rack)));
    CHECK_FALSE(tm.insertChainElementsByPath(ChainNodePath::trackLevel(MASTER_TRACK_ID),
                                             std::move(pastedRack), 0, true));

    UndoManager::getInstance().executeCommand(std::make_unique<ReplaceDeviceByPathCommand>(
        ChainNodePath::topLevelDevice(track, effect), correction()));
    CHECK_FALSE(holds(tm.getChainElements(track)));
    REQUIRE(tm.getChainElements(track).size() == 1);

    auto preset = *tm.getTrack(track);
    preset.chain.postFxChainElements.push_back(PostFxChainElement{correction()});
    CHECK_FALSE(tm.prepareTrackPresetState(track, preset).has_value());
}

TEST_CASE("Monitor Correction stays last in the master's post-FX, and undoes",
          "[monitor-correction][placement][3831]") {
    const CleanModel clean;
    auto& tm = TrackManager::getInstance();
    auto& undo = UndoManager::getInstance();
    undo.executeCommand(std::make_unique<AddDeviceByPathCommand>(
        ChainNodePath::postFxSection(MASTER_TRACK_ID), correction(), 0));
    REQUIRE(
        tm.addDeviceToPostFx(MASTER_TRACK_ID, internalDevice("Convolution", "magda_convolution")) !=
        INVALID_DEVICE_ID);

    const auto order = [&tm] {
        juce::StringArray ids;
        for (const auto& element : tm.getTrack(MASTER_TRACK_ID)->chain.postFxChainElements)
            ids.add(element.device.pluginId);
        return ids;
    };
    const juce::StringArray last{"magda_convolution", kCorrectionId};
    CHECK(order() == last);
    tm.movePostFxDevice(MASTER_TRACK_ID, 1, 0);
    CHECK(order() == last);

    REQUIRE(undo.undo());
    CHECK(order() == juce::StringArray{"magda_convolution"});
    REQUIRE(undo.redo());
    CHECK(order().contains(kCorrectionId));
}
