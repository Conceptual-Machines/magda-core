// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/pianoroll/NoteComponent.hpp"
#include "magda/daw/ui/components/pianoroll/PianoRollGridComponent.hpp"

/**
 * @file test_piano_roll_notes_outside_clip_juce.cpp
 * @brief The clip's span decides what plays, not which notes the piano roll shows.
 */

using namespace magda;

namespace {

constexpr double kBpm = 120.0;

class PianoRollNotesOutsideClipTest final : public juce::UnitTest {
  public:
    PianoRollNotesOutsideClipTest()
        : juce::UnitTest("Piano roll notes outside the clip", "magda") {}

    void runTest() override {
        beginTest("A clip trimmed from the left still shows the notes before its start");
        magda::test::resetJuceProjectState();

        const TrackId track = TrackManager::getInstance().createTrack("MIDI");
        auto& cm = ClipManager::getInstance();
        const ClipId clipId = cm.createMidiClipBeats(track, 0.0, 16.0);
        auto* clip = cm.getClip(clipId);
        expect(clip != nullptr);
        for (int i = 0; i < 16; ++i)
            cm.addMidiNote(clipId, MidiNote{48 + i, 100, static_cast<double>(i), 2.0});

        ClipOperations::resizeContainerFromLeft(*clip, 12.0 * 60.0 / kBpm, kBpm);
        expectEquals(clip->placement.startBeat, 4.0);
        expectEquals(static_cast<int>(clip->midiNotes.size()), 16);

        PianoRollGridComponent grid;
        grid.setBounds(0, 0, 2000, 1200);
        grid.setPixelsPerBeat(40.0);
        grid.setClipStartBeats(clip->placement.startBeat);
        grid.setClipLengthBeats(clip->placement.lengthBeats);
        grid.setClip(clipId);

        int shown = 0;
        double lastNoteWidth = 0.0;
        for (auto* child : grid.getChildren()) {
            auto* note = dynamic_cast<NoteComponent*>(child);
            if (note == nullptr || !note->isVisible())
                continue;
            ++shown;
            if (note->getNoteIndex() == 15)
                lastNoteWidth = note->getWidth();
        }
        expectEquals(shown, 16);

        // The last note runs past the clip's end and is drawn whole.
        expectEquals(lastNoteWidth, 2.0 * 40.0);

        magda::test::resetJuceProjectState();
    }
};

PianoRollNotesOutsideClipTest pianoRollNotesOutsideClipTest;

}  // namespace
