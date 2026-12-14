// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"

/**
 * Tests for MIDI clip splitting operations (destructive mode)
 *
 * These tests verify:
 * - Destructive MIDI clip splitting (notes partitioned between clips)
 * - Correct note position adjustment after split
 * - Sequential splits maintain correct state
 * - Edge cases (empty clips, boundary checks, a clip reading past its content start)
 *
 * Implementation: Notes are partitioned at the split beat.
 * Left clip keeps notes before split point (unchanged).
 * Right clip gets notes at/after split point (adjusted by -splitBeat).
 */

using namespace magda;

// Helper to create a MIDI clip with notes
/// Where an unlooped clip plays @p note, in beats from its start.
static double playedAt(const ClipInfo& clip, const MidiNote& note) {
    return note.startBeat - clip.midiAnchorBeats;
}

static ClipId createMidiClipWithNotes(TrackId trackId, double startBeat, double lengthBeats,
                                      const std::vector<double>& noteBeatPositions) {
    auto& clipManager = ClipManager::getInstance();
    ClipId clipId =
        clipManager.createMidiClipBeats(trackId, startBeat, lengthBeats, ClipView::Arrangement);

    auto* clip = clipManager.getClip(clipId);
    if (clip) {
        for (double beatPos : noteBeatPositions) {
            MidiNote note;
            note.noteNumber = 60;  // Middle C
            note.startBeat = beatPos;
            note.lengthBeats = 1.0;
            note.velocity = 100;
            clip->midiNotes.push_back(note);
        }
    }

    return clipId;
}

// ============================================================================
// Basic MIDI Clip Split
// ============================================================================

TEST_CASE("MIDI clip split - basic operation", "[midi][clip][split]") {
    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    // Setup
    clipManager.clearAllClips();
    trackManager.clearAllTracks();
    TrackId trackId = trackManager.createTrack("Test Track", TrackType::Media);

    SECTION("Split clip with notes at different positions") {
        // Create clip: beats 0-8
        // Notes at beats: 0, 2, 4, 6
        ClipId clipId = createMidiClipWithNotes(trackId, 0.0, 8.0, {0.0, 2.0, 4.0, 6.0});

        // Split at beat 4
        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        REQUIRE(splitCmd.canExecute());
        splitCmd.execute();

        ClipId rightClipId = splitCmd.getRightClipId();
        REQUIRE(rightClipId != INVALID_CLIP_ID);

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(rightClipId);

        REQUIRE(leftClip != nullptr);
        REQUIRE(rightClip != nullptr);

        // Left clip: beats 0-4
        REQUIRE(leftClip->placement.startBeat == Catch::Approx(0.0));
        REQUIRE(leftClip->placement.lengthBeats == Catch::Approx(4.0));

        // Right clip: beats 4-8
        REQUIRE(rightClip->placement.startBeat == Catch::Approx(4.0));
        REQUIRE(rightClip->placement.lengthBeats == Catch::Approx(4.0));

        // Destructive split: notes partitioned at beat 4
        // Left clip gets notes at beats 0, 2 (before split beat 4)
        REQUIRE(leftClip->midiNotes.size() == 2);
        REQUIRE(playedAt(*leftClip, leftClip->midiNotes[0]) == Catch::Approx(0.0));
        REQUIRE(playedAt(*leftClip, leftClip->midiNotes[1]) == Catch::Approx(2.0));

        // Right clip gets notes at beats 4, 6 adjusted by -4 -> 0, 2
        REQUIRE(rightClip->midiNotes.size() == 2);
        REQUIRE(playedAt(*rightClip, rightClip->midiNotes[0]) == Catch::Approx(0.0));
        REQUIRE(playedAt(*rightClip, rightClip->midiNotes[1]) == Catch::Approx(2.0));
    }
}

// ============================================================================
// Note Position Adjustment
// ============================================================================

