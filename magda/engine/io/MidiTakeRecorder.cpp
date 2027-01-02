// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "io/MidiTakeRecorder.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <span>
#include <utility>
#include <vector>

#include "core/MpeWire.hpp"
#include "exec/EngineDevice.hpp"

namespace magda::engine {

namespace {

constexpr unsigned kChannelMask = 0x0fU;
constexpr unsigned kDataMask = 0x7fU;

/// Where a channel's note sits in the held table (io/TakeNotes.hpp).
std::uint32_t entryOf(const RecordedMidiEvent& event) {
    return HeldNotes::entryFor(static_cast<int>(static_cast<unsigned>(event.status) & kChannelMask),
                               static_cast<int>(static_cast<unsigned>(event.data1) & kDataMask));
}

/// The 1-based channel an event was sent on.
int channelOf(const RecordedMidiEvent& event) {
    return static_cast<int>(static_cast<unsigned>(event.status) & kChannelMask) + 1;
}

/// The 1-based channel a held-note entry names.
int channelOf(std::uint32_t entry) {
    return static_cast<int>(entry / HeldNotes::kNotesPerChannel) + 1;
}

/// The 14 bits a pitch wheel splits across its two data bytes.
int pitchBendValue(const RecordedMidiEvent& event) {
    const auto low = static_cast<unsigned>(event.data1) & kDataMask;
    const auto high = static_cast<unsigned>(event.data2) & kDataMask;
    return static_cast<int>((high << 7U) | low);
}

RecordStreamSettings queueFor(const MidiTakeRecorderSettings& settings) {
    auto queue = settings.stream;
    queue.numChannels = 0;
    return queue;
}

LiveMidiInput inputFor(const LiveInputFeed& feed, const MidiTakeRecorderSettings& settings) {
    if (settings.sources)
        return LiveMidiInput(feed, *settings.sources, settings.latencySamples, settings.channel);

    return LiveMidiInput(feed, settings.source, settings.latencySamples, settings.channel);
}

/// A note that has sounded and not yet stopped, and its MPE dimensions so far.
struct HeldNote {
    std::int64_t start = -1;
    int velocity = 0;
    int rackChannel = 0;
    std::vector<MidiPitchExpressionPoint> glide;
    std::vector<MidiNoteExpressionPoint> timbre;
    std::vector<MidiNoteExpressionPoint> pressure;
};

/// Where a member channel's three dimensions stand.
struct MemberChannel {
    int wheel = mpe::kPitchWheelRest;
    int timbre = mpe::kTimbreRest;
    int pressure = mpe::kPressureRest;
};

/// The points of @p lane inside a note @p length long, or none when every one
/// of them is @p rest: any expression puts the whole clip on member channels.
template <typename Point, typename ValueOf>
std::vector<Point> keptLane(const std::vector<Point>& lane, double length, double rest,
                            ValueOf valueOf) {
    std::vector<Point> kept;
    if (std::ranges::none_of(lane, [&](const auto& point) { return valueOf(point) != rest; }))
        return kept;

    for (const auto& point : lane)
        if (point.beat <= length)
            kept.push_back(point);
    return kept;
}

/**
 * @brief Whether a take was played on an MPE controller (#1571).
 *
 * Notes on two or more member channels. A keyboard sending on one channel,
 * whichever, is not one: its wheel is the clip's bend lane.
 */
bool isMpeTake(std::span<const RecordedMidiEvent> events) {
    std::array<bool, HeldNotes::kChannels + 1> used{};
    auto members = 0;

    for (const auto& event : events) {
        const auto channel = channelOf(event);
        if (kindOf(event) != MidiKind::noteOn || !mpe::isMemberChannel(channel) || used[channel])
            continue;

        used[channel] = true;
        if (++members == 2)
            return true;
    }

    return false;
}

/**
 * @brief A take's events, split into the passes an edge list names, in beats.
 *
 * Fed in arrival order. A pass is closed when an event lands past its end, so a
 * note held across a wrap belongs to the pass it started in.
 */
class PassWalk {
  public:
    /// @p beatOf gives the take-relative beat of a take position. An event up
    /// to @p leadIn samples before the take opens is placed on its first beat.
    /// An @p mpe take keeps a member channel's wheel on the notes held there.
    PassWalk(std::span<const std::int64_t> edges, std::function<double(std::int64_t)> beatOf,
             std::int64_t leadIn, bool mpe)
        : edges_(edges),
          beatOf_(std::move(beatOf)),
          leadIn_(leadIn),
          mpe_(mpe),
          takes_(edges.size() - 1),
          pending_(HeldNotes::kEntries) {
        passStart_.reserve(takes_.size());

        for (std::size_t pass = 0; pass < takes_.size(); ++pass)
            passStart_.push_back(beatOf_(edges_[pass]));
    }

