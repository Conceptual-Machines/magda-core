// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../TwoTempoMap.hpp"
#include "AudioClipTestHelpers.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

/// A free audio clip plays its file in real seconds across a tempo change. The map runs at
/// 120 BPM to beat 8 (4 s), then 60 BPM.

using namespace magda;

namespace {

void resetState() {
    UndoManager::getInstance().clearHistory();
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
}

ClipInfo* freeClip(TrackId track, double startBeat, double lengthBeats, const char* file,
                   double fileSeconds, double anchorSeconds) {
    auto& clips = ClipManager::getInstance();
    auto* clip = clips.getClip(
        clips.createAudioClipBeats(track, startBeat, lengthBeats, file, ClipView::Arrangement));
    auto* event = primaryEventOf(clip);
    auto& pool = SourcePool::getInstance();
    pool.seedFactsForTesting(event->sourceFilePath(), fileSeconds, test::kTestSourceSampleRate);
    pool.resolveFacts(event->sourceId);
    event->setAnchorSeconds(anchorSeconds);
    event->setLoopStartSeconds(anchorSeconds);
    return clip;
}

/// ClipManager reads the tempo map through a pointer, so a test clears it before its map goes.
struct HeldTempoMap {
    explicit HeldTempoMap(const TempoMap& tempoMap) {
        ClipManager::getInstance().setTempoMap(&tempoMap);
    }
    ~HeldTempoMap() {
        ClipManager::getInstance().setTempoMap(nullptr);
    }
};

}  // namespace

TEST_CASE("A looped free clip finds where a second of its file plays through the tempo map",
          "[clip][tempo-map]") {
    resetState();
    const test::TwoTempoMap tempoMap;
    const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    // Beat 6 is 3 s in; the loop is the file's first 2 s.
    auto* clip = freeClip(track, 6.0, 8.0, "free_loop.wav", 10.0, 0.0);
    clip->loopEnabled = true;
    primaryEventOf(clip)->setLoopLengthSeconds(2.0);

    // Second 1.5 plays at 4.5 s on the first pass, and at 8.5 s on the third.
    const auto first =
        ClipOperations::timelineBeatForSourceSeconds(*clip, 1.5, 6.0, 120.0, &tempoMap);
    REQUIRE(first);
    CHECK(*first == Catch::Approx(8.5));
    const auto third =
        ClipOperations::timelineBeatForSourceSeconds(*clip, 1.5, 12.0, 120.0, &tempoMap);
    REQUIRE(third);
    CHECK(*third == Catch::Approx(12.5));
}

TEST_CASE("A crossfade moves a free clip's start through the tempo map", "[crossfade][tempo-map]") {
    resetState();
    const test::TwoTempoMap tempoMap;
    const HeldTempoMap held(tempoMap);
    auto& clips = ClipManager::getInstance();
    const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    const auto left = freeClip(track, 0.0, 10.0, "free_left.wav", 100.0, 10.0)->id;
    // Beat 10 is 6 s in, reading the file from second 3.
    const auto right = freeClip(track, 10.0, 4.0, "free_right.wav", 10.0, 3.0)->id;

    // Beat 9 is 5 s in: one second earlier, so the right clip reads from second 2.
    REQUIRE(clips.setCrossfadeRegionBeats(left, right, 9.0, 10.0, 120.0));
    CHECK(clips.getClip(right)->placement.startBeat == Catch::Approx(9.0));
    CHECK(primaryEventOf(clips.getClip(right))->anchorSeconds() == Catch::Approx(2.0));

    // Its file starts playing at 3 s, beat 6, so the start goes no further.
    REQUIRE(clips.setCrossfadeRegionBeats(left, right, 2.0, 10.0, 120.0));
    CHECK(clips.getClip(right)->placement.startBeat == Catch::Approx(6.0));
    CHECK(primaryEventOf(clips.getClip(right))->anchorSeconds() == Catch::Approx(0.0).margin(1e-6));
}

TEST_CASE("A free clip's file runs out where the tempo map says", "[clip][tempo-map]") {
    resetState();
    const test::TwoTempoMap tempoMap;
    const HeldTempoMap held(tempoMap);
    const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    // Beat 6 is 3 s in; the 4 s file ends at 7 s, beat 11.
    auto* clip = freeClip(track, 6.0, 8.0, "free_end.wav", 4.0, 0.0);
    CHECK(ClipOperations::beatsRemainingInSource(*clip, *primaryEventOf(clip), 4.0, 120.0,
                                                 &tempoMap) == Catch::Approx(5.0));

    // Turning the loop off leaves the clip as long as its file plays.
    auto& clips = ClipManager::getInstance();
    clip->loopEnabled = true;
    clips.setClipLoopEnabled(clip->id, false, 120.0);
    CHECK(clips.getClip(clip->id)->placement.lengthBeats == Catch::Approx(5.0));
}

TEST_CASE("A beat of a free clip finds the second of its file through the tempo map",
          "[clip][tempo-map]") {
    resetState();
    const test::TwoTempoMap tempoMap;
    const HeldTempoMap held(tempoMap);
    const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
    // Beat 6 is 3 s in; the 4 s file plays from there to 7 s, beat 11.
    auto* clip = freeClip(track, 6.0, 8.0, "free_seconds.wav", 4.0, 0.0);
    const auto secondsAt = [&](double beat) {
        return ClipOperations::unloopedSourceSeconds(*clip, *primaryEventOf(clip), beat, 120.0,
                                                     &tempoMap);
    };
    CHECK(secondsAt(6.0) == Catch::Approx(0.0).margin(1e-9));
    CHECK(secondsAt(8.0) == Catch::Approx(1.0));
    CHECK(secondsAt(9.0) == Catch::Approx(2.0));
    // Outside the file the answer stays at its ends.
    CHECK(secondsAt(5.0) == Catch::Approx(0.0).margin(1e-9));
    CHECK(secondsAt(12.0) == Catch::Approx(4.0));
}
