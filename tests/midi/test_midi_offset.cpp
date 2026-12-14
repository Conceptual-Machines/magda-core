// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/ClipInfo.hpp"
#include "magda/daw/core/ClipManager.hpp"

/**
 * Tests for MIDI content offset functionality
 *
 * These tests verify:
 * - Offset shifts the visible/playable portion of notes
 * - Split operation sets offset correctly for non-destructive trim
 * - Notes before offset are handled correctly
 * - Arrangement preview accounts for offset
 */

TEST_CASE("MidiOffset - Basic offset behavior", "[midi][offset]") {
    using namespace magda;

    SECTION("Offset shifts visible note window") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 8.0);
        clip.midiAnchorBeats = 0.0;

        // Add notes at beats 0, 1, 2, 3, 4, 5
        for (int i = 0; i < 6; i++) {
            MidiNote note;
            note.startBeat = static_cast<double>(i);
            note.lengthBeats = 0.5;
            note.noteNumber = 60;
            note.velocity = 100;
            clip.midiNotes.push_back(note);
        }

        REQUIRE(clip.midiNotes.size() == 6);

        // With offset = 0, all notes within clip length are visible
        double clipLengthInBeats = clip.placement.lengthBeats;
        int visibleCount = 0;
        for (const auto& note : clip.midiNotes) {
            if (note.startBeat >= clip.midiAnchorBeats &&
                note.startBeat < clip.midiAnchorBeats + clipLengthInBeats) {
                visibleCount++;
            }
        }
        REQUIRE(visibleCount == 6);  // All notes visible

        // Set offset = 2, now only notes 2-5 should be in visible range
        clip.midiAnchorBeats = 2.0;
        visibleCount = 0;
        for (const auto& note : clip.midiNotes) {
            if (note.startBeat >= clip.midiAnchorBeats &&
                note.startBeat < clip.midiAnchorBeats + clipLengthInBeats) {
                visibleCount++;
            }
        }
        REQUIRE(visibleCount == 4);  // Notes at beats 2, 3, 4, 5
    }

    SECTION("Offset doesn't modify note data") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 8.0);
        clip.midiAnchorBeats = 0.0;

        MidiNote note;
        note.startBeat = 2.5;
        note.lengthBeats = 1.0;
        note.noteNumber = 64;
        note.velocity = 80;
        clip.midiNotes.push_back(note);

        double originalBeat = clip.midiNotes[0].startBeat;

        // Change offset
        clip.midiAnchorBeats = 3.0;

        // Note position unchanged
        REQUIRE(clip.midiNotes[0].startBeat == originalBeat);
        REQUIRE(clip.midiNotes[0].startBeat == 2.5);
    }
}

TEST_CASE("MidiOffset - Split operation (destructive)", "[midi][offset][split]") {
    using namespace magda;

    SECTION("Destructive split partitions notes between clips") {
        // Reset ClipManager state
        ClipManager::getInstance().shutdown();

        ClipId clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 8.0);
        REQUIRE(clipId != INVALID_CLIP_ID);

        auto* clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);

        // Add notes at beats 0, 2, 4, 6
        for (int i = 0; i < 4; i++) {
            MidiNote note;
            note.startBeat = static_cast<double>(i * 2);
            note.lengthBeats = 1.0;
            note.noteNumber = 60 + i;
            note.velocity = 100;
            clip->midiNotes.push_back(note);
        }

        REQUIRE(clip->midiNotes.size() == 4);
        REQUIRE(clip->midiAnchorBeats == 0.0);

        ClipId rightClipId = ClipManager::getInstance().splitClipAtBeat(clipId, 4.0);
        REQUIRE(rightClipId != INVALID_CLIP_ID);

        const auto* leftClip = ClipManager::getInstance().getClip(clipId);
        const auto* rightClip = ClipManager::getInstance().getClip(rightClipId);

        REQUIRE(leftClip != nullptr);
        REQUIRE(rightClip != nullptr);

        // Left clip: notes before beat 4 (beats 0, 2)
        REQUIRE(leftClip->placement.lengthBeats == Catch::Approx(4.0));
        REQUIRE(leftClip->midiNotes.size() == 2);
        REQUIRE(leftClip->midiNotes[0].startBeat == Catch::Approx(0.0));
        REQUIRE(leftClip->midiNotes[1].startBeat == Catch::Approx(2.0));

        // Right clip: notes at/after beat 4 (beats 4, 6), read from its anchor at beat 4
        REQUIRE(rightClip->placement.lengthBeats == Catch::Approx(4.0));
        REQUIRE(rightClip->midiAnchorBeats == Catch::Approx(4.0));
        REQUIRE(rightClip->midiNotes.size() == 2);
        REQUIRE(rightClip->midiNotes[0].startBeat == Catch::Approx(4.0));
        REQUIRE(rightClip->midiNotes[1].startBeat == Catch::Approx(6.0));
    }
}

