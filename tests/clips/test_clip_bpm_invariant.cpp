// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "AudioClipTestHelpers.hpp"
#include "magda/daw/audio/AudioThumbnailManager.hpp"
#include "magda/daw/core/ClipInfo.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/SourcePool.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/state/TimelineEvents.hpp"

// Issue #1157: session/autoTempo audio clips have a canonical set of
// interpretation and beat-domain operations (ClipManager::setSourceTempo,
// setSourceBeatCount, setLengthBeats, setLoopLength, ...; #2674 phase 3)
// that separate audio source facts, source interpretation, and user clip
// placement.
// These tests pin the contract:
//   - BPM corrections never resize the clip on the timeline or move the source region in seconds.
//   - Beat-length edits never touch detected BPM.
//   - loopLengthBeats / loopLength are atomically consistent after every call.

using namespace magda;
using Catch::Approx;

namespace {
constexpr double PROJECT_BPM = 120.0;
constexpr double FILE_DURATION = 2.0;       // seconds
constexpr double DETECTED_BPM = 120.0;      // file plays at 120 BPM
constexpr double DETECTED_NUM_BEATS = 4.0;  // 2s × 120/60

ClipInfo makeSessionAutoTempoClip(ClipId id = 1) {
    ClipInfo clip;
    clip.id = id;
    clip.trackId = 1;
    clip.setAudioContent();
    clip.view = ClipView::Session;
    magda::test::giveAudioEvent(clip, "fake.wav");
    magda::test::setSourceDuration(clip, FILE_DURATION);
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).speedRatio = 1.0;

    // Pretend detection has already populated source metadata, and the user
    // asked for beat mode: the intent must be recorded or the next
    // interpretation write resolves the mode off.
    magda::test::audioEvent(clip).interpBpm = DETECTED_BPM;
    magda::test::audioEvent(clip).interpTotalBeats = DETECTED_NUM_BEATS;
    magda::test::audioEvent(clip).setPlaybackIntent(PlaybackIntent::Beat);

    // User intent: clip occupies 4 timeline beats, loop covers the full file.
    clip.setPlacementBeats(0.0, 4.0);
    magda::test::audioEvent(clip).setLoopLengthBeats(4.0);
    magda::test::audioEvent(clip).setLoopStartBeats(0.0);

    // Source-domain loop seconds consistent with the above.
    magda::test::audioEvent(clip).setLoopLengthSeconds(
        magda::test::audioEvent(clip).loopLengthBeats() * 60.0 /
        magda::test::audioEvent(clip).interpBpm);
    magda::test::audioEvent(clip).setLoopStartSeconds(0.0);
    return clip;
}

double inspectorLoopEndReadoutBeats(const ClipInfo& clip, double fallbackBPM) {
    double loopBpm = fallbackBPM;
    if (clip.isAudio() && magda::audioEventRef(clip).interpBpm > 0.0)
        loopBpm = magda::audioEventRef(clip).interpBpm;
    if (loopBpm <= 0.0)
        loopBpm = 120.0;

    const double loopStartBeats = magda::audioEventRef(clip).loopStartSeconds() * loopBpm / 60.0;
    double loopLengthDisplayBeats = 0.0;
    if (magda::audioEventRef(clip).autoTempo &&
        magda::audioEventRef(clip).loopLengthBeats() > 0.0) {
        loopLengthDisplayBeats = magda::audioEventRef(clip).loopLengthBeats();
    } else {
        const double sourceLength =
            magda::audioEventRef(clip).loopLengthSeconds() > 0.0
                ? magda::audioEventRef(clip).loopLengthSeconds()
                : clip.getTimelineLength(fallbackBPM) * magda::audioEventRef(clip).speedRatio;
        loopLengthDisplayBeats = sourceLength * loopBpm / 60.0;
    }
    return loopStartBeats + loopLengthDisplayBeats;
}
}  // namespace

