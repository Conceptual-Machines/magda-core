// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "NoteComponent.hpp"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>

#include "../../themes/ActiveTheme.hpp"
#include "../../themes/CursorManager.hpp"
#include "../../themes/FontManager.hpp"
#include "../../utils/SelectionPolicy.hpp"
#include "MidiEditTool.hpp"
#include "MidiEditorKey.hpp"
#include "NoteGridHost.hpp"
#include "core/ClipArticulations.hpp"
#include "core/ClipManager.hpp"
#include "core/MidiNoteCommands.hpp"
#include "core/TrackManager.hpp"
#include "ui/components/common/HelpText.hpp"

namespace {

constexpr float kNoteLabelFontSize = 9.0f;
constexpr float kNoteLabelHorizontalPadding = 4.0f;
constexpr float kNoteLabelVerticalPadding = 1.0f;

juce::Colour getContrastingNoteLabelColour(juce::Colour fillColour) {
    return fillColour.getPerceivedBrightness() >= 0.5f
               ? magda::ActiveTheme::getColour(magda::ActiveTheme::TEXT_DARK).withAlpha(0.78f)
               : magda::ActiveTheme::getColour(magda::ActiveTheme::TEXT_BRIGHT).withAlpha(0.88f);
}

}  // namespace

namespace magda {

NoteComponent::NoteComponent(size_t noteIndex, NoteGridHost* parent, ClipId sourceClipId)
    : noteIndex_(noteIndex), sourceClipId_(sourceClipId), parentGrid_(parent) {
    setName("NoteComponent");
}

void NoteComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    if (ghost_) {
        // Ghost note: slightly dimmed fill with subtle border
        g.setColour(colour_.withAlpha(0.35f));
        g.fillRoundedRectangle(bounds, CORNER_RADIUS);
        g.setColour(colour_.withAlpha(0.5f));
        g.drawRoundedRectangle(bounds.reduced(0.5f), CORNER_RADIUS, 1.0f);
        return;
    }

    // A muted note keeps its outline only, so it reads as there but silent.
    if (muted_) {
        const auto grey = colour_.withSaturation(0.0f);
        g.setColour(grey.withAlpha(0.25f));
        g.fillRoundedRectangle(bounds, CORNER_RADIUS);
        g.setColour(isSelected_ ? ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT)
                                : grey.withAlpha(0.7f));
        g.drawRoundedRectangle(bounds.reduced(0.5f), CORNER_RADIUS, isSelected_ ? 2.0f : 1.0f);
        return;
    }

    if (style_ == Style::DrumHit) {
        paintDrumHit(g, bounds);
        return;
    }

    // Out-of-scale notes take the amber hatch while the key is lit
    const bool outOfScale = style_ == Style::ScaleAware &&
                            !MidiEditorKeyState::getInstance().activeScale().contains(noteNumber_);
    float velocityRatio = velocity_ / 127.0f;
    auto noteColour = outOfScale ? ActiveTheme::getColour(ActiveTheme::MIDI_MUTE) : colour_;
    auto baseColour = isSelected_ ? noteColour.brighter(0.5f) : noteColour;
    auto fillColour = baseColour.darker(0.6f * (1.0f - velocityRatio));
    g.setColour(fillColour);
    g.fillRoundedRectangle(bounds, CORNER_RADIUS);
    if (outOfScale) {
        g.saveState();
        g.reduceClipRegion(bounds.toNearestInt());
        g.setColour(fillColour.darker(0.5f).withAlpha(0.6f));
        for (float x = bounds.getX() - bounds.getHeight(); x < bounds.getRight(); x += 5.0f)
            g.drawLine(x, bounds.getBottom(), x + bounds.getHeight(), bounds.getY(), 1.2f);
        g.restoreState();
    }

    // Border
    g.setColour(isSelected_ ? ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT)
                            : fillColour.brighter(0.4f));
    float strokeWidth = isSelected_ ? 2.0f : 1.0f;
    if (hasNoChannel_ && !isSelected_) {
        juce::Path outline;
        outline.addRoundedRectangle(bounds.reduced(0.5f), CORNER_RADIUS);
        constexpr std::array<float, 2> dashes{4.0f, 3.0f};
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
        juce::PathStrokeType(1.0f).createDashedStroke(outline, outline, dashes.data(),
                                                      static_cast<int>(dashes.size()));
        g.fillPath(outline);
    } else {
        g.drawRoundedRectangle(bounds.reduced(0.5f), CORNER_RADIUS, strokeWidth);
    }

    // Note label
    auto labelFont = FontManager::getInstance().getUIFont(kNoteLabelFontSize);
    auto noteName =
        juce::MidiMessage::getMidiNoteName(juce::jlimit(0, 127, noteNumber_), true, true, 3);
    juce::GlyphArrangement labelGlyphs;
    labelGlyphs.addLineOfText(labelFont, noteName, 0.0f, 0.0f);
    float labelWidth = labelGlyphs.getBoundingBox(0, -1, true).getWidth();
    float requiredWidth = labelWidth + (kNoteLabelHorizontalPadding * 2.0f);
    auto labelBounds = bounds.reduced(kNoteLabelHorizontalPadding, kNoteLabelVerticalPadding);

    if (labelBounds.getWidth() >= labelWidth && bounds.getWidth() >= requiredWidth &&
        labelBounds.getHeight() >= labelFont.getHeight()) {
        g.setFont(labelFont);
        g.setColour(getContrastingNoteLabelColour(fillColour));
        g.drawText(noteName, labelBounds, juce::Justification::centredLeft, false);
        paintArticulation(g, labelBounds.withTrimmedLeft(labelWidth + 4.0f));
    } else {
        paintArticulation(g, {});
    }

    // Resize handle highlights
    if (hoverLeftEdge_ || hoverRightEdge_) {
        auto handleColour = ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.4f);
        if (hoverLeftEdge_) {
            g.setColour(handleColour);
            g.fillRect(0, 0, RESIZE_HANDLE_WIDTH, getHeight());
        }
        if (hoverRightEdge_) {
            g.setColour(handleColour);
            g.fillRect(getWidth() - RESIZE_HANDLE_WIDTH, 0, RESIZE_HANDLE_WIDTH, getHeight());
        }
    }
}

