// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "clip/MidiClipCompiler.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>

#include "core/MpeWire.hpp"
#include "core/PitchExpressionCurve.hpp"

namespace magda::engine {

namespace {

constexpr std::uint8_t kNoteOn = 0x90;
constexpr std::uint8_t kNoteOff = 0x80;
constexpr std::uint8_t kPolyAftertouch = 0xa0;
constexpr std::uint8_t kControlChange = 0xb0;
constexpr std::uint8_t kProgramChange = 0xc0;
constexpr std::uint8_t kChannelPressure = 0xd0;
constexpr std::uint8_t kPitchWheel = 0xe0;

constexpr auto kMpeTimbreController = static_cast<std::uint8_t>(mpe::kTimbreController);

/// The wheel at rest. A clip whose every pitch-bend event sits here is skipped
/// whole: a stream of no-op wheel messages is pointless and deadlocks fragile
/// synths (#1193). A curve that returns to rest still has a non-rest event in it
/// and is kept.
constexpr int kPitchWheelRest = mpe::kPitchWheelRest;

constexpr int kMpeFirstMemberChannel = mpe::kFirstMemberChannel;
constexpr int kMpeLastMemberChannel = mpe::kLastMemberChannel;

/// Ordering at equal beats. Controllers, then program changes, before notes: a bank
/// select has to precede its program, and both the note they configure; offs before
/// ons because two notes of one pitch meeting exactly is otherwise a coin toss
/// between a retrigger and a hung note.
int rankOf(std::uint8_t status) {
    if (status == GeneratedMidiEvent::kStateSelect)
        return 0;
    switch (status & 0xf0u) {
        case kControlChange:
            return 0;
        case kProgramChange:
            return 1;
        case kChannelPressure:
            return 2;
        case kPitchWheel:
            return 3;
        case kNoteOff:
            return 4;
        case kPolyAftertouch:
            return 6;  // after a note-on authored at the same beat
        default:
            return 5;
    }
}

std::uint8_t statusFor(std::uint8_t kind, int channel) {
    return static_cast<std::uint8_t>(kind | static_cast<std::uint8_t>((channel - 1) & 0x0f));
}

/// The rack channel @p note plays on, as MidiClipEvent::target holds it.
std::int32_t rackChannelOf(const MidiNote& note) {
    return note.rackChannel > 0 ? note.rackChannel : -1;
}

/// A note-on and the note-off that ends it, before either has an index.
struct PendingEvent {
    MidiClipEvent event;

    /// Note edges only: which note of the clip this edge belongs to, so the two
    /// can be paired again once sorting has moved them.
    int pairId = -1;
};

double tensionCurve(double t, double tension) {
    if (std::abs(tension) < 0.001)
        return t;
    if (tension > 0.0)
        return std::pow(t, 1.0 + tension * 2.0);
    return 1.0 - std::pow(1.0 - t, 1.0 - tension * 2.0);
}

/**
 * @brief Walk one curve, emitting where the value changes.
 *
 * @p emit takes a beat and an already-clamped value. Authored points are handed
 * over whenever their value differs from the last emitted; the interpolation
 * between them also has to clear @p floorBeats.
 */
template <typename EventType, typename Emit>
void densify(std::vector<EventType> sorted, int maxValue, double floorBeats, Emit&& emit) {
    if (sorted.empty())
        return;

    std::ranges::stable_sort(sorted, {}, &EventType::beatPosition);

    auto lastValue = std::numeric_limits<int>::min();
    auto lastBeat = -std::numeric_limits<double>::max();

    const auto put = [&](double beat, int value, bool authored) {
        const auto clamped = std::clamp(value, 0, maxValue);
        if (clamped == lastValue)
            return;
        if (!authored && beat - lastBeat < floorBeats)
            return;

        emit(beat, clamped);
        lastValue = clamped;
        lastBeat = beat;
    };

    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const auto& event = sorted[i];
        const auto isLast = i + 1 == sorted.size();

        put(event.beatPosition, event.value, true);

        if (isLast || event.curveType == MidiCurveType::Step)
            continue;  // held until the next point, which is the next iteration

        const auto& next = sorted[i + 1];
        const auto beatStart = event.beatPosition;
        const auto span = next.beatPosition - beatStart;
        if (span <= 0.0)
            continue;

        const auto from = static_cast<double>(event.value);
        const auto to = static_cast<double>(next.value);

        // Nothing moves across this segment, so nothing is sent across it: that
        // is what emitting on value change means.
        if (std::lround(from) == std::lround(to))
            continue;

        const auto shape = [&](double t) {
            if (event.curveType == MidiCurveType::Bezier) {
                // Control points in (beat, value) space, the handles measured
                // against the segment's own value range, exactly as the curve
                // editor draws them.
                const auto range = to - from;
                const auto p1 = from + event.outHandle.dy * range;
                const auto p2 = to + next.inHandle.dy * range;
                const auto u = 1.0 - t;
                return u * u * u * from + 3.0 * u * u * t * p1 + 3.0 * u * t * t * p2 +
                       t * t * t * to;
            }

            return from + tensionCurve(t, event.tension) * (to - from);
        };

        // Bounded twice over: by the floor, and by how many distinct values the
        // segment can pass through at all. Neither alone is enough, since a long
        // segment of a 14-bit curve would otherwise ask for tens of thousands of
        // evaluations and a short one for none.
        const auto byFloor = floorBeats > 0.0 ? static_cast<int>(std::ceil(span / floorBeats))
                                              : kMaxCurveStepsPerSegment;
        const auto byValues = 2 * (static_cast<int>(std::abs(to - from)) + 1);
        const auto steps = std::clamp(std::min(byFloor, byValues), 1, kMaxCurveStepsPerSegment);
        const auto step = span / steps;

        for (auto k = 1; k < steps; ++k) {
            const auto t = static_cast<double>(k) / steps;
            put(beatStart + k * step, static_cast<int>(std::lround(shape(t))), false);
        }
    }
}

/// One MPE member channel and what it is busy with.
struct MpeChannel {
    double freeAtBeat = -std::numeric_limits<double>::max();
    int lastNoteNumber = -1;

