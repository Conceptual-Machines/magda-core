// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/ui/components/common/EditTool.hpp"

namespace {

using namespace magda;

/** @brief The active tool follows the user's keys, each surface its own (#3871). */
class EditToolKeysTest final : public juce::UnitTest {
  public:
    EditToolKeysTest() : juce::UnitTest("Edit Tool Keys", "magda") {}

    void runTest() override {
        test::runWithCleanJuceState([this] { testRemappedKeyPicksPerSurface(); });
        test::runWithCleanJuceState([this] { testReleasingAltKeepsAnAltKeysPick(); });
        EditToolKeys::getInstance().set({});
    }

  private:
    void testRemappedKeyPicksPerSurface() {
        beginTest("A remapped key picks each surface's own tool");

        EditToolKeyMap keys;
        keys.removeKey(EditSurface::Arrangement, EditTool::Slice, 0);
        keys.addKey(EditSurface::Arrangement, EditTool::Slice, juce::KeyPress('b'));
        keys.addKey(EditSurface::MidiEditor, EditTool::Pencil, juce::KeyPress('b'));
        EditToolKeys::getInstance().set(keys);

        EditToolState arrangement(EditSurface::Arrangement);
        EditToolState midi(EditSurface::MidiEditor);
        expect(arrangement.handleKeyPressed(juce::KeyPress('b')));
        expect(midi.handleKeyPressed(juce::KeyPress('b')));
        expect(arrangement.getTool() == EditTool::Slice, "Slice in the arrangement");
        expect(midi.getTool() == EditTool::Pencil, "Pencil in the piano roll");

        expect(!arrangement.handleKeyPressed(juce::KeyPress('3')), "The old key is free");
        expect(arrangement.getTool() == EditTool::Slice);
    }

    void testReleasingAltKeepsAnAltKeysPick() {
        beginTest("Releasing Alt keeps the tool an Alt key picked");

        EditToolKeyMap keys;
        const juce::KeyPress altG('g', juce::ModifierKeys::altModifier, 0);
        keys.addKey(EditSurface::MidiEditor, EditTool::Glue, altG);
        EditToolKeys::getInstance().set(keys);

        EditToolState midi(EditSurface::MidiEditor);
        midi.setAltHeld(true);
        expect(midi.getTool() == EditTool::Pencil);
        expect(midi.handleKeyPressed(altG));
        midi.setAltHeld(false);
        expect(midi.getTool() == EditTool::Glue);
    }
};

EditToolKeysTest editToolKeysTest;

}  // namespace
