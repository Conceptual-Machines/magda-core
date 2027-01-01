// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <magda/sdk/sequencer/TimeBend.hpp>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <variant>
#include <vector>

#include "ClipGainEnvelope.hpp"
#include "ClipTypes.hpp"
#include "MidiClipFold.hpp"
#include "SourcePool.hpp"
#include "TempoMap.hpp"
#include "TempoUtils.hpp"
#include "TimeStretchModes.hpp"
#include "TrackTypes.hpp"
#include "TypeIds.hpp"

namespace magda {

/// Wrap a value into [0, period). Used for loop phase calculations.
inline double wrapPhase(double value, double period) {
    if (period <= 0.0)
        return 0.0;
    double result = std::fmod(value, period);
    if (result < 0.0)
        result += period;
    return result;
}

/**
 * Fade curve type.
 *
 * PINNED: persisted in project files as these integers, and MAGDA-owned. The
 * values do not move.
 */
enum class FadeCurve : int { Linear = 1, Convex = 2, Concave = 3, SCurve = 4 };

/**
 * @brief Per-note pitch expression point (MPE pitch glide)
 *
 * Beat position is relative to the note's start. Value is a pitch offset in
 * semitones from the note's base pitch (MPE pitchbend, ±48 semitone range).
 */
struct MidiPitchExpressionPoint {
    double beat = 0.0;       // Position relative to note start (0..note length)
    double semitones = 0.0;  // Pitch offset in semitones (-48..+48)

    // Shape of the segment running from this point to the next one, in the same
    // -3..+3 scale every other curve in the app uses (CurvePoint::tension,
    // MidiCCData::tension). Zero is the straight line this used to always be,
    // so a glide authored before #2198 reads back unchanged. Owned by the left
    // point, as segments are everywhere else here; the last point's value is
    // carried but never shapes anything.
    double tension = 0.0;

    bool operator==(const MidiPitchExpressionPoint&) const = default;
};

/**
 * @brief One point of a note's MPE timbre or pressure (#1571).
 *
 * Beat is relative to the note's start; value is the 7-bit wire value over 127.
 */
struct MidiNoteExpressionPoint {
    double beat = 0.0;
    double value = 0.0;
    double tension = 0.0;  // The segment to the next point, as MidiPitchExpressionPoint::tension.

    bool operator==(const MidiNoteExpressionPoint&) const = default;
};

/**
 * @brief MIDI note data for MIDI clips
 */
struct MidiNote {
    int noteNumber = 60;       // MIDI note number (0-127)
    int velocity = 100;        // Note velocity (0-127)
    double startBeat = 0.0;    // Start position in beats within clip
    double lengthBeats = 1.0;  // Duration in beats
    int chordGroup = 0;        // 0 = unlinked, >0 = linked to ChordAnnotation with same ID

    // Per-note pitch glide (MPE). Sorted by beat. Empty = no expression.
    std::vector<MidiPitchExpressionPoint> pitchExpression;

    // Per-note MPE timbre (CC74) and pressure, each sorted by beat. Empty = at rest.
    std::vector<MidiNoteExpressionPoint> timbreExpression;
    std::vector<MidiNoteExpressionPoint> pressureExpression;

    // A keyswitch is still an ordinary MIDI note on the wire. Keeping its
    // authored role lets remote clients and editors distinguish articulation
    // triggers from musical notes without changing playback semantics.
    bool keyswitch = false;
    /// Kept in the clip and drawn, but neither played nor exported (#3771).
    bool muted = false;
    /// The channel of the track's multichannel rack this note plays, 0 for none: then the first.
    /// Not a MIDI channel, which per-note expression uses (#3938).
    int rackChannel = 0;
    EventId id = INVALID_EVENT_ID;

    /// Extension data by drawer lane id (#3639). Replaced, never changed in place: copies share it.
    std::map<juce::String, juce::var> extensionData;

    bool hasPitchExpression() const {
        return !pitchExpression.empty();
    }

    /// Any per-note MPE dimension, which puts the whole clip on member channels.
    bool hasExpression() const {
        return hasPitchExpression() || !timbreExpression.empty() || !pressureExpression.empty();
    }

    bool operator==(const MidiNote&) const = default;
};

/// A note's MPE dimensions that are values rather than pitch (#1571).
enum class NoteExpression { Timbre, Pressure };

inline std::vector<MidiNoteExpressionPoint>& expressionLane(MidiNote& note,
                                                            NoteExpression dimension) {
    return dimension == NoteExpression::Timbre ? note.timbreExpression : note.pressureExpression;
}

inline const std::vector<MidiNoteExpressionPoint>& expressionLane(const MidiNote& note,
                                                                  NoteExpression dimension) {
    return dimension == NoteExpression::Timbre ? note.timbreExpression : note.pressureExpression;
}

/// True when every MPE point of the note lies within 0..lengthBeats (#3465).
inline bool expressionWithinNote(const MidiNote& note) {
    constexpr double epsilon = 1e-9;
    const auto within = [&](const auto& lane) {
        return std::ranges::all_of(lane, [&](const auto& point) {
            return point.beat >= 0.0 && point.beat <= note.lengthBeats + epsilon;
        });
    };
    return within(note.pitchExpression) && within(note.timbreExpression) &&
           within(note.pressureExpression);
}

/// Sorts each of the note's MPE lanes by beat, keeping the order of points that share one.
inline void sortExpression(MidiNote& note) {
    std::ranges::stable_sort(note.pitchExpression, {}, &MidiPitchExpressionPoint::beat);
    std::ranges::stable_sort(note.timbreExpression, {}, &MidiNoteExpressionPoint::beat);
    std::ranges::stable_sort(note.pressureExpression, {}, &MidiNoteExpressionPoint::beat);
}

/**
 * @brief Curve interpolation type for CC/PitchBend events
 */
enum class MidiCurveType : int { Step = 0, Linear = 1, Bezier = 2 };

/**
 * @brief Bezier handle offset for CC/PitchBend curve shaping
 */
struct MidiCurveHandle {
    double dx = 0.0;     // Beat offset from parent point
    double dy = 0.0;     // Normalized value offset from parent point
    bool linked = true;  // Mirror handles when one is moved

    bool operator==(const MidiCurveHandle&) const = default;
};

/**
 * @brief MIDI CC data for recorded CC events
 */
struct MidiCCData {
    int controller = 0;         // CC number (0-127)
    int value = 0;              // CC value (0-127)
    double beatPosition = 0.0;  // Position in beats within clip
    MidiCurveType curveType = MidiCurveType::Step;
    double tension = 0.0;  // -3 to +3 curve shape
    MidiCurveHandle inHandle;
    MidiCurveHandle outHandle;
    EventId id = INVALID_EVENT_ID;

    bool operator==(const MidiCCData&) const = default;
};

/**
 * @brief MIDI pitch bend data for recorded pitch bend events
 */
struct MidiPitchBendData {
    int value = 0;              // 0-16383, center=8192
    double beatPosition = 0.0;  // Position in beats within clip
    MidiCurveType curveType = MidiCurveType::Step;
    double tension = 0.0;  // -3 to +3 curve shape
    MidiCurveHandle inHandle;
    MidiCurveHandle outHandle;
    EventId id = INVALID_EVENT_ID;

    bool operator==(const MidiPitchBendData&) const = default;
};

/** @brief One channel-pressure event. */
struct MidiChannelPressureData {
    int value = 0;              // 0-127
    double beatPosition = 0.0;  // Position in beats within clip
    EventId id = INVALID_EVENT_ID;

    bool operator==(const MidiChannelPressureData&) const = default;
};

/** @brief One polyphonic-aftertouch event, addressed to a note number. */
struct MidiPolyAftertouchData {
    int noteNumber = 60;        // 0-127
    int value = 0;              // 0-127
    double beatPosition = 0.0;  // Position in beats within clip
    EventId id = INVALID_EVENT_ID;

    bool operator==(const MidiPolyAftertouchData&) const = default;
};

/** @brief One program change; a set bank is sent as CC 0 and CC 32 before it. */
struct MidiProgramChangeData {
    int program = 0;            // 0-127
    int bankMsb = -1;           // 0-127, or -1 for no bank select
    int bankLsb = -1;           // 0-127, or -1 for no bank select
    double beatPosition = 0.0;  // Position in beats within clip
    EventId id = INVALID_EVENT_ID;

    bool operator==(const MidiProgramChangeData&) const = default;
};

/** @brief One value on an extension's drawer lane, held from its beat until the next (#3639). */
struct ExtensionLaneEvent {
    double beatPosition = 0.0;  ///< In the clip's content, like a program change.
    /// Replaced, never changed in place: copies of the clip share it.
    juce::var value;