    /// The last wheel value written to this channel. Once any note in the clip
    /// has expression every note takes a member channel, so a plain note can
    /// land on one an expressive note left bent, and would inherit that bend for
    /// its whole length. Tracked so the bend can be reset exactly when it is not
    /// already centred, rather than a centre message before every note.
    int lastWheel = kPitchWheelRest;
};

/// A channel for a note starting at @p startBeat, preferring one that is free
/// and did not last play this pitch: reusing the channel a pitch just left makes
/// a receiver read the pair as one retriggered note.
int assignMpeChannel(
    std::array<MpeChannel, kMpeLastMemberChannel - kMpeFirstMemberChannel + 1>& channels,
    double startBeat, double endBeat, int noteNumber) {
    auto best = -1;
    auto bestFreeAt = std::numeric_limits<double>::max();

    for (std::size_t i = 0; i < channels.size(); ++i) {
        const auto& channel = channels[i];
        if (channel.freeAtBeat > startBeat)
            continue;
        if (channel.lastNoteNumber == noteNumber)
            continue;

        // The one free longest, so a channel gets as much room as possible
        // between two notes of the same pitch.
        if (channel.freeAtBeat < bestFreeAt) {
            bestFreeAt = channel.freeAtBeat;
            best = static_cast<int>(i);
        }
    }

    if (best < 0) {
        // Every free channel last played this pitch, or none is free. Take
        // whichever frees earliest: overlapping on one channel is worse than
        // reusing a pitch's own.
        bestFreeAt = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < channels.size(); ++i) {
            if (channels[i].freeAtBeat < bestFreeAt) {
                bestFreeAt = channels[i].freeAtBeat;
                best = static_cast<int>(i);
            }
        }
    }

    channels[static_cast<std::size_t>(best)].freeAtBeat = endBeat;
    channels[static_cast<std::size_t>(best)].lastNoteNumber = noteNumber;
    return best + kMpeFirstMemberChannel;
}

/**
 * @brief A per-note curve as wire values, from the note's start to its end.
 *
 * Densified like any other curve rather than on a coarse grid: expression is
 * heard most directly. @p emit gets each change of value; @p lastWire is the
 * value the channel already carries, so a start that matches it is not resent.
 */
