// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "../MidiClipTestAccess.hpp"
#include "AudioClipTestHelpers.hpp"
#include "magda/daw/core/ClipInfo.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/TrackManager.hpp"

using namespace magda;

/**
 * Tests for session clip playback scheduling and loop behavior.
 *
 * These test the pure logic used by SessionClipScheduler and
 * WaveformGridComponent without requiring the audio engine or JUCE UI.
 */

// =============================================================================
// Playhead position calculation (mirrors SessionClipScheduler logic)
// =============================================================================

namespace {

/**
 * Replicates the playhead position calculation from
 * SessionClipScheduler::getSessionPlayheadPosition().
 *
 * The real implementation reads transport position from the engine; here we
 * accept elapsed time directly so we can test the math in isolation.
 */
double computeSessionPlayhead(double elapsed, double loopLength, double clipLength, bool looping) {
    if (clipLength <= 0.0)
        return -1.0;
    if (elapsed < 0.0)
        elapsed = 0.0;

    if (looping && loopLength > 0.0) {
        return std::fmod(elapsed, loopLength);
    }

    return std::min(elapsed, clipLength);
}

/**
 * Replicates the effective-boundary logic from
 * WaveformGridComponent::paintWaveform() for determining which region
 * of the waveform should be dimmed.
 */
double computeEffectiveLength(double clipLength, double loopEndSeconds) {
    if (loopEndSeconds > 0.0)
        return std::min(clipLength, loopEndSeconds);
    return clipLength;
}

}  // namespace

// =============================================================================
// Playhead: looping behavior
// =============================================================================

TEST_CASE("Session playhead wraps at loop boundary when looping", "[session][playhead][loop]") {
    double loopLength = 2.0;  // 2 seconds (e.g. 4 beats at 120 BPM)
    double clipLength = 8.0;  // full clip is 8 seconds
    bool looping = true;

    SECTION("Playhead at zero") {
        REQUIRE(computeSessionPlayhead(0.0, loopLength, clipLength, looping) == Catch::Approx(0.0));
    }

    SECTION("Playhead before loop end") {
        REQUIRE(computeSessionPlayhead(1.5, loopLength, clipLength, looping) == Catch::Approx(1.5));
    }

    SECTION("Playhead wraps at loop boundary") {
        REQUIRE(computeSessionPlayhead(2.0, loopLength, clipLength, looping) == Catch::Approx(0.0));
    }

    SECTION("Playhead wraps multiple times") {
        REQUIRE(computeSessionPlayhead(5.0, loopLength, clipLength, looping) == Catch::Approx(1.0));
        REQUIRE(computeSessionPlayhead(6.0, loopLength, clipLength, looping) == Catch::Approx(0.0));
        REQUIRE(computeSessionPlayhead(7.3, loopLength, clipLength, looping) == Catch::Approx(1.3));
    }

    SECTION("Playhead wraps at loop length, not clip length") {
        // This is the key distinction — fmod uses loopLength, not clipLength
        double pos = computeSessionPlayhead(3.0, loopLength, clipLength, looping);
        REQUIRE(pos == Catch::Approx(1.0));
        REQUIRE(pos < loopLength);
    }
}

// =============================================================================
// Playhead: non-looping behavior (the bug fix)
// =============================================================================

TEST_CASE("Session playhead runs to clip end when loop is off",
          "[session][playhead][no-loop][regression]") {
    /**
     * REGRESSION TEST
     *
     * Bug: playhead kept wrapping even with loop disabled because
     * launchClipLength_ was set from loopLength instead of
     * the full clip duration, and fmod was used unconditionally.
     *
     * Fix: separated loopLength from clipLength; when not looping the
     * playhead clamps at the full clip duration.
     */

    double loopLength = 2.0;  // loop boundary (unused when not looping)
    double clipLength = 8.0;  // full clip duration
    bool looping = false;

    SECTION("Playhead advances normally") {
        REQUIRE(computeSessionPlayhead(0.0, loopLength, clipLength, looping) == Catch::Approx(0.0));
        REQUIRE(computeSessionPlayhead(3.0, loopLength, clipLength, looping) == Catch::Approx(3.0));
        REQUIRE(computeSessionPlayhead(7.9, loopLength, clipLength, looping) == Catch::Approx(7.9));
    }

    SECTION("Playhead does NOT wrap at loop boundary") {
        // Before the fix this would return fmod(3.0, 2.0) = 1.0
        double pos = computeSessionPlayhead(3.0, loopLength, clipLength, looping);
        REQUIRE(pos == Catch::Approx(3.0));
        REQUIRE(pos > loopLength);
    }

    SECTION("Playhead clamps at clip end") {
        REQUIRE(computeSessionPlayhead(8.0, loopLength, clipLength, looping) == Catch::Approx(8.0));
        REQUIRE(computeSessionPlayhead(10.0, loopLength, clipLength, looping) ==
                Catch::Approx(8.0));
        REQUIRE(computeSessionPlayhead(100.0, loopLength, clipLength, looping) ==
                Catch::Approx(8.0));
    }

    SECTION("Playhead reaches full clip duration, not loop length") {
        double pos = computeSessionPlayhead(5.0, loopLength, clipLength, looping);
        REQUIRE(pos == Catch::Approx(5.0));
        // Must exceed the loop length — the old bug would clamp/wrap at 2.0
        REQUIRE(pos > loopLength);
    }
}

TEST_CASE("Session playhead returns -1 when no clip is active", "[session][playhead]") {
    REQUIRE(computeSessionPlayhead(5.0, 2.0, 0.0, true) == Catch::Approx(-1.0));
    REQUIRE(computeSessionPlayhead(5.0, 2.0, -1.0, false) == Catch::Approx(-1.0));
}

