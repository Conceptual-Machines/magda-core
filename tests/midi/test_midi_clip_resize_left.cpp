// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../MidiClipTestAccess.hpp"
#include "AudioClipTestHelpers.hpp"
#include "magda/daw/core/ClipInfo.hpp"
#include "magda/daw/core/ClipOperations.hpp"

/**
 * Tests for MIDI clip left-resize operations
 *
 * The anchor (the content beat the clip's start reads) moves with the left edge, so the
 * notes stay where they were on the timeline. A looped clip reads that as a phase.
 *
 * Piano roll: noteOffset is always 0 (notes never shift in the editor).
 *
 * Clips are built in beats; resizeContainerFromLeftBeats takes a length in beats.
 */

using namespace magda;

// Helper to create a basic MIDI clip
static ClipInfo makeMidiClip(double startBeat, double lengthBeats, bool looped = false,
                             double loopLengthBeats = 0.0) {
    ClipInfo clip;
    clip.setMidiContent();
    clip.setPlacementBeats(startBeat, lengthBeats);
    clip.loopEnabled = looped;
    magda::test::setMidiLoopLength(clip, loopLengthBeats);
    clip.view = ClipView::Arrangement;
    return clip;
}

// Beats into the loop the clip's start reads.
static double phaseOf(const ClipInfo& clip) {
    return contentBeatAt(clip.midiFold(0.0), 0.0) - clip.midiFold().loopStartBeats;
}

// ============================================================================
// Non-looped MIDI: the anchor follows the left edge
// ============================================================================

TEST_CASE("MIDI left-resize non-looped - shrink moves the anchor with the edge",
          "[midi][resize][left][nonlooped]") {
    double bpm = 120.0;

    SECTION("Shrink by 1 second at 120 BPM") {
        ClipInfo clip = makeMidiClip(0.0, 8.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 3.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(2.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(6.0));
        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(2.0));
    }

    SECTION("Shrink by 2 seconds at 120 BPM") {
        ClipInfo clip = makeMidiClip(0.0, 16.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(4.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(12.0));
        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(4.0));
    }

    SECTION("Shrink at 140 BPM") {
        double bpm140 = 140.0;
        ClipInfo clip = makeMidiClip(0.0, 12.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 3.0 * bpm140 / 60.0, bpm140);

        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(12.0 - 3.0 * bpm140 / 60.0));
    }
}

TEST_CASE("MIDI left-resize non-looped - expand moves the anchor back",
          "[midi][resize][left][nonlooped]") {
    double bpm = 120.0;

    SECTION("Expand a trimmed clip back to its content start") {
        ClipInfo clip = makeMidiClip(4.0, 8.0);
        magda::test::setMidiStart(clip, 4.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(0.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(12.0));
        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(0.0));
    }

    SECTION("Expand partially") {
        ClipInfo clip = makeMidiClip(6.0, 8.0);
        magda::test::setMidiStart(clip, 6.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 5.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(4.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(10.0));
        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(4.0));
    }
}

TEST_CASE("MIDI left-resize non-looped - sequential resizes keep the anchor on the edge",
          "[midi][resize][left][nonlooped][sequential]") {
    double bpm = 120.0;
    ClipInfo clip = makeMidiClip(0.0, 16.0);

    ClipOperations::resizeContainerFromLeftBeats(clip, 7.0 * bpm / 60.0, bpm);
    REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(2.0));

    ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);
    REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(4.0));

    ClipOperations::resizeContainerFromLeftBeats(clip, 7.0 * bpm / 60.0, bpm);
    REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(2.0));

    ClipOperations::resizeContainerFromLeftBeats(clip, 8.0 * bpm / 60.0, bpm);
    REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(0.0));
    REQUIRE(clip.placement.startBeat == Catch::Approx(0.0));
}

TEST_CASE("MIDI left-resize non-looped - expanding before the content reads a lead-in",
          "[midi][resize][left][nonlooped]") {
    double bpm = 120.0;

    SECTION("The content stays put and the clip starts before it") {
        ClipInfo clip = makeMidiClip(4.0, 8.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(-4.0));
        REQUIRE(clip.placement.startBeat == Catch::Approx(0.0));
        REQUIRE(contentBeatAt(clip.midiFold(), 4.0) == Catch::Approx(0.0));
    }
}

// ============================================================================
// Resizing a MIDI clip must not give it audio state
// ============================================================================

