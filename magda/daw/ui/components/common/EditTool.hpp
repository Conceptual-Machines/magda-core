// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <optional>

#include "../../state/EditToolKeys.hpp"

namespace magda {

/**
 * @brief One surface's active edit tool: the MIDI editor and the arrangement each own one.
 *
 * EditToolKeys holds the keys that pick one; holding a key past kHoldMs makes the swap temporary.
 */
class EditToolState : public juce::ChangeBroadcaster {
  public:
    /** Shared by the piano roll, the drum grid and their toolbar. */
    static EditToolState& midiEditor();
    static EditToolState& arrangement();
    /** The audio editor's envelope tools (#3064). */
    static EditToolState& audioEditor();
    /** The audio editor's sample view: the pointer, the warp-marker and the label tools. */
    static EditToolState& sampleEditor();

    explicit EditToolState(EditSurface surface) : surface_(surface) {}

    EditSurface getSurface() const {
        return surface_;
    }

    EditTool getTool() const {
        return tool_;
    }
    /** @brief The tool under a held Alt, which shows the Pencil meanwhile. */
    EditTool getPickedTool() const {
        return altSwapped_ ? toolBeforeAlt_ : tool_;
    }
    void setTool(EditTool tool);

    /** Returns true when @p key is one of the surface's tool keys. */
    bool handleKeyPressed(const juce::KeyPress& key);
    /** Call from keyStateChanged so a held tool key reverts on release. */
    void handleKeyStateChanged();
    /** Option/Alt held over a grid swaps to the Pencil until it is released. */
    void setAltHeld(bool held);

  private:
    static constexpr juce::uint32 kHoldMs = 350;

    const EditSurface surface_;
    EditTool tool_ = EditTool::Pointer;
    EditTool toolBeforeHold_ = EditTool::Pointer;
    int heldKeyCode_ = 0;
    bool altSwapped_ = false;
    EditTool toolBeforeAlt_ = EditTool::Pointer;
    juce::uint32 heldSinceMs_ = 0;
};

/** @brief Cursor a tool shows over its targets; nullopt keeps the pointer's own. */
std::optional<juce::MouseCursor> cursorForEditTool(EditTool tool);

}  // namespace magda