TEST_CASE("setSourceTempo - BPM correction preserves source region seconds",
          "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);

    // The clip plays the same audio, so its beat length refits (#2791).
    SECTION("Doubling BPM doubles the clip's beats over the same audio") {
        ClipManager::getInstance().setSourceTempo(seed.id, 240.0);  // restates to 8 beats

        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c != nullptr);
        // Source fact preserved; interpretation updated.
        REQUIRE(primaryEventOf(c)->sourceDurationSeconds() == Approx(FILE_DURATION));
        REQUIRE(primaryEventOf(c)->interpBpm == Approx(240.0));
        REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(8.0));
        REQUIRE(c->lengthBeats == Approx(8.0));
        // Source region in seconds is untouched, so its source-beat value changes with BPM.
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(8.0));
        REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(4.0));
        REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(FILE_DURATION));
    }

    SECTION("Halving BPM halves the clip's beats") {
        ClipManager::getInstance().setSourceTempo(seed.id, 60.0);  // restates to 2 beats

        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(primaryEventOf(c)->sourceDurationSeconds() == Approx(FILE_DURATION));
        REQUIRE(primaryEventOf(c)->interpBpm == Approx(60.0));
        REQUIRE(c->lengthBeats == Approx(2.0));
        REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(1.0));
    }
}

// The user typed a tempo, not a beat count: the count read off the file is an
// inference a later analysis may still refine.
TEST_CASE("setSourceTempo - a typed tempo restates the beat count from the file",
          "[clip][bpm][issue-2674]") {
    ClipManager::getInstance().shutdown();

    ClipInfo seed;
    seed.id = 7;
    seed.trackId = 1;
    seed.view = ClipView::Session;
    seed.loopEnabled = true;
    magda::test::giveAudioEvent(seed, "derived_beats.wav");
    magda::test::setSourceDuration(seed, FILE_DURATION);
    magda::test::audioEvent(seed).setPlaybackIntent(PlaybackIntent::Beat);
    ClipManager::getInstance().restoreClip(seed);

    // provenance defaults to User
    ClipManager::getInstance().setSourceTempo(seed.id, DETECTED_BPM);

    auto* event = primaryEventOf(ClipManager::getInstance().getClip(seed.id));
    REQUIRE(event != nullptr);
    REQUIRE(event->bpmFrom == Provenance::User);
    REQUIRE(event->interpTotalBeats == Approx(DETECTED_NUM_BEATS));
    // The count is the same statement in other units, so it is the user's.
    REQUIRE(event->beatsFrom == Provenance::User);

    REQUIRE_FALSE(event->adoptTotalBeats(8.0, Provenance::Analysis));
    REQUIRE(event->interpTotalBeats == Approx(DETECTED_NUM_BEATS));
    REQUIRE_FALSE(event->adoptBpm(90.0, Provenance::Analysis));
    REQUIRE(event->interpBpm == Approx(DETECTED_BPM));
}

TEST_CASE("getTimelineLoopLength tracks the loop wrap after a BPM reinterpretation",
          "[clip][bpm][issue-1259]") {
    // Regression: the session slot playhead wraps at the loop length, but the
    // progress-bar denominator used getTimelineLength() (placement-based). After
    // a source-BPM reinterpretation, loopLengthBeats changes while
    // placement.lengthBeats does not, so the bar drifted out of sync with the
    // playhead (visual only — audio loops correctly). getTimelineLoopLength()
    // must follow the loop, matching SessionClipScheduler's playhead basis.
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);
    // Two passes of the loop, so placement and loop differ.
    ClipManager::getInstance().setLengthBeats(seed.id, 8.0, PROJECT_BPM);

    {
        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(4.0));
        REQUIRE(c->getTimelineLoopLength(PROJECT_BPM) == Approx(2.0));
    }

    // Reinterpret the 2s source at 240 BPM: the loop is 8 beats, the clip 16.
    ClipManager::getInstance().setSourceTempo(seed.id, 240.0);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c != nullptr);
    REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(8.0));
    REQUIRE(c->lengthBeats == Approx(16.0));

    REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(8.0));
    // The playhead wraps on the loop, fmod(elapsed, loopLengthBeats) in the scheduler.
    REQUIRE(c->getTimelineLoopLength(PROJECT_BPM) == Approx(4.0));
}

TEST_CASE("setLengthBeats - beat-length edit preserves detected BPM", "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);

    SECTION("Stretching to 8 beats does not change source interpretation BPM") {
        ClipManager::getInstance().setLengthBeats(seed.id, 8.0, PROJECT_BPM);

        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c->lengthBeats == Approx(8.0));
        REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(4.0));  // 8 beats at 120 BPM
        // Detected metadata MUST NOT have changed.
        REQUIRE(primaryEventOf(c)->interpBpm == Approx(DETECTED_BPM));
        REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(DETECTED_NUM_BEATS));
    }

    SECTION("Halving target length does not change source interpretation BPM") {
        ClipManager::getInstance().setLengthBeats(seed.id, 2.0, PROJECT_BPM);

        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c->lengthBeats == Approx(2.0));
        REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(1.0));
        REQUIRE(primaryEventOf(c)->interpBpm == Approx(DETECTED_BPM));
        REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(DETECTED_NUM_BEATS));
    }
}