    bool operator==(const ExtensionLaneEvent&) const = default;
};

/// Each extension lane's events, by lane id, sorted by beat.
using ExtensionLanes = std::map<juce::String, std::vector<ExtensionLaneEvent>>;

/** The complete editable MIDI-event state of one clip. */
struct MidiEventState {
    std::vector<MidiNote> notes;
    std::vector<MidiCCData> cc;
    std::vector<MidiPitchBendData> pitchBend;
    std::vector<MidiChannelPressureData> channelPressure;
    std::vector<MidiPolyAftertouchData> polyAftertouch;
    std::vector<MidiProgramChangeData> programChanges;
    ExtensionLanes extensionLanes;
    EventId nextEventId = 1;

    bool operator==(const MidiEventState&) const = default;
};

/**
 * @brief Clip placement on a musical timeline.
 *
 * This is content-agnostic: audio, MIDI, automation, and future clip-like
 * objects all occupy a project beat range. Audio source offsets and loop
 * regions are separate source-domain data.
 */
struct ClipPlacement {
    double startBeat = 0.0;
    double lengthBeats = 4.0;

    double endBeat() const {
        return startBeat + lengthBeats;
    }

    bool operator==(const ClipPlacement&) const = default;
};

/**
 * @brief One warp marker: a point in the source pinned to a warped position.
 *
 * Both sides are seconds, unchanged from before the event split (#1901): the
 * marker moved onto the event, its units did not. Re-expressing the warp side
 * in beats would change where markers land under a tempo change, and the
 * container/content split is meant to be behaviour-neutral.
 */
struct WarpMarker {
    double sourceTime = 0.0;
    double warpTime = 0.0;

    bool operator==(const WarpMarker&) const = default;
};

/// The warp seconds @p markers read a source instant at: piecewise linear between markers, slope 1
/// past them, identity with none.
inline double warpedSeconds(const std::vector<WarpMarker>& markers, double sourceSeconds) {
    if (markers.empty())
        return sourceSeconds;

    // Storage order is not guaranteed (the renderer sorts by warpTime for
    // its own purposes), so bracket by value rather than by index.
    const WarpMarker* below = nullptr;
    const WarpMarker* above = nullptr;
    for (const auto& marker : markers) {
        if (marker.sourceTime <= sourceSeconds &&
            (below == nullptr || marker.sourceTime > below->sourceTime)) {
            below = &marker;
        }
        if (marker.sourceTime >= sourceSeconds &&
            (above == nullptr || marker.sourceTime < above->sourceTime)) {
            above = &marker;
        }
    }

    if (below == nullptr)
        return sourceSeconds + (above->warpTime - above->sourceTime);
    if (above == nullptr)
        return sourceSeconds + (below->warpTime - below->sourceTime);

    const double span = above->sourceTime - below->sourceTime;
    if (span <= 0.0)
        return below->warpTime;

    const double t = (sourceSeconds - below->sourceTime) / span;
    return below->warpTime + t * (above->warpTime - below->warpTime);
}

/// The inverse of warpedSeconds: the source instant a warp position reads.
inline double unwarpedSeconds(const std::vector<WarpMarker>& markers, double warpSeconds) {
    if (markers.empty())
        return warpSeconds;

    const WarpMarker* below = nullptr;
    const WarpMarker* above = nullptr;
    for (const auto& marker : markers) {
        if (marker.warpTime <= warpSeconds &&
            (below == nullptr || marker.warpTime > below->warpTime)) {
            below = &marker;
        }
        if (marker.warpTime >= warpSeconds &&
            (above == nullptr || marker.warpTime < above->warpTime)) {
            above = &marker;
        }
    }

    if (below == nullptr)
        return warpSeconds + (above->sourceTime - above->warpTime);
    if (above == nullptr)
        return warpSeconds + (below->sourceTime - below->warpTime);

    const double span = above->warpTime - below->warpTime;
    if (span <= 0.0)
        return below->sourceTime;

    const double t = (warpSeconds - below->warpTime) / span;
    return below->sourceTime + t * (above->sourceTime - below->sourceTime);
}

/**
 * @brief A named, coloured range of the source (#2316). Annotation only: playback never reads it.
 *
 * Source seconds, the domain of WarpMarker::sourceTime. sourceEnd == sourceStart is a point label.
 */
struct LabelRegion {
    std::string name;
    juce::Colour colour;
    double sourceStart = 0.0;
    double sourceEnd = 0.0;

    bool isPoint() const {
        return sourceEnd <= sourceStart;
    }

    bool operator==(const LabelRegion&) const = default;
};

/// Who last wrote an interpretation value (#2674). A value the user set is
/// replaced only by the user; anything else gives way to a newer answer.
/// Project is the tempo LOOP assumed for a free clip (#3060), a guess.
enum class Provenance { None, FileMetadata, Analysis, User, Project };

/// What the loop region covers. WholeSource and Interpretation are derived
/// from the file and the interpretation; only Explicit is a range of its own.
enum class RegionExtent { WholeSource, Interpretation, Explicit };

/// Which unit remains authoritative when an explicit loop length is
/// reinterpreted at another source tempo (#2675).
enum class LoopLengthIntent { Source, Musical };

struct LoopLengthState {
    int64_t samples = 0;
    RegionExtent extent = RegionExtent::WholeSource;
    LoopLengthIntent intent = LoopLengthIntent::Source;
    double musicalBeats = 0.0;

    bool operator==(const LoopLengthState&) const = default;
};

/// What the user asked of beat mode. Whether it is active is autoTempo, which
/// also needs a tempo (#2676).
enum class PlaybackIntent { Free, Beat };

/**
 * @brief Placement of a source inside a clip (#1901).
 *
 * Level 2 of the clip model. An event says which Source is heard, which part of
 * it, where inside the clip, and how the audio is interpreted. It does NOT know
 * about the timeline: its geometry is relative to the owning clip's start, and
 * the clip's bounds are a window that crops it.
 *
 * Coordinate rule: everything geometric is beats; source positions and
 * source-authored loop lengths are samples at the source's own rate. A loop
 * authored in beats keeps that beat length across source-BPM corrections.
 */
struct AudioEvent {
    EventId id = INVALID_EVENT_ID;
    SourceId sourceId = INVALID_SOURCE_ID;

    // ---- Clip-relative geometry (beats) ------------------------------------

    /// Start relative to the owning clip's start. May be negative (the head is
    /// cropped by the clip window).
    double startBeat = 0.0;
    double lengthBeats = 0.0;

    // ---- Source domain (samples at the source's own rate) ------------------

    /// Where reading begins in the source, mapped through the warp map.
    int64_t sourceAnchorSamples = 0;

    /// Source region that repeats to fill the event: how ONE event tiles its
    /// own file. Whether it loops at all is ClipInfo::loopEnabled, which both
    /// content types share and which did not move.
    int64_t loopStartSamples = 0;
    int64_t loopLengthSamples = 0;  // 0 = whole source, until phase 4 of #2674
    RegionExtent loopExtent = RegionExtent::WholeSource;
    LoopLengthIntent loopLengthIntent = LoopLengthIntent::Source;
    double musicalLoopLengthBeats = 0.0;

    /// The clip's beat 1 (#3651): where its bars count from, as a position in the source.
    int64_t beatOneSamples = 0;

    /// Source seconds mapped through the warp markers.
    ///
    /// Markers are (sourceTime, warpTime) pairs in source seconds, and the map
    /// between them is piecewise linear. Outside the marker range the source
    /// plays at its own rate, so the nearest marker's offset carries on at
    /// slope 1. Identity when warp is off or no markers exist, which makes
    /// every caller below warp-agnostic.
    double warpedSourceSeconds(double sourceSeconds) const {
        return warpEnabled ? warpedSeconds(warpMarkers, sourceSeconds) : sourceSeconds;
    }

    /// The inverse of warpedSourceSeconds: the source instant a warp position reads.
    double unwarpedSourceSeconds(double warpSeconds) const {
        return warpEnabled ? unwarpedSeconds(warpMarkers, warpSeconds) : warpSeconds;
    }

    /// Warp seconds the event reads across a timeline span of @p beats lasting
    /// @p timelineSeconds: through the interpretation in beat mode or warp,
    /// through speedRatio otherwise.
    double warpExtentSeconds(double beats, double timelineSeconds) const {
        if ((autoTempo || warpEnabled) && hasInterpretedBpm())
            return beats * 60.0 / interpBpm;
        return timelineToSource(timelineSeconds);
    }

    /// Source seconds read from the anchor across @p beats lasting @p timelineSeconds.
    double sourceExtentSeconds(double beats, double timelineSeconds) const {
        const double anchor = anchorSeconds();
        return unwarpedSourceSeconds(warpedSourceSeconds(anchor) +
                                     warpExtentSeconds(beats, timelineSeconds)) -
               anchor;
    }