void NoteComponent::paintArticulation(juce::Graphics& g, juce::Rectangle<float> room) {
    if (articulation_.isEmpty())
        return;
    const auto font = FontManager::getInstance().getUIFont(kNoteLabelFontSize);
    const auto width = juce::GlyphArrangement::getStringWidth(font, articulation_) + 8.0f;
    const auto tagColour = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
    if (width > room.getWidth()) {
        constexpr float kDot = 5.0f;
        g.setColour(tagColour);
        g.fillEllipse(static_cast<float>(getWidth()) - kDot - 2.0f, 2.0f, kDot, kDot);
        return;
    }
    const auto tag =
        room.withWidth(width).withSizeKeepingCentre(width, std::min(room.getHeight(), 14.0f));
    g.setColour(tagColour);
    g.fillRoundedRectangle(tag, 2.0f);
    g.setColour(getContrastingNoteLabelColour(tagColour));
    g.setFont(font);
    g.drawText(articulation_, tag, juce::Justification::centred, false);
}

void NoteComponent::paintDrumHit(juce::Graphics& g, juce::Rectangle<float> bounds) {
    // Full at velocity 100 and up, light for accents (120+), faded for ghosts below 100.
    const auto blue = colour_;
    juce::Colour fill = velocity_ >= 120   ? blue.brighter(0.45f)
                        : velocity_ >= 100 ? blue
                                           : blue.withMultipliedSaturation(0.7f).darker(0.9f);
    if (isSelected_)
        fill = ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT);
    g.setColour(fill);
    g.fillRoundedRectangle(bounds, CORNER_RADIUS);
    if (hoverLeftEdge_ || hoverRightEdge_) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.4f));
        g.fillRect(hoverLeftEdge_ ? 0 : getWidth() - RESIZE_HANDLE_WIDTH, 0, RESIZE_HANDLE_WIDTH,
                   getHeight());
    }
}

void NoteComponent::resized() {
    // Nothing to do - bounds are set by parent
}

void NoteComponent::mouseDown(const juce::MouseEvent& e) {
    press(e, e.position, true);
}

