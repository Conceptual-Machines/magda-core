// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <magda/sdk/sequencer/TimeBend.hpp>
#include <optional>
#include <string>
#include <vector>

#include "clip/MidiEventList.hpp"
#include "clip/WarpMap.hpp"
#include "core/ClipInfo.hpp"
#include "core/TrackTypes.hpp"
#include "core/TypeIds.hpp"
#include "launch/FollowActions.hpp"
#include "launch/SlotRuns.hpp"
#include "transport/TimeDomains.hpp"

/**
 * @file ClipSnapshot.hpp
 * @brief What every track plays, resolved, as one immutable value.
 *
 * Clip positions are deliberately not in the render plan (see RenderPlan.hpp):
 * a plan is topology, and moving a clip is not a topology change. Clips reach
 * the audio thread through this instead, swapped in whole the way a plan is,
 * so an edit to a clip never recompiles a plan.
 *
 * Resolved is the point of it. Occlusion and crossfades are worked out once,
 * at compile time, by the model functions that already own those rules
 * (computeAudibleSpans, effectiveFadesIn), so a `ClipAudio` or `ClipMidi` op
 * never sees an overlap: it plays a span with fades. An edit recompiles this
 * the way a structural change recompiles a plan, so there's no sync protocol
 * between two representations of a lane and no state that can go stale (#2003).
 *
 * Both faces of every instant are carried, beats and seconds. Beats are the
 * model's authority and what auto tempo and warp keep working in; seconds are
 * derived here, once, through the tempo map, since a source is handed seconds
 * (ClipPlacement.hpp) and there must not be a second tempo map on the audio
 * thread. The transport publishes both faces of its cursor for the same
 * reason, and the fingerprint below exists to confirm both were derived
 * through the same map.
 *
 * Not keyed to a plan: everything here is keyed by TrackId, so unlike
 * PlanValues it carries no plan fingerprint and a plan swap doesn't
 * invalidate it. It does carry the tempo map's own fingerprint, since a tempo
 * edit moves every second in it, and a snapshot compiled against a stale map
 * is wrong in a way nothing downstream could otherwise notice.
 */

namespace magda::engine {

/**
 * @brief A stretch of timeline, in both domains.
 *
 * The seconds are what the ends actually are: a beat span occupies different
 * wall-clock seconds depending on where it sits on the tempo curve, so each
 * end is converted separately rather than a length being scaled. Two typed
 * ranges rather than four doubles, so a value from one domain can't arrive
 * where the other was meant with nothing at the call site to catch it
 * (TimeDomains.hpp).
 */
struct SnapshotSpan {
    BeatRange beats;
    SecondsRange seconds;
};

/**
 * @brief One audio event of a clip, and how its file is to be read.
 *
 * The source-domain positions stay in samples at the source's own rate, as
 * the model holds them, so a source-BPM reinterpretation leaves the audible
 * region untouched; converting them is playback's business.
 */
struct AudioEventPlayback {
    EventId eventId = INVALID_EVENT_ID;
    SourceId sourceId = INVALID_SOURCE_ID;

    /// Resolved from the source table at compile time, so nothing on the
    /// audio thread reaches a pool. Always set in a compiled snapshot: an
    /// event whose source the table doesn't hold is dropped with a
    /// diagnostic rather than carried with nothing to read.
    std::string filePath;
    double sourceSampleRate = 0.0;
    double sourceDurationSeconds = 0.0;

    /// Where this event sits on the timeline, absolute: the clip's start
    /// plus the event's own offset. Not cropped to what the lane leaves
    /// audible -- the anchor below is the sample heard at startSeconds, so
    /// this is the origin every read derives from, and only the stretch and
    /// warp settings know how far to advance it if it moved. Cropping
    /// happens via the clip's span and silences, at playback.
    SnapshotSpan span;

    // ---- Source domain (samples at the source's own rate) ------------------

    std::int64_t anchorSamples = 0;
    std::int64_t loopStartSamples = 0;
    std::int64_t loopLengthSamples = 0;

    /// From the clip: whether the region above repeats to fill the event.
    bool loopEnabled = false;

    // ---- Interpretation ----------------------------------------------------

    double interpBpm = 0.0;
    bool autoTempo = false;
    double speedRatio = 1.0;

    /// What actually runs, not the raw field: a mode left at Off still
    /// stretches when something else forced a stretcher on
    /// (AudioEvent::getEffectiveTimeStretchMode). Values are the pinned
    /// project-file integers in TimeStretchModes.hpp.
    int timeStretchMode = 0;

    /// Resampling rather than stretching, only in force when nothing else
    /// has already forced a stretcher on (AudioEvent::isAnalogPitchActive).
    bool analogPitch = false;