    /// Move the anchor @p warpSeconds further along the reading, so a clip
    /// cut there resumes where the uncut one was (#3017).
    void advanceAnchor(double warpSeconds) {
        setAnchorSeconds(unwarpedSourceSeconds(warpedSourceSeconds(anchorSeconds()) + warpSeconds));
    }

    /// A source-domain instant expressed in TIMELINE beats.
    ///
    /// Beat mode and warp both hand the engine source-beat processing, so in
    /// either the warped position scales by the event's own interpretation.
    /// Otherwise the region plays at its recorded rate and the timeline span
    /// comes from seconds and the project tempo.
    double sourceInstantToTimelineBeats(double sourceSeconds, double projectBpm) const {
        const double warped = warpedSourceSeconds(sourceSeconds);

        if ((autoTempo || warpEnabled) && hasInterpretedBpm())
            return warped * interpBpm / 60.0;

        return isValidBpm(projectBpm) ? sourceToTimeline(warped) * projectBpm / 60.0 : 0.0;
    }

    /// Re-express the source-domain positions at a different sample rate.
    ///
    /// They are counts at the source's own rate, so whenever that rate changes
    /// under them (an unresolved source being probed, a relink onto a file at
    /// another rate, a swap onto a different source for the same audio) the
    /// same counts would otherwise mean a different instant in the file.
    void rescaleSourcePositions(double oldRate, double newRate) {
        if (oldRate <= 0.0 || newRate <= 0.0 || std::abs(newRate - oldRate) < 1.0e-9)
            return;

        const double ratio = newRate / oldRate;
        const auto scale = [ratio](int64_t samples) {
            return static_cast<int64_t>(std::llround(static_cast<double>(samples) * ratio));
        };
        sourceAnchorSamples = scale(sourceAnchorSamples);
        loopStartSamples = scale(loopStartSamples);
        loopLengthSamples = scale(loopLengthSamples);
        beatOneSamples = scale(beatOneSamples);
    }

    // ---- Interpretation (seeded from the Source, then owned by the user) ---

    double interpBpm = 0.0;
    Provenance bpmFrom = Provenance::None;
    double interpTotalBeats = 0.0;
    Provenance beatsFrom = Provenance::None;

    /// Musical key this event is interpreted in. Empty = unknown. keyRoot is
    /// "C" / "C#" / ... / "B"; keyScale is "major" / "minor". Inspector edits
    /// live here until the user explicitly saves them to the media library.
    std::string keyRoot;
    std::string keyScale;

    PlaybackIntent playbackIntent = PlaybackIntent::Free;
    bool autoTempo = false;  // granted: the intent asks and a tempo exists
    double speedRatio = 1.0;
    int timeStretchMode = 0;
    bool warpEnabled = false;
    std::vector<WarpMarker> warpMarkers;
    std::vector<LabelRegion> labelRegions;

    bool autoPitch = false;
    bool analogPitch = false;
    int autoPitchMode = 0;     // 0=pitchTrack, 1=chordTrackMono, 2=chordTrackPoly
    float pitchChange = 0.0f;  // -48 to +48 semitones
    int transpose = 0;         // -24 to +24 semitones (only when !autoPitch)

    bool reversed = false;
    bool autoDetectBeats = false;
    float beatSensitivity = 0.5f;

    bool leftChannelActive = true;
    bool rightChannelActive = true;

    // ---- Per-event mix -----------------------------------------------------

    /// Trim for this event alone. The clip's own gain sits above it.
    float gainDB = 0.0f;

    // Seconds, as before the event split. Fades are per-event now, but making
    // them tempo-relative is a behaviour change and does not belong in a
    // structural refactor.
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    int fadeInType = 1;  // FadeCurve
    int fadeOutType = 1;
    int fadeInBehaviour = 0;  // 0=gainFade, 1=speedRamp
    int fadeOutBehaviour = 0;

    /// Amplitude over the source (#3064). Empty is unity, so older projects play as before.
    ClipGainEnvelope gainEnvelope;

    bool operator==(const AudioEvent&) const = default;

    double endBeat() const {
        return startBeat + lengthBeats;
    }

    // ---- Source resolution -------------------------------------------------

    const Source* source() const {
        return SourcePool::getInstance().get(sourceId);
    }
    double sourceSampleRate() const {
        return sourceRateOf(sourceId);
    }
    juce::String sourceFilePath() const {
        return sourcePathOf(sourceId);
    }
    double sourceDurationSeconds() const {
        return sourceDurationOf(sourceId);
    }

    // ---- Source-domain conversions ----------------------------------------
    //
    // Source-authored lengths use samples; musical lengths retain beats and
    // materialize samples at the current interpretation tempo.

    /// Whether this event has been interpreted at a tempo. Every beat view
    /// below is zero without one, and beat mode is a claim nothing can honour
    /// (#2676).
    bool hasInterpretedBpm() const {
        return interpBpm > 0.0;
    }

    int64_t secondsToSourceSamples(double seconds) const {
        return static_cast<int64_t>(std::llround(juce::jmax(0.0, seconds) * sourceSampleRate()));
    }

    void afterInterpretationChange() {
        if (loopExtent == RegionExtent::Interpretation)
            fitRegionToInterpretation();
        else if (loopExtent == RegionExtent::Explicit &&
                 loopLengthIntent == LoopLengthIntent::Musical)
            fitRegionToMusicalLength();
        resolveBeatMode();
    }

    // ---- Playback intent ---------------------------------------------------

    bool wantsBeatMode() const {
        return playbackIntent != PlaybackIntent::Free;
    }

    /// Beat mode is granted only with a tempo behind it: every beat view
    /// answers zero without one and the engine declines the beat face anyway
    /// (EventPlacement.cpp: usesBeatFace, #2676).
    void resolveBeatMode() {
        autoTempo = wantsBeatMode() && hasInterpretedBpm();
    }

    void setPlaybackIntent(PlaybackIntent intent) {
        playbackIntent = intent;
        resolveBeatMode();
    }

    /// The BEAT toggle: a plain yes or no from the user.
    void setBeatMode(bool enabled) {
        setPlaybackIntent(enabled ? PlaybackIntent::Beat : PlaybackIntent::Free);
    }

    // ---- Interpretation writes ---------------------------------------------

    static bool provenanceAllows(Provenance existing, Provenance incoming) {
        return existing != Provenance::User || incoming == Provenance::User;
    }

    /// Write the tempo unless the user owns it. A region sized by the
    /// interpretation follows, and beat mode is re-resolved.
    bool adoptBpm(double bpm, Provenance from) {
        if (bpm <= 0.0 || !provenanceAllows(bpmFrom, from))
            return false;
        interpBpm = bpm;
        bpmFrom = from;
        afterInterpretationChange();
        return true;
    }

    bool adoptTotalBeats(double beats, Provenance from) {
        if (beats <= 0.0 || !provenanceAllows(beatsFrom, from))
            return false;
        interpTotalBeats = beats;
        beatsFrom = from;
        afterInterpretationChange();
        return true;
    }

    /// Take another event's interpretation with its ownership, as a copy or
    /// paste does. Goes through adoption so a value the user owns here stays.
    void adoptInterpretationFrom(const AudioEvent& src) {
        adoptBpm(src.interpBpm, src.bpmFrom);
        adoptTotalBeats(src.interpTotalBeats, src.beatsFrom);
    }

    // ---- Region extent -----------------------------------------------------

    /// The region is totalBeats at bpm from its start; no-op until both exist.
    void fitRegionToInterpretation() {
        if (hasInterpretedBpm() && interpTotalBeats > 0.0)
            loopLengthSamples = secondsToSourceSamples(interpTotalBeats * 60.0 / interpBpm);
    }

    void fitRegionToMusicalLength() {
        if (hasInterpretedBpm() && musicalLoopLengthBeats >= 0.0)
            loopLengthSamples = secondsToSourceSamples(musicalLoopLengthBeats * 60.0 / interpBpm);
    }

    void setLoopExtent(RegionExtent extent) {
        loopExtent = extent;
        if (extent != RegionExtent::Explicit) {
            loopLengthIntent = LoopLengthIntent::Source;
            musicalLoopLengthBeats = 0.0;
        }
        if (extent == RegionExtent::WholeSource)
            loopLengthSamples = 0;
        else if (extent == RegionExtent::Interpretation)
            fitRegionToInterpretation();
    }

    /// A whole-source region becomes the beat count once there is one to
    /// follow. Callers gate on the clip looping: a non-looping clip reads to
    /// the file end and has no cycle to size.
    void followInterpretationIfWholeSource() {
        if (loopExtent == RegionExtent::WholeSource && hasInterpretedBpm() &&
            interpTotalBeats > 0.0)
            setLoopExtent(RegionExtent::Interpretation);
    }

    LoopLengthState loopLengthState() const {
        return {loopLengthSamples, loopExtent, loopLengthIntent, musicalLoopLengthBeats};
    }