TEST_CASE("Session playhead treats negative elapsed as zero", "[session][playhead]") {
    REQUIRE(computeSessionPlayhead(-1.0, 2.0, 8.0, true) == Catch::Approx(0.0));
    REQUIRE(computeSessionPlayhead(-5.0, 2.0, 8.0, false) == Catch::Approx(0.0));
}

// =============================================================================
// Waveform loop boundary dimming
// =============================================================================

TEST_CASE("Waveform effective length uses loop boundary when looping",
          "[waveform][loop][dimming]") {
    double clipLength = 8.0;

    SECTION("No loop — effective length is full clip") {
        REQUIRE(computeEffectiveLength(clipLength, 0.0) == Catch::Approx(8.0));
    }

    SECTION("Loop shorter than clip — effective length is loop end") {
        REQUIRE(computeEffectiveLength(clipLength, 2.0) == Catch::Approx(2.0));
    }

    SECTION("Loop equal to clip — effective length is clip length") {
        REQUIRE(computeEffectiveLength(clipLength, 8.0) == Catch::Approx(8.0));
    }

    SECTION("Loop longer than clip — clamped to clip length") {
        REQUIRE(computeEffectiveLength(clipLength, 12.0) == Catch::Approx(8.0));
    }
}

// =============================================================================
// ClipManager: loop property persistence
// =============================================================================

TEST_CASE("ClipManager persists loop enabled and loop length", "[session][clip][loop][property]") {
    ClipManager::getInstance().shutdown();

    ClipId clipId = ClipManager::getInstance().createAudioClipBeats(1, 0.0, 16.0, "test.wav");
    REQUIRE(clipId != INVALID_CLIP_ID);

    const auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);

    SECTION("Default loop state") {
        REQUIRE(clip->loopEnabled == false);
        // The whole source, which resolves to the clip's own extent.
        REQUIRE(primaryEventOf(clip)->loopExtent == RegionExtent::WholeSource);
        REQUIRE(primaryEventOf(clip)->sourceLengthSeconds(8.0) == Catch::Approx(8.0));
    }

    SECTION("Enable loop") {
        ClipManager::getInstance().setClipLoopEnabled(clipId, true);
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip->loopEnabled == true);
    }

    SECTION("Set loop length") {
        ClipManager::getInstance().setLoopLength(clipId, 8.0);
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(primaryEventOf(clip)->loopLengthSeconds() == Catch::Approx(8.0));
    }

    SECTION("Disable loop") {
        ClipManager::getInstance().setClipLoopEnabled(clipId, true);
        ClipManager::getInstance().setClipLoopEnabled(clipId, false);
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip->loopEnabled == false);
    }
}

TEST_CASE("ClipManager notifies listeners on loop property change",
          "[session][clip][loop][notify]") {
    ClipManager::getInstance().shutdown();

    class TestListener : public ClipManagerListener {
      public:
        void clipsChanged() override {
            clipsChangedCount++;
        }
        void clipPropertyChanged(ClipId id) override {
            propertyChangedCount++;
            lastChangedClipId = id;
        }
        void clipSelectionChanged(ClipId) override {}

        int clipsChangedCount = 0;
        int propertyChangedCount = 0;
        ClipId lastChangedClipId = INVALID_CLIP_ID;
    };

    TestListener listener;
    ClipManager::getInstance().addListener(&listener);

    ClipId clipId = ClipManager::getInstance().createAudioClipBeats(1, 0.0, 16.0, "test.wav");
    REQUIRE(clipId != INVALID_CLIP_ID);

    SECTION("setClipLoopEnabled notifies") {
        listener.propertyChangedCount = 0;
        ClipManager::getInstance().setClipLoopEnabled(clipId, true);
        REQUIRE(listener.propertyChangedCount >= 1);
        REQUIRE(listener.lastChangedClipId == clipId);
    }

    SECTION("setLoopLength notifies") {
        listener.propertyChangedCount = 0;
        ClipManager::getInstance().setLoopLength(clipId, 2.0);
        REQUIRE(listener.propertyChangedCount >= 1);
        REQUIRE(listener.lastChangedClipId == clipId);
    }

    ClipManager::getInstance().removeListener(&listener);
}

// =============================================================================
// Session clip state management
// =============================================================================

TEST_CASE("Session clip trigger/stop state transitions", "[session][clip][state]") {
    ClipManager::getInstance().shutdown();

    ClipId clipId = ClipManager::getInstance().createAudioClipBeats(1, 0.0, 8.0, "test.wav");
    REQUIRE(clipId != INVALID_CLIP_ID);

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);

    // Make it a session clip
    clip->view = ClipView::Session;
    clip->sceneIndex = 0;

    SECTION("triggerClip emits request without crash") {
        // Play state is now owned by SessionClipScheduler, not ClipInfo.
        // Without a scheduler, triggerClip just emits clipPlaybackRequested.
        ClipManager::getInstance().triggerClip(clipId);
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);
    }

    SECTION("stopClip emits request without crash") {
        ClipManager::getInstance().triggerClip(clipId);
        ClipManager::getInstance().stopClip(clipId);
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);
    }

    SECTION("stopAllClips emits requests without crash") {
        ClipManager::getInstance().triggerClip(clipId);
        ClipManager::getInstance().stopAllClips();
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);
    }
}

// =============================================================================
// MIDI clip creation and management
// =============================================================================