    void add(const RecordedMidiEvent& event);

    /// Close every pass still open and hand the takes over.
    std::vector<MidiTake> close();

    /// Events with no field in the model.
    std::int64_t dropped() const {
        return dropped_;
    }

  private:
    double beatIn(std::size_t pass, std::int64_t sample) const {
        return beatOf_(sample) - passStart_[pass];
    }

    void closeNote(std::size_t pass, std::uint32_t entry, std::int64_t endSample);
    void closePass(std::size_t pass);
    void dimension(int channel, std::int64_t sample);

    template <typename Point>
    void mark(int channel, std::int64_t sample, std::vector<Point> HeldNote::*lane, Point point);

    std::span<const std::int64_t> edges_;
    std::function<double(std::int64_t)> beatOf_;
    std::int64_t leadIn_ = 0;
    bool mpe_ = false;
    std::vector<double> passStart_;
    std::vector<MidiTake> takes_;

    /// Which pitches are down, and what a second strike does, shared with the
    /// preview (io/TakeNotes.hpp). What each of them is stays here.
    HeldNotes down_;
    std::vector<HeldNote> pending_;

    /// 1-based, so a channel is its own index.
    std::array<MemberChannel, HeldNotes::kChannels + 1> channels_{};

    std::size_t pass_ = 0;
    std::int64_t dropped_ = 0;