TEST_CASE("MIDI clip split - note position adjustment", "[midi][clip][split][notes]") {
    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    // Setup
    clipManager.clearAllClips();
    trackManager.clearAllTracks();
    TrackId trackId = trackManager.createTrack("Test Track", TrackType::Media);

    SECTION("Right clip notes adjusted relative to split point") {
        // Create clip with notes at beats: 1, 3, 5, 7
        ClipId clipId = createMidiClipWithNotes(trackId, 0.0, 8.0, {1.0, 3.0, 5.0, 7.0});

        // Split at beat 4
        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        splitCmd.execute();

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        // Left clip: notes before beat 4 -> beats 1, 3 (unchanged)
        REQUIRE(leftClip->midiNotes.size() == 2);
        REQUIRE(playedAt(*leftClip, leftClip->midiNotes[0]) == Catch::Approx(1.0));
        REQUIRE(playedAt(*leftClip, leftClip->midiNotes[1]) == Catch::Approx(3.0));

        // Right clip: notes at/after beat 4 -> beats 5, 7 adjusted by -4 -> 1, 3
        REQUIRE(rightClip->midiNotes.size() == 2);
        REQUIRE(playedAt(*rightClip, rightClip->midiNotes[0]) == Catch::Approx(1.0));
        REQUIRE(playedAt(*rightClip, rightClip->midiNotes[1]) == Catch::Approx(3.0));
    }

    SECTION("Notes exactly at split point go to right clip") {
        // Create clip with a note exactly at the split beat
        ClipId clipId = createMidiClipWithNotes(trackId, 0.0, 8.0, {0.0, 4.0, 8.0});

        // Split at beat 4
        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        splitCmd.execute();

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        // Left clip: only note at beat 0 (before beat 4)
        REQUIRE(leftClip->midiNotes.size() == 1);
        REQUIRE(playedAt(*leftClip, leftClip->midiNotes[0]) == Catch::Approx(0.0));

        // Right clip: notes at beats 4, 8 adjusted by -4 -> 0, 4
        REQUIRE(rightClip->midiNotes.size() == 2);
        REQUIRE(playedAt(*rightClip, rightClip->midiNotes[0]) == Catch::Approx(0.0));
        REQUIRE(playedAt(*rightClip, rightClip->midiNotes[1]) == Catch::Approx(4.0));
    }
}

// ============================================================================
// Sequential Splits
// ============================================================================

TEST_CASE("MIDI clip split - sequential operations", "[midi][clip][split][sequential]") {
    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    // Setup
    clipManager.clearAllClips();
    trackManager.clearAllTracks();
    TrackId trackId = trackManager.createTrack("Test Track", TrackType::Media);

    SECTION("Multiple splits maintain correct note positions") {
        // Create clip: beats 0-16
        // Notes at beats: 0, 4, 8, 12
        ClipId clipId = createMidiClipWithNotes(trackId, 0.0, 16.0, {0.0, 4.0, 8.0, 12.0});

        // First split at beat 4 -> left gets beat 0, right gets 4,8,12
        SplitClipCommand split1(clipId, BeatPosition{4.0});
        split1.execute();
        ClipId clip2 = split1.getRightClipId();

        // After split1: clip2 has notes at [0, 4, 8] (adjusted from [4, 8, 12] by -4)
        // Second split clip2 at beat 8. clip2 starts at beat 4, so local splitBeat=4
        // Notes before beat 4: [0] stays in clip2. Notes at/after beat 4: [4, 8] -> adjusted by -4
        // -> [0, 4]
        SplitClipCommand split2(clip2, BeatPosition{8.0});
        split2.execute();
        ClipId clip3 = split2.getRightClipId();

        // After split2: clip3 has notes at [0, 4] (adjusted from [4, 8] by -4)
        // Third split clip3 at beat 12. clip3 starts at beat 8, so local splitBeat=4
        // Notes before beat 4: [0] stays in clip3. Notes at/after beat 4: [4] -> adjusted by -4 ->
        // [0]
        SplitClipCommand split3(clip3, BeatPosition{12.0});
        split3.execute();
        ClipId clip4 = split3.getRightClipId();

        auto* clip1Ptr = clipManager.getClip(clipId);
        auto* clip2Ptr = clipManager.getClip(clip2);
        auto* clip3Ptr = clipManager.getClip(clip3);
        auto* clip4Ptr = clipManager.getClip(clip4);

        REQUIRE(clip1Ptr != nullptr);
        REQUIRE(clip2Ptr != nullptr);
        REQUIRE(clip3Ptr != nullptr);
        REQUIRE(clip4Ptr != nullptr);

        // Verify clip boundaries
        REQUIRE(clip1Ptr->placement.startBeat == Catch::Approx(0.0));
        REQUIRE(clip1Ptr->placement.lengthBeats == Catch::Approx(4.0));

        REQUIRE(clip2Ptr->placement.startBeat == Catch::Approx(4.0));
        REQUIRE(clip2Ptr->placement.lengthBeats == Catch::Approx(4.0));

        REQUIRE(clip3Ptr->placement.startBeat == Catch::Approx(8.0));
        REQUIRE(clip3Ptr->placement.lengthBeats == Catch::Approx(4.0));

        REQUIRE(clip4Ptr->placement.startBeat == Catch::Approx(12.0));
        REQUIRE(clip4Ptr->placement.lengthBeats == Catch::Approx(4.0));

        // Each clip should have exactly 1 note at beat 0
        REQUIRE(clip1Ptr->midiNotes.size() == 1);
        REQUIRE(playedAt(*clip1Ptr, clip1Ptr->midiNotes[0]) == Catch::Approx(0.0));

        REQUIRE(clip2Ptr->midiNotes.size() == 1);
        REQUIRE(playedAt(*clip2Ptr, clip2Ptr->midiNotes[0]) == Catch::Approx(0.0));

        REQUIRE(clip3Ptr->midiNotes.size() == 1);
        REQUIRE(playedAt(*clip3Ptr, clip3Ptr->midiNotes[0]) == Catch::Approx(0.0));

        REQUIRE(clip4Ptr->midiNotes.size() == 1);
        REQUIRE(playedAt(*clip4Ptr, clip4Ptr->midiNotes[0]) == Catch::Approx(0.0));
    }
}

