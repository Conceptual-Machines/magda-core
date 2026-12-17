// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "ClipInfo.hpp"
#include "TempoUtils.hpp"

namespace magda {

/**
 * @brief Pre-computed display values derived from ClipInfo + BPM.
 *
 * Single source of truth for the waveform editor / clip-rendering paths.
 *
 * Field meanings are deliberately one-purpose. The previous version
 * overloaded "sourceLength" and "sourceFileStart/End" to mean both the
 * displayable source range AND the active loop region — which is what
 * caused the editor to truncate the waveform whenever the loop region
 * was smaller than the source file. The clean contract:
 *
 *   - File extent fields  → always describe the source file on disk.
 *                           Renderers should draw THIS range, full stop.
 *   - Loop region fields  → describe the looping subset within the file.
 *                           Drawn as overlays, never gate the file extent.
 *
 * If you find yourself computing "drawable" or "visible" range from a
 * loop field, that's the bug returning. Reach for the file-extent fields.
 */
struct ClipDisplayInfo {
    // ------- The editor's axis -------
    // A musical clip reads source beats at its interpreted tempo, so every position and
    // length below is beats; otherwise it is timeline seconds.
    bool musical = false;
    double warpedOffset;         // offset on the warp time scale; equals offset when not warped
    double warpedFileEnd = 0.0;  // the file's end on the warp time scale
    std::vector<WarpMarker> warpMarkers;  // the event's warp map; empty when it does not warp
    bool reversed;

    // ------- Source file extent (the only "what to draw" answer) -------
    // Always describes the source audio on disk; never a loop subset.
    // When fileDuration is unknown the factory falls back to the clip's
    // own length so callers always get a sensible draw range.
    double sourceFileStart;  // start of the drawable file range (source-time, seconds)
    double sourceFileEnd;    // end of the drawable file range (source-time, seconds)

    // ------- Loop region (only valid when loopEnabled) -------
    // The active loop subset within the file. Renderers should draw loop
    // brackets / dim out-of-loop content using these — never use them to
    // gate the file extent above.
    bool loopEnabled;
    double loopRegionStartSource;   // loop start in source-time
    double loopRegionLengthSource;  // loop length in source-time

    // The loop region on the editor's axis, measured from the file start.
    double loopStartPositionSeconds;
    double loopEndPositionSeconds;
    double loopLengthSeconds;

    // ------- Offset / phase (for playhead and orange-dot overlays) -------
    double offsetPositionSeconds;         // offset on the axis, from the file start
    double loopOffset;                    // phase within the loop region (source-time)
    double loopPhasePositionSeconds;      // phase position on the axis
    double beatOnePositionSeconds = 0.0;  // the clip's beat 1 (#3651), from file start
    double startEdgeSource = 0.0;         // the source instant at clipEdgeSpan's start

    // Active editor span on the original source-file ruler. Reversal mirrors
    // waveform content inside this range without moving the range itself.
    double activeRegionStartPositionSeconds;
    double activeRegionEndPositionSeconds;

    // Source seconds (warp seconds when warped) per axis unit: source = axis * sourcePerUnit.
    double sourcePerUnit;

    // ============================================================
    // Helpers
    // ============================================================

    double sourceToTimeline(double sourceDelta) const {
        return (sourcePerUnit > 0.0) ? sourceDelta / sourcePerUnit : 0.0;
    }

    double timelineToSource(double timelineDelta) const {
        return timelineDelta * sourcePerUnit;
    }

    /// A source instant on the axis, which is warp time when warped.
    double sourceToAxis(double sourceSeconds) const {
        return sourceToTimeline(warpedSeconds(warpMarkers, sourceSeconds));
    }

    /// The source instant an axis position reads.
    double axisToSource(double axis) const {
        return unwarpedSeconds(warpMarkers, timelineToSource(axis));
    }

    /// The source length a loop @p axisLength long from the loop start reads.
    double loopSourceLengthFor(double axisLength) const {
        if (warpMarkers.empty())
            return timelineToSource(axisLength);
        return axisToSource(loopStartPositionSeconds + axisLength) - loopRegionStartSource;
    }