    /// Put an undo or serialized snapshot back without changing its intent.
    void restoreLoopLength(const LoopLengthState& state) {
        loopLengthSamples = juce::jmax<int64_t>(0, state.samples);
        loopExtent = state.extent;
        loopLengthIntent = state.intent;
        musicalLoopLengthBeats =
            std::isfinite(state.musicalBeats) ? juce::jmax(0.0, state.musicalBeats) : 0.0;
        if (loopExtent != RegionExtent::Explicit || loopLengthIntent == LoopLengthIntent::Source) {
            loopLengthIntent = LoopLengthIntent::Source;
            musicalLoopLengthBeats = 0.0;
        }
    }

    void restoreLoopLength(int64_t lengthSamples, RegionExtent extent) {
        restoreLoopLength({lengthSamples, extent, LoopLengthIntent::Source, 0.0});
    }

    /// Keep source-authored explicit ranges inside the file. Derived and
    /// musical ranges may overrun it; the reader handles that (#2674).
    void clampLoopRegionToSource(double fileDurationSeconds) {
        if (fileDurationSeconds <= 0.0)
            return;
        setLoopStartSeconds(juce::jlimit(0.0, fileDurationSeconds, loopStartSeconds()));
        if (loopExtent != RegionExtent::Explicit || loopLengthIntent == LoopLengthIntent::Musical)
            return;
        const double available = fileDurationSeconds - loopStartSeconds();
        if (loopLengthSeconds() > available)
            loopLengthSamples = secondsToSourceSamples(juce::jmax(0.0, available));
    }

    double anchorSeconds() const {
        return static_cast<double>(sourceAnchorSamples) / sourceSampleRate();
    }
    double anchorBeats() const {
        return hasInterpretedBpm() ? anchorSeconds() * interpBpm / 60.0 : 0.0;
    }
    double beatOneSeconds() const {
        return static_cast<double>(beatOneSamples) / sourceSampleRate();
    }
    void setAnchorSeconds(double seconds) {
        sourceAnchorSamples =
            static_cast<int64_t>(std::llround(juce::jmax(0.0, seconds) * sourceSampleRate()));
    }
    void setAnchorBeats(double beats) {
        if (hasInterpretedBpm())
            setAnchorSeconds(juce::jmax(0.0, beats) * 60.0 / interpBpm);
    }

    double loopStartSeconds() const {
        return static_cast<double>(loopStartSamples) / sourceSampleRate();
    }
    double loopLengthSeconds() const {
        return static_cast<double>(loopLengthSamples) / sourceSampleRate();
    }
    double loopStartBeats() const {
        return hasInterpretedBpm() ? loopStartSeconds() * interpBpm / 60.0 : 0.0;
    }
    double loopLengthBeats() const {
        if (loopExtent == RegionExtent::Explicit && loopLengthIntent == LoopLengthIntent::Musical)
            return musicalLoopLengthBeats;
        return hasInterpretedBpm() ? loopLengthSeconds() * interpBpm / 60.0 : 0.0;
    }
    void setLoopStartSeconds(double seconds) {
        loopStartSamples = secondsToSourceSamples(seconds);
    }
    /// A length set directly is a range of its own: the extent becomes
    /// Explicit and stops following the interpretation.
    void setLoopLengthSeconds(double seconds) {
        const double length = std::isfinite(seconds) ? juce::jmax(0.0, seconds) : 0.0;
        loopLengthSamples = secondsToSourceSamples(length);
        loopExtent = RegionExtent::Explicit;
        loopLengthIntent = LoopLengthIntent::Source;
        musicalLoopLengthBeats = 0.0;
    }
    void setLoopStartBeats(double beats) {
        if (hasInterpretedBpm())
            setLoopStartSeconds(juce::jmax(0.0, beats) * 60.0 / interpBpm);
    }
    void setLoopLengthBeats(double beats) {
        musicalLoopLengthBeats = std::isfinite(beats) ? juce::jmax(0.0, beats) : 0.0;
        loopExtent = RegionExtent::Explicit;
        loopLengthIntent = LoopLengthIntent::Musical;
        fitRegionToMusicalLength();
    }

    int64_t resolvedLoopLengthSamples(double sampleRate) const {
        if (loopExtent == RegionExtent::Explicit && loopLengthIntent == LoopLengthIntent::Musical &&
            hasInterpretedBpm() && std::isfinite(sampleRate) && sampleRate > 0.0) {
            return static_cast<int64_t>(
                std::llround(musicalLoopLengthBeats * 60.0 / interpBpm * sampleRate));
        }
        return loopLengthSamples;
    }

    /// Phase of the read position within the loop region (source seconds).
    double loopPhaseSeconds() const {
        return static_cast<double>(sourceAnchorSamples - loopStartSamples) / sourceSampleRate();
    }

    // ---- Playback interpretation -------------------------------------------

    /// Analog pitch resamples instead of stretching, so it is only in force
    /// when nothing else has already forced a stretcher on.
    bool isAnalogPitchActive() const {
        return analogPitch && !autoTempo && !warpEnabled;
    }

    /// The stretch mode actually applied at playback. Leaving the mode at "Off"
    /// while the event is in beat mode, warped, sped up or pitch-shifted still
    /// stretches, using the default quality engine. UI readouts must show this,
    /// not the raw field, so the inspector and the audio editor agree.
    int getEffectiveTimeStretchMode() const {
        if (timeStretchMode == 0 && !isAnalogPitchActive() &&
            (autoTempo || warpEnabled || std::abs(speedRatio - 1.0) > 0.001 ||
             std::abs(pitchChange) > 0.001f)) {
            return time_stretch_mode::kSignalsmith;
        }
        return timeStretchMode;
    }

    /// Source seconds -> timeline seconds (speed FACTOR: faster = shorter).
    double sourceToTimeline(double sourceTime) const {
        return sourceTime / speedRatio;
    }
    /// Timeline seconds -> source seconds.
    double timelineToSource(double timelineTime) const {
        return timelineTime * speedRatio;
    }

    /// Source seconds consumed by the event: the loop region if one is set,
    /// otherwise whatever the event's own timeline extent asks for.
    double sourceLengthSeconds(double eventTimelineSeconds) const {
        const double sampleRate = sourceSampleRate();
        const auto lengthSamples = resolvedLoopLengthSamples(sampleRate);
        return lengthSamples > 0 ? static_cast<double>(lengthSamples) / sampleRate
                                 : timelineToSource(eventTimelineSeconds);
    }

    /// Offset handed to the engine, in timeline seconds. Looped: the phase
    /// within the loop region. Non-looped: the trim point. Measured in warp
    /// time, which is where the fork applies an offset to a warped clip.
    ///
    /// In beat mode speedRatio is pinned to 1 and the real stretch is
    /// projectBpm / interpBpm, so the source distance has to travel through the
    /// beat domain to come out as timeline seconds.
    double engineOffsetSeconds(bool looped, double projectBpm = 0.0) const {
        const double anchorWarp = warpedSourceSeconds(anchorSeconds());
        const double read =
            looped ? anchorWarp - warpedSourceSeconds(loopStartSeconds()) : anchorWarp;
        if (autoTempo && isValidBpm(projectBpm))
            return hasInterpretedBpm() ? read * interpBpm / projectBpm : 0.0;
        return sourceToTimeline(read);
    }
    double engineLoopStartSeconds() const {
        return sourceToTimeline(loopStartSeconds());
    }
    double engineLoopEndSeconds(double eventTimelineSeconds) const {
        return sourceToTimeline(loopStartSeconds() + sourceLengthSeconds(eventTimelineSeconds));
    }

    /// Seed the interpretation from what the file itself says (loop info,
    /// an ACID chunk). Fills gaps only, so a value already here always wins. A beat
    /// count without a tempo is not taken.
    void seedInterpretation(double numBeats, double bpm, Provenance from) {
        if (bpm <= 0.0)
            return;
        if (!hasInterpretedBpm())
            adoptBpm(bpm, from);
        if (interpTotalBeats <= 0.0)
            adoptTotalBeats(numBeats, from);
    }