template <typename Point, typename WireAt, typename Emit>
void walkNoteCurve(std::vector<Point> points, double lengthBeats, double curveFloorBeats,
                   int lastWire, WireAt wireAt, Emit emit) {
    std::ranges::stable_sort(points, {}, &Point::beat);

    auto lastBeat = -std::numeric_limits<double>::max();

    const auto put = [&](double relativeBeat, bool authored) {
        const auto value = wireAt(points, relativeBeat);
        if (value == lastWire)
            return;
        if (!authored && relativeBeat - lastBeat < curveFloorBeats)
            return;

        emit(relativeBeat, value);
        lastWire = value;
        lastBeat = relativeBeat;
    };

    // The value at the note's own start, so playback begins on the curve
    // rather than at rest and glides onto it.
    put(0.0, true);

    for (std::size_t p = 0; p + 1 < points.size(); ++p) {
        const auto from = std::max(0.0, points[p].beat);
        const auto to = std::min(lengthBeats, points[p + 1].beat);
        if (to <= from)
            continue;

        const auto byFloor = curveFloorBeats > 0.0
                                 ? static_cast<int>(std::ceil((to - from) / curveFloorBeats))
                                 : kMaxCurveStepsPerSegment;
        const auto steps = std::clamp(byFloor, 1, kMaxCurveStepsPerSegment);

        for (auto k = 0; k <= steps; ++k)
            put(from + (to - from) * k / steps, k == 0);
    }
}

/// A timbre or pressure curve's wire value at a beat into its note.
int expressionWireAt(const std::vector<MidiNoteExpressionPoint>& points, double relativeBeat) {
    return mpe::wireForValue(evaluateNoteExpressionCurve(points, relativeBeat));
}

void indexStreams(MidiEventList& list) {
    for (std::size_t i = 0; i < list.events.size(); ++i) {
        const auto& event = list.events[i];
        const auto kind = event.kind();
        if (kind != kControlChange && kind != kPitchWheel && kind != kChannelPressure &&
            kind != kProgramChange && !event.isStateSelect())
            continue;

        // Channel pressure is indexed with the rest. It is per-channel state a
        // synth holds exactly as it holds a controller, so a locate has to
        // restore it: an MPE member channel is reused round robin, and a note
        // located into on a channel still carrying another note's pressure is
        // the same staleness the compile emits a resting value at every note
        // start to avoid.
        const auto controller = kind == kPitchWheel        ? MidiControllerStream::kPitchBend
                                : kind == kChannelPressure ? MidiControllerStream::kChannelPressure
                                : kind == kProgramChange   ? MidiControllerStream::kProgram
                                : event.isStateSelect()
                                    ? MidiControllerStream::kStateSelect + event.target
                                    : static_cast<int>(event.data1);

        const auto isThisStream = [&](const MidiControllerStream& stream) {
            return stream.channel == event.channel() && stream.controller == controller;
        };
        auto found = std::ranges::find_if(list.controllers, isThisStream);

        if (found == list.controllers.end()) {
            list.controllers.push_back(MidiControllerStream{event.channel(), controller, {}});
            found = std::prev(list.controllers.end());
        }

        found->events.push_back(static_cast<std::int32_t>(i));
    }

    for (std::size_t i = 0; i < list.events.size(); ++i) {
        const auto& event = list.events[i];
        if (!event.isPolyAftertouch())
            continue;

        const auto note = static_cast<int>(event.data1);
        const auto isThisStream = [&](const MidiPolyAftertouchStream& stream) {
            return stream.channel == event.channel() && stream.note == note;
        };
        auto found = std::ranges::find_if(list.polyAftertouch, isThisStream);
        if (found == list.polyAftertouch.end()) {
            list.polyAftertouch.push_back({event.channel(), note, {}});
            found = std::prev(list.polyAftertouch.end());
        }
        found->events.push_back(static_cast<std::int32_t>(i));
    }
}

}  // namespace

