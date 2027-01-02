// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "clip/ClipMidiSource.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include "clip/SessionPlayback.hpp"
#include "core/NoteTagMessage.hpp"

namespace magda::engine {

namespace {

/// Whether a span reaches into a beat range. Half open at both ends, so a clip
/// ending exactly where a block begins contributes nothing to it.
bool reachesInto(const SnapshotSpan& span, double startBeat, double endBeat) {
    return span.beats.start < endBeat && span.beats.end > startBeat;
}

/// How many notes the source may hold at once before its owed note-offs alone
/// could outrun the port budget. Room for the offs is reserved against this.
constexpr int kOwedCapacity = ActiveNoteList::kChannels * ActiveNoteList::kNotes;

/// Bent strikes one pass of one block can hold; past it the latest are dropped and counted.
constexpr std::size_t kMaxBentHitsPerPass = 4096;

/// A buffer adds six bytes to each message.
constexpr int kNoteTagBytes = NoteTagMessage::kSize + 6;

/// What one edge of the note @p key costs, with the message that names its rack channel.
constexpr int edgeBytes(const NoteKey& key) {
    return kMidiShortMessageBytes + (key.rackChannel >= 0 ? kNoteTagBytes : 0);
}

}  // namespace

ClipMidiSource::ClipMidiSource(TrackId trackId, ClipSnapshotFeed& clips)
    : trackId_(trackId), clips_(clips) {}

ClipMidiSource::ClipMidiSource(TrackId trackId, ClipSnapshotFeed& clips, LaunchHandleFeed& handles,
                               Section section)
    : trackId_(trackId), clips_(clips), handles_(&handles), section_(section) {}

void ClipMidiSource::prepare(const RenderContext&) {
    // Everything the audio thread may need room for, reserved here and never
    // grown there. Neither is sized from the block: what is owed is bounded by
    // what can be sounding, and what a chase gathers by what one clip holds.
    owed_.reserve(kOwedCapacity);
    scratch_.reserve(kOwedCapacity);
    ending_.reserve(kOwedCapacity);
    expectedRackNotes_.reserve(ActiveNoteList::kMaxRackNotes);
    scratchEnds_.reserve(kOwedCapacity);
    bentHits_.reserve(kMaxBentHitsPerPass);
}

bool ClipMidiSource::fits(int bytes) const {
    // Room for this, and for an off for everything currently sounding. A block
    // that spends its last bytes on note-ons is a block that cannot end the
    // notes it started.
    return bytesUsed_ + bytes + activeBytes_ <= kMaxMidiBytesPerPort;
}

int ClipMidiSource::bytesOf(const MidiClipEvent& event) {
    if (event.isStateSelect())
        return StateSelectMessage::kSize + 6;
    return event.isNoteEdge() ? edgeBytes(event.noteKey()) : kMidiShortMessageBytes;
}

void ClipMidiSource::emitTag(juce::MidiBuffer& out, EventSample sample, const NoteKey& key) {
    if (key.rackChannel < 0)
        return;
    const auto bytes = NoteTagMessage{.kind = NoteTagMessage::Kind::RackChannel,
                                      .midiChannel = key.channel,
                                      .note = key.note,
                                      .value = key.rackChannel}
                           .bytes();
    out.addEvent(bytes.data(), NoteTagMessage::kSize, sample.value);
    bytesUsed_ += kNoteTagBytes;
}

void ClipMidiSource::emit(juce::MidiBuffer& out, EventSample sample, const MidiClipEvent& event) {
    if (event.isStateSelect()) {
        const auto bytes = StateSelectMessage{event.target, event.data1}.bytes();
        out.addEvent(bytes.data(), StateSelectMessage::kSize, sample.value);
        bytesUsed_ += bytesOf(event);
        return;
    }

    if (event.isNoteEdge())
        emitTag(out, sample, event.noteKey());

    // Two bytes or three, by status. Program change and channel pressure carry
    // one data byte, and building them as three makes a message whose length
    // disagrees with its status: JUCE would hand a synth a byte nobody sent.
    // MPE is where this stopped being hypothetical, because a note opens with a
    // channel pressure (MidiClipCompiler.cpp).
    const auto kind = event.status & 0xf0;
    const auto message = (kind == 0xc0 || kind == 0xd0)
                             ? juce::MidiMessage(event.status, event.data1)
                             : juce::MidiMessage(event.status, event.data1, event.data2);

    out.addEvent(message, sample.value);

    if (fractions_ != nullptr && message.isNoteOn())
        fractions_->add(sample.value, message.getChannel(), message.getNoteNumber(),
                        static_cast<float>(sample.fraction));

    // Charged as a short message either way. The budget is a ceiling, and one
    // byte of slack per two-byte message spends it slightly early rather than
    // slightly late, which is the direction a ceiling should err in.
    bytesUsed_ += kMidiShortMessageBytes;
}

void ClipMidiSource::endNote(juce::MidiBuffer& out, EventSample sample, const NoteKey& key) {
    if (!active_.active(key))
        return;

    active_.clear(key);
    activeBytes_ = std::max(0, activeBytes_ - edgeBytes(key));

    if (bytesUsed_ + edgeBytes(key) <= kMaxMidiBytesPerPort) {
        emitTag(out, sample, key);
        out.addEvent(juce::MidiMessage::noteOff(key.channel, key.note), sample.value);
        bytesUsed_ += kMidiShortMessageBytes;
        return;
    }

    // Owed rather than dropped. The next block sends it at sample zero, before
    // anything else, which is the one thing that keeps the invariant when the
    // port is full: an off a block late is ten milliseconds of extra tail, an
    // off that never comes is a note that rings until the session ends.
    if (owed_.size() < owed_.capacity())
        owed_.push_back(key);
}

void ClipMidiSource::endAll(juce::MidiBuffer& out, EventSample sample) {
    // Gathered before anything is emitted: endNote mutates the list.
    ending_.clear();
    active_.forEach([this](const NoteKey& key) { ending_.push_back(key); });

    for (const auto& key : ending_)
        endNote(out, sample, key);
}

void ClipMidiSource::endClip(juce::MidiBuffer& out, EventSample sample, ClipId clipId) {
    ending_.clear();
    active_.forEach([this, clipId](const NoteKey& key) {
        if (active_.owner(key) == clipId)
            ending_.push_back(key);
    });

    for (const auto& key : ending_)
        endNote(out, sample, key);
}

bool ClipMidiSource::inHole(const MidiClipPlayback& clip, double beat) {
    return std::any_of(clip.silenced.begin(), clip.silenced.end(),
                       [beat](const SnapshotSpan& hole) {
                           return beat >= hole.beats.start && beat < hole.beats.end;
                       });
}

namespace {

/// A clip's dynamics are drawn on sixteenths, as the time bend editor shows them for a clip.
constexpr double kClipDynamicsStepBeats = 0.25;

/// The dynamics level of the note written at timeline @p patternBeat: 1 without dynamics.
float dynamicsAt(const MidiClipPlayback& clip, double patternBeat) {
    const auto& dynamics = clip.bend.dynamics;
    if (!dynamics)
        return 1.0f;
    return dynamics->level(
        0, sdk::sequencer::figureStep(patternBeat, clip.bendCycleBeats, kClipDynamicsStepBeats));
}

}  // namespace

void ClipMidiSource::startNote(juce::MidiBuffer& out, const BlockInfo& block,
                               const MidiClipPlayback& clip, std::int32_t index,
                               double timelineBeat, double endBeat, float dynamics) {
    const auto& event = clip.events.events[static_cast<std::size_t>(index)];

    if (inHole(clip, timelineBeat))
        return;  // a hole is a reason for a note not to start

    const auto key = event.noteKey();

    // Room for its own off as well, which the active list does not hold yet.
    if (!fits(bytesOf(event)) || !active_.hasRoomFor(key)) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;  // never entered in the active list, so it never comes to owe an off
    }