    /// Seed from the pooled source's analysis. Beats are counted at whatever
    /// tempo the event ends up with, which may be the user's rather than the
    /// source's.
    void seedInterpretationFromSource() {
        const auto* src = source();
        if (src == nullptr)
            return;
        adoptBpm(src->detectedBpm, Provenance::Analysis);
        if (hasInterpretedBpm() && src->durationSeconds > 0.0)
            adoptTotalBeats(beatCountForDuration(src->durationSeconds, interpBpm),
                            Provenance::Analysis);
        if (keyRoot.empty())
            keyRoot = src->detectedKeyRoot;
        if (keyScale.empty())
            keyScale = src->detectedKeyScale;
    }
};

/**
 * @brief One loop-record take: a single recorded pass over the loop range.
 *
 * Loop recording captures each pass as its own audio file (the continuous
 * recording is split at the loop boundaries). filePath is the on-disk source
 * for that pass; durationSeconds is its audio length.
 *
 * Takes have no per-take time offset: they are loop-aligned alternatives that
 * all share the clip start (take 0 at t=0). Recording before the loop with Loop
 * on therefore does not preserve the pre-loop lead-in as a take; the clip is
 * loop-aligned. Supporting a lead-in would require a per-take offset here and in
 * the comp model.
 */
struct AudioTake {
    juce::String filePath;
    double durationSeconds = 0.0;

    bool operator==(const AudioTake&) const = default;
};

/**
 * @brief One comp section: the take that plays over [startSeconds, endSeconds).
 *
 * Comp sections tile the comp timeline (source-domain seconds, take 0 at t=0).
 * They are kept sorted and contiguous; a comp is the ordered list of sections.
 * takeIndex points into AudioClipModel::takes.
 */
struct CompSection {
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    int takeIndex = 0;

    bool operator==(const CompSection&) const = default;
};

struct AudioClipModel {
    // Ordered list of audio events (#1901). The clip hosts them; it knows
    // nothing about files directly. Kept sorted by startBeat.
    //
    // Today nothing in the app produces more than one event: slicing, comping
    // and consolidation-without-render are the event-level features that switch
    // on later. The model, serialization and engine bridge all handle N.
    std::vector<AudioEvent> events;
    int nextEventId = 1;

    // The source clip edges used by fades and speed ramps. Captured material
    // keeps this window while its placement crops the recorded interval.
    std::optional<ClipPlacement> envelopeWindow;

    // Loop-record takes, one per pass. Empty for ordinary single-source clips.
    // When non-empty, the primary event's source mirrors
    // takes[currentTakeIndex].filePath (the active take that plays back).
    std::vector<AudioTake> takes;
    int currentTakeIndex = 0;

    // Comping. When compActive is true the clip plays a rendered composite
    // (the primary event's source is the comp render) assembled from `comp`,
    // which assigns a take to each region of the comp timeline. Empty = no comp.
    //
    // Comping keeps its render-based shape for now; turning takes into event
    // lanes and dropping the render is the follow-up to #1901, not part of the
    // schema split.
    std::vector<CompSection> comp;
    bool compActive = false;

    bool operator==(const AudioClipModel&) const = default;

    AudioEvent* primaryEvent() {
        return events.empty() ? nullptr : &events.front();
    }
    const AudioEvent* primaryEvent() const {
        return events.empty() ? nullptr : &events.front();
    }

    AudioEvent* findEvent(EventId eventId) {
        for (auto& event : events)
            if (event.id == eventId)
                return &event;
        return nullptr;
    }
    const AudioEvent* findEvent(EventId eventId) const {
        for (const auto& event : events)
            if (event.id == eventId)
                return &event;
        return nullptr;
    }

    /// Append an event with a freshly allocated id and return it.
    ///
    /// The reference is into `events`, so a later addEvent invalidates it.
    /// Hold the id, not the reference, across calls.
    AudioEvent& addEvent(AudioEvent event) {
        event.id = nextEventId++;
        events.push_back(std::move(event));
        return events.back();
    }
};

/**
 * @brief One MIDI loop-record take: a single recorded pass over the loop range.
 *
 * The MIDI counterpart of AudioTake. Where audio takes are file references,
 * MIDI takes are full note/controller snapshots — assembling a comp needs no
 * render, just picking which take's events play. Immutable once recorded.
 */
struct MidiTake {
    std::vector<MidiNote> notes;
    std::vector<MidiCCData> cc;
    std::vector<MidiPitchBendData> pitchBend;
    std::vector<MidiChannelPressureData> channelPressure;
    std::vector<MidiPolyAftertouchData> polyAftertouch;
    std::vector<MidiProgramChangeData> programChanges;

    bool operator==(const MidiTake&) const = default;
};

/**
 * @brief One MIDI comp section: the take that plays over [startBeat, endBeat).
 *
 * The beats-domain counterpart of CompSection. Sections tile the comp timeline
 * (take 0 at beat 0), kept sorted and contiguous; a comp is the ordered list.
 * takeIndex points into MidiClipModel::takes. Unlike audio there is no render —
 * the active note list is assembled directly from the sections + take note sets.
 */
struct MidiCompSection {
    double startBeat = 0.0;
    double endBeat = 0.0;
    int takeIndex = 0;

    bool operator==(const MidiCompSection&) const = default;
};

struct MidiClipModel {
    juce::String sourceFilePath;

    // Loop-record takes, one per pass. Empty for ordinary single-pass clips.
    // When non-empty, the active take's events are mirrored into the clip's
    // authoritative ClipInfo::midiNotes / midiCCData / midiPitchBendData (the
    // rendered, engine-synced content) — mirroring how AudioClipModel fronts
    // takes[currentTakeIndex] into the primary event's source.
    std::vector<MidiTake> takes;
    int currentTakeIndex = 0;

    // One id space across every active MIDI event kind. IDs are stable across
    // reordering and undo/redo, and are what remote update/delete operations
    // address. Takes inherit the IDs of the active events mirrored into them.
    EventId nextEventId = 1;

    // Comping. When compActive, the authoritative event vectors are assembled
    // from `comp` (each section assigns a take to a beat range) instead of a
    // single take. Empty comp = no comp.
    std::vector<MidiCompSection> comp;
    bool compActive = false;

    /// The clip's beat 1 (#3651): where its bars count from, in content beats. Unset counts
    /// from where the editor shows the clip starting (ClipOperations::midiBeatOne).
    std::optional<double> beatOneBeats;

    bool operator==(const MidiClipModel&) const = default;
};

using ClipContent = std::variant<MidiClipModel, AudioClipModel>;

/**
 * @brief Clip data structure containing all clip properties
 */
struct ClipInfo {
    friend struct MidiClipEdit;
    ClipId id = INVALID_CLIP_ID;
    TrackId trackId = INVALID_TRACK_ID;
    juce::String name;
    juce::Colour colour;
    ClipView view = ClipView::Arrangement;  // Which view this clip belongs to
    ClipContent content = MidiClipModel{};

    // Ghost clips. Clips sharing a non-zero linkGroupId mirror their
    // content-defining fields (see copySharedContentFrom): editing any member
    // updates all of them. Symmetric — there is no "original". 0 = unlinked.
    // A group with a single remaining member is inert (no propagation, no
    // ghost visuals); groups are never auto-dissolved so delete-undo restores
    // membership cleanly.
    int linkGroupId = 0;

    // Timeline position. This is the canonical placement model for every clip type.
    ClipPlacement placement;

    // Enable/disable toggle (#1736). Disabled clips do not play - excluded
    // from the playback graph.
    // Per-instance (NOT ghost-shared): disabling one link-group member must
    // not silence its siblings.
    bool enabled = true;

    // This clip plays through an overlap instead of the two silencing each
    // other (#2003). Set on either side of an overlap it is enough: the clip
    // you can see and right-click is the one on top, but it is the one
    // underneath that would go quiet, and both gestures mean the same thing.
    //
    // Applies to audio and MIDI alike, and it is the ONLY thing that decides:
    // autoCrossfade shapes an overlap that already plays both, and cannot keep
    // a clip alive on its own.
    bool overlapPlaysBoth = false;

    // Stacking order within a track (#2003). Higher sits on top: it draws over
    // the clips below it and owns the span it covers, which silences the part
    // of a lower clip underneath it without touching that clip's placement or
    // content. Bumped whenever the user places or moves a clip, so "on top"
    // means "put there last" — geometry cannot tell a big clip dropped onto a
    // small one from a small clip dropped onto a big one. 0 on clips saved
    // before this existed; ties fall back to clip id, which preserves the
    // creation order those projects had.
    int stackOrder = 0;

    ClipType getType() const {
        return std::holds_alternative<AudioClipModel>(content) ? ClipType::Audio : ClipType::MIDI;
    }

    bool isAudio() const {
        return std::holds_alternative<AudioClipModel>(content);
    }

    bool isMidi() const {
        return std::holds_alternative<MidiClipModel>(content);
    }

    AudioClipModel& audio() {
        return std::get<AudioClipModel>(content);
    }

    const AudioClipModel& audio() const {
        return std::get<AudioClipModel>(content);
    }

    MidiClipModel& midi() {
        return std::get<MidiClipModel>(content);
    }

    const MidiClipModel& midi() const {
        return std::get<MidiClipModel>(content);
    }

    void setAudioContent() {
        content = AudioClipModel{};
    }

    void setMidiContent() {
        content = MidiClipModel{};
    }

