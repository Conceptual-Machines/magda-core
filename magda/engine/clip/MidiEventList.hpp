// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "clip/ActiveNoteList.hpp"
#include "core/GeneratedMidiEvent.hpp"
#include "core/MidiClipFold.hpp"

/**
 * @file MidiEventList.hpp
 * @brief One MIDI clip's messages, resolved, and how a block finds them.
 *
 * The compiled form of everything the model says about a MIDI clip. Between
 * a `MidiNote` and a note-on stand the curve densification, the MPE channel
 * assignment, the same-pitch overlap rule and the two offsets, each a
 * question about the model with one answer that doesn't change until the
 * model does -- so they're answered once, off the audio thread, and what
 * reaches the callback is one sorted array of short messages.
 *
 * The same move `AudioEventPlayback` makes with `WarpMap`. The sequence is a
 * value in an immutable snapshot, so an edit compiles a new one and swaps it in.
 *
 * A time bend is the one thing not resolved here: it is anchored to the
 * project grid, so a looped clip bends each pass differently whenever its loop
 * length isn't a whole multiple of the bend's cycle (#3044).
 *
 * Beats throughout, in the clip's own content domain. Where those land on
 * the timeline is the fold's answer, below.
 */

namespace magda::engine {

/**
 * @brief One short message, at one content beat.
 *
 * Three data bytes and no more, since a MIDI clip has no SysEx: the model
 * holds notes, CC, pitch bend and pressure events and nothing larger. That keeps the per-block
 * cost bounded by events rather than by bytes, which matters against a port
 * budget counted in bytes (EngineDevice.hpp).
 */
struct MidiClipEvent {
    double beat = 0.0;

    /// Channel included, as it goes out.
    std::uint8_t status = 0;
    std::uint8_t data1 = 0;
    std::uint8_t data2 = 0;

    /// Added by an extension rather than authored in the clip (#3640). Sits in padding.
    bool generated = false;

    /// State selects: the device it is for (#3885). Note edges: the channel of the track's
    /// multichannel rack, or -1 on a track without one (#3938). Sits in padding.
    std::int32_t target = -1;

    /// Note-ons only: the beat this note stops sounding at.
    ///
    /// The only field with no counterpart in the model, and what makes
    /// "which notes are sounding at this instant" answerable without an
    /// unbounded scan -- asked on every locate.
    ///
    /// Where it stops sounding, which isn't always where its own note-off
    /// is: a note whose pitch is struck again before it ends has its
    /// note-off dropped at compile time, since emitting it would cut the
    /// second note short. Such a note keeps
    /// sounding from its onset until the retrigger replaces it, so this
    /// holds the retrigger's beat -- a locate landing in that stretch has to
    /// hear it, and reading a dropped note-off as "never sounding" would
    /// give silence instead.
    double endBeat = 0.0;

    unsigned kind() const {
        return status & 0xf0u;
    }
    bool isNoteOn() const {
        return kind() == 0x90u && data2 > 0;
    }
    bool isNoteOff() const {
        return kind() == 0x80u || (kind() == 0x90u && data2 == 0);
    }
    bool isStateSelect() const {
        return status == GeneratedMidiEvent::kStateSelect;
    }
    bool isNoteEdge() const {
        return isNoteOn() || isNoteOff();
    }
    bool isPolyAftertouch() const {
        return kind() == 0xa0u;
    }
    int channel() const {
        return static_cast<int>(status & 0x0fu) + 1;
    }
    /// Note edges only: what tells this note from the others that may sound beside it.
    NoteKey noteKey() const {
        return {channel(), static_cast<int>(data1), static_cast<int>(target)};
    }
};

static_assert(sizeof(MidiClipEvent) == 24, "walked every block; keep it small");

/**
 * @brief Every controller of one kind on one channel, in order.
 *
 * What the chase reads. Locating into the middle of a clip has to leave
 * every controller at the value the curve is at; the answer is the last
 * event of each stream before the instant, one binary search per stream
 * rather than a whole-sequence scan.
 *
 * Emitting only on value change makes that lookup exactly right rather than
 * nearly right: if nothing was emitted since, nothing changed since, so the
 * last event is the current value. Under a fixed grid it would be up to a
 * grid step stale, with the synth sitting on the stale value until the next
 * point arrived.
 */
struct MidiControllerStream {
    /// 1 to 16.
    int channel = 1;

    /// The controller number, or @ref kPitchBend, @ref kChannelPressure, @ref kProgram
    /// or @ref kStateSelect.
    int controller = 0;