    /// This pass's CC 0 and 32 since its last program change, as indices into its cc.
    std::vector<std::size_t> bankSince_;
};

/// A note the pass owns, positioned against the pass it started in.
void PassWalk::closeNote(std::size_t pass, std::uint32_t entry, std::int64_t endSample) {
    const auto& note = pending_[entry];

    const auto from = beatIn(pass, note.start);
    const auto to = beatIn(pass, endSample);

    // A note whose length fell wholly outside the pass never sounded in it.
    if (to <= from)
        return;

    MidiNote played;
    played.noteNumber = HeldNotes::noteOf(entry);
    played.velocity = note.velocity;
    played.rackChannel = note.rackChannel;
    played.startBeat = from;
    played.lengthBeats = to - from;

    const auto value = [](const auto& point) { return point.value; };
    played.pitchExpression = keptLane(note.glide, played.lengthBeats, 0.0,
                                      [](const auto& point) { return point.semitones; });
    played.timbreExpression =
        keptLane(note.timbre, played.lengthBeats, mpe::valueForWire(mpe::kTimbreRest), value);
    played.pressureExpression =
        keptLane(note.pressure, played.lengthBeats, mpe::valueForWire(mpe::kPressureRest), value);

    takes_[pass].notes.push_back(played);
}

// The dimension as it stands, on every note held on the channel. MPE gives a
// note a channel of its own, so that is one note unless the controller ran out.
template <typename Point>
void PassWalk::mark(int channel, std::int64_t sample, std::vector<Point> HeldNote::*lane,
                    Point point) {
    for (const auto entry : down_.down()) {
        if (channelOf(entry) != channel)
            continue;

        auto& note = pending_[entry];
        auto& points = note.*lane;
        point.beat = std::max(0.0, beatIn(pass_, sample) - beatIn(pass_, note.start));

        if (!points.empty() && points.back().beat >= point.beat)
            points.back() = point;
        else
            points.push_back(point);
    }
}

// Where the channel already stands is where a new note starts: a controller
// sends a note's dimensions ahead of it.
void PassWalk::dimension(int channel, std::int64_t sample) {
    const auto& state = channels_[static_cast<std::size_t>(channel)];

    if (state.wheel != mpe::kPitchWheelRest)
        mark(channel, sample, &HeldNote::glide,
             MidiPitchExpressionPoint{.semitones = mpe::semitonesForWheel(state.wheel)});
    if (state.timbre != mpe::kTimbreRest)
        mark(channel, sample, &HeldNote::timbre,
             MidiNoteExpressionPoint{.value = mpe::valueForWire(state.timbre)});
    if (state.pressure != mpe::kPressureRest)
        mark(channel, sample, &HeldNote::pressure,
             MidiNoteExpressionPoint{.value = mpe::valueForWire(state.pressure)});
}

// A note held across a wrap belongs to the pass it started in, once.
void PassWalk::closePass(std::size_t pass) {
    while (!down_.down().empty()) {
        const auto entry = down_.down().back();
        down_.release(entry);
        closeNote(pass, entry, edges_[pass + 1]);
    }
}

void PassWalk::add(const RecordedMidiEvent& played) {
    auto event = played;
    if (event.sample < 0 && edges_.front() == 0 && event.sample >= -leadIn_)
        event.sample = 0;

    if (event.sample < edges_.front() || event.sample >= edges_.back())
        return;

    while (pass_ + 1 < takes_.size() && event.sample >= edges_[pass_ + 1]) {
        closePass(pass_);
        ++pass_;
        bankSince_.clear();
    }

    switch (kindOf(event)) {
        case MidiKind::noteOn: {
            // A pitch already down is replaced rather than joined: nothing can
            // close two of one pitch (io/TakeNotes.hpp).
            const auto entry = entryOf(event);
            down_.hold(entry);
            pending_[entry] = {
                .start = event.sample, .velocity = event.data2, .rackChannel = event.rackChannel};

            if (const auto channel = channelOf(event); mpe_ && mpe::isMemberChannel(channel))
                dimension(channel, event.sample);
            break;
        }

        case MidiKind::noteOff: {
            if (const auto entry = entryOf(event); down_.release(entry))
                closeNote(pass_, entry, event.sample);
            break;
        }

        case MidiKind::controller: {
            if (const auto channel = channelOf(event);
                mpe_ && mpe::isMemberChannel(channel) && event.data1 == mpe::kTimbreController) {
                channels_[static_cast<std::size_t>(channel)].timbre = event.data2;
                mark(channel, event.sample, &HeldNote::timbre,
                     MidiNoteExpressionPoint{.value = mpe::valueForWire(event.data2)});
                break;
            }

            MidiCCData cc;
            cc.controller = event.data1;
            cc.value = event.data2;
            cc.beatPosition = beatIn(pass_, event.sample);
            cc.curveType = MidiCurveType::Step;
            if (cc.controller == 0 || cc.controller == 32)
                bankSince_.push_back(takes_[pass_].cc.size());
            takes_[pass_].cc.push_back(cc);
            break;
        }

        case MidiKind::pitchBend: {
            if (const auto channel = channelOf(event); mpe_ && mpe::isMemberChannel(channel)) {
                const auto wheel = pitchBendValue(event);
                channels_[static_cast<std::size_t>(channel)].wheel = wheel;
                mark(channel, event.sample, &HeldNote::glide,
                     MidiPitchExpressionPoint{.semitones = mpe::semitonesForWheel(wheel)});
                break;
            }

            MidiPitchBendData bend;
            bend.value = pitchBendValue(event);
            bend.beatPosition = beatIn(pass_, event.sample);
            bend.curveType = MidiCurveType::Step;
            takes_[pass_].pitchBend.push_back(bend);
            break;
        }

        case MidiKind::channelPressure: {
            if (const auto channel = channelOf(event); mpe_ && mpe::isMemberChannel(channel)) {
                channels_[static_cast<std::size_t>(channel)].pressure = event.data1;
                mark(channel, event.sample, &HeldNote::pressure,
                     MidiNoteExpressionPoint{.value = mpe::valueForWire(event.data1)});
                break;
            }

            MidiChannelPressureData pressure;
            pressure.value = event.data1;
            pressure.beatPosition = beatIn(pass_, event.sample);
            takes_[pass_].channelPressure.push_back(pressure);
            break;
        }

        case MidiKind::polyAftertouch: {
            MidiPolyAftertouchData aftertouch;
            aftertouch.noteNumber = event.data1;
            aftertouch.value = event.data2;
            aftertouch.beatPosition = beatIn(pass_, event.sample);
            takes_[pass_].polyAftertouch.push_back(aftertouch);
            break;
        }

        // A bank select sent before a program change joins it rather than staying a controller.
        case MidiKind::programChange: {
            MidiProgramChangeData change;
            change.program = event.data1;
            change.beatPosition = beatIn(pass_, event.sample);
            auto& cc = takes_[pass_].cc;
            for (auto index = bankSince_.rbegin(); index != bankSince_.rend(); ++index) {
                const auto& bank = cc[*index];
                if (auto& field = bank.controller == 0 ? change.bankMsb : change.bankLsb; field < 0)
                    field = bank.value;
                cc.erase(cc.begin() + static_cast<std::ptrdiff_t>(*index));
            }
            bankSince_.clear();
            takes_[pass_].programChanges.push_back(change);
            break;
        }

        // System messages have no model field.
        case MidiKind::unsupported:
            ++dropped_;
            break;
    }
}

std::vector<MidiTake> PassWalk::close() {
    // A note still down when the take ended lasted until it did.
    for (; pass_ < takes_.size(); ++pass_)
        closePass(pass_);

    // Emitted when they close, so a long note lands behind later short ones.
    for (auto& take : takes_)
        std::ranges::sort(take.notes, {}, &MidiNote::startBeat);

    return std::move(takes_);
}

}  // namespace

bool MidiTakeSink::writeMidi(std::span<const RecordedMidiEvent> events) {
    events_.insert(events_.end(), events.begin(), events.end());
    return true;
}

MidiTakeRecorder::MidiTakeRecorder(const LiveInputFeed& feed, RecordTap& tap,
                                   const MidiTakeRecorderSettings& settings)
    : settings_(settings),
      input_(inputFor(feed, settings_)),
      stream_(sink_, queueFor(settings_)),
      tap_(tap) {
    // Sized once, so a block's events are copied into it and never allocate.
    events_.ensureSize(static_cast<std::size_t>(kMaxMidiBytesPerPort));
    incoming_.ensureSize(static_cast<std::size_t>(kMaxMidiBytesPerPort));
    leadInEvents_.ensureSize(static_cast<std::size_t>(kMaxMidiBytesPerPort));
    for (auto* tap : settings_.trackInputs)
        tap->hold();
}

MidiTakeRecorder::~MidiTakeRecorder() {
    for (auto* tap : settings_.trackInputs)
        tap->release();
}

void MidiTakeRecorder::capture(const BlockInfo& block, bool countingIn, const LoopRange& loop) {
    if (postRollRequested_.exchange(false, std::memory_order_acq_rel) && state_ == State::rolling)
        beginPostRoll();

    if (state_ == State::postRoll) {
        capturePostRoll(block, 0, block.numSamples);
        return;
    }

    // A slot take is on its run's own time: neither the count-in nor the loop
    // says anything about it (#2464), but a launch due at the count-in's end
    // still has a lead-in (#2965).
    if (settings_.slot) {
        if (countingIn && !block.playing && state_ == State::waiting)
            holdLeadIn(block);

        captureRun(block);
        return;
    }

    if (state_ == State::stopped)
        return;

    // A count-in is time before the play position and a stop is where a take
    // ends, so neither is part of one.
    if (!block.playing || countingIn) {
        // A count-in holds the timeline; waiting for a punch-in rolls it, and a
        // punch-in point is placed on purpose, so only a count-in has a lead-in.
        if (countingIn && !block.playing && state_ == State::waiting)
            holdLeadIn(block);

        if (state_ == State::rolling) {
            beginPostRoll();
            capturePostRoll(block, 0, block.numSamples);
        }

        return;
    }

    if (state_ == State::waiting) {
        start(block, loop);
    } else if (!block.continuous) {
        if (!atLoopStart(block, loop)) {
            beginPostRoll();
            capturePostRoll(block, 0, block.numSamples);
            return;
        }

        openPass(block, loop);
    }

    write(block, 0, block.numSamples);
    publish(block);
    arrivals_ += block.numSamples;
}

void MidiTakeRecorder::captureRun(const BlockInfo& block) {
    if (state_ == State::stopped)
        return;

    const auto run = slotRun(*settings_.slot);

    // The slot was retired or refilled: the take ends where it stood.
    if (run.gone) {
        if (state_ == State::rolling) {
            beginPostRoll();
            capturePostRoll(block, 0, block.numSamples);
        }

        return;
    }

    // A stopped transport passes no timeline, so the take holds none of this
    // block. Its edges are still read: a request applied in a stopped block is
    // reported by that block alone (#2464 review).
    const auto samples = block.playing ? block.numSamples : 0;

    auto from = 0;
    auto closing = false;

    if (state_ == State::waiting) {
        // An end in this block belongs to the run before this one.
        if (!run.beganAt)
            return;

        from = std::min(run.beganAt->value, samples);
        start(block, LoopRange{}, from);
    } else if (run.endedAt) {
        // A launch in this block begins the next take, not this one.
        closing = true;
    }

    const auto to = closing ? std::min(run.endedAt->value, samples) : samples;

    if (to > from) {
        write(block, from, to);
        publish(block);
        arrivals_ += to - from;
    }

    if (closing) {
        beginPostRoll();
        capturePostRoll(block, to, block.numSamples);
    }
}

void MidiTakeRecorder::start(const BlockInfo& block, const LoopRange& loop, int from) {
    state_ = State::rolling;
    rolled_ = true;
    rolling_.store(true, std::memory_order_relaxed);

    startSeconds_ = block.seconds.start;
    startBeat_ = block.beats.start;

    // A quantized launch begins the take inside the block rather than on its
    // boundary.
    if (from > 0 && block.rate() > 0.0) {
        startSeconds_ = block.seconds.start + (static_cast<double>(from) / block.rate());
        startBeat_ = block.beatAtTime(startSeconds_);
    }

    if (!countedIn_)
        trackMidiFrom_ = block.monotonicSamples.start.sample + from;

    sampleRate_ = block.rate();
    origin_ = block.materialOrigin;
    startedAtLoopStart_ = atLoopStart(block, loop);

    passOrigin_ = 0;
    passOriginBeat_ = startBeat_;
    preview_.open(startBeat_);

    const auto beats = block.beats.end - block.beats.start;
    const auto seconds = block.seconds.end - block.seconds.start;
    leadInSamples_ = beats > 0.0 ? std::llround(kLeadInBeats * seconds / beats * sampleRate_) : 0;
    writeLeadIn(block, from);
}

void MidiTakeRecorder::holdLeadIn(const BlockInfo& block) {
    countedIn_ = true;
    collect(block, 0, block.numSamples);

    for (const auto metadata : events_) {
        if (metadata.numBytes > 3)
            continue;

        if (numLeadIn_ == kMaxLeadInEvents) {
            std::move(leadIn_.begin() + 1, leadIn_.end(), leadIn_.begin());
            --numLeadIn_;
        }

        auto& held = leadIn_[numLeadIn_++];
        held.sample = block.monotonicSamples.start.sample + metadata.samplePosition -
                      settings_.latencySamples;
        held.numBytes = metadata.numBytes;
        std::copy_n(metadata.data, metadata.numBytes, held.bytes.begin());
    }
}

void MidiTakeRecorder::writeLeadIn(const BlockInfo& block, int from) {
    const auto opens = block.monotonicSamples.start.sample + from;
    const auto held = std::span(leadIn_).first(numLeadIn_);
    numLeadIn_ = 0;

    const auto first = std::ranges::find_if(
        held, [&](const auto& event) { return event.sample - opens >= -leadInSamples_; });
    if (first == held.end())
        return;

    // Stamped in take positions, before zero; finish() places them on the first beat.
    const auto base = first->sample - opens;
    leadInEvents_.clear();
    for (auto event = first; event != held.end(); ++event)
        leadInEvents_.addEvent(event->bytes.data(), event->numBytes,
                               static_cast<int>(event->sample - opens - base));

    stream_.writeMidi(leadInEvents_, base, settings_.rackChannels.get());
    captured_.fetch_add(leadInEvents_.getNumEvents(), std::memory_order_relaxed);

    const RecordTap::Change change(tap_);
    for (const auto metadata : leadInEvents_)
        preview(metadata.getMessage(), 0.0);
}

void MidiTakeRecorder::openPass(const BlockInfo& block, const LoopRange& loop) {
    loopStartBeat_ = loop.startBeat;
    loopEndBeat_ = loop.endBeat;

    // The timeline the transport has rolled, which owes the input's latency
    // nothing. Unclamped: nothing is committed until finish(), so an event
    // queued early crosses this boundary rather than pushing it.
    if (numBoundaries_ == kMaxPasses) {
        ++boundariesLost_;
        return;
    }

    boundaries_[numBoundaries_++] = arrivals_;

    // The pass the tap draws is the pass the clip will be, so it opens on the
    // boundary that was taken: a pass end the take could not hold is two passes
    // run together for the preview as well.
    passOrigin_ = arrivals_;
    passOriginBeat_ = liveBeatAt(block, arrivals_);

    preview_.open(block.beats.start);
}

void MidiTakeRecorder::stop() {
    state_ = State::stopped;
    rolling_.store(false, std::memory_order_release);
    capturesPostRoll_.store(false, std::memory_order_release);
    tap_.close();
}

void MidiTakeRecorder::punchOut() {
    if (state_ == State::rolling)
        beginPostRoll();
    else if (state_ == State::waiting)
        stop();
}

bool MidiTakeRecorder::requestPostRoll() {
    if (settings_.latencySamples <= 0 || !rolling_.load(std::memory_order_acquire))
        return false;

    closeRequested_.store(true, std::memory_order_release);
    postRollRequested_.store(true, std::memory_order_relaxed);
    capturesPostRoll_.store(true, std::memory_order_release);
    return true;
}

void MidiTakeRecorder::beginPostRoll() {
    if (state_ != State::rolling)
        return;

    postRollRemaining_ = std::max(0, settings_.latencySamples);
    if (postRollRemaining_ == 0) {
        stop();
        return;
    }

    state_ = State::postRoll;
    capturesPostRoll_.store(true, std::memory_order_release);
}

void MidiTakeRecorder::capturePostRoll(const BlockInfo& block, int from, int to) {
    if (state_ != State::postRoll)
        return;

    const auto available = std::max(0, std::min(to, block.numSamples) - std::max(0, from));
    const auto kept = std::min(postRollRemaining_, available);
    if (kept > 0) {
        const auto offset = std::clamp(from, 0, block.numSamples);
        write(block, offset, offset + kept);
        publish(block);
        arrivals_ += kept;
        postRollRemaining_ -= kept;
    }

    if (postRollRemaining_ == 0)
        stop();
}

void MidiTakeRecorder::collect(const BlockInfo& block, int from, int to) {
    incoming_.clear();
    input_.render(block, incoming_);

    // Read as late as an input arrives, so the one latency correction puts both in place.
    const SamplePosition heard{block.monotonicSamples.start.sample - settings_.latencySamples};
    for (const auto* tap : settings_.trackInputs)
        tap->read(heard, block.numSamples, incoming_, trackMidiFrom_);

    // The whole block, which is every arrangement take: a swap rather than a
    // copy, so the common path costs nothing.
    if (from <= 0 && to >= block.numSamples) {
        events_.swapWith(incoming_);
        return;
    }

    events_.clear();
    for (const auto metadata : incoming_)
        if (metadata.samplePosition >= from && metadata.samplePosition < to)
            events_.addEvent(metadata.data, metadata.numBytes, metadata.samplePosition - from);
}

void MidiTakeRecorder::write(const BlockInfo& block, int from, int to) {
    collect(block, from, to);

    end_ = arrivals_ + (to - from) - settings_.latencySamples;

    if (events_.isEmpty())
        return;

    // The one head correction, applied on the way in.
    stream_.writeMidi(events_, arrivals_ - settings_.latencySamples, settings_.rackChannels.get());
    captured_.fetch_add(events_.getNumEvents(), std::memory_order_relaxed);
}

void MidiTakeRecorder::publish(const BlockInfo& block) {
    const auto head = arrivals_ - settings_.latencySamples;

    // One block is one transition, so a reader takes the pass before this block
    // or after it and never partway through its events.
    const RecordTap::Change change(tap_);

    for (const auto metadata : events_) {
        const auto sample = head + metadata.samplePosition;

        // A latency can stamp an event before the pass it arrived in began,
        // and the pass that owns it has already been drawn. finish() still
        // places it, in the pass it belongs to. Just ahead of the take's
        // first beat, it is on that beat.
        auto beat = liveBeatAt(block, sample) - passOriginBeat_;
        if (sample < passOrigin_) {
            if (passOrigin_ != 0 || sample < -leadInSamples_)
                continue;
            beat = 0.0;
        }

        preview(metadata.getMessage(), beat);
    }

    preview_.reaches(std::max(0.0, liveBeatAt(block, end_) - passOriginBeat_));
}

// The take's own reading of the message and of what a strike does to a pitch
// already down, so the overlay and the clip are the same notes rather than two
// answers about them (io/TakeNotes.hpp).
void MidiTakeRecorder::preview(const juce::MidiMessage& message, double beat) {
    const auto* bytes = message.getRawData();
    const auto data2 = message.getRawDataSize() > 2 ? bytes[2] : 0;

    switch (kindOf(bytes[0], data2)) {
        case MidiKind::noteOn:
            preview_.strike(message.getChannel(), message.getNoteNumber(), message.getVelocity(),
                            beat);
            break;

        case MidiKind::noteOff:
            preview_.release(message.getChannel(), message.getNoteNumber(), beat);
            break;

        default:
            break;
    }
}

double MidiTakeRecorder::timeAt(std::int64_t sample) const {
    if (sampleRate_ <= 0.0)
        return startSeconds_;

    return startSeconds_ + (static_cast<double>(sample) / sampleRate_);
}

double MidiTakeRecorder::beatAt(const TempoMap& tempo, double moment) const {
    return tempo.timeToBeat(moment + origin_.seconds) - origin_.beat;
}

std::vector<MidiTake> MidiTakeRecorder::passesFrom(const TempoMap& tempo,
                                                   std::span<const std::int64_t> edges) {
    PassWalk walk(
        edges, [&](std::int64_t sample) { return beatAt(tempo, timeAt(sample)); }, leadInSamples_,
        isMpeTake(sink_.events()));

    for (const auto& event : sink_.events())
        walk.add(event);

    auto takes = walk.close();
    result_.messagesDropped += walk.dropped();
    return takes;
}

RecordedMidiTake MidiTakeRecorder::finish(const TempoMap& tempo) {
    if (finished_)
        return result_;

    finished_ = true;
    stop();
    stream_.finish();

    result_.eventsLost = stream_.eventsLost();
    result_.passesLost = boundariesLost_;
    result_.recorded = rolled_;

    if (!rolled_) {
        placeClip(tempo, result_);
        return result_;
    }

    // Pass edges in the take's own positions: it opens at zero, every wrap
    // closes one, and the last block closes the last.
    std::vector<std::int64_t> edges;
    edges.reserve(numBoundaries_ + 2);
    edges.push_back(0);

    for (std::size_t at = 0; at < numBoundaries_; ++at)
        edges.push_back(std::max(boundaries_[at], edges.back()));

    edges.push_back(std::max(end_, edges.back()));

    // A pass of no length is not a pass.
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());