    /// The loop phase, source seconds from the loop start, that plays at @p axis. A warped loop
    /// folds in warp time, as playback folds it (EventPlacement.cpp: warpLoopOf).
    double loopPhaseAt(double axis) const {
        if (warpMarkers.empty())
            return timelineToSource(axis - loopStartPositionSeconds);
        const double into = loopLengthSeconds > 0.0
                                ? wrapPhase(axis - loopStartPositionSeconds, loopLengthSeconds)
                                : axis - loopStartPositionSeconds;
        return axisToSource(loopStartPositionSeconds + into) - loopRegionStartSource;
    }

    /// Total source file extent in source-time.
    double fileExtentSource() const {
        return sourceFileEnd - sourceFileStart;
    }

    /// Total source file extent on the axis.
    double fileExtentTimeline() const {
        return sourceToTimeline(fileExtentSource());
    }

    bool isLooped() const {
        return loopEnabled && loopRegionLengthSource > 0.0;
    }

    /// Where the file ends on the axis, which is warp time when warped.
    double fileEndOnAxis() const {
        return sourceToTimeline(warpedFileEnd);
    }

    /// The clip's edges on the axis, where the editor's flags and borders sit: a looped clip's
    /// start and loop end, otherwise its start and end within the file. @p axisLength is the
    /// clip's length on the axis.
    std::pair<double, double> clipEdgeSpan(double axisLength) const {
        if (isLooped())
            return {loopPhasePositionSeconds < loopEndPositionSeconds ? loopPhasePositionSeconds
                                                                      : loopStartPositionSeconds,
                    loopEndPositionSeconds};
        // The axis is warp time when warped.
        const double start = sourceToTimeline(warpedOffset);
        return {start, std::min(start + axisLength, fileEndOnAxis())};
    }

    /// Where on the axis a Session run @p elapsedBeats into the clip is; a free clip's axis is
    /// timeline seconds at @p bpm, the factory's tempo. Looped clips wrap around the loop region.
    double sessionPlayheadToDisplayPosition(double elapsedBeats, double bpm) const {
        if (elapsedBeats < 0.0 || !isValidBpm(bpm))
            return -1.0;
        if (musical)
            return displayPositionAfter(elapsedBeats);
        const double elapsed = elapsedBeats * 60.0 / bpm;
        return displayPositionAfter(elapsed);
    }

    /// The axis position @p elapsed axis units into the clip, wrapped around the loop region.
    double displayPositionAfter(double elapsed) const {
        if (isLooped() && loopLengthSeconds > 0.0) {
            const double phaseDisplay = loopPhasePositionSeconds - loopStartPositionSeconds;
            double wrappedDisplay = std::fmod(phaseDisplay + elapsed, loopLengthSeconds);
            if (wrappedDisplay < 0.0)
                wrappedDisplay += loopLengthSeconds;
            return loopStartPositionSeconds + wrappedDisplay;
        }

        return offsetPositionSeconds + elapsed;
    }

    /// Convert an editor-ruler position to original-file time. Outside the
    /// active span the source stays forward; inside a reversed span it mirrors.
    double displayPositionToSourceTime(double timelinePos) const {
        double sourceDisplayPosition = timelinePos;
        if (reversed && timelinePos >= activeRegionStartPositionSeconds &&
            timelinePos <= activeRegionEndPositionSeconds) {
            sourceDisplayPosition =
                activeRegionStartPositionSeconds + activeRegionEndPositionSeconds - timelinePos;
        }
        return sourceFileStart + timelineToSource(sourceDisplayPosition);
    }

    /// Convert an original-file source position to the editor ruler position.
    /// Only positions inside the reversed active span are mirrored.
    double sourceTimeToDisplayPosition(double sourceTime) const {
        double displayPosition = sourceToTimeline(sourceTime - sourceFileStart);
        if (reversed && displayPosition >= activeRegionStartPositionSeconds &&
            displayPosition <= activeRegionEndPositionSeconds) {
            displayPosition =
                activeRegionStartPositionSeconds + activeRegionEndPositionSeconds - displayPosition;
        }
        return displayPosition;
    }