TEST_CASE("MidiOffset - Display position calculation", "[midi][offset][display]") {
    using namespace magda;

    SECTION("Notes shift left by offset amount in display") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(20.0, 8.0);
        clip.midiAnchorBeats = 2.0;  // Skip first 2 beats

        MidiNote note;
        note.startBeat = 3.0;  // Relative to clip start
        note.lengthBeats = 1.0;
        note.noteNumber = 60;
        note.velocity = 100;
        clip.midiNotes.push_back(note);

        // Absolute display position: clipStartBeats + note.startBeat - clip.midiAnchorBeats
        double clipStartBeats = clip.placement.startBeat;
        double displayBeat = clipStartBeats + note.startBeat - clip.midiAnchorBeats;

        // 20 + 3 - 2 = 21
        REQUIRE(displayBeat == 21.0);
    }

    SECTION("Note before offset should be identified") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 8.0);
        clip.midiAnchorBeats = 3.0;

        // Note at beat 2 (before offset at 3)
        MidiNote noteBeforeOffset;
        noteBeforeOffset.startBeat = 2.0;
        noteBeforeOffset.lengthBeats = 0.5;
        noteBeforeOffset.noteNumber = 60;
        clip.midiNotes.push_back(noteBeforeOffset);

        // Note at beat 4 (after offset at 3)
        MidiNote noteAfterOffset;
        noteAfterOffset.startBeat = 4.0;
        noteAfterOffset.lengthBeats = 0.5;
        noteAfterOffset.noteNumber = 64;
        clip.midiNotes.push_back(noteAfterOffset);

        // Check which notes are before offset
        bool note0BeforeOffset = clip.midiNotes[0].startBeat < clip.midiAnchorBeats;
        bool note1BeforeOffset = clip.midiNotes[1].startBeat < clip.midiAnchorBeats;

        REQUIRE(note0BeforeOffset == true);   // Note at 2 < offset 3
        REQUIRE(note1BeforeOffset == false);  // Note at 4 >= offset 3
    }
}

TEST_CASE("MidiOffset - Arrangement preview with offset", "[midi][offset][preview]") {
    using namespace magda;

    SECTION("Preview shows only visible notes within offset range") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 4.0);
        clip.midiAnchorBeats = 2.0;

        // Add notes at beats 0, 1, 2, 3, 4, 5
        for (int i = 0; i < 6; i++) {
            MidiNote note;
            note.startBeat = static_cast<double>(i);
            note.lengthBeats = 0.5;
            note.noteNumber = 60 + i;
            note.velocity = 100;
            clip.midiNotes.push_back(note);
        }

        double clipLengthInBeats = clip.placement.lengthBeats;

        // Calculate visible notes for preview
        std::vector<int> visibleIndices;
        for (size_t i = 0; i < clip.midiNotes.size(); i++) {
            const auto& note = clip.midiNotes[i];
            double displayStart = note.startBeat - clip.midiAnchorBeats;
            double displayEnd = displayStart + note.lengthBeats;

            // Note is visible if it overlaps [0, clipLengthInBeats]
            if (!(displayEnd <= 0 || displayStart >= clipLengthInBeats)) {
                visibleIndices.push_back(i);
            }
        }

        // With offset=2, visible range is [2, 6) in original coordinates
        // which maps to [0, 4) in display coordinates
        // Notes 2, 3, 4, 5 should be visible
        REQUIRE(visibleIndices.size() == 4);
        REQUIRE(visibleIndices[0] == 2);
        REQUIRE(visibleIndices[1] == 3);
        REQUIRE(visibleIndices[2] == 4);
        REQUIRE(visibleIndices[3] == 5);
    }

    SECTION("Split clips show different content in preview") {
        // Simulate split scenario: L, C, R clips from same source
        ClipInfo sourceClip;
        sourceClip.setMidiContent();
        sourceClip.setPlacementBeats(0.0, 12.0);
        sourceClip.midiAnchorBeats = 0.0;

        // Add notes at beats 0, 2, 4, 6, 8, 10
        for (int i = 0; i < 6; i++) {
            MidiNote note;
            note.startBeat = static_cast<double>(i * 2);
            note.lengthBeats = 1.0;
            note.noteNumber = 60 + i;  // C, D, E, F, G, A
            note.velocity = 100;
            sourceClip.midiNotes.push_back(note);
        }

        // L: beats 0-4, offset 0
        ClipInfo leftClip = sourceClip;
        leftClip.setPlacementBeats(0.0, 4.0);
        leftClip.midiAnchorBeats = 0.0;

        // C: beats 4-8, offset 4
        ClipInfo centerClip = sourceClip;
        centerClip.setPlacementBeats(4.0, 4.0);
        centerClip.midiAnchorBeats = 4.0;

        // R: beats 8-12, offset 8
        ClipInfo rightClip = sourceClip;
        rightClip.setPlacementBeats(8.0, 4.0);
        rightClip.midiAnchorBeats = 8.0;

        // Find which notes are visible in each clip's preview
        auto getVisibleNoteIndices = [](const ClipInfo& clip) {
            std::vector<int> indices;
            double clipLengthInBeats = clip.placement.lengthBeats;
            for (size_t i = 0; i < clip.midiNotes.size(); i++) {
                const auto& note = clip.midiNotes[i];
                double displayStart = note.startBeat - clip.midiAnchorBeats;
                double displayEnd = displayStart + note.lengthBeats;
                if (!(displayEnd <= 0 || displayStart >= clipLengthInBeats)) {
                    indices.push_back(i);
                }
            }
            return indices;
        };

        auto leftVisible = getVisibleNoteIndices(leftClip);
        auto centerVisible = getVisibleNoteIndices(centerClip);
        auto rightVisible = getVisibleNoteIndices(rightClip);

        // L clip: shows notes 0, 1 (C, D)
        REQUIRE(leftVisible.size() == 2);
        REQUIRE(leftVisible[0] == 0);
        REQUIRE(leftVisible[1] == 1);

        // C clip: shows notes 2, 3 (E, F)
        REQUIRE(centerVisible.size() == 2);
        REQUIRE(centerVisible[0] == 2);
        REQUIRE(centerVisible[1] == 3);

        // R clip: shows notes 4, 5 (G, A)
        REQUIRE(rightVisible.size() == 2);
        REQUIRE(rightVisible[0] == 4);
        REQUIRE(rightVisible[1] == 5);

        // Verify they show DIFFERENT notes (different pitch numbers)
        int leftFirstNote = leftClip.midiNotes[leftVisible[0]].noteNumber;
        int centerFirstNote = centerClip.midiNotes[centerVisible[0]].noteNumber;
        int rightFirstNote = rightClip.midiNotes[rightVisible[0]].noteNumber;

        REQUIRE(leftFirstNote == 60);    // C
        REQUIRE(centerFirstNote == 62);  // E
        REQUIRE(rightFirstNote == 64);   // G

        // They should all be different
        REQUIRE(leftFirstNote != centerFirstNote);
        REQUIRE(centerFirstNote != rightFirstNote);
        REQUIRE(leftFirstNote != rightFirstNote);
    }
}