    // Already struck, at this instant, by this clip. Two paths reach the same
    // note-on when a discontinuous block lands exactly on a loop pass boundary:
    // the chase strikes what the instant is inside, and the pass start strikes
    // what hangs over it. They are the same note and it is struck once.
    //
    // The exact equality is load-bearing and the two sides reach it by different
    // arithmetic, so do not "simplify" either: the outer chase is handed the
    // block's cropped start and the pass chase computes contentZero plus the
    // window start, and they cancel to the same bits at a wrap. If they ever
    // differ by an ulp the cost is a duplicate note-on at one sample, which a
    // receiver reads as one note, so this is a tidiness guard rather than the
    // invariant's.
    if (active_.active(key) && active_.owner(key) == clip.clipId &&
        active_.startBeat(key) == timelineBeat)
        return;

    // A pitch struck again while it still sounds ends where the new note begins: the compile
    // dropped the first note's off, and a receiver may ignore a note-on for a held key (#3729).
    // A generated note and a clip note of one pitch share the key instead (#3640).
    const bool sharesKey = event.generated || active_.generated(key);
    if (active_.active(key) && active_.owner(key) == clip.clipId &&
        (std::isfinite(endBeat) || !sharesKey))
        endNote(out, block.eventForBeat(timelineBeat), key);