    /// Front MIDI take `idx`: copy its events into the authoritative active
    /// note/CC/pitchbend vectors and mark it current. No-op unless this is a
    /// MIDI clip with that take. Mirrors how audio fronts takes[idx] into the
    /// clip source.
    void frontMidiTake(int idx) {
        if (!isMidi())
            return;
        auto& m = midi();
        if (idx < 0 || idx >= static_cast<int>(m.takes.size()))
            return;
        m.currentTakeIndex = idx;
        midiNotes = m.takes[static_cast<size_t>(idx)].notes;
        midiCCData = m.takes[static_cast<size_t>(idx)].cc;
        midiPitchBendData = m.takes[static_cast<size_t>(idx)].pitchBend;
        midiChannelPressureData = m.takes[static_cast<size_t>(idx)].channelPressure;
        midiPolyAftertouchData = m.takes[static_cast<size_t>(idx)].polyAftertouch;
        midiProgramChangeData = m.takes[static_cast<size_t>(idx)].programChanges;
        ensureMidiEventIds();
    }

    // Transient UI: whether the loop-record take lanes are expanded in the
    // waveform editor (collapsed = the normal single active-take waveform).
    // Not serialized.
    bool takesExpanded = true;

    // Transitional mirrors for call sites that still access beat fields directly.
    // Kept in sync by setPlacementBeats.
    double startBeats = 0.0;

    // =========================================================================
    // Event access (audio clips)
    //
    // Phase A of #1901 never builds a clip with more than one event, so
    // primaryEvent() is the whole story for existing call sites. It becomes
    // "the event the user is editing" once the UI gains event selection; it is
    // not a permanent stand-in for iterating events.
    // =========================================================================

    AudioEvent* primaryEvent() {
        return isAudio() ? audio().primaryEvent() : nullptr;
    }
    const AudioEvent* primaryEvent() const {
        return isAudio() ? audio().primaryEvent() : nullptr;
    }

    /// Every audio event. Audio clips only: this is a checked variant access
    /// and throws for MIDI, deliberately, so a caller that has not established
    /// the content type fails loudly instead of writing into a discarded list.
    /// Use primaryEvent(), which returns nullptr for MIDI, when unsure.
    std::vector<AudioEvent>& events() {
        return audio().events;
    }
    const std::vector<AudioEvent>& events() const {
        return audio().events;
    }

    // =========================================================================
    // Looping
    //
    // Unchanged by #1901. The toggle is shared by both content types, and
    // loopStartBeats_ / loopLengthBeats_ are the MIDI loop in clip beats. Only
    // an audio clip's source REGION moved, onto its event, because that is a
    // position in a file rather than on the timeline.
    // =========================================================================

    bool loopEnabled = false;

    /// Loop start in TIMELINE beats for whichever content the clip holds.
    /// Same domain rules as loopLengthInBeats below.
    double loopStartInBeats(double projectBpm) const {
        const auto* event = primaryEvent();
        if (event == nullptr)
            return loopStartBeats_;

        return event->sourceInstantToTimelineBeats(event->loopStartSeconds(), projectBpm);
    }

    /// Loop length in TIMELINE beats for whichever content the clip holds.
    ///
    /// A MIDI clip keeps it in the field above, already in timeline beats. An
    /// audio clip's loop is a source region, and the two domains only coincide
    /// under beat mode, where the source is stretched onto the project grid.
    /// Off beat mode the region plays at its own rate, so its timeline span
    /// comes from seconds and the project tempo. AudioEvent::loopLengthBeats()
    /// is the SOURCE-beat view and is not interchangeable with this.
    double loopLengthInBeats(double projectBpm) const {
        const auto* event = primaryEvent();
        if (event == nullptr)
            return loopLengthBeats_;

        // The difference of the two mapped boundaries, not a scaled length: a
        // warped region does not stretch uniformly, so scaling its duration
        // would disagree with where its end actually lands.
        const double start = event->loopStartSeconds();
        return event->sourceInstantToTimelineBeats(start + event->loopLengthSeconds(), projectBpm) -
               event->sourceInstantToTimelineBeats(start, projectBpm);
    }

    /**
     * @brief @ref loopLengthBeats_, or the whole clip when it carries a zero.
     *
     * A v1 project can still hold the 0 sentinel, which would otherwise ask the
     * engine to loop nothing. Read straight from the field rather than through
     * loopLengthInBeats() above: the callers are MIDI clips, whose loop is
     * already in clip beats and needs no source-region mapping.
     */
    double effectiveLoopLengthBeats() const {
        return loopLengthBeats_ > 0.0 ? loopLengthBeats_ : getLengthInBeats();
    }

    // =========================================================================
    // Clip-level placement and mix
    //
    // How the audio is read and interpreted lives on the events. What stays
    // here belongs to the container: where it sits, whether it plays, how it is
    // launched, and its own gain.
    // =========================================================================

    double lengthBeats = 4.0;  // Transitional mirror of placement.lengthBeats

    // Per-Clip Mix
    static constexpr float kMinVolumeDB = -100.0f;
    static constexpr float kMaxVolumeDB = 0.0f;
    static constexpr float kMinGainDB = 0.0f;
    static constexpr float kMaxGainDB = 24.0f;
    float volumeDB = 0.0f;  // Volume: -inf to 0 dB (clip handle)
    float gainDB = 0.0f;    // Gain: 0 to +24 dB (inspector only)
    float pan = 0.0f;       // -1.0 to 1.0

    // Fade this clip's edge across an overlap with the neighbouring clip on the
    // same track, instead of cutting. It shapes an overlap that plays both
    // (overlapPlaysBoth) and does not create one: fading into a clip that has
    // been silenced under this one is a dip, not a fade (#2003). Crossfades
    // BETWEEN events inside one clip are an event-level concern.
    bool autoCrossfade = false;

    /// Whether the editors show and edit the gain envelope (#3064). A view flag, per instance.
    bool gainEnvelopeShown = false;

    // launchFadeSamples: ramp on the stopped→playing transition. Default 256;
    // 0 preserves the leading transient.
    int launchFadeSamples = 256;

    // MIDI-specific properties
    std::vector<MidiNote> midiNotes;
    std::vector<MidiCCData> midiCCData;
    std::vector<MidiPitchBendData> midiPitchBendData;
    std::vector<MidiChannelPressureData> midiChannelPressureData;
    std::vector<MidiPolyAftertouchData> midiPolyAftertouchData;
    std::vector<MidiProgramChangeData> midiProgramChangeData;
    /// Kept for lanes no installed extension provides.
    ExtensionLanes extensionLanes;

    MidiEventState midiEventState() const {
        MidiEventState state;
        state.notes = midiNotes;
        state.cc = midiCCData;
        state.pitchBend = midiPitchBendData;
        state.channelPressure = midiChannelPressureData;
        state.polyAftertouch = midiPolyAftertouchData;
        state.programChanges = midiProgramChangeData;
        state.extensionLanes = extensionLanes;
        state.nextEventId = isMidi() ? midi().nextEventId : 1;
        return state;
    }

    void setMidiEventState(MidiEventState state) {
        if (!isMidi())
            return;
        midiNotes = std::move(state.notes);
        midiCCData = std::move(state.cc);
        midiPitchBendData = std::move(state.pitchBend);
        midiChannelPressureData = std::move(state.channelPressure);
        midiPolyAftertouchData = std::move(state.polyAftertouch);
        midiProgramChangeData = std::move(state.programChanges);
        extensionLanes = std::move(state.extensionLanes);
        midi().nextEventId = state.nextEventId;
        ensureMidiEventIds();
    }

    /** Assign ids to legacy/imported events and advance the per-clip allocator. */
    void ensureMidiEventIds() {
        if (!isMidi())
            return;

        auto& next = midi().nextEventId;
        const auto observe = [&next](const auto& events) {
            for (const auto& event : events)
                if (event.id != INVALID_EVENT_ID)
                    next = std::max(next, event.id + 1);
        };
        observe(midiNotes);
        observe(midiCCData);
        observe(midiPitchBendData);
        observe(midiChannelPressureData);
        observe(midiPolyAftertouchData);
        observe(midiProgramChangeData);

        // IDs only need to be unique in the active event set. A take mirrors
        // that set while it is active, so identical IDs in inactive takes are
        // intentional rather than collisions.
        std::unordered_set<EventId> seen;

        const auto assign = [&next, &seen](auto& events) {
            for (auto& event : events) {
                if (event.id == INVALID_EVENT_ID || !seen.insert(event.id).second) {
                    event.id = next++;
                    seen.insert(event.id);
                }
            }
        };
        assign(midiNotes);
        assign(midiCCData);
        assign(midiPitchBendData);
        assign(midiChannelPressureData);
        assign(midiPolyAftertouchData);
        assign(midiProgramChangeData);

        auto& model = midi();
        if (!model.compActive && !model.takes.empty()) {
            const auto index =
                std::clamp(model.currentTakeIndex, 0, static_cast<int>(model.takes.size()) - 1);
            auto& active = model.takes[static_cast<std::size_t>(index)];
            active.notes = midiNotes;
            active.cc = midiCCData;
            active.pitchBend = midiPitchBendData;
            active.channelPressure = midiChannelPressureData;
            active.polyAftertouch = midiPolyAftertouchData;
            active.programChanges = midiProgramChangeData;
        }
    }