void NoteComponent::press(const juce::MouseEvent& e, juce::Point<float> local, bool canResize) {
    snapBypass_.press(e.mods);

    // Block all interaction on frozen tracks
    if (sourceClipId_ != INVALID_CLIP_ID) {
        auto* clip = ClipManager::getInstance().getClip(sourceClipId_);
        if (clip) {
            auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
            if (trackInfo && trackInfo->frozen)
                return;
        }
    }

    const bool isEraseClick =
        e.mods.isLeftButtonDown() && e.mods.isShiftDown() && e.mods.isCtrlDown();

    // Shift+Ctrl-click acts as an eraser for the note under the cursor. The parent
    // grid expands this to the selected note group when appropriate.
    if (isEraseClick) {
        if (onNoteDeleted)
            onNoteDeleted(noteIndex_);
        dragMode_ = DragMode::None;
        return;
    }

    if (!e.mods.isPopupMenu() && handleToolClick(local)) {
        dragMode_ = DragMode::None;
        return;
    }

    // Right-click: forward to parent for context menu
    if (e.mods.isPopupMenu()) {
        if (onRightClick) {
            onRightClick(noteIndex_, e);
        }
        return;
    }

    const bool isAdditiveSelectionClick = magda::isToggleSelectClick(e.mods);
    const bool isRangeSelectionClick = magda::isRangeSelectClick(e.mods);

    // Single click - select this note
    if (isRangeSelectionClick) {
        setSelected(true);
        if (onNoteRangeSelected) {
            onNoteRangeSelected(noteIndex_);
        }
        deferredDeselect_ = false;
    } else if (!isSelected_) {
        setSelected(true);
        if (onNoteSelected) {
            onNoteSelected(noteIndex_, isAdditiveSelectionClick);
        }
        deferredDeselect_ = false;
    } else if (isAdditiveSelectionClick) {
        setSelected(false);
        if (onNoteDeselected) {
            onNoteDeselected(noteIndex_);
        }
        deferredDeselect_ = false;
        dragMode_ = DragMode::None;
        return;
    } else {
        // Already selected: defer deselect-others to mouseUp so multi-drag works
        deferredDeselect_ = true;
    }

    // Audition the clicked note if a preview host is wired (gated upstream by
    // the editor's preview toggle). Note-off fires on mouseUp; the sent pitch is
    // captured so the note-off matches even if noteNumber_ shifts during a drag.
    if (onNotePreview) {
        auditionNoteNumber_ = noteNumber_;
        onNotePreview(auditionNoteNumber_, velocity_, true);
        previewNoteActive_ = true;
    }

    // Store drag start info (in grid-relative coordinates)
    if (parentGrid_) {
        auto screenPos = e.getScreenPosition();
        dragStartPos_ = screenPos - parentGrid_->getGridScreenPosition();
    } else {
        dragStartPos_ = local.toInt();
    }
    dragStartBeat_ = startBeat_;
    dragStartLength_ = lengthBeats_;
    dragStartNoteNumber_ = noteNumber_;

    // Initialize preview state
    previewStartBeat_ = startBeat_;
    previewLengthBeats_ = lengthBeats_;
    previewNoteNumber_ = noteNumber_;
    isDragging_ = false;

    // Determine drag mode based on click position
    if (canResize && isOnLeftEdge(juce::roundToInt(local.x))) {
        dragMode_ = DragMode::ResizeLeft;
    } else if (canResize && isOnRightEdge(juce::roundToInt(local.x))) {
        dragMode_ = DragMode::ResizeRight;
    } else {
        dragMode_ = DragMode::Move;
        // Alt+drag starts a copy operation (matches clip copy-drag)
        isCopyDrag_ = e.mods.isAltDown() && !e.mods.isCommandDown();
    }

    repaint();
}

