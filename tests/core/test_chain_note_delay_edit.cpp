// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

// Editing a rack chain's note delay: live while dragging, one undo step per drag (#3590).

using namespace magda;

namespace {

void resetState() {
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
    SelectionManager::getInstance().clearSelection();
    UndoManager::getInstance().clearHistory();
}

struct Notifications : TrackManagerListener {
    int properties = 0;
    int devices = 0;
    int deviceProperties = 0;
    void tracksChanged() override {}
    void trackPropertyChanged(int) override {
        ++properties;
    }
    void trackDevicesChanged(TrackId) override {
        ++devices;
    }
    void devicePropertyChanged(const ChainNodePath&) override {
        ++deviceProperties;
    }
};

ChainNoteDelay timeDelay(double ms) {
    ChainNoteDelay delay;
    delay.ms = ms;
    return delay;
}

}  // namespace

TEST_CASE("A chain's note delay keeps hundredths of a millisecond", "[notedelay][3590]") {
    resetState();
    auto& tracks = TrackManager::getInstance();
    const auto track = tracks.createTrack("Layers");
    const auto rack = ChainNodePath::rack(track, tracks.addRackToTrack(track));
    const auto chain = rack.withChain(tracks.getRackByPath(rack)->chains[0].id);

    tracks.setChainNoteDelay(chain, timeDelay(0.43923));
    CHECK(tracks.getChainByPath(chain)->noteDelay.ms == ChainNoteDelay::snapMs(0.44));
    CHECK(tracks.getChainByPath(chain)->noteDelay.describe() == "0.44 ms");
    CHECK(timeDelay(30.0).describe() == "30 ms");
    CHECK(timeDelay(2.5).describe() == "2.5 ms");
    resetState();
}

TEST_CASE("Setting a chain's note delay does not rebuild the chain UI", "[notedelay][3590]") {
    resetState();
    auto& tracks = TrackManager::getInstance();
    const auto track = tracks.createTrack("Layers");
    const auto rack = ChainNodePath::rack(track, tracks.addRackToTrack(track));
    const auto chain = rack.withChain(tracks.getRackByPath(rack)->chains[0].id);

    Notifications heard;
    tracks.addListener(&heard);
    for (const double ms : {1.0, 2.0, 0.0})
        tracks.setChainNoteDelay(chain, timeDelay(ms));
    tracks.removeListener(&heard);
    CHECK(heard.properties == 3);
    CHECK(heard.deviceProperties == 3);
    CHECK(heard.devices == 0);
    resetState();
}

TEST_CASE("A note delay drag is one undo step for every chain it moved", "[notedelay][3590]") {
    resetState();
    auto& tracks = TrackManager::getInstance();
    auto& undo = UndoManager::getInstance();
    const auto track = tracks.createTrack("Layers");
    const auto rack = ChainNodePath::rack(track, tracks.addRackToTrack(track));
    const auto first = rack.withChain(tracks.getRackByPath(rack)->chains[0].id);
    const auto second = rack.withChain(tracks.addChainToRack(rack));
    tracks.setChainNoteDelay(second, timeDelay(5.0));
    undo.clearHistory();

    // The drag sets each chain live at every step.
    for (const double step : {1.0, 2.5, 4.0}) {
        tracks.setChainNoteDelay(first, timeDelay(step));
        tracks.setChainNoteDelay(second, timeDelay(5.0 + step));
    }
    recordChainNoteDelayDrag({{first, timeDelay(0.0)}, {second, timeDelay(5.0)}});
    CHECK(tracks.getChainByPath(first)->noteDelay.ms == 4.0);
    CHECK(tracks.getChainByPath(second)->noteDelay.ms == 9.0);

    REQUIRE(undo.undo());
    CHECK(tracks.getChainByPath(first)->noteDelay.ms == 0.0);
    CHECK(tracks.getChainByPath(second)->noteDelay.ms == 5.0);
    CHECK_FALSE(undo.canUndo());

    REQUIRE(undo.redo());
    CHECK(tracks.getChainByPath(first)->noteDelay.ms == 4.0);
    CHECK(tracks.getChainByPath(second)->noteDelay.ms == 9.0);

    SECTION("A drag that ends where it started records nothing") {
        undo.clearHistory();
        recordChainNoteDelayDrag({{first, timeDelay(4.0)}});
        CHECK_FALSE(undo.canUndo());
    }
    resetState();
}
