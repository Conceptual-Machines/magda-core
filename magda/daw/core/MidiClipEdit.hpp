// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cmath>

#include "ClipInfo.hpp"
#include "MidiClipFold.hpp"

/**
 * @file MidiClipEdit.hpp
 * @brief The only code that changes a MIDI clip's start and loop region, one function per rule
 *        of docs/specs/midi-clip-model.md.
 */

namespace magda {

/** @brief Edits to a MIDI clip's start and loop region, as the MIDI clip spec defines them. */
struct MidiClipEdit {
    /// Puts back a start and loop region as saved, for projects, undo and imports.
    static void restore(ClipInfo& clip, double startBeats, double loopStartBeats,
                        double loopLengthBeats) {
        clip.midiAnchorBeats_ = clean(startBeats);
        clip.loopStartBeats_ = clean(loopStartBeats);
        clip.loopLengthBeats_ = clean(std::max(0.0, loopLengthBeats));
    }

    /// P4: moves the start; while the loop is on, a start at or past the loop end takes the
    /// region along.
    static void setStart(ClipInfo& clip, double startBeats) {
        clip.midiAnchorBeats_ = clean(startBeats);
        if (clip.loopEnabled && hasLoopRegion(clip) && clip.midiAnchorBeats_ >= loopEnd(clip))
            clip.loopStartBeats_ = clip.midiAnchorBeats_;
    }

    /// R1, P4: moves or resizes the loop region; while the loop is on, a loop end at or before
    /// the start takes the start to the new loop start.
    static void setLoopRegion(ClipInfo& clip, double loopStartBeats, double loopLengthBeats) {
        clip.loopStartBeats_ = clean(std::max(0.0, loopStartBeats));
        clip.loopLengthBeats_ = clean(std::max(0.0, loopLengthBeats));
        if (clip.loopEnabled && hasLoopRegion(clip) && loopEnd(clip) <= clip.midiAnchorBeats_)
            clip.midiAnchorBeats_ = clip.loopStartBeats_;
    }

    /// L1 to L3: the region and the start stay as set; a clip with no region gets one over
    /// what it shows.
    static void setLoopEnabled(ClipInfo& clip, bool enabled) {
        if (enabled && !hasLoopRegion(clip)) {
            clip.loopStartBeats_ = clip.midiAnchorBeats_;
            clip.loopLengthBeats_ = clean(clip.getLengthInBeats());
        }
        clip.loopEnabled = enabled;
        if (enabled && hasLoopRegion(clip) && clip.midiAnchorBeats_ >= loopEnd(clip))
            clip.loopStartBeats_ = clip.midiAnchorBeats_;
    }

    /// E1: the left edge moved by @p deltaBeats; the start becomes the content heard there.
    /// Moved earlier, a start inside the loop reads earlier passes, so trimming in and back out
    /// restores the clip. Call before the placement changes.
    static void moveLeftEdge(ClipInfo& clip, double deltaBeats) {
        const auto fold = clip.midiFold(0.0);
        if (deltaBeats > 0.0) {
            clip.midiAnchorBeats_ = clean(contentBeatAt(fold, deltaBeats));
        } else if (fold.loops() && clip.midiAnchorBeats_ >= clip.loopStartBeats_) {
            const double length = clip.loopLengthBeats_;
            const double phase = clip.midiAnchorBeats_ - clip.loopStartBeats_ + deltaBeats;
            clip.midiAnchorBeats_ =
                clean(clip.loopStartBeats_ + (phase - std::floor(phase / length) * length));
        } else {
            clip.midiAnchorBeats_ = clean(clip.midiAnchorBeats_ + deltaBeats);
        }
    }

    /// S1, C2: @p piece starts at the content @p whole plays @p clipBeat beats into it.
    static void startAt(ClipInfo& piece, const ClipInfo& whole, double clipBeat) {
        piece.midiAnchorBeats_ = clean(contentBeatAt(whole.midiFold(0.0), clipBeat));
        piece.loopStartBeats_ = whole.loopStartBeats_;
        piece.loopLengthBeats_ = whole.loopLengthBeats_;
    }

    /// F1, J1: the notes now are what played, from content beat zero, with no loop. Beat 1
    /// moves with the start, which becomes beat zero.
    static void clear(ClipInfo& clip) {
        if (clip.isMidi() && clip.midi().beatOneBeats)
            *clip.midi().beatOneBeats -= clip.midiAnchorBeats_;
        clip.loopEnabled = false;
        restore(clip, 0.0, 0.0, 0.0);
    }

  private:
    /// Every stored value goes through here, so float residue never reaches the fold (#3683).
    static double clean(double beats) {
        return withoutFoldResidue(beats);
    }

    static bool hasLoopRegion(const ClipInfo& clip) {
        return clip.loopLengthBeats_ > 0.0;
    }

    static double loopEnd(const ClipInfo& clip) {
        return clip.loopStartBeats_ + clip.loopLengthBeats_;
    }
};

}  // namespace magda