TEST_CASE("CreateMidiClip — create via ClipManager and verify type", "[session][midi][create]") {
    ClipManager::getInstance().shutdown();

    ClipId clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 4.0, ClipView::Session);
    REQUIRE(clipId != INVALID_CLIP_ID);

    const auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->isMidi());
    REQUIRE(clip->view == ClipView::Session);
    REQUIRE(clip->trackId == 1);
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(4.0));
    REQUIRE(clip->midiNotes.empty());
}

TEST_CASE("AddMidiNotes — add notes and verify storage", "[session][midi][notes]") {
    ClipManager::getInstance().shutdown();

    ClipId clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    REQUIRE(clipId != INVALID_CLIP_ID);

    // Add notes
    MidiNote note1{60, 100, 0.0, 1.0};  // C4, beat 0, 1 beat
    MidiNote note2{64, 80, 1.0, 0.5};   // E4, beat 1, half beat
    MidiNote note3{67, 110, 2.0, 2.0};  // G4, beat 2, 2 beats

    ClipManager::getInstance().addMidiNote(clipId, note1);
    ClipManager::getInstance().addMidiNote(clipId, note2);
    ClipManager::getInstance().addMidiNote(clipId, note3);

    const auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->midiNotes.size() == 3);

    REQUIRE(clip->midiNotes[0].noteNumber == 60);
    REQUIRE(clip->midiNotes[0].velocity == 100);
    REQUIRE(clip->midiNotes[0].startBeat == Catch::Approx(0.0));
    REQUIRE(clip->midiNotes[0].lengthBeats == Catch::Approx(1.0));

    REQUIRE(clip->midiNotes[1].noteNumber == 64);
    REQUIRE(clip->midiNotes[1].velocity == 80);
    REQUIRE(clip->midiNotes[1].startBeat == Catch::Approx(1.0));
    REQUIRE(clip->midiNotes[1].lengthBeats == Catch::Approx(0.5));

    REQUIRE(clip->midiNotes[2].noteNumber == 67);
    REQUIRE(clip->midiNotes[2].velocity == 110);
    REQUIRE(clip->midiNotes[2].startBeat == Catch::Approx(2.0));
    REQUIRE(clip->midiNotes[2].lengthBeats == Catch::Approx(2.0));
}

TEST_CASE("SyncMidiClipToSlot — verify ClipManager state for MIDI session clip",
          "[session][midi][sync]") {
    // Note: Full engine sync requires a running engine. This test verifies the
    // ClipManager side: creating a MIDI clip and assigning it to a session slot.
    ClipManager::getInstance().shutdown();

    ClipId clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    REQUIRE(clipId != INVALID_CLIP_ID);

    // Add some notes
    ClipManager::getInstance().addMidiNote(clipId, {60, 100, 0.0, 1.0});
    ClipManager::getInstance().addMidiNote(clipId, {64, 80, 1.0, 1.0});

    // Assign to scene slot
    ClipManager::getInstance().setClipSceneIndex(clipId, 0);

    const auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->sceneIndex == 0);
    REQUIRE(clip->isMidi());
    REQUIRE(clip->midiNotes.size() == 2);

    // Verify the clip is retrievable by slot
    ClipId slotClipId = ClipManager::getInstance().getClipInSlot(1, 0);
    REQUIRE(slotClipId == clipId);
}

TEST_CASE("LaunchMidiClip — verify launch/stop cycle via ClipManager state",
          "[session][midi][launch]") {
    // Note: Actual audio playback requires the engine. This test verifies the
    // ClipManager state transitions for MIDI clips match audio clips.
    ClipManager::getInstance().shutdown();

    ClipId clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    REQUIRE(clipId != INVALID_CLIP_ID);
    ClipManager::getInstance().setClipSceneIndex(clipId, 0);

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    clip->view = ClipView::Session;

    SECTION("triggerClip emits request without crash (MIDI)") {
        // Play state is now owned by SessionClipScheduler, not ClipInfo.
        ClipManager::getInstance().triggerClip(clipId);
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);
    }

    SECTION("stopClip emits request without crash (MIDI)") {
        ClipManager::getInstance().triggerClip(clipId);
        ClipManager::getInstance().stopClip(clipId);
        clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);
    }
}

TEST_CASE("StopMidiClipSendsAllNotesOff — verify MIDI clip type is detectable for all-notes-off",
          "[session][midi][allnotesoff]") {
    // Note: Actual MIDI message sending requires the running engine.
    // This test verifies the clip type detection that gates the all-notes-off logic.
    ClipManager::getInstance().shutdown();

    ClipId midiClipId =
        ClipManager::getInstance().createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    ClipId audioClipId =
        ClipManager::getInstance().createAudioClipBeats(1, 0.0, 8.0, "test.wav", ClipView::Session);

    const auto* midiClip = ClipManager::getInstance().getClip(midiClipId);
    const auto* audioClip = ClipManager::getInstance().getClip(audioClipId);

    REQUIRE(midiClip != nullptr);
    REQUIRE(audioClip != nullptr);

    // Only MIDI clips should trigger all-notes-off
    REQUIRE(midiClip->isMidi());
    REQUIRE(audioClip->isAudio());

    // Verify the type check used in AudioBridge::stopSessionClip
    REQUIRE((midiClip->isMidi()) == true);
    REQUIRE((audioClip->isMidi()) == false);
}