void NoteComponent::mouseDrag(const juce::MouseEvent& e) {
    if (dragMode_ == DragMode::None || !parentGrid_) {
        return;
    }

    isDragging_ = true;

    // Get pixels per beat and note height from parent
    double pixelsPerBeat = parentGrid_->getPixelsPerBeat();
    int noteHeight = parentGrid_->getNoteHeight();

    if (pixelsPerBeat <= 0 || noteHeight <= 0) {
        return;
    }

    // Calculate delta in parent coordinates
    auto parentPos = e.getScreenPosition() - parentGrid_->getGridScreenPosition();

    int deltaX = parentPos.x - dragStartPos_.x;
    int deltaY = parentPos.y - dragStartPos_.y;

    double deltaBeat = deltaX / pixelsPerBeat;
    int deltaNote = -deltaY / noteHeight;  // Negative because Y increases downward

    const bool snaps = snapBeatToGrid && !snapBypass_.update(e.mods);

    switch (dragMode_) {
        case DragMode::Move: {
            double rawStartBeat = dragStartBeat_ + deltaBeat;
            // Fold-aware: deltaNote is a row delta. On the linear axis this is a
            // semitone delta; on the folded axis it walks visible rows.
            int rawNoteNumber = parentGrid_->noteNumberByRowDelta(dragStartNoteNumber_, deltaNote);

            // Apply grid snap if available
            if (snaps) {
                rawStartBeat = snapBeatToGrid(rawStartBeat);
            }

            previewStartBeat_ = rawStartBeat;
            previewNoteNumber_ = rawNoteNumber;

            // The audition follows the drag, so each new pitch is heard.
            if (previewNoteActive_ && onNotePreview && previewNoteNumber_ != auditionNoteNumber_) {
                onNotePreview(auditionNoteNumber_, 0, false);
                auditionNoteNumber_ = previewNoteNumber_;
                onNotePreview(auditionNoteNumber_, velocity_, true);
            }

            double snappedBeatDelta = previewStartBeat_ - dragStartBeat_;
            int snappedNoteDelta = previewNoteNumber_ - dragStartNoteNumber_;

            // For copy drag, keep original in place and show ghost at destination
            if (isCopyDrag_) {
                parentGrid_->setCopyDragPreview(previewStartBeat_, previewNoteNumber_,
                                                dragStartLength_, colour_, true, noteIndex_);
            } else {
                parentGrid_->updateNotePosition(this, previewStartBeat_, previewNoteNumber_,
                                                dragStartLength_);
                // Update all other selected notes by the same delta
                parentGrid_->updateSelectedNotePositions(this, snappedBeatDelta, snappedNoteDelta);
            }

            // Notify listeners of drag preview
            if (onNoteDragging) {
                onNoteDragging(noteIndex_, previewStartBeat_, true);
            }
            break;
        }

        case DragMode::ResizeLeft: {
            double rawStartBeat = juce::jmax(0.0, dragStartBeat_ + deltaBeat);
            double endBeat = dragStartBeat_ + dragStartLength_;

            // Apply grid snap
            if (snaps) {
                rawStartBeat = snapBeatToGrid(rawStartBeat);
            }

            // Ensure minimum length
            double minLength = 1.0 / 16.0;  // 1/16th note minimum
            rawStartBeat = juce::jmin(rawStartBeat, endBeat - minLength);
            double newLength = endBeat - rawStartBeat;

            previewStartBeat_ = rawStartBeat;
            previewLengthBeats_ = newLength;

            // Update visual position
            parentGrid_->updateNotePosition(this, previewStartBeat_, noteNumber_,
                                            previewLengthBeats_);
            // Update all other selected notes: shift both start and length for left-resize
            parentGrid_->updateSelectedNoteLeftResize(this, previewLengthBeats_ - dragStartLength_);
            break;
        }

        case DragMode::ResizeRight: {
            double rawEndBeat = dragStartBeat_ + dragStartLength_ + deltaBeat;

            // Apply grid snap to end beat
            if (snaps) {
                rawEndBeat = snapBeatToGrid(rawEndBeat);
            }

            // Ensure minimum length
            double minLength = 1.0 / 16.0;
            double newLength = juce::jmax(minLength, rawEndBeat - dragStartBeat_);
            previewLengthBeats_ = newLength;

            // Update visual position
            parentGrid_->updateNotePosition(this, dragStartBeat_, noteNumber_, previewLengthBeats_);
            // Update all other selected notes by the same length delta
            parentGrid_->updateSelectedNoteLengths(this, previewLengthBeats_ - dragStartLength_);
            break;
        }

        default:
            break;
    }
}