// ============================================================================
// Edge Cases
// ============================================================================

TEST_CASE("MIDI clip split - edge cases", "[midi][clip][split][edge]") {
    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    // Setup
    clipManager.clearAllClips();
    trackManager.clearAllTracks();
    TrackId trackId = trackManager.createTrack("Test Track", TrackType::Media);

    SECTION("Split a clip that reads from past its content start") {
        ClipId clipId = createMidiClipWithNotes(trackId, 0.0, 8.0, {2.0, 4.0, 6.0});

        auto* clip = clipManager.getClip(clipId);
        clip->midiAnchorBeats = 2.0;

        // The left half plays content 2..6 and the right half from content 6.
        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        splitCmd.execute();

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        REQUIRE(leftClip->midiNotes.size() == 2);
        REQUIRE(playedAt(*leftClip, leftClip->midiNotes[0]) == Catch::Approx(0.0));
        REQUIRE(playedAt(*leftClip, leftClip->midiNotes[1]) == Catch::Approx(2.0));

        REQUIRE(rightClip->midiNotes.size() == 1);
        REQUIRE(playedAt(*rightClip, rightClip->midiNotes[0]) == Catch::Approx(0.0));
    }

    SECTION("Split empty MIDI clip") {
        ClipId clipId = clipManager.createMidiClipBeats(trackId, 0.0, 8.0, ClipView::Arrangement);

        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        REQUIRE(splitCmd.canExecute());
        splitCmd.execute();

        ClipId rightClipId = splitCmd.getRightClipId();
        REQUIRE(rightClipId != INVALID_CLIP_ID);

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(rightClipId);

        REQUIRE(leftClip->midiNotes.empty());
        REQUIRE(rightClip->midiNotes.empty());
    }

    SECTION("Cannot split outside clip boundaries") {
        ClipId clipId = createMidiClipWithNotes(trackId, 4.0, 8.0, {0.0});

        // Try to split before clip start
        SplitClipCommand splitBefore(clipId, BeatPosition{2.0});
        REQUIRE_FALSE(splitBefore.canExecute());

        // Try to split after clip end
        SplitClipCommand splitAfter(clipId, BeatPosition{14.0});
        REQUIRE_FALSE(splitAfter.canExecute());

        // Valid split should work
        SplitClipCommand splitValid(clipId, BeatPosition{6.0});
        REQUIRE(splitValid.canExecute());
    }
}

// ============================================================================
// Undo/Redo
// ============================================================================

TEST_CASE("MIDI clip split - undo/redo", "[midi][clip][split][undo]") {
    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    // Setup
    clipManager.clearAllClips();
    trackManager.clearAllTracks();
    TrackId trackId = trackManager.createTrack("Test Track", TrackType::Media);

    SECTION("Undo restores original clip state") {
        ClipId clipId = createMidiClipWithNotes(trackId, 0.0, 8.0, {0.0, 2.0, 4.0, 6.0});

        // Capture original state
        auto* originalClip = clipManager.getClip(clipId);
        double originalLength = originalClip->placement.lengthBeats;
        size_t originalNoteCount = originalClip->midiNotes.size();
        double originalFirstNotePos = originalClip->midiNotes[0].startBeat;

        // Split
        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        splitCmd.execute();
        ClipId rightClipId = splitCmd.getRightClipId();

        // Verify split happened
        REQUIRE(clipManager.getClip(clipId)->placement.lengthBeats < originalLength);
        REQUIRE(clipManager.getClip(rightClipId) != nullptr);

        // Undo
        splitCmd.undo();

        // Verify restoration
        auto* restoredClip = clipManager.getClip(clipId);
        REQUIRE(restoredClip->placement.lengthBeats == Catch::Approx(originalLength));
        REQUIRE(restoredClip->midiNotes.size() == originalNoteCount);
        REQUIRE(playedAt(*restoredClip, restoredClip->midiNotes[0]) ==
                Catch::Approx(originalFirstNotePos));

        // Right clip should be deleted
        REQUIRE(clipManager.getClip(rightClipId) == nullptr);
    }
}