    EventId allocateMidiEventId() {
        if (!isMidi())
            return INVALID_EVENT_ID;
        ensureMidiEventIds();
        return midi().nextEventId++;
    }

    // Chord annotations (displayed in piano roll chord row)
    struct ChordAnnotation {
        double beatPosition = 0.0;  // Position within clip (beats)
        double lengthBeats = 4.0;   // Display width (beats)
        juce::String chordName;     // Display name, e.g. "Cmaj7", "Am/E"
        int chordGroup = 0;         // 0 = unlinked, >0 = linked to notes with same ID

        bool operator==(const ChordAnnotation&) const = default;
    };
    std::vector<ChordAnnotation> chordAnnotations;
    int nextChordGroupId = 1;  // Counter for generating unique chord group IDs
    /// How far into the loop region the clip's start reads, unwrapped.
    double midiLoopPhaseBeats() const {
        return midiAnchorBeats_ - loopStartBeats_;
    }

    /// The fold of this MIDI clip's content, with the clip starting at @p clipStartBeat.
    MidiFold midiFold(double clipStartBeat) const {
        return {clipStartBeat, midiAnchorBeats_, loopEnabled, loopStartBeats_, loopLengthBeats_};
    }

    MidiFold midiFold() const {
        return midiFold(placement.startBeat);
    }

    /// The read-head curve the clip's notes play through, on the project grid (#3044).
    sdk::sequencer::TimeBend timeBend;

    // Session view properties
    int sceneIndex = -1;  // -1 = not in session view (arrangement only)

    // Per-clip grid settings (MIDI editor)
    static constexpr int DEFAULT_MIDI_EDITOR_ROW_HEIGHT = 12;
    static constexpr int MIN_MIDI_EDITOR_ROW_HEIGHT = 6;
    static constexpr int MAX_MIDI_EDITOR_ROW_HEIGHT = 40;

    bool gridAutoGrid = true;
    int gridNumerator = 1;
    int gridDenominator = 4;
    bool gridSnapEnabled = true;
    int midiEditorRowHeight = 0;  // 0 = editor default
    // Piano roll chord lane, per clip; unset follows the track (on with a Chord Engine).
    std::optional<bool> chordLaneVisible;

    // Session launch properties
    LaunchMode launchMode = LaunchMode::Trigger;
    LaunchQuantize launchQuantize = LaunchQuantize::OneBar;
    FollowAction followAction = FollowAction::None;
    double followActionDelayBeats = 0.0;
    int followActionLoopCount = 1;

    // Session playhead in clip-elapsed beats, wrapped at the cycle; -1.0 = not playing.
    double sessionPlayheadBeats = -1.0;

    // Constants
    static constexpr double MIN_CLIP_LENGTH = 0.1;

    // Helpers
    void setPlacementBeats(double startBeat, double beatLength) {
        placement.startBeat = juce::jmax(0.0, startBeat);
        placement.lengthBeats = juce::jmax(0.0, beatLength);
        startBeats = placement.startBeat;
        lengthBeats = placement.lengthBeats;
        syncSingleEventToClipBounds();
    }

    /// Keep a single-event clip's content coextensive with its container.
    ///
    /// Phase A of #1901 splits the schema without changing behaviour, so a clip
    /// and the one event inside it stay the same extent and every existing
    /// resize/trim path keeps working unchanged. Clips holding several events
    /// are already representable, and for those the clip bounds are a window
    /// that crops rather than resizes, so this deliberately does nothing.
    void syncSingleEventToClipBounds() {
        if (!isAudio())
            return;
        auto& list = audio().events;
        if (list.size() != 1 || audio().envelopeWindow.has_value())
            return;
        list.front().startBeat = 0.0;
        list.front().lengthBeats = placement.lengthBeats;
    }

    /// Event fields a ghost sibling mirrors: what the source IS and how it is
    /// interpreted, plus the gain envelope and beat 1, which belong to the sound. The
    /// placement-coupled fields (anchor, loop region, speedRatio, fades,
    /// channels, gain, and the event's own geometry) stay
    /// per-instance, so one ghost's resize or trim cannot corrupt its siblings.
    /// Kept in lockstep with sharedEventFieldsEqual below.
    static void copySharedEventFieldsFrom(AudioEvent& dst, const AudioEvent& src) {
        dst.sourceId = src.sourceId;
        dst.interpBpm = src.interpBpm;
        dst.bpmFrom = src.bpmFrom;
        dst.interpTotalBeats = src.interpTotalBeats;
        dst.beatsFrom = src.beatsFrom;
        dst.keyRoot = src.keyRoot;
        dst.keyScale = src.keyScale;
        dst.playbackIntent = src.playbackIntent;
        dst.autoTempo = src.autoTempo;
        dst.timeStretchMode = src.timeStretchMode;
        dst.warpEnabled = src.warpEnabled;
        dst.warpMarkers = src.warpMarkers;
        dst.labelRegions = src.labelRegions;
        dst.autoPitch = src.autoPitch;
        dst.analogPitch = src.analogPitch;
        dst.autoPitchMode = src.autoPitchMode;
        dst.pitchChange = src.pitchChange;
        dst.transpose = src.transpose;
        dst.reversed = src.reversed;
        dst.autoDetectBeats = src.autoDetectBeats;
        dst.beatSensitivity = src.beatSensitivity;
        dst.gainEnvelope = src.gainEnvelope;
        dst.beatOneSamples = src.beatOneSamples;
        // The region stays per-instance, but one sized by the interpretation
        // has to follow the interpretation it just received.
        dst.afterInterpretationChange();
    }

    static bool sharedEventFieldsEqual(const AudioEvent& a, const AudioEvent& b) {
        return a.sourceId == b.sourceId && a.interpBpm == b.interpBpm && a.bpmFrom == b.bpmFrom &&
               a.interpTotalBeats == b.interpTotalBeats && a.beatsFrom == b.beatsFrom &&
               a.keyRoot == b.keyRoot && a.keyScale == b.keyScale &&
               a.playbackIntent == b.playbackIntent && a.autoTempo == b.autoTempo &&
               a.timeStretchMode == b.timeStretchMode && a.warpEnabled == b.warpEnabled &&
               a.warpMarkers == b.warpMarkers && a.labelRegions == b.labelRegions &&
               a.autoPitch == b.autoPitch && a.analogPitch == b.analogPitch &&
               a.autoPitchMode == b.autoPitchMode && a.pitchChange == b.pitchChange &&
               a.transpose == b.transpose && a.reversed == b.reversed &&
               a.autoDetectBeats == b.autoDetectBeats && a.beatSensitivity == b.beatSensitivity &&
               a.gainEnvelope == b.gainEnvelope && a.beatOneSamples == b.beatOneSamples;
    }

    /// Copy the content-defining fields from a link-group sibling (ghost-clip
    /// mirroring). Everything that says WHAT the clip contains and how the
    /// source is interpreted is shared — including the name (the UI appends a
    /// per-instance #index for display); everything that says WHERE it sits
    /// and how it mixes stays per-instance: id, trackId, colour, view,
    /// placement (+ derived mirrors), volume/gain/pan, launch and grid
    /// settings, plus the per-instance event fields listed above.
    ///
    /// When the two clips disagree on how many events they hold, the sibling's
    /// event list is taken wholesale: the structure itself changed, and there
    /// is no per-instance state on an event that does not exist yet.
    void copySharedContentFrom(const ClipInfo& src) {
        const EventId previousMidiNextEventId = isMidi() ? midi().nextEventId : 1;
        name = src.name;

        if (isAudio() && src.isAudio() && events().size() == src.events().size()) {
            for (size_t i = 0; i < events().size(); ++i)
                copySharedEventFieldsFrom(events()[i], src.events()[i]);
            auto& dstAudio = audio();
            const auto& srcAudio = src.audio();
            // Ids stay per-instance, so the allocator must never step back
            // behind one already handed out here. Equal today because every
            // live flow keeps link-group members at one event; once slicing
            // lets their histories diverge, taking the source's counter
            // verbatim could mint a duplicate on the next addEvent.
            dstAudio.nextEventId = juce::jmax(dstAudio.nextEventId, srcAudio.nextEventId);
            dstAudio.takes = srcAudio.takes;
            dstAudio.currentTakeIndex = srcAudio.currentTakeIndex;
            dstAudio.comp = srcAudio.comp;
            dstAudio.compActive = srcAudio.compActive;
        } else {
            // Wholesale: this replaces every per-instance event field (anchor,
            // region, speedRatio, fades, channels, gain, geometry) and adopts
            // the source's event ids. Only reachable when the event structure
            // itself differs, which no Phase A flow produces. Slicing will:
            // it needs a prefix match here, not a swap.
            jassert(!isAudio() || !src.isAudio() || events().size() == src.events().size());
            content = src.content;
        }

        // MIDI ids are copied with the shared event vectors below, but the
        // allocator remains per clip instance and must never move backwards.
        // Otherwise a ghost with a longer edit history could reuse an id on
        // its next local add after receiving a sibling update.
        if (isMidi() && src.isMidi())
            midi().nextEventId = juce::jmax(previousMidiNextEventId, src.midi().nextEventId);

        midiNotes = src.midiNotes;
        midiCCData = src.midiCCData;
        midiPitchBendData = src.midiPitchBendData;
        midiChannelPressureData = src.midiChannelPressureData;
        midiPolyAftertouchData = src.midiPolyAftertouchData;
        midiProgramChangeData = src.midiProgramChangeData;
        extensionLanes = src.extensionLanes;
        chordAnnotations = src.chordAnnotations;
        nextChordGroupId = src.nextChordGroupId;
        timeBend = src.timeBend;
    }