TEST_CASE("loop-length edit does not rewrite source total beats", "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);

    SECTION("Total beats is source interpretation, not loop length") {
        // Two beats: an explicit region is clamped to the 2 s file.
        ClipManager::getInstance().setLoopLength(seed.id, 2.0 * 60.0 / DETECTED_BPM);

        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c != nullptr);
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(2.0));
        REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(DETECTED_NUM_BEATS));
        REQUIRE(primaryEventOf(c)->beatsFrom != Provenance::User);
    }

    SECTION("Manual total beats override remains independent from future loop edits") {
        ClipManager::getInstance().setSourceBeatCount(seed.id, 13.0);

        const auto* afterManual = primaryEventOf(ClipManager::getInstance().getClip(seed.id));
        ClipManager::getInstance().setLoopLength(seed.id, 8.0 * 60.0 / afterManual->interpBpm);

        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c != nullptr);
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(8.0));
        REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(13.0));
        REQUIRE(primaryEventOf(c)->beatsFrom == Provenance::User);
    }
}

TEST_CASE("source beats edits update inspector loop end readout",
          "[clip][bpm][inspector][issue-1157]") {
    ClipManager::getInstance().shutdown();

    constexpr double sourceBPM = 172.0;
    constexpr double sourceBeats = 16.0;
    constexpr double sourceDuration = sourceBeats * 60.0 / sourceBPM;

    auto seed = makeSessionAutoTempoClip();
    magda::test::setSourceDuration(seed, sourceDuration);
    magda::test::audioEvent(seed).interpBpm = sourceBPM;
    magda::test::audioEvent(seed).interpTotalBeats = sourceBeats;
    seed.setPlacementBeats(0.0, 16.0);
    magda::test::audioEvent(seed).setLoopStartSeconds(0.0);
    magda::test::audioEvent(seed).setLoopStartBeats(0.0);
    magda::test::audioEvent(seed).setLoopLengthBeats(sourceBeats);
    magda::test::audioEvent(seed).setLoopLengthSeconds(sourceDuration);
    ClipManager::getInstance().restoreClip(seed);

    auto applySourceBeats = [&](double beats) {
        ClipManager::getInstance().setSourceBeatCount(seed.id, beats);
    };

    SECTION("16 beats displays a four-bar loop end") {
        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c != nullptr);
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(16.0));
        REQUIRE(inspectorLoopEndReadoutBeats(*c, PROJECT_BPM) == Approx(16.0));
    }

    SECTION("12 then 8 beats updates the loop end without changing source region seconds") {
        applySourceBeats(12.0);
        const auto* c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c != nullptr);
        REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(12.0));
        REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(sourceDuration));
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(12.0));
        REQUIRE(inspectorLoopEndReadoutBeats(*c, PROJECT_BPM) == Approx(12.0));

        applySourceBeats(8.0);
        c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c != nullptr);
        REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(8.0));
        REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(sourceDuration));
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(8.0));
        REQUIRE(inspectorLoopEndReadoutBeats(*c, PROJECT_BPM) == Approx(8.0));
    }
}

TEST_CASE("musical loop edits keep their beat length across source tempo corrections",
          "[clip][bpm][loop][issue-2675]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);
    ClipManager::getInstance().setAudioLoopLengthBeats(seed.id, 4.0);

    ClipManager::getInstance().setSourceTempo(seed.id, 240.0);
    const auto* event = primaryEventOf(ClipManager::getInstance().getClip(seed.id));
    REQUIRE(event != nullptr);
    REQUIRE(event->loopExtent == RegionExtent::Explicit);
    REQUIRE(event->loopLengthIntent == LoopLengthIntent::Musical);
    REQUIRE(event->loopLengthBeats() == Approx(4.0));
    REQUIRE(event->loopLengthSeconds() == Approx(1.0));

    ClipManager::getInstance().setSourceTempo(seed.id, 60.0);
    event = primaryEventOf(ClipManager::getInstance().getClip(seed.id));
    REQUIRE(event->loopLengthBeats() == Approx(4.0));
    REQUIRE(event->loopLengthSeconds() == Approx(4.0));
    REQUIRE(event->loopLengthSeconds() > event->sourceDurationSeconds());
}

