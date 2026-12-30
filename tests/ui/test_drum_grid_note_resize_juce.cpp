// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <vector>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/ui/components/pianoroll/NoteComponent.hpp"
#include "magda/daw/ui/panels/content/DrumGridClipContent.hpp"

/**
 * @file test_drum_grid_note_resize_juce.cpp
 * @brief Dragging a drum note's edge commits what the drag previews.
 */

using namespace magda;

namespace {

void collectNotes(juce::Component& parent, std::vector<NoteComponent*>& notes) {
    for (auto* child : parent.getChildren()) {
        if (auto* note = dynamic_cast<NoteComponent*>(child))
            notes.push_back(note);
        collectNotes(*child, notes);
    }
}

juce::MouseEvent eventOn(NoteComponent& note, juce::Point<int> inGrid,
                         juce::Point<int> downInGrid) {
    const auto position = note.getLocalPoint(note.getParentComponent(), inGrid).toFloat();
    const auto down = note.getLocalPoint(note.getParentComponent(), downInGrid).toFloat();
    const auto now = juce::Time::getCurrentTime();
    return {juce::Desktop::getInstance().getMainMouseSource(),
            position,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
            1.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            &note,
            &note,
            now,
            down,
            now,
            1,
            inGrid != downInGrid};
}

class DrumGridNoteResizeTest final : public juce::UnitTest {
  public:
    DrumGridNoteResizeTest() : juce::UnitTest("Drum Grid Note Resize", "magda") {}

    void runTest() override {
        beginTest("A left trim moves the start and keeps the end");
        dragEdge(true, {0}, 0.5, {{1.5, 0.5}, {4.0, 2.0}});

        beginTest("A left trim resizes the whole selection");
        dragEdge(true, {0, 1}, 0.5, {{1.5, 0.5}, {4.5, 1.5}});

        beginTest("A right drag resizes the whole selection");
        dragEdge(false, {0, 1}, 1.0, {{1.0, 2.0}, {4.0, 3.0}});
    }

  private:
    struct Span {
        double startBeat;
        double lengthBeats;
    };

    /// Drags an edge of the note at beat 1, with the notes at @p selected selected.
    void dragEdge(bool leftEdge, const std::vector<size_t>& selected, double beats,
                  const std::vector<Span>& expected) {
        magda::test::runWithCleanJuceState([&] {
            auto& clips = ClipManager::getInstance();
            const auto track = TrackManager::getInstance().createTrack("Drums");
            const auto clipId = clips.createMidiClipBeats(track, 0.0, 16.0);
            clips.addMidiNote(clipId, MidiNote{36, 100, 1.0, 1.0});
            clips.addMidiNote(clipId, MidiNote{38, 100, 4.0, 2.0});

            daw::ui::DrumGridClipContent content;
            content.setSize(1600, 600);
            content.setClip(clipId);
            UndoManager::getInstance().clearHistory();

            std::vector<NoteComponent*> notes;
            collectNotes(content, notes);
            expectEquals(static_cast<int>(notes.size()), 2);
            if (notes.size() != 2)
                return;
            for (auto* note : notes)
                note->setSelected(std::ranges::find(selected, note->getNoteIndex()) !=
                                  selected.end());

            auto& dragged = *notes[0];
            const double pixelsPerBeat = (notes[1]->getX() - notes[0]->getX()) / 3.0;
            const auto bounds = dragged.getBounds();
            const juce::Point<int> down{leftEdge ? bounds.getX() + 1 : bounds.getRight() - 2,
                                        bounds.getCentreY()};
            const auto to = down.translated(juce::roundToInt(beats * pixelsPerBeat), 0);
            dragged.mouseDown(eventOn(dragged, down, down));
            dragged.mouseDrag(eventOn(dragged, to, down));

            const auto previewed = notes[1]->getBounds();
            dragged.mouseUp(eventOn(dragged, to, down));

            const auto& committed = clips.getClip(clipId)->midiNotes;
            for (size_t i = 0; i < expected.size(); ++i) {
                expectWithinAbsoluteError(committed[i].startBeat, expected[i].startBeat, 1.0e-6);
                expectWithinAbsoluteError(committed[i].lengthBeats, expected[i].lengthBeats,
                                          1.0e-6);
            }
            expectWithinAbsoluteError(static_cast<double>(previewed.getX() - bounds.getX()),
                                      (committed[1].startBeat - 1.0) * pixelsPerBeat, 2.0);

            expect(UndoManager::getInstance().undo());
            expectEquals(committed[0].startBeat, 1.0);
            expectEquals(committed[0].lengthBeats, 1.0);
            expectEquals(committed[1].startBeat, 4.0);
            expectEquals(committed[1].lengthBeats, 2.0);
            expect(!UndoManager::getInstance().canUndo());
        });
    }
};

DrumGridNoteResizeTest drumGridNoteResizeTest;

}  // namespace
