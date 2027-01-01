// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "EditTool.hpp"

#include "../../themes/CursorManager.hpp"

namespace magda {

EditToolState& EditToolState::midiEditor() {
    static EditToolState instance(EditSurface::MidiEditor);
    return instance;
}

EditToolState& EditToolState::arrangement() {
    static EditToolState instance(EditSurface::Arrangement);
    return instance;
}

EditToolState& EditToolState::audioEditor() {
    // The envelope has no pointer tool; the line is where it starts.
    static EditToolState instance(EditSurface::GainEnvelope);
    static const bool started = (instance.tool_ = EditTool::Line, true);
    juce::ignoreUnused(started);
    return instance;
}

EditToolState& EditToolState::sampleEditor() {
    static EditToolState instance(EditSurface::AudioEditor);
    return instance;
}

void EditToolState::setTool(EditTool tool) {
    if (tool == tool_)
        return;
    tool_ = tool;
    sendChangeMessage();
}

void EditToolState::setAltHeld(bool held) {
    if (held && !altSwapped_ && tool_ != EditTool::Pencil) {
        altSwapped_ = true;
        toolBeforeAlt_ = tool_;
        setTool(EditTool::Pencil);
    } else if (!held && altSwapped_) {
        altSwapped_ = false;
        setTool(toolBeforeAlt_);
    }
}

bool EditToolState::handleKeyPressed(const juce::KeyPress& key) {
    const auto picked = EditToolKeys::getInstance().get().toolFor(surface_, key);
    if (!picked)
        return false;
    const int code = key.getKeyCode();
    if (code == heldKeyCode_)
        return true;  // auto-repeat while held

    heldKeyCode_ = code;
    heldSinceMs_ = juce::Time::getMillisecondCounter();
    // A key with Alt in it: releasing Alt must not undo the pick.
    if (altSwapped_) {
        altSwapped_ = false;
        setTool(toolBeforeAlt_);
    }
    toolBeforeHold_ = tool_;
    setTool(*picked);
    return true;
}

void EditToolState::handleKeyStateChanged() {
    if (heldKeyCode_ == 0 || juce::KeyPress::isKeyCurrentlyDown(heldKeyCode_))
        return;
    if (juce::Time::getMillisecondCounter() - heldSinceMs_ >= kHoldMs)
        setTool(toolBeforeHold_);
    heldKeyCode_ = 0;
}

std::optional<juce::MouseCursor> cursorForEditTool(EditTool tool) {
    auto& cursors = CursorManager::getInstance();
    switch (tool) {
        case EditTool::Pencil:
            return cursors.getNoteDrawCursor();
        case EditTool::Slice:
            return cursors.getBladeCursor();
        case EditTool::Glue:
            return cursors.getGlueCursor();
        case EditTool::Erase:
            return cursors.getEraseCursor();
        case EditTool::Flat:
            return cursors.getFlatCursor();
        case EditTool::Pointer:
        case EditTool::Line:
        case EditTool::Marker:
        case EditTool::Label:
        case EditTool::Move:
        case EditTool::Range:
            break;
    }
    return std::nullopt;
}

}  // namespace magda
