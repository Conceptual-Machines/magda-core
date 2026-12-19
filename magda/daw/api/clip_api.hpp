// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "../core/ClipInfo.hpp"
#include "../core/ClipTypes.hpp"
#include "../core/TypeIds.hpp"

namespace magda {

enum class MidiNoteQuantizeMode { StartOnly, LengthOnly, StartAndLength };

/// Abstract view onto ClipManager — what the agent layer reads and writes.
class ClipApi {
  public:
    virtual ~ClipApi() = default;

    virtual ClipInfo* getClip(ClipId clipId) = 0;
    virtual std::vector<ClipInfo> getArrangementClips() const = 0;
    virtual std::vector<ClipId> getClipsOnTrack(TrackId trackId) const = 0;

    virtual ClipId createMidiClipBeats(TrackId trackId, double startBeats, double lengthBeats,
                                       ClipView view) = 0;
    ClipId createMidiClipBeats(TrackId trackId, double startBeats, double lengthBeats) {
        return createMidiClipBeats(trackId, startBeats, lengthBeats, ClipView::Arrangement);
    }
    virtual void deleteClip(ClipId clipId) = 0;

    virtual void setClipName(ClipId clipId, const juce::String& name) = 0;
    // Enable/disable a clip (#1736): a disabled clip stays on the timeline but
    // does not play. Exposed here so the DSL can mute a specific clip, which
    // is tedious by hand and is the realistic use for a typed command.
    virtual void setClipEnabled(ClipId clipId, bool enabled) = 0;
    virtual void setTimeBend(ClipId clipId, const sdk::sequencer::TimeBend& bend) = 0;

    /// Adds the note with its MPE lanes sorted; refuses a point outside the note (#3465).
    virtual bool addMidiNote(ClipId clipId, const MidiNote& note) = 0;
    bool addMidiNote(ClipId clipId, double startBeat, int noteNumber, double lengthBeats,
                     int velocity) {
        MidiNote note;
        note.startBeat = startBeat;
        note.noteNumber = noteNumber;
        note.lengthBeats = lengthBeats;
        note.velocity = velocity;
        return addMidiNote(clipId, note);
    }
    virtual bool quantizeMidiNotes(ClipId clipId, const std::vector<size_t>& noteIndices,
                                   double gridResolution, MidiNoteQuantizeMode mode) = 0;
    virtual bool sliceMidiNotes(ClipId clipId, const std::vector<size_t>& noteIndices,
                                int subdivisions) = 0;
    virtual bool transposeMidiClip(ClipId clipId, int semitones) = 0;

    /**
     * @brief Cached transient times for an audio clip's source file.
     *
     * Looks the file path up in the audio thumbnail / transient cache.
     * @return Array of transient times in seconds, or nullptr if no
     *         transients have been detected for this file.
     */
    virtual const juce::Array<double>* getCachedTransients(const juce::String& filePath) const = 0;
};

}  // namespace magda