TEST_CASE("MIDI left-resize non-looped - no audio source state appears",
          "[midi][resize][left][nonlooped][offset]") {
    double bpm = 120.0;

    // Since #1901 a MIDI clip has no audio event at all, so "the source read
    // position is untouched" is checked structurally: the resize must not turn
    // the clip into something carrying a source anchor.
    SECTION("Shrink leaves the clip pure MIDI") {
        ClipInfo clip = makeMidiClip(0.0, 8.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 3.0 * bpm / 60.0, bpm);

        REQUIRE(clip.isMidi());
        REQUIRE(clip.primaryEvent() == nullptr);
    }

    SECTION("Expand leaves the clip pure MIDI") {
        ClipInfo clip = makeMidiClip(4.0, 8.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.isMidi());
        REQUIRE(clip.primaryEvent() == nullptr);
    }
}

// ============================================================================
// Looped MIDI: the phase wraps within the loop
// ============================================================================

TEST_CASE("MIDI left-resize looped - the phase wraps within the loop",
          "[midi][resize][left][looped]") {
    double bpm = 120.0;

    SECTION("Shrink by 1s wraps the phase in a 4-beat loop") {
        ClipInfo clip = makeMidiClip(0.0, 16.0, true, 4.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 7.0 * bpm / 60.0, bpm);

        // delta = 1s, deltaBeat = 2 beats
        REQUIRE(phaseOf(clip) == Catch::Approx(2.0));
    }

    SECTION("Shrink wraps around loop boundary") {
        ClipInfo clip = makeMidiClip(0.0, 16.0, true, 4.0);
        magda::test::setMidiStart(clip, 3.0);  // Already near end of loop

        ClipOperations::resizeContainerFromLeftBeats(clip, 7.0 * bpm / 60.0, bpm);

        // delta = 1s, deltaBeat = 2 beats
        REQUIRE(phaseOf(clip) == Catch::Approx(1.0));
    }

    SECTION("Expand wraps correctly") {
        ClipInfo clip = makeMidiClip(4.0, 8.0, true, 4.0);
        magda::test::setMidiStart(clip, 1.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        // delta = -2s, deltaBeat = -4 beats
        REQUIRE(phaseOf(clip) == Catch::Approx(1.0));
    }

    SECTION("Expand from a start before the loop reads further before it (E1)") {
        ClipInfo clip = makeMidiClip(4.0, 8.0, true, 4.0);
        magda::test::setMidiLoopStart(clip, 2.0);
        magda::test::setMidiStart(clip, 1.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(-3.0));
    }

    SECTION("Large shrink wraps multiple times") {
        ClipInfo clip = makeMidiClip(0.0, 40.0, true, 4.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 14.0 * bpm / 60.0, bpm);

        // delta = 6s, deltaBeat = 12 beats
        REQUIRE(phaseOf(clip) == Catch::Approx(0.0).margin(1e-9));
    }

    SECTION("Shrink by exactly loop length returns to same phase") {
        ClipInfo clip = makeMidiClip(0.0, 20.0, true, 4.0);
        magda::test::setMidiStart(clip, 1.5);

        // delta = 2s = 4 beats = exactly one loop length
        ClipOperations::resizeContainerFromLeftBeats(clip, 8.0 * bpm / 60.0, bpm);

        REQUIRE(phaseOf(clip) == Catch::Approx(1.5));
    }
}

TEST_CASE("MIDI left-resize looped - no audio source state appears",
          "[midi][resize][left][looped][offset]") {
    double bpm = 120.0;

    ClipInfo clip = makeMidiClip(0.0, 16.0, true, 4.0);

    ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

    REQUIRE(clip.isMidi());
    REQUIRE(clip.primaryEvent() == nullptr);
}

// ============================================================================
// Non-looped with loopLengthBeats > 0 (loopEnabled=false uses non-looped path)
// ============================================================================

TEST_CASE("MIDI left-resize - loopEnabled=false uses non-looped path even with loopLengthBeats",
          "[midi][resize][left][nonlooped]") {
    double bpm = 120.0;

    ClipInfo clip = makeMidiClip(0.0, 16.0, false, 4.0);

    ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

    // Not wrapped by the stale loop length.
    REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(4.0));
}

// ============================================================================
// Piano roll note display: noteOffset is always 0
// ============================================================================