MidiEventList compileMidiEvents(const ClipInfo& clip, double curveFloorBeats) {
    MidiEventList list;

    std::vector<PendingEvent> pending;

    // ---- Notes -------------------------------------------------------------

    auto notes = clip.midiNotes;
    std::erase_if(notes, [](const MidiNote& note) { return note.muted; });
    std::ranges::stable_sort(notes, {}, &MidiNote::startBeat);

    const auto hasExpression = [](const MidiNote& note) { return note.hasExpression(); };
    list.mpe = std::ranges::any_of(notes, hasExpression);

    std::array<MpeChannel, kMpeLastMemberChannel - kMpeFirstMemberChannel + 1> mpeChannels{};
    std::vector<int> channelOf(notes.size(), 1);

    // Every channel decided before any event is built, because the overlap rule
    // below asks which channel a LATER note will land on. Assigning as we went
    // read those as the default, so under MPE the rule never fired: harmless
    // while every overlapping note gets its own channel, and wrong the moment
    // more than fifteen of them force one to be reused, where the earlier note's
    // off would then cut the note that replaced it.
    if (list.mpe)
        for (std::size_t i = 0; i < notes.size(); ++i)
            if (notes[i].lengthBeats > 0.0)
                channelOf[i] = assignMpeChannel(mpeChannels, notes[i].startBeat,
                                                notes[i].startBeat + notes[i].lengthBeats,
                                                notes[i].noteNumber);

    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto& note = notes[i];
        if (note.lengthBeats <= 0.0)
            continue;

        const auto channel = channelOf[i];
        const auto rackChannel = rackChannelOf(note);

        const auto number = static_cast<std::uint8_t>(std::clamp(note.noteNumber, 0, 127));
        // A note-on of velocity zero reads as a note-off, so the floor is one.
        const auto velocity = static_cast<std::uint8_t>(std::clamp(note.velocity, 1, 127));

        const auto pairId = static_cast<int>(i);

        // A member channel this clip left bent, about to carry a note that says
        // nothing about pitch. Centre it first: at equal beats a wheel sorts
        // before a note-on, so the note starts in tune.
        if (list.mpe && !note.hasPitchExpression()) {
            auto& state = mpeChannels[static_cast<std::size_t>(channel - kMpeFirstMemberChannel)];
            if (state.lastWheel != kPitchWheelRest) {
                pending.push_back(PendingEvent{
                    MidiClipEvent{note.startBeat, statusFor(kPitchWheel, channel),
                                  static_cast<std::uint8_t>(kPitchWheelRest & 0x7f),
                                  static_cast<std::uint8_t>((kPitchWheelRest >> 7) & 0x7f)},
                    -1});
                state.lastWheel = kPitchWheelRest;
            }
        }

        // Its own pitch struck again before this note ends: the note-off is
        // dropped, because emitting it would cut the second note short. What
        // ends such a note is the pass or the span it sits in.
        //
        // It goes on SOUNDING until the retrigger replaces it, though, so that
        // is where its end beat is. Reading a dropped note-off as "no end" would
        // make a locate inside that stretch find nothing and play silence where
        // playback would have been holding the note.
        auto endBeat = note.startBeat + note.lengthBeats;
        auto endedBySelf = true;

        for (std::size_t j = i + 1; j < notes.size(); ++j) {
            if (notes[j].startBeat >= note.startBeat + note.lengthBeats)
                break;
            if (notes[j].noteNumber == note.noteNumber && notes[j].lengthBeats > 0.0 &&
                rackChannelOf(notes[j]) == rackChannel && (!list.mpe || channelOf[j] == channel)) {
                endedBySelf = false;
                endBeat = notes[j].startBeat;
                break;
            }
        }

        // ---- The MPE dimensions a note opens with --------------------------
        //
        // The specification asks for timbre before the note-on and pressure
        // beside it, for every note put on a member channel. A synth that never
        // receives them is left holding whatever the last note on that channel
        // set, which under a round-robin is another note's expression: the
        // channel is reused, so the state is inherited rather than fresh.
        //
        // A note with no curve for a dimension opens it at rest, so the channel
        // means the same thing to a synth on every note.
        //
        // Ordered before the note-on by the same rule as everything else at one
        // instant: controllers, then pitch bend, then offs, then ons.
        const auto timbreAtStart = note.timbreExpression.empty()
                                       ? mpe::kTimbreRest
                                       : expressionWireAt(note.timbreExpression, 0.0);
        const auto pressureAtStart = note.pressureExpression.empty()
                                         ? mpe::kPressureRest
                                         : expressionWireAt(note.pressureExpression, 0.0);
        if (list.mpe) {
            pending.push_back(PendingEvent{
                MidiClipEvent{note.startBeat, statusFor(kControlChange, channel),
                              kMpeTimbreController, static_cast<std::uint8_t>(timbreAtStart)},
                pairId});
            pending.push_back(
                PendingEvent{MidiClipEvent{note.startBeat, statusFor(kChannelPressure, channel),
                                           static_cast<std::uint8_t>(pressureAtStart), 0},
                             pairId});
        }

        pending.push_back(PendingEvent{MidiClipEvent{note.startBeat, statusFor(kNoteOn, channel),
                                                     number, velocity, false, rackChannel, endBeat},
                                       pairId});

        if (endedBySelf)
            pending.push_back(PendingEvent{MidiClipEvent{note.startBeat + note.lengthBeats,
                                                         statusFor(kNoteOff, channel), number, 0,
                                                         false, rackChannel},
                                           pairId});

        list.longestNoteBeats = std::max(list.longestNoteBeats, note.lengthBeats);

        // ---- Per-note expression -------------------------------------------
        //
        // Pitch shaped by core, so what compiles is what the piano roll drew
        // (#2198); timbre and pressure the same way (#1571).
        if (!list.mpe)
            continue;

        auto& channelState =
            mpeChannels[static_cast<std::size_t>(channel - kMpeFirstMemberChannel)];

        if (note.hasPitchExpression())
            walkNoteCurve(
                note.pitchExpression, note.lengthBeats, curveFloorBeats,
                std::numeric_limits<int>::min(),
                [](const auto& points, double beat) {
                    return mpe::wheelForSemitones(evaluatePitchExpressionCurve(points, beat));
                },
                [&](double beat, int value) {
                    pending.push_back(PendingEvent{
                        MidiClipEvent{note.startBeat + beat, statusFor(kPitchWheel, channel),
                                      static_cast<std::uint8_t>(value & 0x7f),
                                      static_cast<std::uint8_t>((value >> 7) & 0x7f)},
                        -1});
                    channelState.lastWheel = value;
                });

        if (!note.timbreExpression.empty())
            walkNoteCurve(
                note.timbreExpression, note.lengthBeats, curveFloorBeats, timbreAtStart,
                expressionWireAt, [&](double beat, int value) {
                    pending.push_back(PendingEvent{
                        MidiClipEvent{note.startBeat + beat, statusFor(kControlChange, channel),
                                      kMpeTimbreController, static_cast<std::uint8_t>(value)},
                        -1});
                });

        if (!note.pressureExpression.empty())
            walkNoteCurve(note.pressureExpression, note.lengthBeats, curveFloorBeats,
                          pressureAtStart, expressionWireAt, [&](double beat, int value) {
                              pending.push_back(
                                  PendingEvent{MidiClipEvent{note.startBeat + beat,
                                                             statusFor(kChannelPressure, channel),
                                                             static_cast<std::uint8_t>(value), 0},
                                               -1});
                          });
    }

    // ---- Controllers -------------------------------------------------------

    {
        std::map<int, std::vector<MidiCCData>> byController;
        for (const auto& cc : clip.midiCCData)
            byController[cc.controller].push_back(cc);

        for (auto& [controller, events] : byController) {
            const auto number = static_cast<std::uint8_t>(std::clamp(controller, 0, 127));
            densify(std::move(events), 127, curveFloorBeats, [&](double beat, int value) {
                pending.push_back(
                    PendingEvent{MidiClipEvent{beat, statusFor(kControlChange, 1), number,
                                               static_cast<std::uint8_t>(value)},
                                 -1});
            });
        }
    }

    {
        const auto& bend = clip.midiPitchBendData;
        const auto atRest = [](const MidiPitchBendData& event) {
            return event.value == kPitchWheelRest;
        };
        const auto allAtRest = !bend.empty() && std::ranges::all_of(bend, atRest);

        if (!allAtRest) {
            densify(bend, 16383, curveFloorBeats, [&](double beat, int value) {
                pending.push_back(
                    PendingEvent{MidiClipEvent{beat, statusFor(kPitchWheel, 1),
                                               static_cast<std::uint8_t>(value & 0x7f),
                                               static_cast<std::uint8_t>((value >> 7) & 0x7f)},
                                 -1});
            });
        }
    }

    for (const auto& pressure : clip.midiChannelPressureData) {
        pending.push_back(PendingEvent{
            MidiClipEvent{pressure.beatPosition, statusFor(kChannelPressure, 1),
                          static_cast<std::uint8_t>(std::clamp(pressure.value, 0, 127)), 0},
            -1});
    }

    for (const auto& aftertouch : clip.midiPolyAftertouchData) {
        pending.push_back(PendingEvent{
            MidiClipEvent{aftertouch.beatPosition, statusFor(kPolyAftertouch, 1),
                          static_cast<std::uint8_t>(std::clamp(aftertouch.noteNumber, 0, 127)),
                          static_cast<std::uint8_t>(std::clamp(aftertouch.value, 0, 127))},
            -1});
    }

    for (const auto& change : clip.midiProgramChangeData) {
        const auto bankSelect = [&](std::uint8_t controller, int value) {
            if (value >= 0)
                pending.push_back(PendingEvent{
                    MidiClipEvent{change.beatPosition, statusFor(kControlChange, 1), controller,
                                  static_cast<std::uint8_t>(std::min(value, 127))},
                    -1});
        };
        bankSelect(0, change.bankMsb);
        bankSelect(32, change.bankLsb);
        pending.push_back(PendingEvent{
            MidiClipEvent{change.beatPosition, statusFor(kProgramChange, 1),
                          static_cast<std::uint8_t>(std::clamp(change.program, 0, 127)), 0},
            -1});
    }

    // ---- Sort, then pair the notes up again ---------------------------------

    const auto beatThenRank = [](const PendingEvent& pendingEvent) {
        return std::tuple{pendingEvent.event.beat, rankOf(pendingEvent.event.status)};
    };
    std::ranges::stable_sort(pending, {}, beatThenRank);

    list.events.reserve(pending.size());
    for (const auto& entry : pending)
        list.events.push_back(entry.event);

    indexStreams(list);
    return list;
}