TEST_CASE("MidiClipSlotAppearance — clip slot shows as occupied after MIDI clip creation",
          "[session][midi][appearance]") {
    ClipManager::getInstance().shutdown();

    TrackId trackId = 1;
    int sceneIndex = 0;

    // No clip in slot initially
    REQUIRE(ClipManager::getInstance().getClipInSlot(trackId, sceneIndex) == INVALID_CLIP_ID);

    // Create MIDI clip and assign to slot
    ClipId clipId =
        ClipManager::getInstance().createMidiClipBeats(trackId, 0.0, 8.0, ClipView::Session);
    REQUIRE(clipId != INVALID_CLIP_ID);
    ClipManager::getInstance().setClipSceneIndex(clipId, sceneIndex);

    // Slot should now be occupied
    ClipId slotClipId = ClipManager::getInstance().getClipInSlot(trackId, sceneIndex);
    REQUIRE(slotClipId == clipId);

    // Clip should be identifiable as MIDI
    const auto* clip = ClipManager::getInstance().getClip(slotClipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->isMidi());
}

TEST_CASE("getClipInSlot stays correct across mutation paths",
          "[session][slot][index][regression]") {
    // The slot-index cache must stay in sync with clips_ on every mutation
    // path (create / setSceneIndex / moveClipToTrack / delete / clearAll).
    // Pre-index, getClipInSlot scanned every clip — the failure mode here was
    // performance, not correctness. With the cache, a missing hook would
    // return a stale or empty result.
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();

    SECTION("Empty index returns INVALID_CLIP_ID") {
        REQUIRE(cm.getClipInSlot(1, 0) == INVALID_CLIP_ID);
        REQUIRE(cm.getClipInSlot(99, 99) == INVALID_CLIP_ID);
    }

    SECTION("Negative sceneIndex never resolves") {
        ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        REQUIRE(cm.getClipInSlot(1, -1) == INVALID_CLIP_ID);
        cm.deleteClip(id);
    }

    SECTION("createMidiClipBeats+setClipSceneIndex registers in slot") {
        ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(id, 2);
        REQUIRE(cm.getClipInSlot(1, 2) == id);
        REQUIRE(cm.getClipInSlot(1, 0) == INVALID_CLIP_ID);
    }

    SECTION("Arrangement clips are NOT registered in session slot index") {
        ClipId id = cm.createAudioClipBeats(1, 0.0, 8.0, "x.wav", ClipView::Arrangement);
        REQUIRE(id != INVALID_CLIP_ID);
        REQUIRE(cm.getClipInSlot(1, 0) == INVALID_CLIP_ID);
    }

    SECTION("setClipSceneIndex moves the clip between slots") {
        ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(id, 1);
        REQUIRE(cm.getClipInSlot(1, 1) == id);

        cm.setClipSceneIndex(id, 5);
        REQUIRE(cm.getClipInSlot(1, 1) == INVALID_CLIP_ID);
        REQUIRE(cm.getClipInSlot(1, 5) == id);
    }

    SECTION("moveClipToTrack moves the clip between tracks") {
        ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(id, 3);
        REQUIRE(cm.getClipInSlot(1, 3) == id);

        cm.moveClipToTrack(id, 7);
        REQUIRE(cm.getClipInSlot(1, 3) == INVALID_CLIP_ID);
        REQUIRE(cm.getClipInSlot(7, 3) == id);
    }

    SECTION("deleteClip clears the slot") {
        ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(id, 0);
        REQUIRE(cm.getClipInSlot(1, 0) == id);

        cm.deleteClip(id);
        REQUIRE(cm.getClipInSlot(1, 0) == INVALID_CLIP_ID);
    }

    SECTION("clearAllClips empties the slot index") {
        ClipId a = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(a, 0);
        ClipId b = cm.createMidiClipBeats(2, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(b, 1);

        cm.clearAllClips();
        REQUIRE(cm.getClipInSlot(1, 0) == INVALID_CLIP_ID);
        REQUIRE(cm.getClipInSlot(2, 1) == INVALID_CLIP_ID);
    }

    SECTION("restoreClip re-registers the slot (undo path)") {
        ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(id, 4);
        const auto* cached = cm.getClip(id);
        REQUIRE(cached != nullptr);
        ClipInfo snapshot = *cached;

        cm.deleteClip(id);
        REQUIRE(cm.getClipInSlot(1, 4) == INVALID_CLIP_ID);

        cm.restoreClip(snapshot);
        REQUIRE(cm.getClipInSlot(1, 4) == id);
    }

    SECTION("duplicateClip does not overwrite the source session slot") {
        ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
        cm.setClipSceneIndex(id, 0);

        ClipId duplicateId = cm.duplicateClip(id);
        REQUIRE(duplicateId != INVALID_CLIP_ID);
        REQUIRE(cm.getClipInSlot(1, 0) == id);

        cm.setClipSceneIndex(duplicateId, 2);
        REQUIRE(cm.getClipInSlot(1, 0) == id);
        REQUIRE(cm.getClipInSlot(1, 2) == duplicateId);
    }
}

TEST_CASE("Deleting a track removes its session clips from slots",
          "[session][slot][track-delete][regression]") {
    auto& tm = TrackManager::getInstance();
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    tm.clearAllTracks();

    TrackId deletedTrackId = tm.createTrack("Deleted");
    REQUIRE(deletedTrackId != INVALID_TRACK_ID);

    ClipId clipId = cm.createMidiClipBeats(deletedTrackId, 0.0, 8.0, ClipView::Session);
    REQUIRE(clipId != INVALID_CLIP_ID);
    cm.setClipSceneIndex(clipId, 0);
    REQUIRE(cm.getClipInSlot(deletedTrackId, 0) == clipId);

    tm.deleteTrack(deletedTrackId);

    REQUIRE(cm.getClip(clipId) == nullptr);
    REQUIRE(cm.getClipsOnTrack(deletedTrackId).empty());
    REQUIRE(cm.getClipInSlot(deletedTrackId, 0) == INVALID_CLIP_ID);

    TrackId newTrackId = tm.createTrack("New");
    REQUIRE(newTrackId != INVALID_TRACK_ID);
    REQUIRE(cm.getClipInSlot(newTrackId, 0) == INVALID_CLIP_ID);

    cm.clearAllClips();
    tm.clearAllTracks();
}

TEST_CASE("Session MIDI clip loop offset", "[session][midi][loop]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();

    constexpr double bpm = 120.0;
    TrackId trackId = 1;
    int sceneIndex = 0;

    // Create an 8-beat session MIDI clip (loop on by default)
    ClipId clipId = cm.createMidiClipBeats(trackId, 0.0, 8.0, ClipView::Session);
    REQUIRE(clipId != INVALID_CLIP_ID);
    cm.setClipSceneIndex(clipId, sceneIndex);

    const auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);

    SECTION("Session clips default to loop enabled with loop length matching clip length") {
        REQUIRE(clip->loopEnabled == true);
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(8.0));
    }

    SECTION("Loop offset defaults to zero") {
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(0.0));
    }

    SECTION("Setting loop offset updates clip state") {
        cm.setMidiLoopStartBeats(clipId, 2.0, bpm);
        clip = cm.getClip(clipId);
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(2.0));
    }

    SECTION("Loop region accounts for offset") {
        cm.setMidiLoopStartBeats(clipId, 2.0, bpm);
        cm.setMidiLoopLengthBeats(clipId, 4.0, bpm);
        clip = cm.getClip(clipId);

        double loopStart = clip->midiFold().loopStartBeats;
        double loopEnd = loopStart + clip->midiFold().loopLengthBeats;
        REQUIRE(loopStart == Catch::Approx(2.0));
        REQUIRE(loopEnd == Catch::Approx(6.0));
    }

    SECTION("Notes extending past loop end should be truncatable") {
        // Add a note that extends past the loop boundary
        cm.setMidiLoopStartBeats(clipId, 1.0, bpm);
        cm.setMidiLoopLengthBeats(clipId, 2.0, bpm);
        clip = cm.getClip(clipId);

        double loopEnd = clip->midiFold().loopStartBeats + clip->midiFold().loopLengthBeats;
        REQUIRE(loopEnd == Catch::Approx(3.0));

        // A note at beat 2.5 with length 1.0 would end at 3.5, past loop end
        double noteStart = 2.5;
        double noteLength = 1.0;
        double noteEnd = noteStart + noteLength;
        REQUIRE(noteEnd > loopEnd);

        // Truncated length should clamp to loop end
        double truncatedLength = std::max(0.001, loopEnd - noteStart);
        REQUIRE(truncatedLength == Catch::Approx(0.5));
    }
}

