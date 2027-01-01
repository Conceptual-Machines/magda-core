// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "../../interaction/SnapBypass.hpp"
#include "core/ClipInfo.hpp"

namespace magda {

// Forward declarations
class NoteGridHost;

// Modifier + wheel over a note (or with a selection) edits velocity (#1706).
// Shift is the velocity modifier: its normal role (horizontal scroll) is
// inhibited while the gesture applies. One wheel tick moves velocity by this
// much; the sign follows the wheel direction.
inline constexpr int kVelocityWheelStep = 4;
inline bool isVelocityWheelGesture(const juce::ModifierKeys& mods) {
    return mods.isShiftDown() && !mods.isAltDown() && !mods.isCommandDown() && !mods.isCtrlDown();
}

/**
 * @brief Visual representation of a MIDI note in the piano roll
 *
 * Handles:
 * - Note rendering with velocity indicator
 * - Drag to move (horizontally and vertically)
 * - Resize handles (left/right edges)
 * - Selection
 */
class NoteComponent : public juce::Component, public juce::TooltipClient, private juce::Timer {
  public:
    /**
     * @brief Construct a note component
     * @param noteIndex Index into the clip's midiNotes vector
     * @param parent The parent grid component
     * @param sourceClipId The ID of the clip this note belongs to
     */
    NoteComponent(size_t noteIndex, NoteGridHost* parent, ClipId sourceClipId);
    ~NoteComponent() override = default;

    size_t getNoteIndex() const {
        return noteIndex_;
    }

    ClipId getSourceClipId() const {
        return sourceClipId_;
    }

    // Component overrides
    void paint(juce::Graphics& g) override;
    void resized() override;

    // Mouse handling
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    juce::String getTooltip() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseEnter(const juce::MouseEvent& e) override;
    void modifierKeysChanged(const juce::ModifierKeys& modifiers) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // Selection state
    bool isSelected() const {
        return isSelected_;
    }
    void setSelected(bool selected);
    void setGhost(bool ghost);

    // Piano roll notes mark out-of-scale pitches; drum hits shade by velocity tier.
    enum class Style { Plain, ScaleAware, DrumHit };
    void setStyle(Style style) {
        style_ = style;
    }
    /// Marks a note whose rack channel no chain has any more (#3938).
    void setHasNoChannel(bool hasNone) {
        hasNoChannel_ = hasNone;
    }
    bool isGhost() const {
        return ghost_;
    }

    double getLengthBeats() const {
        return lengthBeats_;
    }
    juce::Colour getColour() const {
        return colour_;
    }

    /// Beats from where the note is written to where it is drawn, under a time bend (#3814).
    void setPlayedOffset(double beats) {
        playedOffset_ = beats;
    }
    double getPlayedOffset() const {
        return playedOffset_;
    }

    /// A press at @p local on the note, or on a mark standing for it, which only moves it.
    void press(const juce::MouseEvent& e, juce::Point<float> local, bool canResize);

    // Update note data from clip
    void updateFromNote(const MidiNote& note, juce::Colour colour);
    void updatePreviewPitch(int noteNumber);

    // Callbacks
    std::function<void(size_t, bool)> onNoteSelected;      // noteIndex, isAdditive
    std::function<void(size_t)> onNoteRangeSelected;       // noteIndex
    std::function<void(size_t)> onNoteDeselected;          // noteIndex (Cmd+click toggle off)
    std::function<void(size_t, double, int)> onNoteMoved;  // noteIndex, newStartBeat, newNoteNumber
    std::function<void(size_t, double, int)> onNoteCopied;    // noteIndex, destBeat, destNoteNumber
    std::function<void(size_t, double, bool)> onNoteResized;  // noteIndex, newLength, fromStart
    std::function<void(size_t)> onNoteDeleted;                // noteIndex
    std::function<double(double)> snapBeatToGrid;             // Optional grid snapping

    // Drag preview callback - fires during drag with preview position
    std::function<void(size_t, double, bool)>
        onNoteDragging;  // noteIndex, previewStartBeat, isDragging

    // Right-click callback for context menu
    std::function<void(size_t, const juce::MouseEvent&)> onRightClick;

    // Note preview (audition) callback — fires note-on on mouse-down and
    // note-off on mouse-up so clicking a note can play it (#1705). The host
    // decides whether preview is enabled and routes it to the track instrument.
    std::function<void(int /*noteNumber*/, int /*velocity*/, bool /*isNoteOn*/)> onNotePreview;

    // Modifier + wheel over this note adjusts velocity (#1706). Signed delta is
    // already scaled by the wheel direction; the host applies it to this note
    // (and the rest of the selection when this note is part of it).
    std::function<void(size_t /*noteIndex*/, int /*velocityDelta*/)> onVelocityWheel;

  private:
    // Slice, Glue and Erase act on this note directly; returns true when the click was theirs.
    bool handleToolClick(juce::Point<float> local);
    void paintDrumHit(juce::Graphics& g, juce::Rectangle<float> bounds);
    /// The note's own articulation, by name in @p room or as a dot where it does not fit.
    void paintArticulation(juce::Graphics& g, juce::Rectangle<float> room);

    size_t noteIndex_;
    ClipId sourceClipId_;
    NoteGridHost* parentGrid_;
    bool isSelected_ = false;

    // Note data cache
    int noteNumber_ = 60;
    double startBeat_ = 0.0;
    double lengthBeats_ = 1.0;
    int velocity_ = 100;
    double playedOffset_ = 0.0;
    juce::Colour colour_;
    bool muted_ = false;
    juce::String articulation_;
    bool ghost_ = false;
    bool hasNoChannel_ = false;
    Style style_ = Style::Plain;

    // Interaction state
    enum class DragMode { None, Move, ResizeLeft, ResizeRight };
    DragMode dragMode_ = DragMode::None;

    // Drag state
    juce::Point<int> dragStartPos_;
    double dragStartBeat_ = 0.0;
    double dragStartLength_ = 0.0;
    int dragStartNoteNumber_ = 60;

    // Preview state during drag
    double previewStartBeat_ = 0.0;
    double previewLengthBeats_ = 0.0;
    int previewNoteNumber_ = 60;
    bool isDragging_ = false;
    bool isCopyDrag_ = false;
    interaction::SnapBypass snapBypass_;
    bool deferredDeselect_ = false;

    // Audition state (#1705): the pitch a note-on was sent for, so the matching
    // note-off targets it even if noteNumber_ changes mid-drag.
    bool previewNoteActive_ = false;
    int auditionNoteNumber_ = -1;

    // Hover state for resize handles
    bool hoverLeftEdge_ = false;
    bool hoverRightEdge_ = false;

    // Visual constants
    static constexpr int RESIZE_HANDLE_WIDTH = 6;
    static constexpr int CORNER_RADIUS = 2;
    static constexpr int MIN_WIDTH_PIXELS = 8;

    // Modifier polling for cursor updates
    bool mouseIsOver_ = false;
    void timerCallback() override;

    // Interaction helpers
    static bool isOnLeftEdge(int x);
    bool isOnRightEdge(int x) const;
    void updateCursor();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NoteComponent)
};

}  // namespace magda
