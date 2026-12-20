// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/IdRanges.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/SourcePool.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

using namespace magda;

namespace {

constexpr IdKind kAllKinds[] = {
    IdKind::Track,
    IdKind::Device,
    IdKind::PostFxDevice,
    IdKind::MixerAnalysisDevice,
    IdKind::Rack,
    IdKind::Chain,
    IdKind::Clip,
    IdKind::LinkGroup,
    IdKind::AutomationLane,
    IdKind::AutomationClip,
    IdKind::AutomationPoint,
    IdKind::Source,
};

// Ranges live on the singletons, so each test starts and ends without any.
struct Fresh {
    Fresh() {
        reset();
    }
    ~Fresh() {
        reset();
    }
    static void reset() {
        for (const auto kind : kAllKinds)
            id_ranges::clear(kind);
        AutomationManager::getInstance().clearAll();
        ClipManager::getInstance().clearAllClips();
        TrackManager::getInstance().clearAllTracks();
        UndoManager::getInstance().clearHistory();
        SelectionManager::getInstance().clearSelection();
        SourcePool::getInstance().clear();
        SourcePool::getInstance().clearSeededFactsForTesting();
    }
};

AutomationTarget volumeTarget(TrackId id) {
    AutomationTarget target;
    target.kind = ControlTarget::Kind::TrackVolume;
    target.devicePath = ChainNodePath::trackLevel(id);
    return target;
}

}  // namespace

TEST_CASE("Without ranges an allocator counts past the highest id", "[id-ranges]") {
    IdAllocator ids;
    CHECK(ids.take() == 1);
    ids.note(7);
    CHECK(ids.take() == 8);
    CHECK_FALSE(ids.ranged());
    CHECK(ids.canTake(1000));
}

TEST_CASE("Ranged ids come from the ranges in order", "[id-ranges]") {
    IdAllocator ids;
    ids.note(40);
    ids.addRange(10, 11);
    ids.addRange(20, 20);

    CHECK(ids.take() == 10);
    CHECK(ids.take() == 11);
    CHECK(ids.take() == 20);
    CHECK(ids.spent());
    CHECK(ids.take() == IdAllocator::kNone);
    CHECK(ids.misses() == 1);

    // A range added once the others are spent is taken from.
    ids.addRange(30, 30);
    CHECK(ids.take() == 30);
}

TEST_CASE("An explicit id outside the ranges leaves them alone", "[id-ranges]") {
    IdAllocator ids;
    ids.addRange(10, 12);
    ids.note(5);
    ids.note(100);
    CHECK(ids.take() == 10);
}

TEST_CASE("An id in use inside a range is skipped, and only that one", "[id-ranges]") {
    IdAllocator ids;
    ids.addRange(10, 13);
    ids.note(11);
    CHECK(ids.canTake(3));
    CHECK_FALSE(ids.canTake(4));
    CHECK(ids.peek() == 10);
    CHECK(ids.take() == 10);
    CHECK(ids.peek() == 12);
    CHECK(ids.take() == 12);
    CHECK(ids.take() == 13);
    CHECK(ids.take() == IdAllocator::kNone);
}

TEST_CASE("Clearing the ranges goes back to counting past every id seen", "[id-ranges]") {
    IdAllocator ids;
    ids.addRange(50, 60);
    CHECK(ids.take() == 50);
    ids.clearRanges();
    CHECK(ids.take() == 51);
}

TEST_CASE("Ranges are refused when empty, overlapping or past the track limit", "[id-ranges]") {
    Fresh fresh;
    CHECK(id_ranges::add(IdKind::Clip, 0, 5).isNotEmpty());
    CHECK(id_ranges::add(IdKind::Clip, 9, 5).isNotEmpty());
    CHECK(id_ranges::add(IdKind::Track, 500, TrackManager::kMaxBusTracks).isNotEmpty());
    CHECK(id_ranges::add(IdKind::Clip, 100, 199).isEmpty());
    CHECK(id_ranges::add(IdKind::Clip, 150, 250).isNotEmpty());
    CHECK(id_ranges::add(IdKind::Clip, 200, 299).isEmpty());
}

TEST_CASE("Tracks take ids from the range, then fail with a reason", "[id-ranges]") {
    Fresh fresh;
    auto& tracks = TrackManager::getInstance();
    REQUIRE(id_ranges::add(IdKind::Track, 100, 101).isEmpty());

    CHECK(tracks.createTrack("A") == 100);
    CHECK(tracks.createTrack("B") == 101);
    CHECK(id_ranges::spentReason(IdKind::Track).isNotEmpty());
    CHECK(tracks.createTrack("C") == INVALID_TRACK_ID);
    CHECK(tracks.getTracks().size() == 2);

    // A step from another copy names its own id, and needs none of ours.
    CHECK(tracks.createTrack("Theirs", TrackType::Media, 7) == 7);

    REQUIRE(id_ranges::add(IdKind::Track, 102, 102).isEmpty());
    CHECK(id_ranges::spentReason(IdKind::Track).isEmpty());
    CHECK(tracks.createTrack("D") == 102);
}

TEST_CASE("A range skips the ids the project already uses", "[id-ranges]") {
    Fresh fresh;
    auto& tracks = TrackManager::getInstance();
    REQUIRE(tracks.createTrack("A") == 1);
    REQUIRE(tracks.createTrack("B") == 2);
    REQUIRE(id_ranges::add(IdKind::Track, 1, 3).isEmpty());
    CHECK(tracks.createTrack("C") == 3);
}