TEST_CASE("a four-bar region inside a longer file survives a BPM correction",
          "[clip][bpm][loop][issue-2675]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    magda::test::setSourceDuration(seed, 20.0);
    auto& seedEvent = magda::test::audioEvent(seed);
    seedEvent.interpBpm = 100.0;
    seedEvent.interpTotalBeats = 100.0 / 3.0;
    seedEvent.setLoopStartSeconds(2.0);
    seedEvent.setLoopLengthBeats(16.0);
    const auto placement = seed.placement;
    ClipManager::getInstance().restoreClip(seed);

    ClipManager::getInstance().setSourceTempo(seed.id, 120.0);

    const auto* clip = ClipManager::getInstance().getClip(seed.id);
    const auto* event = primaryEventOf(clip);
    REQUIRE(event != nullptr);
    REQUIRE(clip->placement == placement);
    REQUIRE(event->loopStartSeconds() == Approx(2.0));
    REQUIRE(event->loopLengthIntent == LoopLengthIntent::Musical);
    REQUIRE(event->loopLengthBeats() == Approx(16.0));
    REQUIRE(event->loopLengthSeconds() == Approx(8.0));
}

TEST_CASE("setLengthBeats extends placement without growing source loop or interpretation",
          "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);

    ClipManager::getInstance().setLengthBeats(seed.id, 8.0, PROJECT_BPM);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c != nullptr);
    REQUIRE(c->lengthBeats == Approx(8.0));
    REQUIRE(c->placement.lengthBeats == Approx(8.0));
    REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(4.0));

    REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(4.0));
    REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(2.0));
    REQUIRE(primaryEventOf(c)->interpBpm == Approx(DETECTED_BPM));
    REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(DETECTED_NUM_BEATS));
    REQUIRE(primaryEventOf(c)->sourceDurationSeconds() == Approx(FILE_DURATION));
}

TEST_CASE("late source metadata does not overwrite extended clip placement",
          "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto clip = makeSessionAutoTempoClip();
    magda::test::audioEvent(clip).interpBpm = 0.0;
    magda::test::audioEvent(clip).interpTotalBeats = 0.0;
    magda::test::setSourceDuration(clip, 0.0);
    clip.setPlacementBeats(0.0, 356.0);  // 89 bars at 4/4
    magda::test::audioEvent(clip).setLoopLengthBeats(8.0);
    magda::test::audioEvent(clip).setLoopLengthSeconds(8.0 * 60.0 / 172.0);

    magda::test::audioEvent(clip).seedInterpretation(8.0, 172.0, Provenance::FileMetadata);

    REQUIRE(clip.placement.lengthBeats == Approx(356.0));
    REQUIRE(clip.lengthBeats == Approx(356.0));
    REQUIRE(magda::test::audioEvent(clip).loopLengthBeats() == Approx(8.0));
    REQUIRE(magda::test::audioEvent(clip).interpBpm == Approx(172.0));
    REQUIRE(magda::test::audioEvent(clip).interpTotalBeats == Approx(8.0));
}

TEST_CASE("resizeClipBeats extends looped beat-mode clip placement only",
          "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    magda::test::audioEvent(seed).interpBpm = 172.0;
    magda::test::audioEvent(seed).interpTotalBeats = 8.0;
    magda::test::setSourceDuration(seed, 8.0 * 60.0 / 172.0);
    seed.setPlacementBeats(0.0, 8.0);
    magda::test::audioEvent(seed).setLoopLengthBeats(8.0);
    magda::test::audioEvent(seed).setLoopLengthSeconds(8.0 * 60.0 / 172.0);
    ClipManager::getInstance().restoreClip(seed);

    ClipManager::getInstance().resizeClipBeats(seed.id, 356.0, false, PROJECT_BPM);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c != nullptr);
    REQUIRE(c->placement.lengthBeats == Approx(356.0));
    REQUIRE(c->lengthBeats == Approx(356.0));
    REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(8.0));
    REQUIRE(primaryEventOf(c)->interpBpm == Approx(172.0));
    REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(8.0));
    REQUIRE(primaryEventOf(c)->sourceDurationSeconds() == Approx(8.0 * 60.0 / 172.0));
}