void NoteComponent::mouseUp(const juce::MouseEvent& /*e*/) {
    // Release the auditioned note before committing edits (which may rebuild
    // note components), so the preview note-off always reaches the instrument.
    if (previewNoteActive_) {
        if (onNotePreview)
            onNotePreview(auditionNoteNumber_, 0, false);
        previewNoteActive_ = false;
    }

    if (isDragging_ && dragMode_ != DragMode::None) {
        // Commit the change via callback
        switch (dragMode_) {
            case DragMode::Move:
                if (isCopyDrag_) {
                    // Copy: add a new note at destination, leave original in place
                    if (onNoteCopied) {
                        onNoteCopied(noteIndex_, previewStartBeat_, previewNoteNumber_);
                    }
                } else {
                    if (onNoteMoved) {
                        onNoteMoved(noteIndex_, previewStartBeat_, previewNoteNumber_);
                    }
                }
                break;

            case DragMode::ResizeLeft:
                // Left-resize changes both start and length.
                // Pass fromStart=true so the handler can batch both changes atomically.
                if (onNoteResized) {
                    onNoteResized(noteIndex_, previewLengthBeats_, true);
                }
                break;

            case DragMode::ResizeRight:
                if (onNoteResized) {
                    onNoteResized(noteIndex_, previewLengthBeats_, false);
                }
                break;

            default:
                break;
        }
    }

    // Deferred deselect: click on already-selected note without dragging
    if (deferredDeselect_ && !isDragging_) {
        if (onNoteSelected) {
            onNoteSelected(noteIndex_, false);
        }
    }
    deferredDeselect_ = false;

    // Clear copy drag ghost
    if (isCopyDrag_ && parentGrid_) {
        parentGrid_->setCopyDragPreview(0, 0, 0, {}, false, 0);
    }

    // Notify that drag has ended
    if (onNoteDragging) {
        onNoteDragging(noteIndex_, previewStartBeat_, false);
    }

    dragMode_ = DragMode::None;
    isDragging_ = false;
    isCopyDrag_ = false;
}

juce::String NoteComponent::getTooltip() {
    switch (EditToolState::midiEditor().getTool()) {
        case EditTool::Slice:
            return "Slice: click the note to split it there.";
        case EditTool::Glue:
            return "Glue: click the note to join it with the next note of the same pitch.";
        case EditTool::Erase:
            return "Erase: click the note to delete it.";
        default:
            break;
    }
    const int x = getMouseXYRelative().x;
    if (isOnLeftEdge(x))
        return helpText(
            "Drag to change where the note starts. Press Alt while dragging to ignore the "
            "grid.");
    if (isOnRightEdge(x))
        return helpText(
            "Drag to change where the note ends. Press Alt while dragging to ignore the grid.");
    return helpText(
        "Drag to move the note. Alt-drag to copy it. Press Alt while dragging to ignore the grid. "
        "Cmd-click to select several notes. "
        "Double-click to delete it. Right-click for the menu.");
}

void NoteComponent::mouseMove(const juce::MouseEvent& e) {
    bool wasHoverLeft = hoverLeftEdge_;
    bool wasHoverRight = hoverRightEdge_;

    hoverLeftEdge_ = isOnLeftEdge(e.x);
    hoverRightEdge_ = isOnRightEdge(e.x);

    updateCursor();

    if (hoverLeftEdge_ != wasHoverLeft || hoverRightEdge_ != wasHoverRight) {
        repaint();
    }
}

void NoteComponent::mouseExit(const juce::MouseEvent& /*e*/) {
    mouseIsOver_ = false;
    stopTimer();
    hoverLeftEdge_ = false;
    hoverRightEdge_ = false;
    updateCursor();
    repaint();
}

void NoteComponent::mouseDoubleClick(const juce::MouseEvent& /*e*/) {
    // Double-click to delete note
    if (onNoteDeleted) {
        onNoteDeleted(noteIndex_);
    }
}

void NoteComponent::mouseEnter(const juce::MouseEvent& /*e*/) {
    mouseIsOver_ = true;
    startTimer(50);  // Poll modifiers at 20Hz while mouse is over
    updateCursor();
}

