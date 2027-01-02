// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../../common/DraggableValueLabel.hpp"
#include "BaseInspector.hpp"
#include "core/ClipManager.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"

namespace magda::daw::ui {

/**
 * @brief Inspector for MIDI note properties
 *
 * A header naming the pitch (or the note count) over the owning clip, then
 * captioned rows for Pitch, Velocity, Start and Length, and for the notes' own
 * articulation and rack channel when the track has any.
 *
 * The first four are draggable. For multi-selection, shows property
 * ranges and allows relative delta-based adjustments via dragging.
 *
 * Updates via UndoManager commands to support undo/redo.
 * Listens to ClipManager for realtime data updates.
 */
class NoteInspector : public BaseInspector,
                      private magda::ClipManagerListener,
                      private magda::TrackManagerListener,
                      private juce::ChangeListener {
  public:
    NoteInspector();
    ~NoteInspector() override;

    void onActivated() override;
    void onDeactivated() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    /**
     * @brief Set the currently selected notes
     * @param selection Note selection (can be empty, single, or multiple notes)
     */
    void setSelectedNotes(const magda::NoteSelection& selection);

  private:
    // Current selection
    magda::NoteSelection noteSelection_;

    // Header: pitch or note count over the clip's name
    juce::Label headerName_;
    juce::Label headerSubline_;

    // Note properties
    juce::Label notePitchLabel_;
    std::unique_ptr<magda::DraggableValueLabel> notePitchValue_;
    juce::Label noteVelocityLabel_;
    std::unique_ptr<magda::DraggableValueLabel> noteVelocityValue_;
    juce::Label noteStartLabel_;
    std::unique_ptr<magda::DraggableValueLabel> noteStartValue_;
    juce::Label noteLengthLabel_;
    std::unique_ptr<magda::DraggableValueLabel> noteLengthValue_;

    juce::Label articulationLabel_;
    juce::ComboBox articulation_;

    /// The channel of the track's multichannel rack the notes play on (#3938).
    juce::Label channelLabel_;
    juce::ComboBox channel_;

    // Multi-selection range cache
    struct NoteRange {
        bool valid = false;  // True if at least one note was processed
        int minPitch = 0, maxPitch = 0;
        int minVelocity = 0, maxVelocity = 0;
        double minLength = 0.0, maxLength = 0.0;
        double minStart = 0.0, maxStart = 0.0;
    };
    NoteRange multiRange_;

    // Drag-start tracking for multi-selection delta edits
    double multiPitchDragStart_ = 0.0;
    double multiVelocityDragStart_ = 0.0;
    double multiStartDragStart_ = 0.0;
    double multiLengthDragStart_ = 0.0;

    // Update methods
    void updateFromSelectedNotes();
    void computeMultiRange();
    void showNoteControls(bool show);

    // ClipManagerListener
    void clipsChanged() override {}
    void clipPropertyChanged(magda::ClipId clipId) override;

    // TrackManagerListener
    void tracksChanged() override {}
    void trackPropertyChanged(int trackId) override;
    void trackDevicesChanged(magda::TrackId trackId) override;

    /// A device's named states changed.
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    void refreshArticulation();
    void articulationChosen();
    void refreshChannel();
    void channelChosen();

    // Helpers
    static juce::String midiNoteToName(int noteNumber);
    void refreshMultiRangeDisplay();
    void refreshDisplayValues();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NoteInspector)
};

}  // namespace magda::daw::ui