TEST_CASE("Interpretation operations - all derived fields agree after edit",
          "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);

    // Combine a BPM correction with a beat-length stretch and a loop resize —
    // the inspector and waveform display read loopLength and loopLengthBeats.
    // They must be consistent after these calls.
    ClipManager::getInstance().setSourceTempo(seed.id, 100.0);
    ClipManager::getInstance().setLengthBeats(seed.id, 6.0, PROJECT_BPM);
    const auto* primed = primaryEventOf(ClipManager::getInstance().getClip(seed.id));
    ClipManager::getInstance().setLoopLength(seed.id, 6.0 * 60.0 / primed->interpBpm);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    // Source-domain pair: loopLength must equal loopLengthBeats * 60 / source interpretation BPM.
    REQUIRE(primaryEventOf(c)->loopLengthSeconds() ==
            Approx(primaryEventOf(c)->loopLengthBeats() * 60.0 / primaryEventOf(c)->interpBpm));
    // speedRatio is forced to 1.0.
    REQUIRE(primaryEventOf(c)->speedRatio == Approx(1.0));
}

TEST_CASE("beat-mode phase edits do not mutate loop length", "[clip][bpm][phase]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    seed.loopEnabled = true;
    magda::test::audioEvent(seed).setLoopStartSeconds(0.0);
    magda::test::audioEvent(seed).setLoopStartBeats(0.0);
    magda::test::audioEvent(seed).setAnchorSeconds(0.0);
    magda::test::audioEvent(seed).setAnchorBeats(0.0);
    magda::test::audioEvent(seed).setLoopLengthBeats(4.0);
    magda::test::audioEvent(seed).setLoopLengthSeconds(FILE_DURATION);
    ClipManager::getInstance().restoreClip(seed);

    const double phaseBeats = 1.0;
    const double phaseSeconds = phaseBeats * 60.0 / DETECTED_BPM;
    ClipManager::getInstance().setLoopPhase(seed.id, phaseSeconds);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c != nullptr);
    REQUIRE(primaryEventOf(c)->anchorSeconds() == Approx(phaseSeconds));
    REQUIRE(primaryEventOf(c)->anchorBeats() == Approx(phaseBeats));
    REQUIRE(primaryEventOf(c)->loopStartSeconds() == Approx(0.0));
    REQUIRE(primaryEventOf(c)->loopStartBeats() == Approx(0.0));
    REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(FILE_DURATION));
    REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(4.0));
}

TEST_CASE("setLengthBeats - no-op for non-autoTempo clips", "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    magda::test::audioEvent(seed).autoTempo = false;
    seed.setPlacementBeats(0.0, 2.0);
    ClipManager::getInstance().restoreClip(seed);

    ClipManager::getInstance().setLengthBeats(seed.id, 8.0, PROJECT_BPM);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    // Update was rejected — non-autoTempo clips don't go through this path.
    REQUIRE(c->placement.lengthBeats == Approx(2.0));
    REQUIRE(c->lengthBeats == Approx(2.0));
}

TEST_CASE("setLengthBeats - source interpretation BPM unknown leaves source-seconds intact",
          "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    magda::test::audioEvent(seed).interpBpm = 0.0;         // detection has not yet completed
    magda::test::audioEvent(seed).interpTotalBeats = 0.0;  // ditto
    magda::test::audioEvent(seed).setLoopLengthSeconds(0.0);
    magda::test::audioEvent(seed).setLoopStartSeconds(0.0);
    ClipManager::getInstance().restoreClip(seed);

    // user resizes before detection lands
    ClipManager::getInstance().setLengthBeats(seed.id, 8.0, PROJECT_BPM);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c->lengthBeats == Approx(8.0));
    REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(4.0));  // 8 beats at 120 BPM
    // loopLength stays 0 — we only touch source-domain seconds when source interpretation BPM
    // is known. ClipDisplayInfo and TE have fallback paths for the pre-detection
    // window.
    REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(0.0));
}