    /// True when the content-defining fields are identical: the exact set
    /// copySharedContentFrom mirrors, kept in lockstep with it. Lets the
    /// ghost-clip propagation skip the deep sibling copies (and the sibling
    /// notifications) when an edit only touched per-instance state.
    bool sharedContentEquals(const ClipInfo& src) const {
        if (name != src.name || midiNotes != src.midiNotes || midiCCData != src.midiCCData ||
            midiPitchBendData != src.midiPitchBendData ||
            midiChannelPressureData != src.midiChannelPressureData ||
            midiPolyAftertouchData != src.midiPolyAftertouchData ||
            midiProgramChangeData != src.midiProgramChangeData ||
            extensionLanes != src.extensionLanes || chordAnnotations != src.chordAnnotations ||
            nextChordGroupId != src.nextChordGroupId || !(timeBend == src.timeBend)) {
            return false;
        }

        if (isMidi() && src.isMidi()) {
            auto a = midi();
            auto b = src.midi();
            // Allocation history is intentionally per-instance and is not
            // shared content. Ignore it once all persisted MIDI content has
            // otherwise been compared.
            a.nextEventId = b.nextEventId;
            return a == b;
        }

        if (!isAudio() || !src.isAudio())
            return content == src.content;

        const auto& a = audio();
        const auto& b = src.audio();
        if (a.events.size() != b.events.size() || a.nextEventId != b.nextEventId ||
            a.takes != b.takes || a.currentTakeIndex != b.currentTakeIndex || a.comp != b.comp ||
            a.compActive != b.compActive) {
            return false;
        }
        for (size_t i = 0; i < a.events.size(); ++i)
            if (!sharedEventFieldsEqual(a.events[i], b.events[i]))
                return false;
        return true;
    }

    /// Get end position in beats without BPM conversion (beats are always valid for MIDI)
    double getEndBeatsRaw() const {
        return placement.endBeat();
    }

    /// The clip's length, which is already in beats (#2563).
    double getLengthInBeats() const {
        return placement.lengthBeats;
    }

    /// Get clip start position in project beats.
    double getStartBeats(double bpm) const {
        juce::ignoreUnused(bpm);
        return placement.startBeat;
    }

    /// Get clip end position in project beats.
    double getEndBeats(double bpm) const {
        juce::ignoreUnused(bpm);
        return placement.endBeat();
    }

    // =========================================================================
    // Timeline seconds, derived from placement beats. A clip stores no
    // timeline seconds (#2791); the TempoMap overloads are right under a
    // tempo change, the scalar ones only at a constant tempo.
    // =========================================================================

    /// Timeline-domain seconds for the clip's length at a constant tempo.
    double getTimelineLength(double projectBPM) const {
        return isValidBpm(projectBPM) ? placement.lengthBeats * 60.0 / projectBPM : 0.0;
    }

    /// Timeline-domain seconds for the clip's start at a constant tempo.
    double getTimelineStart(double projectBPM) const {
        return isValidBpm(projectBPM) ? placement.startBeat * 60.0 / projectBPM : 0.0;
    }

    /// Timeline-domain end position (start + length).
    double getTimelineEnd(double projectBPM) const {
        return getTimelineStart(projectBPM) + getTimelineLength(projectBPM);
    }

    // ----- Position-aware overloads (tempo single-source-of-truth) -----
    // These walk the tempo curve via the facade, so they stay correct under a
    // varying tempo where `beats * 60 / bpm` would drift. Beats are
    // authoritative; placement.startBeat / endBeat() drive the result.

    /// Timeline-domain seconds for the clip's start position.
    double getTimelineStart(const TempoMap& tempoMap) const {
        return tempoMap.beatToTime(placement.startBeat);
    }

    /// Timeline-domain seconds for the clip's length. Position-aware: a beat
    /// span occupies different wall-clock seconds depending on where it sits on
    /// the tempo curve, so length = end-time minus start-time (not a direct
    /// lengthBeats conversion).
    double getTimelineLength(const TempoMap& tempoMap) const {
        return tempoMap.beatToTime(placement.endBeat()) - tempoMap.beatToTime(placement.startBeat);
    }

    /// Timeline-domain end position.
    double getTimelineEnd(const TempoMap& tempoMap) const {
        return tempoMap.beatToTime(placement.endBeat());
    }

    /// What one pass of a session slot is worth, in project beats: the loop
    /// region when the clip loops, else the placement. The launcher retriggers
    /// on it and the playhead wraps on it (#2674). An audio region is its two
    /// boundaries mapped through the warp (loopLengthInBeats); a free-playing
    /// clip with no region set loops the whole file at its own rate.
    double sessionCycleBeats(double projectBpm) const {
        if (loopEnabled) {
            const auto* event = primaryEvent();
            if (event == nullptr) {
                if (loopLengthBeats_ > 0.0)
                    return loopLengthBeats_;
            } else if (const double beats = loopLengthInBeats(projectBpm); beats > 0.0) {
                return beats;
            } else if (!event->autoTempo && isValidBpm(projectBpm) &&
                       event->loopLengthSamples <= 0) {
                if (const double seconds = event->sourceDurationSeconds(); seconds > 0.0)
                    return event->sourceInstantToTimelineBeats(seconds, projectBpm) -
                           event->sourceInstantToTimelineBeats(0.0, projectBpm);
            }
        }
        return placement.lengthBeats;
    }

    /// A looped MIDI clip's start before its loop (P3), which a Session slot plays once before
    /// the first repeat. Zero for every other clip.
    double sessionIntroBeats() const {
        if (!isMidi() || !loopEnabled || loopLengthBeats_ <= 0.0)
            return 0.0;
        return std::max(0.0, loopStartBeats_ - midiAnchorBeats_);
    }

    /// The first pass of a Session slot: the intro, then one cycle.
    double sessionFirstPassBeats(double projectBpm) const {
        return sessionIntroBeats() + sessionCycleBeats(projectBpm);
    }

  private:
    /// The start (the content beat the clip's left edge reads, the MIDI twin of
    /// AudioEvent::sourceAnchorSamples) and the loop region. Only MidiClipEdit changes them;
    /// everything else reads them through midiFold().
    double midiAnchorBeats_ = 0.0;
    double loopStartBeats_ = 0.0;
    double loopLengthBeats_ = 0.0;
};

/// Primary audio event of a clip, null-safe on both the clip pointer and the
/// clip's content type. Most call sites hold a `ClipInfo*` from a lookup that
/// can miss, and MIDI clips have no events at all.
inline AudioEvent* primaryEventOf(ClipInfo* clip) {
    return clip != nullptr ? clip->primaryEvent() : nullptr;
}
inline const AudioEvent* primaryEventOf(const ClipInfo* clip) {
    return clip != nullptr ? clip->primaryEvent() : nullptr;
}

/// Read-only view of a clip's audio event for code that only ever reads.
///
/// Phase A of #1901 gives every audio clip exactly one event spanning it, so
/// readers that used to reach for a clip-level audio field can reach for this
/// instead. A MIDI clip yields a default event, which keeps those readers total
/// without a null branch. Anything that needs to handle several events per clip
/// iterates ClipInfo::events() rather than calling this.
inline const AudioEvent& audioEventRef(const ClipInfo& clip) {
    static const AudioEvent kNoEvent{};
    const auto* event = clip.primaryEvent();
    return event != nullptr ? *event : kNoEvent;
}

}  // namespace magda