    /// Convert a ruler/display range to an ascending original-file range.
    std::pair<double, double> displayRangeToSourceRange(double displayStart,
                                                        double displayEnd) const {
        const double sourceAtStart = displayPositionToSourceTime(displayStart);
        const double sourceAtEnd = displayPositionToSourceTime(displayEnd);
        return {std::min(sourceAtStart, sourceAtEnd), std::max(sourceAtStart, sourceAtEnd)};
    }

    /// The edit a loop drawn on the axis from @p start to @p end makes to the source region.
    struct LoopEdit {
        enum class Kind { Move, Musical, Source };
        Kind kind = Kind::Move;
        double startSeconds = 0.0;   // loop start in the source
        double lengthBeats = 0.0;    // Musical: the drawn length
        double lengthSeconds = 0.0;  // Source: the drawn length in the source
    };
    /// Beat mode keeps a resized loop's length in beats; anything else edits a source region.
    LoopEdit loopEdit(double start, double end, bool beatMode) const {
        LoopEdit edit;
        edit.startSeconds = axisToSource(start);
        const double length = end - start;
        // A warped loop's source length is what its drawn span reads through the warp.
        const double sourceLength =
            warpMarkers.empty() ? timelineToSource(length) : axisToSource(end) - edit.startSeconds;
        // A warped loop moved at the same axis length can still read a different source length.
        const bool sameLength = warpMarkers.empty()
                                    ? std::abs(length - loopLengthSeconds) <= 1.0e-6
                                    : std::abs(sourceLength - loopRegionLengthSource) <= 1.0e-9;
        if (sameLength) {
            edit.kind = LoopEdit::Kind::Move;
        } else if (beatMode) {
            edit.kind = LoopEdit::Kind::Musical;
            edit.lengthBeats = warpMarkers.empty() ? length : sourceToTimeline(sourceLength);
        } else {
            edit.kind = LoopEdit::Kind::Source;
            edit.lengthSeconds = sourceLength;
        }
        return edit;
    }

    /// A rightward editor drag moves backwards through the original file when reversed.
    double displayDeltaToSourceDelta(double timelineDelta) const {
        const double sourceDelta = timelineToSource(timelineDelta);
        return reversed ? -sourceDelta : sourceDelta;
    }

    /// The engine's beat face (EventPlacement.cpp: usesBeatFace): one source beat plays per
    /// timeline beat, so the axis is the event's own beats.
    static bool isMusical(const AudioEvent& event) {
        return (event.autoTempo || event.warpEnabled) && event.hasInterpretedBpm();
    }

