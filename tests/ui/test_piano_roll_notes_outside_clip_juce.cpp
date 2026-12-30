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
 * @brief The clip's span decides what plays, not which notes the piano roll shows; the notes
 *        it does not play are dimmed.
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

        ClipOperations::resizeContainerFromLeftBeats(*clip, 12.0, kBpm);
        expectEquals(clip->placement.startBeat, 4.0);
        expectEquals(static_cast<int>(clip->midiNotes.size()), 16);

        PianoRollGridComponent grid;
        grid.setBounds(0, 0, 2000, 1200);
        grid.setPixelsPerBeat(40.0);
        grid.setClipStartBeats(clip->placement.startBeat);
        grid.setClipLengthBeats(clip->placement.lengthBeats);
        grid.setClip(clipId);

        int shown = 0;
        int dimmed = 0;
        double lastNoteWidth = 0.0;
        for (auto* child : grid.getChildren()) {
            auto* note = dynamic_cast<NoteComponent*>(child);
            if (note == nullptr || !note->isVisible())
                continue;
            ++shown;
            if (note->getNoteIndex() == 15)
                lastNoteWidth = note->getWidth();
            // Notes 0 to 2 end by beat 4, where the clip starts reading, so it never plays them.
            const bool played = note->getNoteIndex() >= 3;
            expect((note->getAlpha() < 1.0f) == !played);
            dimmed += played ? 0 : 1;
        }
        expectEquals(shown, 16);
        expectEquals(dimmed, 3);

        // The last note runs past the clip's end and is drawn whole.
        expectEquals(lastNoteWidth, 2.0 * 40.0);

        magda::test::resetJuceProjectState();

        beginTest("A bent note is clicked where it plays, on either strike");
        {
            const TrackId bentTrack = TrackManager::getInstance().createTrack("Bent");
            const ClipId bentId = cm.createMidiClipBeats(bentTrack, 0.0, 4.0);
            cm.addMidiNote(bentId, MidiNote{60, 100, 1.0, 0.25});
            // There and back strikes the note written at 1 at beats 0.5 and 3.5.
            auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::ThereAndBack);
            bend.on = true;
            cm.setTimeBend(bentId, bend);

            PianoRollGridComponent bentGrid;
            bentGrid.setBounds(0, 0, 2000, 3000);
            bentGrid.setPixelsPerBeat(40.0);
            bentGrid.setClipLengthBeats(4.0);
            bentGrid.setClip(bentId);

            NoteComponent* note = nullptr;
            for (auto* child : bentGrid.getChildren())
                if (auto* candidate = dynamic_cast<NoteComponent*>(child))
                    note = candidate;
            expect(note != nullptr);
            if (note == nullptr)
                return;
            expectWithinAbsoluteError(note->getPlayedOffset(), -0.5, 1e-6);
            expectEquals(cm.getClip(bentId)->midiNotes[0].startBeat, 1.0);
            expectEquals(note->getAlpha(), 1.0f);

            const auto first = note->getBounds();
            const auto second = first.translated(3 * 40, 0).getCentre();
            expect(!note->isSelected());
            const auto now = juce::Time::getCurrentTime();
            const juce::MouseEvent press(
                juce::Desktop::getInstance().getMainMouseSource(), second.toFloat(),
                juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
                &bentGrid, &bentGrid, now, second.toFloat(), now, 1, false);
            bentGrid.mouseDown(press);
            bentGrid.mouseUp(press);
            expect(note->isSelected());

            const auto strikeAt = [&](juce::Point<int> position) {
                note->setSelected(false);
                const juce::MouseEvent click(
                    juce::Desktop::getInstance().getMainMouseSource(), position.toFloat(),
                    juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
                    &bentGrid, &bentGrid, now, position.toFloat(), now, 1, false);
                bentGrid.mouseDown(click);
                bentGrid.mouseUp(click);
                return note->isSelected();
            };

            // The dim mark at the written position selects the note too.
            const auto mark = first.translated(20, 0);
            expect(strikeAt(mark.getCentre()));

            // Dragged by its dim mark, from near its edge, the note follows the mouse and its
            // swing is worked out as it goes; it is neither thrown nor resized.
            const auto eventAt = [&](juce::Point<int> position, juce::Point<int> down) {
                return juce::MouseEvent(
                    juce::Desktop::getInstance().getMainMouseSource(), position.toFloat(),
                    juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
                    &bentGrid, &bentGrid, now, down.toFloat(), now, 1, position != down);
            };
            double movedTo = -1.0;
            int movedPitch = -1;
            bool resized = false;
            bentGrid.onNoteMoved = [&](ClipId, size_t, double beat, int pitch) {
                movedTo = beat;
                movedPitch = pitch;
            };
            bentGrid.onNotesResized = [&](ClipId, const std::vector<size_t>&, double, bool) {
                resized = true;
            };
            bentGrid.setSnapEnabled(false);
            const auto down = mark.getTopLeft().translated(1, 2);
            bentGrid.mouseDown(eventAt(down, down));
            for (int x = 1; x <= 40; ++x) {
                bentGrid.mouseDrag(eventAt(down.translated(x, 0), down));
                // Written at 1 + x / 40, the first strike is at half that.
                expectWithinAbsoluteError(static_cast<double>(note->getX()), first.getX() + x / 2.0,
                                          1.01);
                expectEquals(note->getY(), first.getY());
                expectEquals(note->getWidth(), first.getWidth());
            }
            // The other strike has moved with it, before the note is dropped.
            bentGrid.mouseUp(eventAt(down.translated(40, 0), down));
            expect(!resized);
            expectWithinAbsoluteError(movedTo, 2.0, 1.0e-6);
            expectEquals(movedPitch, 60);
            expect(strikeAt(second.translated(-20, 0)));
            expect(!strikeAt(second));
        }
        magda::test::resetJuceProjectState();
    }
};

PianoRollNotesOutsideClipTest pianoRollNotesOutsideClipTest;

}  // namespace