    /**
     * @brief Whether the event warps at all -- not the same question as
     * whether @ref warp bends anything.
     *
     * Warp with no markers is identity as a map but is still warp as an
     * interpretation: the model puts such an event in the beat domain at its
     * own bpm and forces a stretcher on it
     * (AudioEvent::sourceInstantToTimelineBeats,
     * AudioEvent::getEffectiveTimeStretchMode). Reading an empty map as "not
     * warping" would play it on the seconds face instead -- a clip that
     * stops following tempo the moment its last marker is deleted.
     */
    bool warpEnabled = false;

    /**
     * @brief Compiled and inverted, never the model's marker list (WarpMap.hpp).
     *
     * Empty is the identity lookup, for an event with no markers and one
     * with none left after compiling alike. In the model's own coordinates,
     * forwards; reverse is a coordinate change EventPlacement.hpp resolves
     * per lookup rather than being baked in, since mirroring the map would
     * need the length of the region the event reads, itself an answer from
     * the map.
     */
    WarpMap warp;

    bool autoPitch = false;
    int autoPitchMode = 0;
    float pitchChange = 0.0f;
    int transpose = 0;

    bool reversed = false;
    bool leftChannelActive = true;
    bool rightChannelActive = true;

    /// This event's own trim. The clip's gain sits above it.
    float gainDb = 0.0f;

    /**
     * @brief The event's own fades, not the clip's.
     *
     * The clip's pair is what its edges play, resolved against the lane;
     * these are what this event fades with inside it. For the event at a
     * clip edge the two are the same fade before and after resolution, so
     * playback shapes that edge once, together with the clip's. Carried per
     * event because fades are per event in the model, and a clip holding
     * several events (#1901) has fades the clip-level pair can't express --
     * promoting only the primary event's would lose every other event's.
     */
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    FadeCurve fadeInCurve = FadeCurve::Linear;
    FadeCurve fadeOutCurve = FadeCurve::Linear;

    /// 0 = gain fade, 1 = speed ramp, as on the clip.
    int fadeInBehaviour = 0;
    int fadeOutBehaviour = 0;

    /// Amplitude over the source, in forward source seconds (#3064). Empty is unity.
    ClipGainEnvelope gainEnvelope;
};

/**
 * @brief One audio clip, as it plays.
 *
 * The span is what the lane leaves audible, not the clip's placement, and
 * the silenced ranges are the holes inside it: nothing on a lane is cut any
 * more, so a clip dropped inside another leaves a hole in the middle of an
 * audio clip rather than splitting it (#2003).
 */
struct AudioClipPlayback {
    ClipId clipId = INVALID_CLIP_ID;

    SnapshotSpan span;
    std::vector<SnapshotSpan> silenced;

    /// The source clip's full envelope when @ref span is a captured window.
    /// Empty for ordinary clips, whose audible span remains the envelope.
    std::optional<SnapshotSpan> envelope;

    const SnapshotSpan& envelopeSpan() const {
        return envelope ? *envelope : span;
    }

    /**
     * @brief Fades, already resolved.
     *
     * What the clip plays with once the lane is known: its own fades,
     * replaced at either edge by a crossfade the length of the overlap that
     * covers it, and scaled to fit when the two would together outrun the
     * clip. A crossfade between two clips is therefore two clips each
     * playing the fade it was given, with nothing downstream pairing them up.
     */
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    FadeCurve fadeInCurve = FadeCurve::Linear;
    FadeCurve fadeOutCurve = FadeCurve::Linear;

    /// The same two lengths on the beat face, derived through the same tempo
    /// map. Only a speed ramp asks for them, and only on an auto tempo clip,
    /// where the material's position is a question about beats -- the ramp
    /// has to be measured in that domain, and converting a fade length on
    /// the audio thread would need a tempo map there.
    double fadeInBeats = 0.0;
    double fadeOutBeats = 0.0;

    /// 0 = gain fade, 1 = speed ramp. A speed ramp is a stretch feature
    /// rather than a gain one, which is why it travels with the fade.
    int fadeInBehaviour = 0;
    int fadeOutBehaviour = 0;

    // ---- Mix ---------------------------------------------------------------

    /// The clip's volume and gain summed, in dB. Per-event trim sits under it
    /// on the event.
    float gainDb = 0.0f;
    float pan = 0.0f;

    /// Ramp on the stopped-to-playing transition. 0 preserves the leading
    /// transient.
    int launchFadeSamples = 0;

    std::vector<AudioEventPlayback> events;
};

/**
 * @brief One MIDI clip, as it plays.
 *
 * The events are the clip's authoritative lists resolved into the messages
 * they play (MidiEventList.hpp) -- what a fronted take or an assembled comp
 * has already been written into: choosing between takes happens in the
 * model, never here, and turning a note into a note-on happens at compile
 * time, never on the audio thread.
 */
struct MidiClipPlayback {
    ClipId clipId = INVALID_CLIP_ID;