    // ============================================================
    // Factory
    // ============================================================
    //
    // fileDuration is optional; pass 0 if unknown. The source-domain values come off the
    // clip's audio event (#1901).
    static ClipDisplayInfo from(const ClipInfo& clip, double bpm, double fileDuration = 0.0) {
        ClipDisplayInfo d{};
        const double projectBpm = isValidBpm(bpm) ? bpm : DEFAULT_BPM;
        const auto& event = audioEventRef(clip);

        const double clipOffset = event.anchorSeconds();
        const double clipLoopStart = event.loopStartSeconds();
        const double clipLoopLength = event.loopLengthSeconds();

        d.warpedOffset = event.warpedSourceSeconds(clipOffset);
        if (event.warpEnabled)
            d.warpMarkers = event.warpMarkers;
        d.reversed = event.reversed;

        d.musical = isMusical(event);
        if (d.musical) {
            d.sourcePerUnit = event.warpExtentSeconds(1.0, 0.0);
        } else {
            d.sourcePerUnit = (event.speedRatio > 0.0) ? event.speedRatio : 1.0;
        }
        const double clipLength =
            d.musical ? clip.placement.lengthBeats : clip.getTimelineLength(projectBpm);

        // ---- Source file extent (always [0, fileDuration]) ----
        d.sourceFileStart = 0.0;
        if (fileDuration > 0.0) {
            d.sourceFileEnd = fileDuration;
        } else {
            // No thumbnail / file metadata available — fall back to a
            // conservative range derived from the clip's own length so
            // the editor still gets something sane to draw.
            d.sourceFileEnd =
                std::max(clipOffset + d.timelineToSource(clipLength), clipOffset + 0.001);
        }
        d.warpedFileEnd = event.warpedSourceSeconds(d.sourceFileEnd);

        // ---- Loop region ----
        d.loopEnabled = clip.loopEnabled;
        d.loopRegionStartSource = clipLoopStart;
        d.loopRegionLengthSource = clipLoopLength;

        // Sentinel: in the rest of the codebase, `loopLength == 0` while
        // `loopEnabled` is true means "loop the whole remaining source"
        // — the playback path (SessionClipScheduler etc.) treats it that
        // way and it shows up on older / imported / freshly-toggled
        // clips. We mirror that here so the editor / playhead / overlays
        // don't read the same clip as non-looped while it's actively
        // looping in audio. Without this fallback, isLooped() returns
        // false for any zero-length sentinel.
        if (clip.loopEnabled && d.loopRegionLengthSource <= 0.0) {
            const double anchor = std::max(d.loopRegionStartSource, d.sourceFileStart);
            d.loopRegionStartSource = anchor;
            d.loopRegionLengthSource = std::max(0.0, d.sourceFileEnd - anchor);
        }

        // Clamp loop region to file bounds when known. Don't shrink the
        // file-extent fields — only the loop region itself.
        if (fileDuration > 0.0) {
            d.loopRegionStartSource = std::min(d.loopRegionStartSource, fileDuration);
            if (d.loopRegionStartSource + d.loopRegionLengthSource > fileDuration) {
                d.loopRegionLengthSource = std::max(0.0, fileDuration - d.loopRegionStartSource);
            }
        }

        // ---- Phase / offset ----
        // loopOffset = where in the loop region playback starts, relative
        // to loopRegionStartSource; wrapped into [0, loopLength).
        d.loopOffset =
            (d.loopRegionLengthSource > 0.0)
                ? wrapPhase(clipOffset - d.loopRegionStartSource, d.loopRegionLengthSource)
                : 0.0;

        // ---- Editor regions on the axis, from the file start ----
        // A warped loop sits where playback folds it, in warp time.
        const bool warped = !d.warpMarkers.empty();
        d.loopStartPositionSeconds = d.sourceToAxis(d.loopRegionStartSource);
        d.loopLengthSeconds =
            warped ? d.sourceToAxis(d.loopRegionStartSource + d.loopRegionLengthSource) -
                         d.loopStartPositionSeconds
                   : d.sourceToTimeline(d.loopRegionLengthSource);
        // A musical length is authored in beats; its samples only approximate it. A region the
        // file cut short by more than a sample keeps the file's length.
        const double sampleRate = event.sourceSampleRate();
        if (!warped && d.musical && event.loopExtent == RegionExtent::Explicit &&
            event.loopLengthIntent == LoopLengthIntent::Musical && sampleRate > 0.0 &&
            (clipLoopLength - d.loopRegionLengthSource) * sampleRate < 1.0)
            d.loopLengthSeconds = event.loopLengthBeats();
        d.loopEndPositionSeconds = d.loopStartPositionSeconds + d.loopLengthSeconds;

        d.offsetPositionSeconds = d.sourceToAxis(clipOffset);
        d.beatOnePositionSeconds = d.sourceToAxis(event.beatOneSeconds());
        d.loopPhasePositionSeconds =
            warped && d.loopLengthSeconds > 0.0
                ? d.loopStartPositionSeconds +
                      wrapPhase(d.offsetPositionSeconds - d.loopStartPositionSeconds,
                                d.loopLengthSeconds)
                : d.loopStartPositionSeconds + d.sourceToTimeline(d.loopOffset);
        const double phaseSource = warped ? d.axisToSource(d.loopPhasePositionSeconds)
                                          : d.loopRegionStartSource + d.loopOffset;
        d.startEdgeSource = !d.isLooped() ? clipOffset
                            : d.loopPhasePositionSeconds < d.loopEndPositionSeconds
                                ? phaseSource
                                : d.loopRegionStartSource;

        d.activeRegionStartPositionSeconds =
            d.isLooped() ? d.loopStartPositionSeconds : d.offsetPositionSeconds;
        d.activeRegionEndPositionSeconds =
            d.isLooped() ? d.loopEndPositionSeconds
                         : std::min(d.offsetPositionSeconds + clipLength, d.fileEndOnAxis());

        return d;
    }
};

}  // namespace magda