TEST_CASE("MidiOffset - Edge cases", "[midi][offset][edge]") {
    using namespace magda;

    SECTION("Offset equals clip length shows no notes") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 4.0);
        clip.midiAnchorBeats = 4.0;  // Same as clip length

        MidiNote note;
        note.startBeat = 2.0;
        note.lengthBeats = 1.0;
        note.noteNumber = 60;
        clip.midiNotes.push_back(note);

        double clipLengthInBeats = 4.0;

        // No notes should be visible (all before visible range)
        int visibleCount = 0;
        for (const auto& n : clip.midiNotes) {
            if (n.startBeat >= clip.midiAnchorBeats &&
                n.startBeat < clip.midiAnchorBeats + clipLengthInBeats) {
                visibleCount++;
            }
        }

        REQUIRE(visibleCount == 0);
    }

    SECTION("A negative anchor starts the content into the clip") {
        // A clip stretched left past its first note reads from before the content.
        ClipManager::getInstance().shutdown();

        ClipId clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 8.0);
        REQUIRE(clipId != INVALID_CLIP_ID);

        ClipManager::getInstance().setClipMidiAnchor(clipId, -2.0);

        const auto* clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);
        REQUIRE(clip->midiAnchorBeats == -2.0);
        REQUIRE(contentBeatAt(clip->midiFold(), 2.0) == Catch::Approx(0.0));
    }

    SECTION("Partial note visibility at offset boundary") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 4.0);
        clip.midiAnchorBeats = 2.0;

        // Note that starts before offset but extends into visible range
        MidiNote note;
        note.startBeat = 1.5;    // Starts before offset (2.0)
        note.lengthBeats = 1.0;  // Ends at 2.5 (after offset)
        note.noteNumber = 60;
        clip.midiNotes.push_back(note);

        double clipLengthInBeats = 4.0;
        double displayStart = note.startBeat - clip.midiAnchorBeats;  // 1.5 - 2.0 = -0.5
        double displayEnd = displayStart + note.lengthBeats;          // -0.5 + 1.0 = 0.5

        // Note should be partially visible (clips to [0, clipLengthInBeats])
        double visibleStart = std::max(0.0, displayStart);
        double visibleEnd = std::min(clipLengthInBeats, displayEnd);

        REQUIRE(visibleStart == 0.0);
        REQUIRE(visibleEnd == 0.5);
        REQUIRE(visibleEnd > visibleStart);  // Note is visible
    }
}