    // The dynamics scale the velocity as it plays; the clip keeps the one written.
    auto struck = event;
    if (dynamics != 1.0f)
        struck.data2 = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(std::lround(event.data2 * dynamics)), 1, 127));
    emit(out, block.eventForBeat(timelineBeat), struck);

    if (!active_.active(key))
        activeBytes_ += edgeBytes(key);

    active_.start(key, clip.clipId, timelineBeat, endBeat, event.generated);
}

void ClipMidiSource::collectBentHits(const MidiClipPlayback& clip, const MidiFoldPass& pass,
                                     double from, double to) {
    bentHits_.clear();
    const auto zero = pass.timelineOfContentZero;
    const auto& list = clip.events;

    // Note-ons whose timeline beat is in [lo, hi], inside the pass's window.
    const auto notesIn = [&](double lo, double hi, const auto& visit) {
        const auto first = list.lowerBound(std::max(lo - zero, pass.windowStart));
        const auto last = list.lowerBound(std::min(
            std::nextafter(hi - zero, std::numeric_limits<double>::infinity()), pass.windowEnd));
        for (auto i = first; i < last; ++i)
            if (list.events[i].isNoteOn())
                visit(zero + list.events[i].beat, static_cast<std::int32_t>(i));
    };

    sdk::sequencer::forEachBentHit(clip.bend, clip.bendCycleBeats, from, to, notesIn,
                                   [&](double beat, std::int32_t index) {
                                       if (bentHits_.size() < kMaxBentHitsPerPass)
                                           bentHits_.push_back({beat, index});
                                       else
                                           dropped_.fetch_add(1, std::memory_order_relaxed);
                                   });

    // A falling bend emits later notes first. Insertion sort: in order already, but for those.
    for (std::size_t i = 1; i < bentHits_.size(); ++i) {
        const auto held = bentHits_[i];
        auto j = i;
        for (; j > 0 && bentHits_[j - 1].beat > held.beat; --j)
            bentHits_[j] = bentHits_[j - 1];
        bentHits_[j] = held;
    }
}

void ClipMidiSource::endBentNotesBefore(juce::MidiBuffer& out, const BlockInfo& block,
                                        ClipId clipId, double beat) {
    ending_.clear();
    active_.forEach([&](const NoteKey& key) {
        if (active_.owner(key) == clipId && active_.endBeat(key) < beat)
            ending_.push_back(key);
    });
    for (const auto& key : ending_) {
        const auto at = std::max(active_.endBeat(key), active_.startBeat(key));
        endNote(out, block.eventForBeat(at), key);
    }
}

void ClipMidiSource::playBentNotes(juce::MidiBuffer& out, const BlockInfo& block,
                                   const MidiClipPlayback& clip, const MidiFoldPass& pass,
                                   double from, double to) {
    const auto passEndBeat = pass.timelineOfContentZero + pass.windowEnd;
    collectBentHits(clip, pass, from, std::min(to, passEndBeat));

    for (const auto& hit : bentHits_) {
        endBentNotesBefore(out, block, clip.clipId, hit.beat);
        const auto& event = clip.events.events[static_cast<std::size_t>(hit.index)];
        const auto end = std::min(hit.beat + (event.endBeat - event.beat), passEndBeat);
        startNote(out, block, clip, hit.index, hit.beat, end,
                  dynamicsAt(clip, pass.timelineOfContentZero + event.beat));
    }
    endBentNotesBefore(out, block, clip.clipId, to);
}

