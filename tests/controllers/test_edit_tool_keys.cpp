// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/state/EditToolKeys.hpp"

using namespace magda;

namespace {

/** @brief A key as the window sends it, with its character. */
juce::KeyPress typed(char c, int modifiers = 0) {
    return {static_cast<int>(juce::CharacterFunctions::toUpperCase(c)),
            juce::ModifierKeys(modifiers), static_cast<juce::juce_wchar>(c)};
}

}  // namespace

TEST_CASE("EditToolKeyMap: the defaults are 1 onwards in toolbar order", "[keymap][3871]") {
    const EditToolKeyMap keys;
    for (const auto surface : {EditSurface::Arrangement, EditSurface::MidiEditor}) {
        CHECK(keys.toolFor(surface, typed('1')) == EditTool::Pointer);
        CHECK(keys.toolFor(surface, typed('5')) == EditTool::Erase);
    }
    CHECK(keys.toolFor(EditSurface::Arrangement, typed('6')) == EditTool::Move);
    CHECK(keys.toolFor(EditSurface::Arrangement, typed('7')) == EditTool::Range);
    CHECK_FALSE(keys.toolFor(EditSurface::MidiEditor, typed('6')));
    CHECK(keys.toolFor(EditSurface::AudioEditor, typed('3')) == EditTool::Marker);
    CHECK(keys.toolFor(EditSurface::GainEnvelope, typed('1')) == EditTool::Line);
    CHECK_FALSE(keys.toolFor(EditSurface::GainEnvelope, typed('4')));
    CHECK_FALSE(
        keys.toolFor(EditSurface::Arrangement, typed('1', juce::ModifierKeys::commandModifier)));
    CHECK(keys.toVar().isVoid());
}

TEST_CASE("EditToolKeyMap: one key picks a different tool on each surface", "[keymap][3871]") {
    EditToolKeyMap keys;
    keys.addKey(EditSurface::Arrangement, EditTool::Slice, typed('b'));
    keys.addKey(EditSurface::MidiEditor, EditTool::Pencil, typed('b'));

    CHECK(keys.toolFor(EditSurface::Arrangement, typed('b')) == EditTool::Slice);
    CHECK(keys.toolFor(EditSurface::MidiEditor, typed('b')) == EditTool::Pencil);
    CHECK_FALSE(keys.toolFor(EditSurface::AudioEditor, typed('b')));
    // Added beside the default, once however often it is recorded.
    keys.addKey(EditSurface::Arrangement, EditTool::Slice, typed('b'));
    CHECK(keys.keysFor(EditSurface::Arrangement, EditTool::Slice).size() == 2);
}

TEST_CASE("EditToolKeyMap: remapped and cleared keys survive a save", "[keymap][3871]") {
    EditToolKeyMap keys;
    keys.removeKey(EditSurface::Arrangement, EditTool::Glue, 0);
    keys.removeKey(EditSurface::MidiEditor, EditTool::Erase, 0);
    keys.addKey(EditSurface::MidiEditor, EditTool::Erase,
                typed('x', juce::ModifierKeys::shiftModifier));
    keys.addKey(EditSurface::MidiEditor, EditTool::Erase, juce::KeyPress(juce::KeyPress::F5Key));

    EditToolKeyMap loaded;
    loaded.loadFromVar(juce::JSON::parse(juce::JSON::toString(keys.toVar())));

    CHECK(loaded.keysFor(EditSurface::Arrangement, EditTool::Glue).empty());
    CHECK_FALSE(loaded.toolFor(EditSurface::Arrangement, typed('4')));
    CHECK(loaded.toolFor(EditSurface::MidiEditor, typed('x', juce::ModifierKeys::shiftModifier)) ==
          EditTool::Erase);
    CHECK(loaded.toolFor(EditSurface::MidiEditor, juce::KeyPress(juce::KeyPress::F5Key)) ==
          EditTool::Erase);
    CHECK_FALSE(loaded.toolFor(EditSurface::MidiEditor, typed('5')));
    CHECK(loaded.toolFor(EditSurface::MidiEditor, typed('4')) == EditTool::Glue);

    loaded.loadFromVar({});
    CHECK(loaded.toVar().isVoid());
}