// ============================================================================
// Looped MIDI Clip Split
// ============================================================================

// Helper to create a looped MIDI clip
static ClipId createLoopedMidiClip(TrackId trackId, double startBeat, double lengthBeats,
                                   double loopLengthBeats,
                                   const std::vector<double>& noteBeatPositions,
                                   double anchorBeats = 0.0) {
    auto& clipManager = ClipManager::getInstance();
    ClipId clipId =
        clipManager.createMidiClipBeats(trackId, startBeat, lengthBeats, ClipView::Arrangement);

    auto* clip = clipManager.getClip(clipId);
    if (clip) {
        clip->loopEnabled = true;
        clip->loopLengthBeats = loopLengthBeats;
        clip->midiAnchorBeats = anchorBeats;
        for (double beatPos : noteBeatPositions) {
            MidiNote note;
            note.noteNumber = 60;
            note.startBeat = beatPos;
            note.lengthBeats = 0.5;
            note.velocity = 100;
            clip->midiNotes.push_back(note);
        }
    }

    return clipId;
}

TEST_CASE("Looped MIDI clip split - both halves keep notes", "[midi][clip][split][loop]") {
    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    clipManager.clearAllClips();
    trackManager.clearAllTracks();
    TrackId trackId = trackManager.createTrack("Test Track", TrackType::Media);

    SECTION("Split in middle preserves notes on both sides") {
        // Looped clip: 16 beats, loop = 4 beats
        // Notes at beats 0, 1, 2, 3 within the loop region
        ClipId clipId = createLoopedMidiClip(trackId, 0.0, 16.0, 4.0, {0.0, 1.0, 2.0, 3.0});

        // Split at beat 8 (middle)
        SplitClipCommand splitCmd(clipId, BeatPosition{8.0});
        REQUIRE(splitCmd.canExecute());
        splitCmd.execute();

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        REQUIRE(leftClip != nullptr);
        REQUIRE(rightClip != nullptr);

        // Both clips must have all 4 notes (same loop pattern)
        REQUIRE(leftClip->midiNotes.size() == 4);
        REQUIRE(rightClip->midiNotes.size() == 4);

        // Notes unchanged in both clips
        REQUIRE(leftClip->midiNotes[0].startBeat == Catch::Approx(0.0));
        REQUIRE(leftClip->midiNotes[1].startBeat == Catch::Approx(1.0));
        REQUIRE(leftClip->midiNotes[2].startBeat == Catch::Approx(2.0));
        REQUIRE(leftClip->midiNotes[3].startBeat == Catch::Approx(3.0));

        REQUIRE(rightClip->midiNotes[0].startBeat == Catch::Approx(0.0));
        REQUIRE(rightClip->midiNotes[1].startBeat == Catch::Approx(1.0));
        REQUIRE(rightClip->midiNotes[2].startBeat == Catch::Approx(2.0));
        REQUIRE(rightClip->midiNotes[3].startBeat == Catch::Approx(3.0));
    }

    SECTION("Split at non-loop-boundary adjusts the right clip's anchor") {
        // Looped clip: 16 beats, loop = 4 beats, no initial offset
        ClipId clipId = createLoopedMidiClip(trackId, 0.0, 16.0, 4.0, {0.0, 1.0, 2.0, 3.0});

        // Split at beat 6. Phase = 6 % 4 = 2 beats.
        // Right clip starts playing from beat 2 within the loop pattern.
        SplitClipCommand splitCmd(clipId, BeatPosition{6.0});
        splitCmd.execute();

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        REQUIRE(leftClip->midiAnchorBeats == Catch::Approx(0.0));
        REQUIRE(rightClip->midiAnchorBeats == Catch::Approx(2.0));

        // Both keep all notes
        REQUIRE(leftClip->midiNotes.size() == 4);
        REQUIRE(rightClip->midiNotes.size() == 4);
    }

    SECTION("Split keeps an existing phase") {
        // Looped clip with existing offset of 1 beat
        ClipId clipId = createLoopedMidiClip(trackId, 0.0, 16.0, 4.0, {0.0, 1.0, 2.0, 3.0}, 1.0);

        // Split at beat 4. New phase = (1.0 + 4.0) % 4.0 = 1.0
        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        splitCmd.execute();

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        REQUIRE(leftClip->midiAnchorBeats == Catch::Approx(1.0));
        REQUIRE(rightClip->midiAnchorBeats == Catch::Approx(1.0));

        REQUIRE(leftClip->midiNotes.size() == 4);
        REQUIRE(rightClip->midiNotes.size() == 4);
    }

    SECTION("Split at loop boundary keeps zero phase") {
        // Looped clip: 16 beats, loop = 4 beats
        ClipId clipId = createLoopedMidiClip(trackId, 0.0, 16.0, 4.0, {0.0, 2.0});

        // Split at beat 8. Phase = (0 + 8) % 4 = 0
        SplitClipCommand splitCmd(clipId, BeatPosition{8.0});
        splitCmd.execute();

        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        REQUIRE(rightClip->midiAnchorBeats == Catch::Approx(0.0));
        REQUIRE(rightClip->midiNotes.size() == 2);
    }

    SECTION("Split 2-bar loop mid-loop adjusts the anchor correctly") {
        // Loop from bar 1 to bar 3 (8 beats).
        // Clip extended to 32 beats (4 loop repetitions).
        // Notes at beats 0, 2, 4, 6 within the 8-beat loop.
        ClipId clipId = createLoopedMidiClip(trackId, 0.0, 32.0, 8.0, {0.0, 2.0, 4.0, 6.0});

        // Split at bar 2 (beat 4).
        // Phase within loop = fmod(4, 8) = 4 beats (half way through loop).
        SplitClipCommand splitCmd(clipId, BeatPosition{4.0});
        splitCmd.execute();

        auto* leftClip = clipManager.getClip(clipId);
        auto* rightClip = clipManager.getClip(splitCmd.getRightClipId());

        REQUIRE(leftClip != nullptr);
        REQUIRE(rightClip != nullptr);

        // Left clip keeps its anchor (0)
        REQUIRE(leftClip->midiAnchorBeats == Catch::Approx(0.0));
        // Right clip starts from beat 4 within the 8-beat loop
        REQUIRE(rightClip->midiAnchorBeats == Catch::Approx(4.0));

        // Both keep all 4 notes
        REQUIRE(leftClip->midiNotes.size() == 4);
        REQUIRE(rightClip->midiNotes.size() == 4);

        // Notes unchanged (same pattern, different phase)
        REQUIRE(rightClip->midiNotes[0].startBeat == Catch::Approx(0.0));
        REQUIRE(rightClip->midiNotes[1].startBeat == Catch::Approx(2.0));
        REQUIRE(rightClip->midiNotes[2].startBeat == Catch::Approx(4.0));
        REQUIRE(rightClip->midiNotes[3].startBeat == Catch::Approx(6.0));

        // Loop region: truncated to clip length when clip is shorter than one cycle
        REQUIRE(leftClip->loopLengthBeats == Catch::Approx(4.0));   // clip is 4 beats
        REQUIRE(rightClip->loopLengthBeats == Catch::Approx(8.0));  // clip is 28 beats > 8
        REQUIRE(leftClip->loopEnabled == true);
        REQUIRE(rightClip->loopEnabled == true);

        // Container lengths are correct
        REQUIRE(leftClip->placement.lengthBeats == Catch::Approx(4.0));
        REQUIRE(rightClip->placement.lengthBeats == Catch::Approx(28.0));
    }

    SECTION("Sequential splits of looped clip all keep notes") {
        // Looped clip: 16 beats, loop = 2 beats
        ClipId clipId = createLoopedMidiClip(trackId, 0.0, 16.0, 2.0, {0.0, 1.0});

        // Split into 4 x 4-beat clips
        SplitClipCommand split1(clipId, BeatPosition{8.0});
        split1.execute();
        ClipId clip2 = split1.getRightClipId();

        SplitClipCommand split2(clipId, BeatPosition{4.0});
        split2.execute();
        ClipId clip1b = split2.getRightClipId();

        SplitClipCommand split3(clip2, BeatPosition{12.0});
        split3.execute();
        ClipId clip2b = split3.getRightClipId();

        // All 4 clips should have 2 notes each
        REQUIRE(clipManager.getClip(clipId)->midiNotes.size() == 2);
        REQUIRE(clipManager.getClip(clip1b)->midiNotes.size() == 2);
        REQUIRE(clipManager.getClip(clip2)->midiNotes.size() == 2);
        REQUIRE(clipManager.getClip(clip2b)->midiNotes.size() == 2);
    }
}
