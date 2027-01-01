// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "EditTool.hpp"
#include "EditToolbar.hpp"
#include "SvgButton.hpp"

namespace magda {

inline const EditToolList kArrangementTools{
    {EditTool::Pointer, "Pointer: move clips by their top half, select time in the bottom half"},
    {EditTool::Pencil, "Pencil: draw a MIDI clip on an empty lane"},
    {EditTool::Slice, "Slice: split a clip where you click"},
    {EditTool::Glue, "Glue: join a clip to the next one on its track"},
    {EditTool::Erase, "Erase: click or sweep over clips"},
    {EditTool::Move, "Move: drag anywhere on a clip to move it"},
    {EditTool::Range, "Range: drag anywhere to select time"},
};

/** @brief Opens @p tools in a popup over @p screenArea; a pick or a tool key closes it. */
void showEditToolPalette(EditToolState& state, const EditToolList& tools,
                         juce::Rectangle<int> screenArea);

/** @brief Shows @p state's tool; a click opens the palette under it. */
class CurrentEditToolButton final : public SvgButton, private juce::ChangeListener {
  public:
    CurrentEditToolButton(EditToolState& state, const EditToolList& tools);
    ~CurrentEditToolButton() override;

  private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void showTool();

    EditToolState& state_;
    EditToolList tools_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CurrentEditToolButton)
};

}  // namespace magda