// =============================================================================
// =============================================================================
// Session clip: clip end / loop clamping logic
// Mirrors the clamping done in InspectorContent callbacks.
// =============================================================================

namespace {

constexpr double MIN_LOOP_LENGTH_BEATS = 0.25;

/**
 * Replicates InspectorContent End callback clamping for session clips.
 * Given a clip with loop state, applies a new clip end and clamps loop.
 */
void applyClipEnd(ClipManager& cm, ClipId clipId, double newClipEndBeats, double bpm) {
    cm.resizeClipBeats(clipId, newClipEndBeats, false, bpm);

    // Re-fetch clip after mutation
    const auto* clip = cm.getClip(clipId);
    double loopOffset = clip->midiFold().loopStartBeats;
    double loopLength = clip->midiFold().loopLengthBeats;

    // If loop offset is past new clip end, pull it back
    if (loopOffset >= newClipEndBeats) {
        loopOffset = std::max(0.0, newClipEndBeats - loopLength);
        if (loopOffset < 0.0)
            loopOffset = 0.0;
        cm.setMidiLoopStartBeats(clipId, loopOffset, bpm);
    }

    // If loop end exceeds clip end, shrink loop length
    double loopEnd = loopOffset + loopLength;
    if (loopEnd > newClipEndBeats) {
        double clampedLength = std::max(MIN_LOOP_LENGTH_BEATS, newClipEndBeats - loopOffset);
        cm.setMidiLoopLengthBeats(clipId, clampedLength, bpm);
    }
}

/**
 * Replicates InspectorContent Loop Pos callback clamping for session clips.
 */
void applyLoopPos(ClipManager& cm, ClipId clipId, double newLoopPos, double bpm) {
    const auto* clip = cm.getClip(clipId);
    double clipEndBeats = clip->placement.lengthBeats;

    if (newLoopPos + clip->midiFold().loopLengthBeats > clipEndBeats) {
        newLoopPos = clipEndBeats - clip->midiFold().loopLengthBeats;
    }
    if (newLoopPos < 0.0)
        newLoopPos = 0.0;

    cm.setMidiLoopStartBeats(clipId, newLoopPos, bpm);
}

/**
 * Replicates InspectorContent Loop Length callback clamping for session clips.
 */
void applyLoopLength(ClipManager& cm, ClipId clipId, double newLoopLength, double bpm) {
    const auto* clip = cm.getClip(clipId);
    double clipEndBeats = clip->placement.lengthBeats;
    double loopEnd = clip->midiFold().loopStartBeats + clip->midiFold().loopLengthBeats;

    bool loopEndMatchedClipEnd = std::abs(loopEnd - clipEndBeats) < 0.001;
    double newLoopEnd = clip->midiFold().loopStartBeats + newLoopLength;

    if (loopEndMatchedClipEnd && newLoopEnd > clipEndBeats) {
        // Grow clip to follow
        cm.resizeClipBeats(clipId, newLoopEnd, false, bpm);
    } else {
        // Re-fetch after potential mutation above
        clip = cm.getClip(clipId);
        clipEndBeats = clip->placement.lengthBeats;
        if (newLoopEnd > clipEndBeats) {
            newLoopLength = clipEndBeats - clip->midiFold().loopStartBeats;
        }
    }

    cm.setMidiLoopLengthBeats(clipId, newLoopLength, bpm);
}

}  // namespace

