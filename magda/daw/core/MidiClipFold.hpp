// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cmath>
#include <optional>

/**
 * @file MidiClipFold.hpp
 * @brief Where a MIDI clip's content sounds on the timeline: the one fold that the engine,
 *        the editors, the painters and every edit share.
 */

namespace magda {

/** @brief A MIDI clip's placement over its content, as the fold reads it. */
struct MidiFold {
    /// Timeline beat the clip starts at.
    double clipStartBeat = 0.0;

    /// The content beat the clip's start reads, looped or not.
    double anchorBeats = 0.0;

    bool loopEnabled = false;
    double loopStartBeats = 0.0;
    double loopLengthBeats = 0.0;

    bool loops() const {
        return loopEnabled && loopLengthBeats > 0.0;
    }
};

/// A MIDI clip's start or loop value this close to a 1/960-beat tick is on it: residue left by
/// seconds round trips must not skip the note at a clip's start (#3683).
constexpr double kFoldEpsilon = 1.0e-9;

inline double withoutFoldResidue(double beats) {
    const double tick = std::round(beats * 960.0) / 960.0;
    return std::abs(beats - tick) < kFoldEpsilon ? tick : beats;
}

/**
 * @brief One stretch of a timeline range, in one pass of a clip's loop.
 *
 * A loop is a coordinate change rather than a copy: folding a range through a loop gives a
 * handful of sub-ranges over the one list.
 */
struct MidiFoldPass {
    /// The half-open content range this pass covers of the range.
    double contentStart = 0.0;
    double contentEnd = 0.0;

    /// The timeline beat content beat zero sits at in this pass, so content beat c sounds at
    /// `timelineOfContentZero + c`.
    double timelineOfContentZero = 0.0;

    /// Whether this pass begins inside the range, where notes hanging over into it are struck
    /// again and the previous pass's notes end.
    bool startsPass = false;

    /// Whether this pass runs out inside the range, where everything still sounding from it ends.
    bool endsPass = false;