TEST_CASE("A rack that runs out of chain ids is not made and takes no rack id", "[id-ranges]") {
    Fresh fresh;
    auto& tracks = TrackManager::getInstance();
    const auto track = tracks.createTrack("T");
    REQUIRE(id_ranges::add(IdKind::Rack, 10, 11).isEmpty());
    REQUIRE(id_ranges::add(IdKind::Chain, 20, 20).isEmpty());

    CHECK(tracks.addRackToTrack(track, "first") == 10);
    CHECK(tracks.addRackToTrack(track, "second") == INVALID_RACK_ID);
    CHECK(tracks.getChainElements(track).size() == 1);

    REQUIRE(id_ranges::add(IdKind::Chain, 21, 21).isEmpty());
    CHECK(tracks.addRackToTrack(track, "second") == 11);
}

TEST_CASE("A track duplicate that runs out of device ids leaves nothing behind", "[id-ranges]") {
    Fresh fresh;
    auto& tracks = TrackManager::getInstance();
    const auto track = tracks.createTrack("T");
    DeviceInfo device;
    device.name = "FX";
    device.pluginId = "fx";
    REQUIRE(tracks.addDeviceToTrack(track, device) != INVALID_DEVICE_ID);

    REQUIRE(id_ranges::add(IdKind::Track, 50, 60).isEmpty());
    REQUIRE(id_ranges::add(IdKind::Device, 70, 70).isEmpty());
    REQUIRE(id_ranges::add(IdKind::Device, 71, 71).isEmpty());
    REQUIRE(tracks.addDeviceToTrack(track, device) == 70);
    REQUIRE(tracks.addDeviceToTrack(track, device) == 71);

    CHECK(tracks.duplicateTrack(track) == INVALID_TRACK_ID);
    CHECK(tracks.getTracks().size() == 1);
    CHECK(id_ranges::allocator(IdKind::Track).peek() == 50);
}

TEST_CASE("Clips take ids from the range and a ghost needs a link group", "[id-ranges]") {
    Fresh fresh;
    auto& tracks = TrackManager::getInstance();
    auto& clips = ClipManager::getInstance();
    const auto track = tracks.createTrack("T", TrackType::Media);
    REQUIRE(id_ranges::add(IdKind::Clip, 300, 301).isEmpty());
    REQUIRE(id_ranges::add(IdKind::LinkGroup, 5, 5).isEmpty());

    const auto clip = clips.createMidiClipBeats(track, 0.0, 4.0);
    CHECK(clip == 300);
    CHECK(clips.duplicateClipAsGhost(clip) == 301);
    CHECK(clips.getClip(clip)->linkGroupId == 5);
    CHECK(clips.duplicateClip(clip) == INVALID_CLIP_ID);
    CHECK(id_ranges::spentReason(IdKind::Clip).isNotEmpty());
}

TEST_CASE("Point replacements that would run out change nothing", "[id-ranges]") {
    Fresh fresh;
    auto& tracks = TrackManager::getInstance();
    auto& automation = AutomationManager::getInstance();
    const auto track = tracks.createTrack("T");
    REQUIRE(id_ranges::add(IdKind::AutomationPoint, 900, 902).isEmpty());

    const auto lane = automation.createLane(volumeTarget(track), AutomationLaneType::Absolute);
    REQUIRE(lane != INVALID_AUTOMATION_LANE_ID);
    REQUIRE(automation.getLane(lane)->absolutePoints.size() == 1);
    CHECK(automation.getLane(lane)->absolutePoints.front().id == 900);

    std::vector<AutomationPoint> points(3);
    for (std::size_t i = 0; i < points.size(); ++i)
        points[i].beatPosition = static_cast<double>(i);
    automation.replaceLanePoints(lane, points);
    CHECK(automation.getLane(lane)->absolutePoints.size() == 1);

    points.pop_back();
    automation.replaceLanePoints(lane, points);
    REQUIRE(automation.getLane(lane)->absolutePoints.size() == 2);
    CHECK(automation.getLane(lane)->absolutePoints[1].id == 902);
}

TEST_CASE("Sources take ids from the range, and a file already pooled needs none", "[id-ranges]") {
    Fresh fresh;
    auto& pool = SourcePool::getInstance();
    REQUIRE(id_ranges::add(IdKind::Source, 40, 40).isEmpty());

    CHECK(pool.acquire("/media/a.wav") == 40);
    CHECK(pool.acquire("/media/a.wav") == 40);
    CHECK(pool.canAcquire("/media/a.wav"));
    CHECK_FALSE(pool.canAcquire("/media/b.wav"));
    CHECK(pool.acquire("/media/b.wav") == INVALID_SOURCE_ID);
    CHECK(id_ranges::spentReason(IdKind::Source).isNotEmpty());

    // Another copy's file arrives under its own id.
    Source theirs;
    theirs.id = 7;
    theirs.filePath = "/media/theirs.wav";
    CHECK(pool.insert(theirs) == 7);
}

TEST_CASE("An audio clip whose file would need a source id it cannot have is not made",
          "[id-ranges]") {
    Fresh fresh;
    auto& clips = ClipManager::getInstance();
    const auto track = TrackManager::getInstance().createTrack("T");
    SourcePool::getInstance().seedFactsForTesting("/media/a.wav", 4.0, 48000.0);
    SourcePool::getInstance().seedFactsForTesting("/media/b.wav", 4.0, 48000.0);
    REQUIRE(id_ranges::add(IdKind::Source, 40, 40).isEmpty());
    REQUIRE(id_ranges::add(IdKind::Clip, 60, 70).isEmpty());

    CHECK(clips.createAudioClipBeats(track, 0.0, 4.0, "/media/a.wav") == 60);
    CHECK(clips.createAudioClipBeats(track, 8.0, 4.0, "/media/b.wav") == INVALID_CLIP_ID);
    CHECK(id_ranges::allocator(IdKind::Clip).peek() == 61);
    CHECK(clips.createAudioClipBeats(track, 8.0, 4.0, "/media/a.wav") == 61);
}