TEST_CASE("Shrinking clip end clamps loop length", "[session][clip][clamp][end]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    constexpr double bpm = 120.0;

    // 8-beat clip, loop offset=0, loop length=8 (loop end == clip end)
    ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    cm.setMidiLoopStartBeats(id, 0.0, bpm);
    cm.setMidiLoopLengthBeats(id, 8.0, bpm);

    SECTION("Shrink clip to 6 beats — loop length clamped to 6") {
        applyClipEnd(cm, id, 6.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->placement.lengthBeats == Catch::Approx(6.0));
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(6.0));
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(0.0));
    }

    SECTION("Shrink clip to 4 beats — loop length clamped to 4") {
        applyClipEnd(cm, id, 4.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->placement.lengthBeats == Catch::Approx(4.0));
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(4.0));
    }
}

TEST_CASE("Shrinking clip end clamps loop with offset", "[session][clip][clamp][end][offset]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    constexpr double bpm = 120.0;

    // 8-beat clip, loop offset=2, loop length=4 (loop end = 6)
    ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    cm.setMidiLoopStartBeats(id, 2.0, bpm);
    cm.setMidiLoopLengthBeats(id, 4.0, bpm);

    SECTION("Shrink clip to 5 — loop end was 6, clamp length to 3") {
        applyClipEnd(cm, id, 5.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(2.0));
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(3.0));
        double loopEnd = clip->midiFold().loopStartBeats + clip->midiFold().loopLengthBeats;
        REQUIRE(loopEnd <= 5.0 + 0.001);
    }

    SECTION("Shrink clip to 3 — loop end was 6, clamp length to 1") {
        applyClipEnd(cm, id, 3.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(2.0));
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(1.0));
    }

    SECTION("Shrink clip past loop offset — offset pulled back") {
        applyClipEnd(cm, id, 1.0, bpm);
        auto* clip = cm.getClip(id);
        // Offset must be pulled back so loop fits
        REQUIRE(clip->midiFold().loopStartBeats < 1.0);
        double loopEnd = clip->midiFold().loopStartBeats + clip->midiFold().loopLengthBeats;
        REQUIRE(loopEnd <= 1.0 + 0.001);
    }
}

TEST_CASE("Shrinking clip end does not affect loop when loop is inside",
          "[session][clip][clamp][end][no-change]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    constexpr double bpm = 120.0;

    // 8-beat clip, loop offset=1, loop length=2 (loop end = 3)
    ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    cm.setMidiLoopStartBeats(id, 1.0, bpm);
    cm.setMidiLoopLengthBeats(id, 2.0, bpm);

    // Shrink clip to 5 — loop end is 3, still within bounds
    applyClipEnd(cm, id, 5.0, bpm);
    auto* clip = cm.getClip(id);

    REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(1.0));
    REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(2.0));
}

TEST_CASE("Loop pos clamped to keep loop within clip", "[session][clip][clamp][pos]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    constexpr double bpm = 120.0;

    // 8-beat clip, loop length=4
    ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    cm.setMidiLoopStartBeats(id, 0.0, bpm);
    cm.setMidiLoopLengthBeats(id, 4.0, bpm);

    SECTION("Move loop pos to 4 — loop end 8 == clip end, allowed") {
        applyLoopPos(cm, id, 4.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(4.0));
    }

    SECTION("Move loop pos to 6 — loop end would be 10, clamped to 4") {
        applyLoopPos(cm, id, 6.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(4.0));
        double loopEnd = clip->midiFold().loopStartBeats + clip->midiFold().loopLengthBeats;
        REQUIRE(loopEnd <= 8.0 + 0.001);
    }

    SECTION("Negative loop pos clamped to 0") {
        applyLoopPos(cm, id, -2.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(0.0));
    }
}

TEST_CASE("Shrinking loop length does not shrink clip", "[session][clip][clamp][loop-length]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    constexpr double bpm = 120.0;

    // 8-beat clip, loop offset=0, loop length=8 (aligned with clip end)
    ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    cm.setMidiLoopStartBeats(id, 0.0, bpm);
    cm.setMidiLoopLengthBeats(id, 8.0, bpm);

    SECTION("Shrink loop to 4 — clip stays at 8") {
        applyLoopLength(cm, id, 4.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(4.0));
        REQUIRE(clip->placement.lengthBeats == Catch::Approx(8.0));
    }

    SECTION("Shrink loop to 2 — clip stays at 8") {
        applyLoopLength(cm, id, 2.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(2.0));
        REQUIRE(clip->placement.lengthBeats == Catch::Approx(8.0));
    }
}

TEST_CASE("Growing loop length when aligned extends clip",
          "[session][clip][clamp][loop-length][grow]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    constexpr double bpm = 120.0;

    // 8-beat clip, loop offset=0, loop length=8 (aligned with clip end)
    ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    cm.setMidiLoopStartBeats(id, 0.0, bpm);
    cm.setMidiLoopLengthBeats(id, 8.0, bpm);

    applyLoopLength(cm, id, 12.0, bpm);
    auto* clip = cm.getClip(id);

    REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(12.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(12.0));
}