TEST_CASE("The BEAT toggle asks for a detection and takes it",
          "[clip][bpm][auto-tempo][issue-1157]") {
    ClipManager::getInstance().shutdown();
    AudioThumbnailManager::getInstance().clearCache();

    constexpr double detectedBPM = 135.0;
    constexpr double sourceDuration = 6.0;
    constexpr double expectedSourceBeats = sourceDuration * detectedBPM / 60.0;
    const juce::String path = "/tmp/cached-detection-defaulted-source.wav";

    ClipInfo seed;
    seed.id = 77;
    seed.trackId = 1;
    seed.setAudioContent();
    seed.view = ClipView::Arrangement;
    magda::test::giveAudioEvent(seed, path);
    seed.loopEnabled = false;
    magda::test::audioEvent(seed).autoTempo = false;
    magda::test::audioEvent(seed).speedRatio = 1.0;
    magda::test::audioEvent(seed).setLoopStartSeconds(0.0);
    magda::test::audioEvent(seed).setLoopLengthSeconds(sourceDuration);
    magda::test::setSourceDuration(seed, sourceDuration);
    magda::test::audioEvent(seed).interpBpm = 0.0;  // no tempo yet
    magda::test::audioEvent(seed).interpTotalBeats = 0.0;
    seed.setPlacementBeats(0.0, sourceDuration * PROJECT_BPM / 60.0);

    ClipManager::getInstance().restoreClip(seed);
    AudioThumbnailManager::getInstance().cacheBPM(path, detectedBPM);

    // What the BEAT button does: ask, then toggle. A cached answer lands at once.
    ClipManager::getInstance().detectMissingTempo({seed.id}, PROJECT_BPM, nullptr);
    ClipManager::getInstance().setAutoTempo(seed.id, true, PROJECT_BPM);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c != nullptr);
    REQUIRE(primaryEventOf(c)->autoTempo);
    REQUIRE(primaryEventOf(c)->interpBpm == Approx(detectedBPM));
    REQUIRE(primaryEventOf(c)->interpTotalBeats == Approx(expectedSourceBeats));
    REQUIRE(c->lengthBeats == Approx(expectedSourceBeats));
    REQUIRE(c->placement.lengthBeats == Approx(expectedSourceBeats));
    REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(expectedSourceBeats * 60.0 / PROJECT_BPM));

    AudioThumbnailManager::getInstance().clearCache();
}

TEST_CASE("A session drop takes the cached detection at once", "[clip][bpm][session][issue-1157]") {
    ClipManager::getInstance().shutdown();
    AudioThumbnailManager::getInstance().clearCache();

    constexpr double cachedDetectorBPM = 99.0;
    constexpr double sourceDuration = 5.58141;
    auto path = juce::File::getCurrentWorkingDirectory().getChildFile(
        "magda-session-import-cached-bpm.wav");
    REQUIRE(path.replaceWithText("placeholder"));

    AudioThumbnailManager::getInstance().cacheBPM(path.getFullPathName(), cachedDetectorBPM);
    // A placeholder file has no thumbnail, so the pool supplies the length.
    SourcePool::getInstance().seedFactsForTesting(path.getFullPathName(), sourceDuration, 44100.0);

    ClipId clipId = ClipManager::getInstance().createAudioClipBeats(
        1, 0.0, sourceDuration * PROJECT_BPM / 60.0, path.getFullPathName(), ClipView::Session);

    const auto* c = ClipManager::getInstance().getClip(clipId);
    REQUIRE(c != nullptr);
    REQUIRE(c->view == ClipView::Session);

    // The slot assumes the project tempo and asks for the real one; the cache
    // answers at once (#3060).
    REQUIRE(primaryEventOf(c)->autoTempo);
    REQUIRE(c->loopEnabled);
    REQUIRE(primaryEventOf(c)->interpBpm == Approx(cachedDetectorBPM));
    REQUIRE(primaryEventOf(c)->interpTotalBeats ==
            Approx(sourceDuration * cachedDetectorBPM / 60.0));
    REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(sourceDuration));
    REQUIRE(primaryEventOf(c)->loopLengthBeats() ==
            Approx(sourceDuration * cachedDetectorBPM / 60.0));

    AudioThumbnailManager::getInstance().clearCache();
    SourcePool::getInstance().clearSeededFactsForTesting();
    path.deleteFile();
}