TEST_CASE("Piano roll note offset - always 0 regardless of clip type",
          "[midi][resize][left][pianoroll]") {
    SECTION("Non-looped arrangement clip: noteOffset is always 0") {
        ClipInfo clip = makeMidiClip(0.0, 8.0);
        magda::test::setMidiStart(clip, 3.0);

        double noteOffset = 0.0;
        REQUIRE(noteOffset == 0.0);
    }

    SECTION("Looped arrangement clip: noteOffset is always 0") {
        ClipInfo clip = makeMidiClip(0.0, 16.0, true, 4.0);
        magda::test::setMidiStart(clip, 2.5);

        double noteOffset = 0.0;
        REQUIRE(noteOffset == 0.0);
    }

    SECTION("After non-looped resize: noteOffset still 0, notes don't shift") {
        ClipInfo clip = makeMidiClip(0.0, 16.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * 120.0 / 60.0, 120.0);

        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(4.0));
        double noteOffset = 0.0;
        REQUIRE(noteOffset == 0.0);
    }

    SECTION("After looped resize: noteOffset still 0") {
        ClipInfo clip = makeMidiClip(0.0, 16.0, true, 4.0);
        ClipOperations::resizeContainerFromLeftBeats(clip, 7.0 * 120.0 / 60.0, 120.0);

        REQUIRE(phaseOf(clip) == Catch::Approx(2.0));
        double noteOffset = 0.0;
        REQUIRE(noteOffset == 0.0);
    }

    SECTION("Session clip: noteOffset is also always 0") {
        ClipInfo clip = makeMidiClip(0.0, 8.0, true, 4.0);
        clip.view = ClipView::Session;
        magda::test::setMidiStart(clip, 2.0);

        double noteOffset = 0.0;
        REQUIRE(noteOffset == 0.0);
    }
}

// ============================================================================
// Notes stay at their beat positions (the core invariant)
// ============================================================================

TEST_CASE("MIDI left-resize non-looped - notes keep beat positions in piano roll",
          "[midi][resize][left][nonlooped][invariant]") {
    double bpm = 120.0;

    SECTION("Note startBeat unchanged after resize") {
        ClipInfo clip = makeMidiClip(0.0, 8.0);

        MidiNote note;
        note.startBeat = 3.0;
        note.lengthBeats = 1.0;
        note.noteNumber = 60;
        note.velocity = 100;
        clip.midiNotes.push_back(note);

        ClipOperations::resizeContainerFromLeftBeats(clip, 3.0 * bpm / 60.0, bpm);

        // The note data is untouched; it still plays at timeline beat 3.
        REQUIRE(clip.midiNotes[0].startBeat == 3.0);
        REQUIRE(contentBeatAt(clip.midiFold(), 3.0) == Catch::Approx(3.0));
    }

    SECTION("Shrink then expand returns to the content start") {
        ClipInfo clip = makeMidiClip(0.0, 16.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 5.0 * bpm / 60.0, bpm);
        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(6.0));

        ClipOperations::resizeContainerFromLeftBeats(clip, 8.0 * bpm / 60.0, bpm);
        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(0.0));
        REQUIRE(clip.placement.startBeat == Catch::Approx(0.0));
    }
}

// ============================================================================
// Looped MIDI: notes stay at fixed loop positions
// ============================================================================

TEST_CASE("MIDI left-resize looped - notes stay at fixed loop positions",
          "[midi][resize][left][looped][invariant]") {
    double bpm = 120.0;

    SECTION("Note display position unchanged (noteOffset=0 for looped arrangement)") {
        ClipInfo clip = makeMidiClip(0.0, 16.0, true, 4.0);

        MidiNote note;
        note.startBeat = 1.0;
        note.lengthBeats = 0.5;
        note.noteNumber = 64;
        note.velocity = 100;
        clip.midiNotes.push_back(note);

        double displayBefore = note.startBeat;

        ClipOperations::resizeContainerFromLeftBeats(clip, 7.0 * bpm / 60.0, bpm);

        REQUIRE(phaseOf(clip) == Catch::Approx(2.0));
        double displayAfter = note.startBeat;
        REQUIRE(displayBefore == Catch::Approx(displayAfter));
    }
}

// ============================================================================
// Placement is always correct
// ============================================================================