TEST_CASE("Growing loop length when NOT aligned clamps to clip end",
          "[session][clip][clamp][loop-length][clamp-grow]") {
    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    constexpr double bpm = 120.0;

    // 8-beat clip, loop offset=0, loop length=4 (NOT aligned with clip end)
    ClipId id = cm.createMidiClipBeats(1, 0.0, 8.0, ClipView::Session);
    cm.setMidiLoopStartBeats(id, 0.0, bpm);
    cm.setMidiLoopLengthBeats(id, 4.0, bpm);

    SECTION("Grow loop to 6 — within clip, allowed") {
        applyLoopLength(cm, id, 6.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(6.0));
        REQUIRE(clip->placement.lengthBeats == Catch::Approx(8.0));
    }

    SECTION("Grow loop to 10 — exceeds clip, clamped to 8") {
        applyLoopLength(cm, id, 10.0, bpm);
        auto* clip = cm.getClip(id);
        REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(8.0));
        REQUIRE(clip->placement.lengthBeats == Catch::Approx(8.0));
    }
}

// =============================================================================
// Session autoTempo: playhead timing calculations
// =============================================================================

namespace {

/**
 * Replicates SessionClipScheduler::updateLaunchTimings() for autoTempo clips.
 * Returns {clipLength, loopLength} in wall-clock seconds.
 */
std::pair<double, double> computeAutoTempoTimings(const ClipInfo& clip, double bpm) {
    if (bpm <= 0.0)
        bpm = 120.0;
    double clipLength = clip.lengthBeats * 60.0 / bpm;
    double loopLength = (magda::audioEventRef(clip).loopLengthBeats() > 0.0)
                            ? magda::audioEventRef(clip).loopLengthBeats() * 60.0 / bpm
                            : clipLength;
    return {clipLength, loopLength};
}

/**
 * Replicates the non-autoTempo timing path for comparison.
 * Returns {clipLength, loopLength} in wall-clock seconds.
 */
std::pair<double, double> computeTimeBasedTimings(const ClipInfo& clip, double bpm) {
    double clipLength = clip.getTimelineLength(bpm);
    double srcLength = magda::audioEventRef(clip).loopLengthSeconds() > 0.0
                           ? magda::audioEventRef(clip).loopLengthSeconds()
                           : clipLength * magda::audioEventRef(clip).speedRatio;
    double loopLength = srcLength / magda::audioEventRef(clip).speedRatio;
    return {clipLength, loopLength};
}

}  // namespace

TEST_CASE("AutoTempo session clip timing: 172bpm clip in 120bpm project",
          "[session][auto-tempo][playhead]") {
    // Scenario from the bug report: 2-bar loop at 172bpm, project at 120bpm
    ClipInfo clip;
    clip.setAudioContent();
    magda::test::giveAudioEvent(clip, "loop_172bpm.wav");
    magda::test::audioEvent(clip).interpBpm = 172.0;
    magda::test::audioEvent(clip).interpTotalBeats = 8.0;  // 2 bars = 8 beats
    constexpr double PROJECT_BPM = 120.0;
    // The whole ~2.79 s file, unstretched on the 120 bpm timeline.
    clip.setPlacementBeats(0.0, 8.0 * PROJECT_BPM / 172.0);
    magda::test::audioEvent(clip).speedRatio = 1.0;
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopStartSeconds(0.0);
    magda::test::audioEvent(clip).setLoopLengthSeconds(8.0 * 60.0 / 172.0);

    ClipOperations::setAutoTempo(clip, true, PROJECT_BPM);

    SECTION("lengthBeats stays at the file's musical beat count") {
        // Issue #1157: in beat mode, beats are beats. A 2-bar (8-beat) loop is
        // 8 beats long regardless of project tempo. The wall-clock duration
        // adapts to project BPM; the beat count does not.
        REQUIRE(clip.lengthBeats == Catch::Approx(8.0));
    }

    SECTION("Wall-clock duration scales with project BPM in beat mode") {
        auto [clipLen, loopLen] = computeAutoTempoTimings(clip, PROJECT_BPM);
        // lengthBeats × 60 / projectBPM = 8 × 60 / 120 = 4s. The original
        // ~2.79s duration is no longer relevant — the clip has been retuned
        // to play at the project tempo.
        REQUIRE(clipLen == Catch::Approx(8.0 * 60.0 / PROJECT_BPM));
        REQUIRE(loopLen == Catch::Approx(8.0 * 60.0 / PROJECT_BPM));
    }

    SECTION("Playhead wraps at clip duration") {
        auto [clipLen, loopLen] = computeAutoTempoTimings(clip, PROJECT_BPM);
        double dur = clipLen;
        // Within one loop
        REQUIRE(computeSessionPlayhead(dur * 0.5, loopLen, clipLen, true) ==
                Catch::Approx(dur * 0.5));
        // At the exact loop boundary, wraps to 0. The loop length comes off a
        // source region stored in samples (#1901), so the boundary is exact to
        // a fraction of a sample rather than bit-exact.
        REQUIRE(computeSessionPlayhead(dur, loopLen, clipLen, true) ==
                Catch::Approx(0.0).margin(1.0e-4));
        // One second past the loop boundary, to the same sample tolerance
        REQUIRE(computeSessionPlayhead(dur + 1.0, loopLen, clipLen, true) ==
                Catch::Approx(1.0).margin(1.0e-4));
    }

    SECTION("Without autoTempo, playhead uses original duration (wrong)") {
        // This demonstrates the bug: without autoTempo timing,
        // the playhead wraps at the original ~2.79s instead of 4s
        ClipInfo rawClip = clip;
        magda::test::audioEvent(rawClip).autoTempo = false;
        // The original ~2.79 s
        magda::test::audioEvent(rawClip).setLoopLengthSeconds(8.0 * 60.0 / 172.0);
        auto [clipLen, loopLen] = computeTimeBasedTimings(rawClip, PROJECT_BPM);
        // Would wrap at ~2.79s — incorrect for a 120bpm playback
        REQUIRE(loopLen < 3.0);
    }
}