TEST_CASE("audio clip creation accepts beat placement without seconds round-trip",
          "[clip][bpm][beats][audio]") {
    ClipManager::getInstance().shutdown();

    constexpr double projectBpm = 96.0;
    constexpr double startBeats = 8.0;
    constexpr double lengthBeats = 4.0;

    ClipId clipId = ClipManager::getInstance().createAudioClipBeats(
        1, startBeats, lengthBeats, "beat-placed.wav", ClipView::Arrangement);

    const auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Approx(startBeats));
    REQUIRE(clip->placement.lengthBeats == Approx(lengthBeats));
    REQUIRE(clip->startBeats == Approx(startBeats));
    REQUIRE(clip->lengthBeats == Approx(lengthBeats));
    REQUIRE(clip->getTimelineStart(projectBpm) == Approx(startBeats * 60.0 / projectBpm));
    REQUIRE(clip->getTimelineLength(projectBpm) == Approx(lengthBeats * 60.0 / projectBpm));
    // Nothing chose a range: the region is the whole source and resolves to
    // the clip's own extent.
    REQUIRE(primaryEventOf(clip)->loopExtent == RegionExtent::WholeSource);
    REQUIRE(primaryEventOf(clip)->sourceLengthSeconds(clip->getTimelineLength(projectBpm)) ==
            Approx(lengthBeats * 60.0 / projectBpm));
}

TEST_CASE("audio clip manager operations accept beat placement", "[clip][bpm][beats][audio]") {
    ClipManager::getInstance().shutdown();

    constexpr double projectBpm = 96.0;
    auto& clipManager = ClipManager::getInstance();
    ClipId clipId =
        clipManager.createAudioClipBeats(1, 8.0, 4.0, "beat-ops.wav", ClipView::Arrangement);

    clipManager.moveClipBeats(clipId, 16.0, projectBpm);
    auto* clip = clipManager.getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Approx(16.0));
    REQUIRE(clip->getTimelineStart(projectBpm) == Approx(16.0 * 60.0 / projectBpm));

    clipManager.resizeClipBeats(clipId, 6.0, false, projectBpm);
    REQUIRE(clip->placement.lengthBeats == Approx(6.0));
    REQUIRE(clip->getTimelineLength(projectBpm) == Approx(6.0 * 60.0 / projectBpm));

    ClipId duplicateId = clipManager.duplicateClipAtBeats(clipId, 32.0, 1, projectBpm);
    const auto* duplicate = clipManager.getClip(duplicateId);
    REQUIRE(duplicate != nullptr);
    REQUIRE(duplicate->placement.startBeat == Approx(32.0));
    REQUIRE(duplicate->placement.lengthBeats == Approx(6.0));

    ClipId rightId = clipManager.splitClipAtBeat(clipId, 18.0, projectBpm);
    const auto* left = clipManager.getClip(clipId);
    const auto* right = clipManager.getClip(rightId);
    REQUIRE(left != nullptr);
    REQUIRE(right != nullptr);
    REQUIRE(left->placement.startBeat == Approx(16.0));
    REQUIRE(left->placement.lengthBeats == Approx(2.0));
    REQUIRE(right->placement.startBeat == Approx(18.0));
    REQUIRE(right->placement.lengthBeats == Approx(4.0));
}

TEST_CASE("A split beat-mode clip's halves read the source at its own tempo",
          "[clip][bpm][beats][audio][split]") {
    ClipManager::getInstance().shutdown();

    constexpr double projectBpm = 96.0;
    constexpr double sourceBpm = 120.0;
    auto& clipManager = ClipManager::getInstance();
    ClipId clipId =
        clipManager.createAudioClipBeats(1, 0.0, 8.0, "beat-split.wav", ClipView::Arrangement);
    auto* event = clipManager.getClip(clipId)->primaryEvent();
    REQUIRE(event != nullptr);
    event->autoTempo = true;
    event->interpBpm = sourceBpm;

    SECTION("unwarped") {}
    SECTION("warped") {
        event->warpEnabled = true;
        event->warpMarkers = {{0.0, 0.0}, {1.0, 1.4}, {3.0, 2.6}, {8.0, 8.0}};
    }
    const auto warping = event->warpEnabled;

    const ClipId rightId = clipManager.splitClipAtBeat(clipId, 3.0, projectBpm);
    const auto* left = primaryEventOf(clipManager.getClip(clipId));
    const auto* right = primaryEventOf(clipManager.getClip(rightId));
    REQUIRE(left != nullptr);
    REQUIRE(right != nullptr);

    // Three beats of a 120 BPM source are 1.5 warp seconds, whatever the project tempo.
    const double splitSource = warping ? left->unwarpedSourceSeconds(1.5) : 1.5;
    const double endSource = warping ? left->unwarpedSourceSeconds(4.0) : 4.0;
    CHECK(left->loopLengthSeconds() == Approx(splitSource).margin(1e-4));
    CHECK(right->anchorSeconds() == Approx(splitSource).margin(1e-4));
    CHECK(right->loopLengthSeconds() == Approx(endSource - splitSource).margin(1e-4));
}