void ClipMidiSource::chaseClip(juce::MidiBuffer& out, const BlockInfo& block,
                               const MidiClipPlayback& clip, const MidiFoldPass& pass,
                               double timelineBeat) {
    const auto contentBeat = timelineBeat - pass.timelineOfContentZero;
    const auto sample = block.eventForBeat(timelineBeat);

    // Controllers first, so a note struck below lands on a configured synth.
    //
    // Never one a hole swallowed. Playback suppresses a controller inside a
    // silenced stretch, so what the synth is holding is the last value that
    // actually reached it, and chasing from inside the hole would set a value
    // the listener never got. The walk goes further back instead of giving up.
    scratch_.clear();
    clip.events.controllerStateAt(
        contentBeat,
        [&](std::int32_t index) {
            const auto& event = clip.events.events[static_cast<std::size_t>(index)];
            return !inHole(clip, pass.timelineOfContentZero + event.beat);
        },
        scratch_);
    // In list order, so a chased bank select precedes the program change it belongs to.
    std::ranges::sort(scratch_);

    // By index rather than by iterator, and never through a copy: startNote and
    // endNote do not touch the scratch, and copying a reserved vector on the
    // audio thread would allocate, which is the one thing this class may not do.
    for (std::size_t i = 0; i < scratch_.size(); ++i) {
        const auto& event = clip.events.events[static_cast<std::size_t>(scratch_[i])];
        if (!fits(bytesOf(event))) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        emit(out, sample, event);
    }

    // Then the notes this instant is inside.
    gatherSounding(clip, pass, timelineBeat);

    const bool bent = clip.bend.isActive();
    for (std::size_t i = 0; i < scratch_.size(); ++i) {
        const auto written = clip.events.events[static_cast<std::size_t>(scratch_[i])].beat;
        startNote(out, block, clip, scratch_[i], timelineBeat, bent ? scratchEnds_[i] : INFINITY,
                  dynamicsAt(clip, pass.timelineOfContentZero + written));
    }

    // Polyphonic aftertouch belongs to a sounding note, so it is chased only
    // after the note-on above and only for notes this clip actually owns.
    scratch_.clear();
    clip.events.polyAftertouchStateAt(
        contentBeat,
        [&](std::int32_t index) {
            const auto& event = clip.events.events[static_cast<std::size_t>(index)];
            return !inHole(clip, pass.timelineOfContentZero + event.beat);
        },
        scratch_);
    for (const auto index : scratch_) {
        const auto& event = clip.events.events[static_cast<std::size_t>(index)];
        if (!active_.owns(clip.clipId, event.channel(), static_cast<int>(event.data1)))
            continue;
        if (!fits(kMidiShortMessageBytes)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        emit(out, sample, event);
    }
}

void ClipMidiSource::gatherSounding(const MidiClipPlayback& clip, const MidiFoldPass& pass,
                                    double timelineBeat) {
    // Where they SOUND, which a time bend moves away from where they were written.
    //
    // One implementation for both callers. The chase asks this, and so does the
    // snapshot reconcile, and two derivations of "is it sounding" would be two
    // things to keep in step.
    if (clip.bend.isActive()) {
        // Struck within a note's length before the instant and still sounding at it.
        collectBentHits(clip, pass, timelineBeat - clip.events.longestNoteBeats,
                        std::nextafter(timelineBeat, std::numeric_limits<double>::infinity()));
        scratch_.clear();
        scratchEnds_.clear();
        const auto passEndBeat = pass.timelineOfContentZero + pass.windowEnd;
        for (const auto& hit : bentHits_) {
            const auto& event = clip.events.events[static_cast<std::size_t>(hit.index)];
            const auto end = std::min(hit.beat + (event.endBeat - event.beat), passEndBeat);
            if (end <= timelineBeat || inHole(clip, hit.beat))
                continue;
            // A later strike of the same pitch is the one sounding.
            const auto key = event.noteKey();
            for (std::size_t k = 0; k < scratch_.size(); ++k) {
                const auto& kept = clip.events.events[static_cast<std::size_t>(scratch_[k])];
                if (kept.noteKey() == key) {
                    scratch_.erase(scratch_.begin() + static_cast<std::ptrdiff_t>(k));
                    scratchEnds_.erase(scratchEnds_.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
            scratch_.push_back(hit.index);
            scratchEnds_.push_back(end);
        }
        return;
    }

    const auto contentBeat = timelineBeat - pass.timelineOfContentZero;

    scratch_.clear();
    clip.events.notesSoundingAt(contentBeat, scratch_);

    std::size_t kept = 0;
    for (std::size_t i = 0; i < scratch_.size(); ++i) {
        const auto index = scratch_[i];
        const auto& event = clip.events.events[static_cast<std::size_t>(index)];

        const auto onBeat = pass.timelineOfContentZero + event.beat;
        const auto offBeat = pass.timelineOfContentZero + event.endBeat;

        if (onBeat > timelineBeat || offBeat <= timelineBeat)
            continue;

        // Its onset was swallowed by a hole, so it never sounded and is not
        // sounding now. startNote tests the instant being asked about, which is
        // the onset during the walk and the locate's position here, so this is
        // the check the two cases do not share.
        if (inHole(clip, onBeat))
            continue;

        scratch_[kept++] = index;
    }

    scratch_.resize(kept);
}

void ClipMidiSource::renderClip(juce::MidiBuffer& out, const BlockInfo& block,
                                const MidiClipPlayback& clip, double from, double to, bool jumped) {
    MidiFoldPass passes[kMaxFoldPassesPerBlock];
    const auto count = foldBlock(clip.fold, from, to, clip.span.beats.end, passes);

    if (count == kMaxFoldPassesPerBlock)
        overflowed_.fetch_add(1, std::memory_order_relaxed);

    const auto& list = clip.events;

    for (auto index = 0; index < count; ++index) {
        const auto& pass = passes[static_cast<std::size_t>(index)];

        // Notes hanging over the start of the loop region are struck again at
        // it.
        if (pass.startsPass)
            chaseClip(out, block, clip, pass, pass.timelineOfContentZero + pass.windowStart);

        const auto searchFrom = std::max(pass.windowStart, pass.contentStart);
        const auto searchTo = std::min(pass.windowEnd, pass.contentEnd);

        const auto first = list.lowerBound(searchFrom);
        const auto last = list.lowerBound(searchTo);

        // Two walks rather than a scratch sort. juce::MidiBuffer inserts by
        // sample and keeps insertion order for ties, so the output lands in the
        // compile's own order at every sample without one.
        //
        // The split is controllers from note edges, and NOT note-offs from
        // note-ons. Separating those would put a note's off before its on
        // whenever both fall in one callback, and the off would then find
        // nothing active, be skipped, and leave the note sounding until a
        // boundary: MidiBuffer can sort the output, it cannot repair @ref
        // active_. So note edges are walked in list order, which is beat order
        // with the compile's off-before-on tie-break, and a note's own on
        // therefore always precedes its own off.
        const auto passEndBeat = pass.timelineOfContentZero + pass.windowEnd;

        for (auto phase = 0; phase < 2; ++phase) {
            if (phase == 1 && clip.bend.isActive()) {
                playBentNotes(out, block, clip, pass,
                              std::max(from, pass.timelineOfContentZero + pass.contentStart),
                              std::min(to, pass.timelineOfContentZero + pass.contentEnd));
                continue;
            }
            for (auto i = first; i < last; ++i) {
                const auto& event = list.events[i];

                const auto isOff = event.isNoteOff();
                const auto isOn = event.isNoteOn();
                const auto followsNotes = event.isPolyAftertouch();
                if ((isOn || isOff || followsNotes) != (phase == 1))
                    continue;

                // The search above decided this block owns the event. Filtering again on the
                // timeline beat can round the other way and lose it between two blocks (#3730).
                const auto timelineBeat = pass.timelineOfContentZero + event.beat;

                if (isOn) {
                    // Past its own pass. The pass end below has already ended
                    // everything the pass started, and MidiBuffer orders by
                    // sample, so emitting this would put the off before the on
                    // and leave a note sounding that nothing here knows about.
                    if (timelineBeat >= passEndBeat)
                        continue;

                    startNote(out, block, clip, static_cast<std::int32_t>(i), timelineBeat,
                              INFINITY, dynamicsAt(clip, timelineBeat));
                    continue;
                }

                if (isOff) {
                    const auto key = event.noteKey();
                    // Only for a note this source started, and never suppressed
                    // by a hole.
                    if (!active_.active(key) || active_.owner(key) != clip.clipId)
                        continue;

                    // Held inside its own note and inside its own pass: an off
                    // past the wrap would clear the active entry, leave the
                    // pass-end cleanup below with nothing to end, and ring the
                    // note into the next pass with a stray off waiting to cut
                    // whatever starts there.
                    const auto onBeat = active_.startBeat(key);
                    const auto at = std::clamp(timelineBeat, onBeat, passEndBeat);

                    // Both MIDI edges must use the same sample conversion.
                    // Rounding this off to nearest while flooring the next on
                    // can release the replacement voice one sample after it
                    // starts. eventForBeat also clamps a boundary event to N-1.
                    endNote(out, block.eventForBeat(at), key);
                    continue;
                }

                if (inHole(clip, timelineBeat))
                    continue;

                if (!fits(bytesOf(event))) {
                    dropped_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }

                emit(out, block.eventForBeat(timelineBeat), event);
            }
        }

        // The pass ran out inside this block, so nothing it started may outlive
        // it. This is what the fold owes the invariant: every note that sounded
        // in a pass is ended inside the same pass.
        if (pass.endsPass)
            endClip(out, block.eventForBeat(pass.timelineOfContentZero + pass.windowEnd),
                    clip.clipId);
    }

    juce::ignoreUnused(jumped);
}

void ClipMidiSource::playLane(juce::MidiBuffer& out, const BlockInfo& block,
                              const std::vector<MidiClipPlayback>& clips, double laneFrom,
                              double laneTo) {
    for (const auto& clip : clips) {
        // Sorted by where they start, so once one begins at or after the end of
        // this lane, so does everything behind it.
        if (clip.span.beats.start >= laneTo)
            break;

        if (!reachesInto(clip.span, laneFrom, laneTo)) {
            // Not sounding, and possibly only just: a clip whose span ended in
            // an earlier block has already been ended by that block.
            continue;
        }

        const auto from = std::max(laneFrom, clip.span.beats.start);
        const auto to = std::min(laneTo, clip.span.beats.end);
        if (to <= from)
            continue;

        // Locating into the middle of a clip has to leave every controller at
        // the value its curve is at and strike the notes the instant is inside,
        // or seeking into a sustained pad is silence until the next note. A
        // launch is the same discontinuity (SessionPlayback.hpp).
        if (!block.continuous) {
            MidiFoldPass passes[kMaxFoldPassesPerBlock];
            if (foldBlock(clip.fold, from, to, clip.span.beats.end, passes) > 0)
                chaseClip(out, block, clip, passes[0], from);
        }

        renderClip(out, block, clip, from, to, !block.continuous);

        // The span is the length of a MIDI clip, so its end is where the clip's
        // notes end. Nothing here reads a loop as a length, which is why turning
        // looping off does not shorten a clip the way MidiClip::disableLooping
        // does.
        if (clip.span.beats.end > from && clip.span.beats.end <= to)
            endClip(out, block.eventForBeat(clip.span.beats.end), clip.clipId);
    }
}

void ClipMidiSource::expectLane(juce::MidiBuffer& out, const BlockInfo& block,
                                const std::vector<MidiClipPlayback>& clips, double laneFrom,
                                double laneTo, NoteMask& expected) {
    for (const auto& clip : clips) {
        if (!reachesInto(clip.span, laneFrom, laneTo))
            continue;

        MidiFoldPass passes[kMaxFoldPassesPerBlock];
        const auto from = std::max(laneFrom, clip.span.beats.start);
        if (foldBlock(clip.fold, from, laneTo, clip.span.beats.end, passes) == 0)
            continue;

        gatherSounding(clip, passes[0], from);

        for (std::size_t i = 0; i < scratch_.size(); ++i) {
            const auto index = scratch_[i];
            const auto& event = clip.events.events[static_cast<std::size_t>(index)];
            const auto key = event.noteKey();

            expected.set(key);

            if (active_.active(key)) {
                if (active_.owner(key) == clip.clipId)
                    continue;  // already sounding, from the clip that should own it

                // The wrong clip is holding this pitch. Hand it over rather
                // than leaving it: ending first keeps the receiver's count
                // right, and striking it again is what makes the new clip's own
                // note-off legal when it arrives instead of rejected for the
                // wrong owner.
                endNote(out, EventSample{0}, key);
            }

            // Nobody is holding it, and the new snapshot says it should be
            // sounding here: a note whose pitch was shifted while it played, or
            // one moved so that it now covers the cursor. Struck, for the
            // reason a locate strikes what it lands inside -- the alternative
            // is that editing a held note silences it until the next one, which
            // is what this did before (#2568).
            //
            // Only a note the swap changed can reach this: one the edit left
            // alone is still active and owned by its own clip, and was skipped
            // above. So an unrelated edit somewhere else in the project, which
            // republishes the whole snapshot, re-strikes nothing.
            // A bent note keeps the end its strike scheduled, which no note-off in the list
            // carries.
            startNote(out, block, clip, index, from,
                      clip.bend.isActive() ? scratchEnds_[i] : INFINITY,
                      dynamicsAt(clip, passes[0].timelineOfContentZero + event.beat));
        }
    }
}

void ClipMidiSource::endUnexpected(juce::MidiBuffer& out, const NoteMask& expected) {
    // Gathered before anything is emitted because endNote mutates the list.
    ending_.clear();
    active_.forEach([this, &expected](const NoteKey& key) {
        if (!expected.test(key))
            ending_.push_back(key);
    });

    for (const auto& key : ending_)
        endNote(out, EventSample{0}, key);
}

void ClipMidiSource::endSlot(juce::MidiBuffer& out, EventSample sample,
                             const SessionSlotPlayback& slot) {
    for (const auto& clip : slot.midi)
        endClip(out, sample, clip.clipId);
}

bool ClipMidiSource::renderSession(juce::MidiBuffer& out, const BlockInfo& block,
                                   const TrackClipPlayback& track, bool reconcile) {
    const LaunchHandleFeed::Reader handles(*handles_, block);
    if (!handles)
        return false;

    // The whole block rather than a piece of it: a MIDI event is placed at a
    // sample of the callback, so the sub-range decides which events are emitted
    // and not where they land (SessionPlayback.hpp). atCut runs where the event
    // cuts the block: between its halves, or ahead of it for an event on its first sample.
    const auto eachPlaying = [&block](const SplitStatus& status, const auto& fn,
                                      const auto& atCut) {
        // A run beginning at the cut is a jump for its material even when it joins one already
        // under way, so the notes it lands inside are chased.
        const auto play = [&](const BlockPiece& piece, bool afterCut) {
            if (!piece.origin)
                return;

            auto material = materialBlock(block, piece.range, *piece.origin);
            if (afterCut && status.runBeganAt)
                material.continuous = false;
            fn(material, piece.range.start - piece.origin->beat,
               piece.range.end - piece.origin->beat);
        };

        if (!status.afterEvent)
            atCut();

        play(status.beforeEvent, !status.afterEvent);

        if (status.afterEvent) {
            atCut();
            play(*status.afterEvent, true);
        }
    };

    if (reconcile) {
        // Every lane marked before anything is ended: a sweep per lane would end
        // the notes of the slot walked after it.
        NoteMask expected(expectedRackNotes_);

        forEachSlot(*handles.get(), track,
                    [&](const SessionSlotPlayback& slot, const SplitStatus& status) {
                        eachPlaying(
                            status,
                            [&](const BlockInfo& material, double from, double to) {
                                expectLane(out, material, slot.midi, from, to, expected);
                            },
                            [] {});
                    });

        endUnexpected(out, expected);
    }

    forEachSlot(
        *handles.get(), track, [&](const SessionSlotPlayback& slot, const SplitStatus& status) {
            // A run that ended here, a loop wrap included, ends its notes at the cut. The wrap is
            // floored to a sample, so the half before it can stop short of the span end that would
            // end them, and the run after it restarts the beats they were scheduled on (#3726).
            eachPlaying(
                status,
                [&](const BlockInfo& material, double from, double to) {
                    playLane(out, material, slot.midi, from, to);
                },
                [&] {
                    if (status.runEndedAt)
                        endSlot(
                            out,
                            EventSample{std::min(status.runEndedAt->value, block.numSamples - 1)},
                            slot);
                });

            // The session's own way for a note to end: a stop is not a hole,
            // not a snapshot swap and not the end of a span.
            //
            // Unconditional rather than edge-triggered. An already stopped
            // slot holds nothing, so this emits nothing and needs no memory
            // of the previous block.
            if (!status.playingAtEnd())
                endSlot(out, EventSample{status.afterEvent ? status.event.sample : 0}, slot);
        });

    return true;
}

void ClipMidiSource::renderWithFractions(const BlockInfo& block, juce::MidiBuffer& out,
                                         NoteFractions& fractions) {
    fractions_ = &fractions;
    render(block, out);
    fractions_ = nullptr;
}

void ClipMidiSource::render(const BlockInfo& block, juce::MidiBuffer& out) {
    bytesUsed_ = 0;
    raisedAllNotesOff_ = false;

    // What a previous block could not fit goes out first, before anything can
    // start a note of the same pitch behind it.
    for (const auto& note : owed_) {
        if (bytesUsed_ + edgeBytes(note) > kMaxMidiBytesPerPort)
            break;
        emitTag(out, EventSample{0}, note);
        out.addEvent(juce::MidiMessage::noteOff(note.channel, note.note), 0);
        bytesUsed_ += kMidiShortMessageBytes;
    }
    owed_.clear();

    // What the callback pinned for this block (#2490), which is what this
    // track's audio plays over the same one.
    const auto* live = clips_.live(block);

    if (live == nullptr) {
        endAll(out, EventSample{0});
        lastSnapshot_ = nullptr;
        return;
    }

    // Compiled against a tempo map that has since changed: every second in it
    // is wrong by however much the map moved (ClipSnapshot.hpp).
    //
    // Counted, and then played anyway. Not because playing it is right, but
    // because the alternatives are worse in front of an audience: silence is a
    // hole in the middle of a set, and the stale spans usually stop overlapping
    // the block anyway, so refusing them mostly turns an accidental gap into a
    // deliberate one. Re-deriving the seconds from the beats, which do survive
    // a tempo edit, would be compiling on the audio thread, which is the one
    // thing a snapshot exists to have already done.
    //
    // The count is the point. Zero is the only right answer and reaching it is
    // the publish's job: the map and the snapshot compiled for it are meant to
    // swap together, and this says when they did not (#2337).
    //
    // Coarser than the question it stands in for, and knowingly. The
    // fingerprint is the whole map, while an arrangement clip's seconds depend
    // on the map at its own placement and a session slot's depend on it only
    // over beats zero to its length, because a slot compiles at the origin
    // (ClipSnapshotCompiler.cpp). A tempo change at bar 200 moves neither a
    // slot nor a clip before it, and still changes the fingerprint. Which is
    // another reason this counts rather than acts.
    if (block.tempo != nullptr && live->tempoFingerprint != block.tempo->fingerprint())
        staleSnapshots_.fetch_add(1, std::memory_order_relaxed);

    const auto* track = live->find(trackId_);

    // A stopped transport does not advance the timeline, so nothing new sounds;
    // what was sounding still has to end. The graph keeps running either way.
    if (!block.playing || track == nullptr || block.numSamples <= 0) {
        endAll(out, EventSample{0});
        lastSnapshot_ = live;
        return;
    }

    if (!block.continuous)
        endAll(out, EventSample{0});

    // A swap that moved or deleted what was sounding. Everything the new
    // snapshot agrees should be sounding here is left alone; the rest is
    // ended. Costs one pointer comparison on every block that is not a swap.
    //
    // Agreement is about the owner as well as the pitch. A bare
    // (channel, note) mask would call it settled when one clip is deleted
    // and another starts sounding the same pitch, and the note would stay
    // registered to the clip that is gone: a continuous block chases
    // nothing, so the new clip's own note-off is later rejected for coming
    // from the wrong owner and the note hangs until the transport stops.
    const auto swapped = live != lastSnapshot_;

    if (section_ == Section::Session) {
        if (!renderSession(out, block, *track, swapped))
            endAll(out, EventSample{0});  // no handles published yet: nothing can be playing

        lastSnapshot_ = live;
        return;
    }

    // The arrangement's share, which is all of it on a track the session never
    // took, and none of it in Session mode (#2302, #2485). The same answer the
    // track's audio applies.
    auto lane = block;
    auto from = 0;
    auto until = block.numSamples;
    auto gained = false;
    auto lost = false;

    {
        // The block's own answer, worked out before anything rendered
        // (SessionPlayback.hpp), so the mode gating this is the one gating the
        // track's audio.
        const auto* resolved = clips_.holdFor(trackId_, block);
        const auto hold =
            resolved != nullptr ? *resolved : SectionHold::arrangement(block.numSamples);

        from = std::clamp(hold.from.value, 0, block.numSamples);
        until = std::clamp(hold.until.value, from, block.numSamples);
        gained = hold.gained;
        lost = hold.lost;

        // A discontinuity even though the transport never moved: its notes were
        // ended when it lost the track and the timeline ran on underneath.
        // Resuming without a chase leaves a sustained pad silent, which is the
        // case playLane already answers for a locate.
        if (gained) {
            lane.continuous = false;
            raisedAllNotesOff_ = true;
        }
    }

    // The session owns every sample. The arrangement owes note-offs on the
    // block it loses the track, even losing it on the first sample and sounding
    // none of that block, and nothing on the blocks after.
    if (until == from) {
        if (lost)
            endAll(out, EventSample{0});

        lastSnapshot_ = live;
        return;
    }

    const auto range = syncRangeFor(block);
    const auto laneStart =
        from == 0 ? block.beats.start : range.timelineBeatAt(range.atSample(from));
    const auto laneEnd =
        until == block.numSamples ? block.beats.end : range.timelineBeatAt(range.atSample(until));

    if (swapped) {
        NoteMask expected(expectedRackNotes_);
        expectLane(out, lane, track->midi, laneStart, laneEnd, expected);
        endUnexpected(out, expected);
    }

    playLane(out, lane, track->midi, laneStart, laneEnd);

    // It sounds up to the hand-over the way its audio renders up to it, and
    // owes note-offs there: a note left holding would sound under the session's
    // own until the transport stopped.
    if (lost)
        endAll(out, EventSample{std::min(until, block.numSamples - 1)});

    lastSnapshot_ = live;
}

}  // namespace magda::engine