TEST_CASE("AutoTempo session clip timing: sub-loop region",
          "[session][auto-tempo][playhead][sub-loop]") {
    // 8-beat source, but only looping 4 beats
    ClipInfo clip;
    clip.setAudioContent();
    magda::test::giveAudioEvent(clip, "sample.wav");
    magda::test::audioEvent(clip).interpBpm = 140.0;
    magda::test::audioEvent(clip).interpTotalBeats = 8.0;
    constexpr double PROJECT_BPM = 120.0;
    // The whole file, unstretched on the 120 bpm timeline.
    clip.setPlacementBeats(0.0, 8.0 * PROJECT_BPM / 140.0);
    magda::test::audioEvent(clip).speedRatio = 1.0;
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopStartSeconds(0.0);
    magda::test::audioEvent(clip).setLoopLengthSeconds(4.0 * 60.0 / 140.0);  // half the file

    ClipOperations::setAutoTempo(clip, true, PROJECT_BPM);

    // lengthBeats preserves timeline length, loopLengthBeats preserves loop length
    auto [clipLen, loopLen] = computeAutoTempoTimings(clip, PROJECT_BPM);

    SECTION("Clip length stays at file's musical beat count") {
        // Issue #1157: lengthBeats = source interpretation total beats. clipLen derives from
        // lengthBeats × 60 / projectBPM.
        REQUIRE(clip.lengthBeats == Catch::Approx(8.0));
        REQUIRE(clipLen == Catch::Approx(8.0 * 60.0 / PROJECT_BPM));
    }

    SECTION("Loop length uses loopLengthBeats") {
        REQUIRE(loopLen ==
                Catch::Approx(magda::audioEventRef(clip).loopLengthBeats() * 60.0 / PROJECT_BPM));
    }
}

TEST_CASE("AutoTempo session clip timing: BPM edge cases",
          "[session][auto-tempo][playhead][edge]") {
    ClipInfo clip;
    clip.setAudioContent();
    magda::test::giveAudioEvent(clip, "sample.wav");
    magda::test::audioEvent(clip).interpBpm = 120.0;
    magda::test::audioEvent(clip).interpTotalBeats = 4.0;
    clip.setPlacementBeats(0.0, 4.0);
    magda::test::audioEvent(clip).speedRatio = 1.0;
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopStartSeconds(0.0);
    magda::test::audioEvent(clip).setLoopLengthSeconds(2.0);

    ClipOperations::setAutoTempo(clip, true, 120.0);

    SECTION("Zero BPM falls back to 120") {
        auto [clipLen, loopLen] = computeAutoTempoTimings(clip, 0.0);
        REQUIRE(clipLen == Catch::Approx(clip.lengthBeats * 60.0 / 120.0));
        REQUIRE(loopLen > 0.0);
    }

    SECTION("Negative BPM falls back to 120") {
        auto [clipLen, loopLen] = computeAutoTempoTimings(clip, -50.0);
        REQUIRE(clipLen > 0.0);
        REQUIRE(loopLen > 0.0);
    }

    SECTION("Very fast project BPM produces short durations") {
        auto [clipLen, loopLen] = computeAutoTempoTimings(clip, 300.0);
        // 4 beats at 300bpm = 0.8s
        REQUIRE(clipLen == Catch::Approx(0.8));
    }

    SECTION("Very slow project BPM produces long durations") {
        auto [clipLen, loopLen] = computeAutoTempoTimings(clip, 30.0);
        // 4 beats at 30bpm = 8s
        REQUIRE(clipLen == Catch::Approx(8.0));
    }
}

TEST_CASE("AutoTempo session clip: getAutoTempoBeatRange for session loop",
          "[session][auto-tempo][beat-range]") {
    ClipInfo clip;
    clip.setAudioContent();
    magda::test::giveAudioEvent(clip, "loop.wav");
    magda::test::audioEvent(clip).interpBpm = 172.0;
    magda::test::audioEvent(clip).interpTotalBeats = 8.0;
    constexpr double PROJECT_BPM = 120.0;
    clip.setPlacementBeats(0.0, 8.0 * PROJECT_BPM / 172.0);  // the whole file, unstretched
    magda::test::audioEvent(clip).speedRatio = 1.0;
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopStartSeconds(0.0);
    magda::test::audioEvent(clip).setLoopLengthSeconds(8.0 * 60.0 / 172.0);

    ClipOperations::setAutoTempo(clip, true, PROJECT_BPM);

    SECTION("Beat range is valid after setAutoTempo") {
        auto [startBeats, lengthBeats] =
            ClipOperations::getAutoTempoBeatRange(magda::test::audioEvent(clip));
        REQUIRE(startBeats >= 0.0);
        REQUIRE(lengthBeats > 0.0);
        REQUIRE(startBeats + lengthBeats <= magda::audioEventRef(clip).interpTotalBeats + 0.001);
    }

    SECTION("Beat range matches stored loopLengthBeats") {
        auto [startBeats, lengthBeats] =
            ClipOperations::getAutoTempoBeatRange(magda::test::audioEvent(clip));
        REQUIRE(lengthBeats == Catch::Approx(magda::audioEventRef(clip).loopLengthBeats()));
    }

    SECTION("Returns {0,0} when autoTempo is off") {
        magda::test::audioEvent(clip).autoTempo = false;
        auto [startBeats, lengthBeats] =
            ClipOperations::getAutoTempoBeatRange(magda::test::audioEvent(clip));
        REQUIRE(startBeats == 0.0);
        REQUIRE(lengthBeats == 0.0);
    }
}