// ============================================================================
// BPM-change invariants — the core regression suite for issue #1157.
//
// Project BPM and source BPM live in different domains:
//   - project BPM change → lengthBeats unchanged, timeline seconds follow.
//   - source interpretation BPM correction → the clip refits around the same
//     audio (#2791); source-region seconds stay fixed.
// ============================================================================

TEST_CASE("Project-BPM change preserves autoTempo lengthBeats", "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);

    ClipManager::getInstance().setLengthBeats(seed.id, 24.0, PROJECT_BPM);
    ClipManager::getInstance().setLoopLength(seed.id, 4.0 * 60.0 / DETECTED_BPM);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c->lengthBeats == Approx(24.0));
    REQUIRE(c->getTimelineLength(240.0) == Approx(6.0));
    REQUIRE(c->getTimelineLength(60.0) == Approx(24.0));
    REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(12.0));
}

TEST_CASE("source interpretation BPM correction refits the clip around the same audio",
          "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    // The loop's own interpretation implies an 8-second source region,
    // independent of the 2s FILE_DURATION most fixtures use.
    magda::test::setSourceDuration(seed, 8.0);
    ClipManager::getInstance().restoreClip(seed);

    // Initial state: clip is 24 timeline beats long, file interpreted at 120 BPM,
    // loop covers an 8-second source region. Its beat readout is 16 beats at 120 BPM.
    ClipManager::getInstance().setSourceTempo(seed.id, 120.0);
    ClipManager::getInstance().setLengthBeats(seed.id, 24.0, PROJECT_BPM);
    ClipManager::getInstance().setLoopLength(seed.id, 8.0);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(12.0));  // 24 × 60 / 120

    SECTION("Doubling source interpretation BPM: clip and loop beats double") {
        ClipManager::getInstance().setSourceTempo(seed.id, 240.0);

        c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c->placement.startBeat == Approx(0.0));
        REQUIRE(c->lengthBeats == Approx(48.0));
        REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(24.0));
        REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(8.0));
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(32.0));  // 8s × 240/60
    }

    SECTION("Halving source interpretation BPM: clip and loop beats halve") {
        ClipManager::getInstance().setSourceTempo(seed.id, 60.0);

        c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c->placement.startBeat == Approx(0.0));
        REQUIRE(c->lengthBeats == Approx(12.0));
        REQUIRE(c->getTimelineLength(PROJECT_BPM) == Approx(6.0));
        REQUIRE(primaryEventOf(c)->loopLengthSeconds() == Approx(8.0));
        REQUIRE(primaryEventOf(c)->loopLengthBeats() == Approx(8.0));  // 8s × 60/60
    }
}

TEST_CASE("Beats-only edits never drift through float round-trips", "[clip][bpm][issue-1157]") {
    ClipManager::getInstance().shutdown();

    auto seed = makeSessionAutoTempoClip();
    ClipManager::getInstance().restoreClip(seed);

    magda::TimelineController controller;
    controller.dispatch(magda::SetTempoEvent{120.0});

    // Stress: bounce the project BPM around and confirm lengthBeats is bit-stable.
    ClipManager::getInstance().setLengthBeats(seed.id, 24.0, 120.0);

    const auto* c = ClipManager::getInstance().getClip(seed.id);
    const double originalBeats = c->lengthBeats;

    for (double bpm : {88.0, 99.0, 137.5, 60.0, 240.0, 120.0}) {
        controller.dispatch(magda::SetTempoEvent{bpm});
        c = ClipManager::getInstance().getClip(seed.id);
        REQUIRE(c->lengthBeats == originalBeats);  // exact equality
        REQUIRE(c->getTimelineLength(bpm) == Approx(originalBeats * 60.0 / bpm));
    }
    ClipManager::getInstance().shutdown();
}