    SnapshotSpan span;

    /// A note starting inside one of these does not sound. MIDI plays
    /// around a hole rather than being cut by it.
    std::vector<SnapshotSpan> silenced;

    /// Compiled, never the model's own lists: curve densification, MPE
    /// channel assignment, the same-pitch overlap rule and the two offsets
    /// all resolve once, in the compiler that already owns the rest of the
    /// resolution.
    MidiEventList events;

    /// How the clip's content maps onto the timeline: its loop, its phase
    /// and its content origin -- the only interpretation left for the block
    /// to do.
    MidiFold fold;

    /// The read-head curve the notes play through, on the project grid (#3044). When it is
    /// active the notes are struck where the head crosses them and ended a written length
    /// later; controllers stay where they are written.
    sdk::sequencer::TimeBend bend;
    double bendCycleBeats = 0.0;
};

/**
 * @brief One session slot's material, as if it began at beat zero.
 *
 * A session clip has no position on the timeline: its scene index says
 * which slot it sits in, not when it sounds, since that's decided by a
 * launch at runtime rather than by the model (#2301). So it's compiled at
 * the origin, describing the material and nothing else, and the launch
 * handle's virtual origin maps a block onto it. Compiled through the same
 * path the arrangement's clips go through, so a clip dragged from a slot to
 * the timeline sounds the same in both places.
 */
struct SessionSlotPlayback {
    int sceneIndex = -1;

    CaptureSource captureSource;

    /// Whether this slot is armed to record into (#2464). An armed empty slot
    /// is in the snapshot so that it gets a handle: its launch is quantized
    /// like any other, and there is no clip to compile.
    bool recordTarget = false;

    /// The slot's material, at most one of each. Empty means the slot holds
    /// a clip that compiled to nothing playable, a diagnostic rather than a
    /// slot that does nothing.
    std::vector<AudioClipPlayback> audio;
    std::vector<MidiClipPlayback> midi;

    /// What one pass through the slot is worth, which is what a launch
    /// handle re-triggers on. The clip's own loop is a separate thing that
    /// happens inside this.
    double lengthBeats = 0.0;

    /// The handle's re-trigger interval, or none for a slot that does not
    /// loop. Kept separate from lengthBeats: one describes the material and
    /// the other whether the launcher repeats it.
    std::optional<double> loopBeats;

    /// Where in the material each repeat starts: past an intro the first pass plays once.
    double loopFromBeats = 0.0;

    /// What the slot does when its run reaches the end (#2304). Carried into
    /// the handle table, which is what the audio thread reads it from.
    SlotFollow follow;
};

struct TrackClipPlayback {
    TrackId trackId = INVALID_TRACK_ID;
    std::vector<AudioClipPlayback> audio;
    std::vector<MidiClipPlayback> midi;

    /// Whether the arrangement above sounds. Session mode silences it whether
    /// or not a slot is launched (#2485).
    /// Read per block by the track's arrangement sources.
    TrackPlaybackMode playbackMode = TrackPlaybackMode::Arrangement;

    /// Sorted by scene index, so two compiles of one model agree.
    std::vector<SessionSlotPlayback> session;

    /// The slot at @p sceneIndex, or null.
    const SessionSlotPlayback* slot(int sceneIndex) const;
};

/**
 * @brief The whole arrangement, resolved.
 *
 * Tracks are sorted by id and clips within a track by start, so two compiles
 * of the same model produce the same snapshot -- what makes it golden
 * testable and keeps a dump diff meaningful.
 */
struct ClipSnapshot {
    static constexpr int kVersion = 2;

    int version = kVersion;

    /// The tempo map the seconds were derived through. A snapshot whose
    /// fingerprint is not the transport's was compiled against a tempo that
    /// has since changed, and every second in it is wrong by however much
    /// the map moved.
    std::uint64_t tempoFingerprint = 0;

    /// Distinct per compile, and so not part of what makes two compiles the same snapshot: an
    /// identity, which a stretcher primed against one snapshot is checked against (#2786).
    std::uint64_t serial = 0;

    std::vector<TrackClipPlayback> tracks;

    /// Clips the compile could not express, in compile order. Never a
    /// silent drop: a clip that will not sound says here why. A clip the
    /// lane leaves inaudible is not one of these, since being covered isn't
    /// a failure.
    std::vector<std::string> diagnostics;

    /// The track's playback, or null. A binary search: the audio thread
    /// asks once per block and the list is sorted, so nothing hashes and
    /// nothing allocates.
    const TrackClipPlayback* find(TrackId trackId) const;
};

}  // namespace magda::engine