    /// The content a pass runs from and to: the loop region for a looped clip, and for one that
    /// does not loop, the content under the clip.
    double windowStart = 0.0;
    double windowEnd = 0.0;
};

/// How many passes of one clip's loop a single audio block may cover. loopLengthBeats has no
/// floor in the model, so past this the source counts rather than looping unbounded.
constexpr int kMaxFoldPassesPerBlock = 8;

/**
 * @brief Call @p visit with each pass of the timeline range [@p startBeat, @p endBeat), in order,
 *        until it returns false.
 *
 * A clip that does not loop is always exactly one pass.
 */
template <typename Visit>
void forEachFoldPass(const MidiFold& fold, double startBeat, double endBeat, double clipEndBeat,
                     Visit&& visit) {
    if (endBeat <= startBeat)
        return;

    if (!fold.loops()) {
        MidiFoldPass pass;
        pass.timelineOfContentZero = fold.clipStartBeat - fold.anchorBeats;
        pass.contentStart = startBeat - pass.timelineOfContentZero;
        pass.contentEnd = endBeat - pass.timelineOfContentZero;
        pass.windowStart = fold.anchorBeats;
        pass.windowEnd = clipEndBeat - pass.timelineOfContentZero;
        pass.startsPass = startBeat <= fold.clipStartBeat && fold.clipStartBeat < endBeat;
        pass.endsPass = startBeat < clipEndBeat && clipEndBeat <= endBeat;
        visit(pass);
        return;
    }

    // Elapsed beats are measured in loop time, from the loop start. The first pass runs from the
    // start, which may sit before the loop (P3), to the loop end; each later pass is the region.
    const double length = fold.loopLengthBeats;
    const double phase = fold.anchorBeats - fold.loopStartBeats;
    const double elapsedStart = startBeat - fold.clipStartBeat + phase;
    const double elapsedEnd = endBeat - fold.clipStartBeat + phase;

    const double firstPass = std::fmax(0.0, std::floor(elapsedStart / length));
    // The end is half open, so a range ending exactly on a wrap belongs to the pass it played.
    const double lastPass =
        std::fmax(0.0, std::floor(std::nextafter(elapsedEnd, elapsedStart) / length));

    for (double index = firstPass; index <= lastPass; index += 1.0) {
        const double passStart = index == 0.0 ? std::fmin(0.0, phase) : index * length;
        const double passEnd = (index + 1.0) * length;

        const double from = std::fmax(elapsedStart, passStart);
        const double to = std::fmin(elapsedEnd, passEnd);
        if (to <= from)
            continue;

        const double loopTime = index * length;
        MidiFoldPass pass;
        pass.timelineOfContentZero = fold.clipStartBeat - phase + loopTime - fold.loopStartBeats;
        pass.contentStart = fold.loopStartBeats + (from - loopTime);
        pass.contentEnd = fold.loopStartBeats + (to - loopTime);
        pass.windowStart = fold.loopStartBeats + (passStart - loopTime);
        pass.windowEnd = fold.loopStartBeats + length;
        pass.startsPass = elapsedStart <= passStart;
        pass.endsPass = elapsedEnd >= passEnd;
        if (!visit(pass))
            return;
    }
}

/**
 * @brief Fold [@p startBeat, @p endBeat) into at most kMaxFoldPassesPerBlock passes.
 * @return How many were written into @p out.
 */
inline int foldBlock(const MidiFold& fold, double startBeat, double endBeat, double clipEndBeat,
                     MidiFoldPass (&out)[kMaxFoldPassesPerBlock]) {
    int count = 0;
    forEachFoldPass(fold, startBeat, endBeat, clipEndBeat, [&](const MidiFoldPass& pass) {
        out[count++] = pass;
        return count < kMaxFoldPassesPerBlock;
    });
    return count;
}

/**
 * @brief Calls @p visit(pass, from, to) for each pass across a clip @p clipLengthBeats long, in
 *        clip beats from its start, with the content range [from, to) the pass plays.
 */
template <typename Visit>
void forEachPlayedRange(MidiFold fold, double clipLengthBeats, Visit&& visit) {
    fold.clipStartBeat = 0.0;
    forEachFoldPass(fold, 0.0, clipLengthBeats, clipLengthBeats, [&](const MidiFoldPass& pass) {
        const double from = std::fmax(pass.windowStart, pass.contentStart);
        const double to = std::fmin(pass.windowEnd, pass.contentEnd);
        if (from < to)
            visit(pass, from, to);
        return true;
    });
}

/// The pass a clip's start plays, for a clip ending at @p clipEndBeat.
inline MidiFoldPass firstPass(const MidiFold& fold, double clipEndBeat) {
    MidiFoldPass first;
    forEachFoldPass(fold, fold.clipStartBeat, clipEndBeat, clipEndBeat,
                    [&first](const MidiFoldPass& pass) {
                        first = pass;
                        return false;
                    });
    return first;
}

/// The content beat heard at @p timelineBeat, by the same arithmetic as the passes.
inline double contentBeatAt(const MidiFold& fold, double timelineBeat) {
    const double elapsed = timelineBeat - fold.clipStartBeat;
    if (!fold.loops())
        return fold.anchorBeats + elapsed;

    const double length = fold.loopLengthBeats;
    const double phased = elapsed + fold.anchorBeats - fold.loopStartBeats;
    if (phased < length)
        return fold.loopStartBeats + phased;
    return fold.loopStartBeats + (phased - std::floor(phased / length) * length);
}

/**
 * @brief The clip beat, from the clip's start, where @p contentBeat plays in the pass nearest
 *        @p nearClipBeat, or nullopt when a clip @p clipLengthBeats long never plays it.
 */
inline std::optional<double> clipBeatOfContent(const MidiFold& fold, double clipLengthBeats,
                                               double contentBeat, double nearClipBeat) {
    std::optional<double> best;
    forEachPlayedRange(
        fold, clipLengthBeats, [&](const MidiFoldPass& pass, double from, double to) {
            if (contentBeat < from || contentBeat >= to)
                return;
            const double at = pass.timelineOfContentZero + contentBeat;
            if (!best || std::abs(at - nearClipBeat) < std::abs(*best - nearClipBeat))
                best = at;
        });
    return best;
}

/**
 * @brief Calls @p visit with each clip beat, from the clip's start, where a clip
 *        @p clipLengthBeats long goes back to its loop start.
 */
template <typename Visit>
void forEachLoopReturn(const MidiFold& fold, double clipLengthBeats, Visit&& visit) {
    if (!fold.loops())
        return;
    const double length = fold.loopLengthBeats;
    const double phase = fold.anchorBeats - fold.loopStartBeats;
    const double first = std::fmax(1.0, std::floor(phase / length) + 1.0);
    for (double index = first;; index += 1.0) {
        const double at = index * length - phase;
        if (at >= clipLengthBeats)
            return;
        visit(at);
    }
}

}  // namespace magda