    if (edges.size() < 2) {
        placeClip(tempo, result_);
        return result_;
    }

    // A first pass that did not begin on the loop start is a lead-in: MidiTake
    // has no offset of its own, so it cannot share the clip start.
    if (edges.size() > 2 && !startedAtLoopStart_)
        edges.erase(edges.begin());

    const auto numPasses = edges.size() - 1;
    auto takes = passesFrom(tempo, edges);

    std::vector<std::int64_t> lengths;
    lengths.reserve(numPasses);
    for (std::size_t at = 0; at < numPasses; ++at)
        lengths.push_back(edges[at + 1] - edges[at]);

    const auto active = activeTake(lengths);
    result_.active = takes[active];

    // The model keeps `takes` empty for a single pass: they are loop-record
    // alternatives or nothing.
    if (numPasses > 1) {
        result_.clip.takes = std::move(takes);
        result_.clip.currentTakeIndex = static_cast<int>(active);
    }

    placeClip(tempo, result_);
    return result_;
}

void MidiTakeRecorder::placeClip(const TempoMap& tempo, RecordedMidiTake& take) const {
    // Loop-aligned once a boundary has been reached, not once a wrap has been
    // seen: a take stopped between the two holds only the stretch it began on.
    if (numBoundaries_ > 0 && end_ > boundaries_[0]) {
        take.startBeat = loopStartBeat_;
        take.lengthBeats = std::max(0.0, loopEndBeat_ - loopStartBeat_);
        return;
    }

    take.startBeat = startBeat_;
    take.lengthBeats = std::max(0.0, beatAt(tempo, timeAt(end_)) - startBeat_);
}

}  // namespace magda::engine