namespace {

/**
 * @brief Places the note-offs of each pitch again over every note on it, the clip's and generated.
 *
 * The rule compileMidiEvents applies: a note struck again before it ends loses its note-off and
 * sounds until the retrigger. A clip note whose own off was dropped already sounds until the next.
 */
void endNotesAgain(MidiEventList& list, const std::vector<NoteKey>& keys) {
    for (const auto& key : keys) {
        const auto isKey = [&](const MidiClipEvent& event) { return event.noteKey() == key; };

        std::multiset<double> ownOffs;
        for (const auto& event : list.events)
            if (event.isNoteOff() && isKey(event))
                ownOffs.insert(event.beat);
        std::erase_if(list.events, [&](const MidiClipEvent& event) {
            return event.isNoteOff() && isKey(event);
        });

        std::vector<std::size_t> ons;
        for (std::size_t i = 0; i < list.events.size(); ++i)
            if (list.events[i].isNoteOn() && isKey(list.events[i]))
                ons.push_back(i);
        std::ranges::stable_sort(ons, {}, [&](std::size_t i) {
            return std::tuple{list.events[i].beat, !list.events[i].generated};
        });

        std::vector<MidiClipEvent> offs;
        for (std::size_t k = 0; k < ons.size(); ++k) {
            auto& on = list.events[ons[k]];
            const bool endsItself = on.generated || ownOffs.contains(on.endBeat);
            const double end = endsItself ? on.endBeat : std::numeric_limits<double>::infinity();
            if (k + 1 < ons.size() && list.events[ons[k + 1]].beat < end) {
                on.endBeat = list.events[ons[k + 1]].beat;
                continue;
            }
            if (endsItself)
                offs.push_back(MidiClipEvent{end, statusFor(kNoteOff, key.channel), on.data1, 0,
                                             on.generated, on.target});
        }
        list.events.insert(list.events.end(), offs.begin(), offs.end());
    }
}

}  // namespace