    /// Indices into MidiEventList::events, ascending.
    std::vector<std::int32_t> events;

    static constexpr int kPitchBend = 256;

    /// Channel pressure. Per-channel state a synth holds exactly as it holds
    /// a controller, so it's chased like one: under MPE a member channel is
    /// reused round robin, and a note located into on a channel carrying
    /// another note's pressure is the same staleness the compile takes care
    /// to avoid at a note's start.
    static constexpr int kChannelPressure = 257;

    /// Program change, chased so a locate past one plays the program it chose.
    static constexpr int kProgram = 258;

    /// State selects, one stream per device: this plus the device id (#3885), or the
    /// rack's target (#3921).
    static constexpr int kStateSelect = 1000;
};

/** The authored poly-aftertouch history for one note/channel pair. */
struct MidiPolyAftertouchStream {
    int channel = 1;
    int note = 60;
    std::vector<std::int32_t> events;
};

/**
 * @brief One MIDI clip's messages and the indexes over them.
 */
struct MidiEventList {
    /// Sorted by beat, and at equal beats by kind: controllers, program changes, channel
    /// pressure, pitch bend, note-offs, note-ons, then poly aftertouch. A bank select and
    /// its program change have to land before the note they configure; offs
    /// before ons since two notes of one pitch
    /// meeting exactly is otherwise a coin toss between a retrigger and a
    /// hung note.
    std::vector<MidiClipEvent> events;

    std::vector<MidiControllerStream> controllers;
    std::vector<MidiPolyAftertouchStream> polyAftertouch;

    /// The longest note in the list. What bounds the backwards scan the chase
    /// makes: a note-on further back than this cannot still be sounding, so
    /// "what is on at this instant" is a bounded window rather than a walk from
    /// the top.
    double longestNoteBeats = 0.0;

    /// Whether any note carries pitch expression, which is what puts the clip
    /// on MPE channels.
    bool mpe = false;

    bool empty() const {
        return events.empty();
    }

    /// The first event at or after @p beat. Binary search; the list is sorted.
    std::size_t lowerBound(double beat) const;

    /**
     * @brief The value of every controller as of @p beat, into @p out.
     *
     * Event indices. A stream with nothing before the instant has no value
     * to chase to and contributes nothing.
     *
     * @p allowed vetoes an event the caller knows never sounded, and the
     * walk keeps going back through that stream rather than giving up: what
     * a synth is holding is the last value that actually reached it. A clip
     * hole suppresses controllers during playback, so chasing one from
     * inside a hole would set a value the listener never got.
     */
    template <typename Allowed>
    void controllerStateAt(double beat, Allowed&& allowed, std::vector<std::int32_t>& out) const {
        for (const auto& stream : controllers) {
            // Strictly before, never at: an event sitting exactly on the instant
            // is about to be walked by the block itself, and chasing it as well
            // would send it twice.
            auto found =
                std::lower_bound(stream.events.begin(), stream.events.end(), beat,
                                 [this](std::int32_t index, double b) {
                                     return events[static_cast<std::size_t>(index)].beat < b;
                                 });

            while (found != stream.events.begin()) {
                --found;
                if (allowed(*found)) {
                    out.push_back(*found);
                    break;
                }
            }
        }
    }

    template <typename Allowed>
    void polyAftertouchStateAt(double beat, Allowed&& allowed,
                               std::vector<std::int32_t>& out) const {
        for (const auto& stream : polyAftertouch) {
            auto found =
                std::lower_bound(stream.events.begin(), stream.events.end(), beat,
                                 [this](std::int32_t index, double b) {
                                     return events[static_cast<std::size_t>(index)].beat < b;
                                 });
            while (found != stream.events.begin()) {
                --found;
                if (allowed(*found)) {
                    out.push_back(*found);
                    break;
                }
            }
        }
    }

    /**
     * @brief Note-ons before @p beat whose note ends after it, into @p out.
     *
     * What a locate needs, and what a loop pass needs: a note hanging over
     * the point being jumped to has to be struck. A note with no note-off at
     * all is never sounding
     * here, since what ended it was a boundary rather than itself.
     *
     * Bounded by @ref longestNoteBeats rather than walked from the top.
     */
    void notesSoundingAt(double beat, std::vector<std::int32_t>& out) const;
};

using magda::foldBlock;
using magda::kMaxFoldPassesPerBlock;
using magda::MidiFold;
using magda::MidiFoldPass;

}  // namespace magda::engine