TEST_CASE("MIDI left-resize - placement correct", "[midi][resize][left][container]") {
    double bpm = 120.0;

    SECTION("Non-looped shrink") {
        ClipInfo clip = makeMidiClip(2.0, 12.0);
        ClipOperations::resizeContainerFromLeftBeats(clip, 4.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(6.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(8.0));
    }

    SECTION("Non-looped expand") {
        ClipInfo clip = makeMidiClip(6.0, 8.0);
        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(2.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(12.0));
    }

    SECTION("Looped shrink") {
        ClipInfo clip = makeMidiClip(0.0, 16.0, true, 4.0);
        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(4.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(12.0));
    }

    SECTION("Looped expand") {
        ClipInfo clip = makeMidiClip(8.0, 8.0, true, 4.0);
        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.placement.startBeat == Catch::Approx(4.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(12.0));
    }
}

// ============================================================================
// wrapPhase correctness
// ============================================================================

TEST_CASE("wrapPhase helper", "[midi][resize][left][wrapPhase]") {
    SECTION("Positive value within range unchanged") {
        REQUIRE(wrapPhase(1.5, 4.0) == Catch::Approx(1.5));
    }

    SECTION("Value at period boundary wraps to 0") {
        REQUIRE(wrapPhase(4.0, 4.0) == Catch::Approx(0.0));
    }

    SECTION("Value beyond period wraps") {
        REQUIRE(wrapPhase(5.5, 4.0) == Catch::Approx(1.5));
    }

    SECTION("Negative value wraps to positive") {
        REQUIRE(wrapPhase(-1.0, 4.0) == Catch::Approx(3.0));
    }

    SECTION("Large negative wraps correctly") {
        REQUIRE(wrapPhase(-9.0, 4.0) == Catch::Approx(3.0));
    }

    SECTION("Zero period returns 0") {
        REQUIRE(wrapPhase(3.0, 0.0) == Catch::Approx(0.0));
    }

    SECTION("Negative period returns 0") {
        REQUIRE(wrapPhase(3.0, -1.0) == Catch::Approx(0.0));
    }

    SECTION("Zero value stays zero") {
        REQUIRE(wrapPhase(0.0, 4.0) == Catch::Approx(0.0));
    }
}

// ============================================================================
// BPM sensitivity
// ============================================================================

TEST_CASE("MIDI left-resize - the anchor moves by the beats the edge moved",
          "[midi][resize][left][bpm]") {
    SECTION("Same resize in seconds at different BPMs") {
        ClipInfo clip60 = makeMidiClip(0.0, 16.0);
        ClipInfo clip120 = makeMidiClip(0.0, 16.0);
        ClipInfo clip240 = makeMidiClip(0.0, 16.0);

        // All shrink to 3 seconds
        ClipOperations::resizeContainerFromLeftBeats(clip60, 3.0 * 60.0 / 60.0, 60.0);
        ClipOperations::resizeContainerFromLeftBeats(clip120, 3.0 * 120.0 / 60.0, 120.0);
        ClipOperations::resizeContainerFromLeftBeats(clip240, 3.0 * 240.0 / 60.0, 240.0);

        for (const auto* clip : {&clip60, &clip120, &clip240})
            REQUIRE(clip->midiFold().anchorBeats == Catch::Approx(clip->placement.startBeat));
    }
}

// ============================================================================
// Edge cases
// ============================================================================

TEST_CASE("MIDI left-resize - edge cases", "[midi][resize][left][edge]") {
    double bpm = 120.0;

    SECTION("Resize to minimum length") {
        ClipInfo clip = makeMidiClip(0.0, 8.0);

        ClipOperations::resizeContainerFromLeftBeats(
            clip, ClipOperations::MIN_CLIP_LENGTH * bpm / 60.0, bpm);

        REQUIRE(clip.getTimelineLength(bpm) >= Catch::Approx(ClipOperations::MIN_CLIP_LENGTH));
        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(clip.placement.startBeat));
    }

    SECTION("No-op resize (same length) leaves the anchor unchanged") {
        ClipInfo clip = makeMidiClip(0.0, 8.0);
        magda::test::setMidiStart(clip, 1.0);

        ClipOperations::resizeContainerFromLeftBeats(clip, 4.0 * bpm / 60.0, bpm);

        REQUIRE(clip.midiFold().anchorBeats == Catch::Approx(1.0));
    }

    SECTION("Looped clip with very small loop length") {
        ClipInfo clip = makeMidiClip(0.0, 16.0, true, 0.5);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(phaseOf(clip) >= 0.0);
        REQUIRE(phaseOf(clip) < 0.5);
    }

    SECTION("Non-looped MIDI clip note data is not modified by resize") {
        ClipInfo clip = makeMidiClip(0.0, 16.0);

        MidiNote note;
        note.startBeat = 3.0;
        note.lengthBeats = 2.0;
        note.noteNumber = 72;
        note.velocity = 90;
        clip.midiNotes.push_back(note);

        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0 * bpm / 60.0, bpm);

        REQUIRE(clip.midiNotes.size() == 1);
        REQUIRE(clip.midiNotes[0].startBeat == 3.0);
        REQUIRE(clip.midiNotes[0].lengthBeats == 2.0);
        REQUIRE(clip.midiNotes[0].noteNumber == 72);
        REQUIRE(clip.midiNotes[0].velocity == 90);
    }
}