void addGeneratedEvents(MidiEventList& list, const std::vector<GeneratedMidiEvent>& generated,
                        std::span<const int> rackChannels) {
    if (generated.empty())
        return;

    std::vector<NoteKey> struck;
    for (const auto& event : generated) {
        MidiClipEvent compiled{event.beat,  event.status, event.data1,
                               event.data2, true,         event.stateDevice};
        if (compiled.isNoteOff())
            continue;  // the note-on's length places it
        if (compiled.isNoteOn()) {
            if (event.lengthBeats <= 0.0)
                continue;
            compiled.endBeat = event.beat + event.lengthBeats;
            compiled.target = rackChannels.empty() ? -1 : rackChannels.front();
            if (!std::ranges::contains(struck, compiled.noteKey()))
                struck.push_back(compiled.noteKey());
            list.longestNoteBeats = std::max(list.longestNoteBeats, event.lengthBeats);
        }
        list.events.push_back(compiled);
    }
    endNotesAgain(list, struck);

    // At one beat and kind a generated event goes first, so a keyswitch sets up the note it
    // shares a beat with.
    std::ranges::stable_sort(list.events, {}, [](const MidiClipEvent& event) {
        return std::tuple{event.beat, rankOf(event.status), !event.generated};
    });
    list.controllers.clear();
    list.polyAftertouch.clear();
    indexStreams(list);
}

}  // namespace magda::engine