void NoteComponent::modifierKeysChanged(const juce::ModifierKeys& modifiers) {
    if (isDragging_) {
        updateCursor();
        interaction::replayDrag();
    }
    juce::Component::modifierKeysChanged(modifiers);
}

void NoteComponent::setSelected(bool selected) {
    if (isSelected_ != selected) {
        isSelected_ = selected;
        updateCursor();
        repaint();
    }
}

void NoteComponent::setGhost(bool ghost) {
    if (ghost_ != ghost) {
        ghost_ = ghost;
        repaint();
    }
}

void NoteComponent::updateFromNote(const MidiNote& note, juce::Colour colour) {
    noteNumber_ = note.noteNumber;
    startBeat_ = note.startBeat;
    lengthBeats_ = note.lengthBeats;
    velocity_ = note.velocity;
    muted_ = note.muted;
    articulation_ = articulations::ofNote(note);
    colour_ = colour;
    repaint();
}

void NoteComponent::updatePreviewPitch(int noteNumber) {
    noteNumber = juce::jlimit(0, 127, noteNumber);
    if (noteNumber_ != noteNumber) {
        noteNumber_ = noteNumber;
        repaint();
    }
}

void NoteComponent::mouseWheelMove(const juce::MouseEvent& e,
                                   const juce::MouseWheelDetails& wheel) {
    // Shift + wheel over a note edits its velocity (#1706); consume so the view
    // does not also scroll. Every other wheel gesture is forwarded to the grid
    // (scroll / zoom) via the base class.
    if (isVelocityWheelGesture(e.mods) && onVelocityWheel) {
        float dy = wheel.deltaY;
        if (wheel.isReversed)
            dy = -dy;
        if (dy != 0.0f)
            onVelocityWheel(noteIndex_, (dy > 0.0f ? 1 : -1) * kVelocityWheelStep);
        return;
    }

    juce::Component::mouseWheelMove(e, wheel);
}

void NoteComponent::timerCallback() {
    if (mouseIsOver_) {
        updateCursor();
    } else {
        stopTimer();
    }
}

bool NoteComponent::isOnLeftEdge(int x) {
    return x < RESIZE_HANDLE_WIDTH;
}

bool NoteComponent::isOnRightEdge(int x) const {
    return x > getWidth() - RESIZE_HANDLE_WIDTH;
}

bool NoteComponent::handleToolClick(juce::Point<float> local) {
    if (sourceClipId_ == INVALID_CLIP_ID || parentGrid_ == nullptr)
        return false;
    switch (EditToolState::midiEditor().getTool()) {
        case EditTool::Slice: {
            double beat = startBeat_ + local.x / parentGrid_->getPixelsPerBeat();
            if (snapBeatToGrid)
                beat = snapBeatToGrid(beat);
            splitMidiNoteWithUndo(sourceClipId_, noteIndex_, beat);
            return true;
        }
        case EditTool::Glue:
            glueMidiNoteWithUndo(sourceClipId_, noteIndex_);
            return true;
        case EditTool::Erase:
            UndoManager::getInstance().executeCommand(
                std::make_unique<DeleteMidiNoteCommand>(sourceClipId_, noteIndex_));
            return true;
        case EditTool::Pointer:
        case EditTool::Pencil:
        case EditTool::Line:
        case EditTool::Flat:
        case EditTool::Marker:
        case EditTool::Label:
            break;
    }
    return false;
}

void NoteComponent::updateCursor() {
    const auto mods = juce::ModifierKeys::currentModifiers;
    const auto tool = EditToolState::midiEditor().getTool();
    if (tool != EditTool::Pointer && tool != EditTool::Pencil) {
        setMouseCursor(*cursorForEditTool(tool));
        return;
    }
    if (mods.isShiftDown() && mods.isCtrlDown()) {
        setMouseCursor(CursorManager::getInstance().getEraseCursor());
    } else if (isDragging_ ? isCopyDrag_
                           : mods.isAltDown() && !mods.isCommandDown() && !mods.isShiftDown()) {
        setMouseCursor(juce::MouseCursor::CopyingCursor);
    } else if (hoverLeftEdge_ || hoverRightEdge_) {
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
    } else if (magda::isRangeSelectClick(mods)) {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    } else if (isSelected_) {
        setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    } else {
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
}

}  // namespace magda
