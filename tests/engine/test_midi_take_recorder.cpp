// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "core/MpeWire.hpp"
#include "exec/RenderContext.hpp"
#include "io/LiveInput.hpp"
#include "io/MidiTakeRecorder.hpp"
#include "launch/SessionLauncher.hpp"
#include "tap/RecordTap.hpp"
#include "transport/TempoMap.hpp"
#include "transport/TransportClock.hpp"
#include "transport/TransportState.hpp"

/**
 * @file test_midi_take_recorder.cpp
 * @brief A MIDI take, from armed to clip (#2462).
 *
 * A scheduled input and a driven transport, offline: an event is named by the
 * arrival it was played on.
 */

using magda::MidiCurveType;
using magda::engine::advanceLaunchHandles;
using magda::engine::BlockInfo;
using magda::engine::kAnyLiveMidiSource;
using magda::engine::LaunchHandle;
using magda::engine::LaunchHandleFeed;
using magda::engine::LaunchHandleTable;
using magda::engine::LaunchRequestQueue;
using magda::engine::LiveInputBlock;
using magda::engine::LiveInputFeed;
using magda::engine::LiveMidiInput;
using magda::engine::LiveMidiSourceId;
using magda::engine::LiveMidiStream;
using magda::engine::LoopRange;
using magda::engine::MidiTakeRecorder;
using magda::engine::MidiTakeRecorderSettings;
using magda::engine::RecordedMidiTake;
using magda::engine::SamplePosition;
using magda::engine::SlotKey;
using magda::engine::SlotRunTarget;
using magda::engine::TempoMap;
using magda::engine::TransportClock;
using magda::engine::TransportSnapshot;

namespace {

constexpr double kSampleRate = 8000.0;
constexpr int kBlockSize = 64;

/// A beat at 120 bpm and this rate: every position here is a whole number of
/// samples.
constexpr int kBeatSamples = 4000;

TempoMap flat() {
    return TempoMap({{0.0, 120.0, 0.0f}}, {{0.0, 4, 4}});
}

/// 120 bpm to beat 2, then 60 bpm. Two changes on one beat is a step, not a ramp.
TempoMap halvedAtBeatTwo() {
    return TempoMap({{0.0, 120.0, 0.0f}, {2.0, 120.0, 0.0f}, {2.0, 60.0, 0.0f}}, {{0.0, 4, 4}});
}

/// One event, named by the arrival it was played on.
struct Played {
    std::int64_t arrival = 0;
    juce::MidiMessage message;
    LiveMidiSourceId source = 0;
};

Played noteOn(std::int64_t arrival, int note, int velocity = 100, int channel = 1,
              LiveMidiSourceId source = 0) {
    return {arrival, juce::MidiMessage::noteOn(channel, note, static_cast<juce::uint8>(velocity)),
            source};
}

Played noteOff(std::int64_t arrival, int note, int channel = 1, LiveMidiSourceId source = 0) {
    return {arrival, juce::MidiMessage::noteOff(channel, note), source};
}

Played controller(std::int64_t arrival, int number, int value, int channel = 1,
                  LiveMidiSourceId source = 0) {
    return {arrival, juce::MidiMessage::controllerEvent(channel, number, value), source};
}

Played pitchBend(std::int64_t arrival, int value, int channel = 1, LiveMidiSourceId source = 0) {
    return {arrival, juce::MidiMessage::pitchWheel(channel, value), source};
}

/// What the track's instrument was handed.
struct Heard {
    std::int64_t sample = 0;
    int status = 0;
    int data1 = 0;
    int data2 = 0;

    bool operator==(const Heard&) const = default;
};

MidiTakeRecorderSettings takeOf(int latencySamples = 0) {
    MidiTakeRecorderSettings settings;
    settings.source = kAnyLiveMidiSource;
    settings.latencySamples = latencySamples;
    return settings;
}

/**
 * @brief A transport, a scheduled MIDI input and one take, a callback at a time.
 *
 * The monitor input renders every block whether or not a take is recording.
 */
class Rig {
  public:
    explicit Rig(MidiTakeRecorderSettings settings, TempoMap tempo = flat(), bool records = true)
        : monitor_(feed_, kAnyLiveMidiSource) {
        transport_.tempo = std::move(tempo);
        feed_.prepare(0, kBlockSize);

        if (records)
            recorder_ = std::make_unique<MidiTakeRecorder>(feed_, tap_, std::move(settings));
    }

    void schedule(std::vector<Played> events) {
        schedule_ = std::move(events);
    }

    void play(double fromBeat = 0.0, double countInBeats = 0.0) {
        ++transport_.request.generation;
        transport_.request.playing = true;
        transport_.request.locate = true;
        transport_.request.positionBeat = fromBeat;
        transport_.request.countInBeats = countInBeats;
    }

    void stop() {
        ++transport_.request.generation;
        transport_.request.playing = false;
        transport_.request.locate = false;
        transport_.request.countInBeats = 0.0;
    }

    void loop(double startBeat, double endBeat) {
        transport_.loop = LoopRange{true, startBeat, endBeat};
    }

    /// Feed @p numSamples of callbacks through the take.
    void run(int numSamples) {
        for (auto left = numSamples; left > 0;) {
            const auto callback = std::min(kBlockSize, left);
            deliver(callback);
            left -= callback;
        }
    }

    /// Empty the queue after every callback, the way the record thread would.
    void drainAsItGoes() {
        drains_ = true;
    }

    MidiTakeRecorder& recorder() {
        return *recorder_;
    }

    RecordedMidiTake finish() {
        return recorder_->finish(transport_.tempo);
    }

    const std::vector<Heard>& heard() const {
        return heard_;
    }

  private:
    void deliver(int numSamples) {
        std::map<LiveMidiSourceId, juce::MidiBuffer> arriving;
        for (const auto& event : schedule_)
            if (event.arrival >= arrival_ && event.arrival < arrival_ + numSamples)
                arriving[event.source].addEvent(event.message,
                                                static_cast<int>(event.arrival - arrival_));

        std::vector<LiveMidiStream> streams;
        streams.reserve(arriving.size());
        for (const auto& [source, events] : arriving)
            streams.push_back({source, &events});
        const LiveInputBlock block{{}, streams};

        feed_.beginCallback(block, numSamples);

        for (const auto& segment : clock_.advance(transport_, kSampleRate, numSamples)) {
            feed_.beginSegment(segment.startSample, segment.block.numSamples);

            if (recorder_ != nullptr)
                recorder_->capture(segment.block, segment.countingIn, transport_.loop);

            juce::MidiBuffer monitored;
            monitor_.render(segment.block, monitored);

            for (const auto metadata : monitored) {
                const auto message = metadata.getMessage();
                heard_.push_back(Heard{arrival_ + segment.startSample + metadata.samplePosition,
                                       message.getRawData()[0], message.getRawData()[1],
                                       message.getRawDataSize() > 2 ? message.getRawData()[2] : 0});
            }
        }

        feed_.endCallback();
        arrival_ += numSamples;

        if (drains_ && recorder_ != nullptr)
            while (recorder_->stream().drain()) {
            }
    }

    TransportSnapshot transport_;
    TransportClock clock_;
    LiveInputFeed feed_;
    LiveMidiInput monitor_;

    /// Nothing here draws the pass; #2463 is where that is covered.
    magda::engine::RecordTap tap_{magda::engine::RecordMaterial::midi, {}};

    std::unique_ptr<MidiTakeRecorder> recorder_;

    std::vector<Played> schedule_;
    std::vector<Heard> heard_;

    /// Input samples delivered so far, which the schedule is numbered by.
    std::int64_t arrival_ = 0;

    bool drains_ = false;
};

/// The one slot every case below launches, and the handle it is published on.
constexpr SlotKey kSlot{1, 0};
constexpr std::uint64_t kIncarnation = 1;

/**
 * @brief A launcher over one slot, a scheduled input, and a take of its run.
 *
 * Blocks are hand-built and always kBlockSize long, so a launch quantized to a
 * beat lands where the beat does rather than on a callback boundary (#2464).
 */
class SlotRig {
  public:
    explicit SlotRig(int latencySamples = 0) {
        feed_.prepare(0, kBlockSize);

        auto table = std::make_shared<LaunchHandleTable>();
        table->entries.push_back(LaunchHandleTable::Entry{
            .key = kSlot, .handle = &handle_, .incarnation = kIncarnation});

        handles_.publish(std::move(table));
        requests_.setIncarnations({{kSlot, kIncarnation}});

        auto settings = takeOf(latencySamples);
        settings.slot =
            SlotRunTarget{.handles = &handles_, .key = kSlot, .incarnation = kIncarnation};

        recorder_ = std::make_unique<MidiTakeRecorder>(feed_, tap_, settings);
    }

    void schedule(std::vector<Played> events) {
        schedule_ = std::move(events);
    }

    /// Start the slot on monotonic beat @p beat.
    void launch(double beat) {
        LaunchRequestQueue::Gesture gesture(requests_);
        gesture.play(kSlot, beat);
    }

    /// Stop it on monotonic beat @p beat, or nothing for the next sample.
    void stopSlot(std::optional<double> beat = {}) {
        LaunchRequestQueue::Gesture gesture(requests_);
        gesture.stop(kSlot, beat);
    }

    /// Callbacks until the input has delivered @p sample samples.
    void runTo(std::int64_t sample) {
        while (arrival_ < sample)
            deliver(true);
    }

    /// @p blocks callbacks the transport does not roll: the input keeps
    /// arriving and the timeline stands still.
    void runStopped(int blocks) {
        for (auto at = 0; at < blocks; ++at)
            deliver(false);
    }

    /// @p samples of count-in: the timeline holds, the monotonic count and the input go on.
    void countIn(std::int64_t samples) {
        for (auto at = std::int64_t{0}; at < samples; at += kBlockSize)
            deliver(false, true);
    }

    MidiTakeRecorder& recorder() {
        return *recorder_;
    }

    RecordedMidiTake finish() {
        return recorder_->finish(tempo_);
    }

  private:
    BlockInfo blockAt(std::int64_t startSample) const {
        const auto endSample = startSample + kBlockSize;

        BlockInfo block;
        block.numSamples = kBlockSize;
        block.sampleRate = kSampleRate;
        block.playing = true;
        block.continuous = startSample != 0;
        block.tempo = &tempo_;
        block.seconds = {static_cast<double>(startSample) / kSampleRate,
                         static_cast<double>(endSample) / kSampleRate};
        block.beats = {static_cast<double>(startSample) / kBeatSamples,
                       static_cast<double>(endSample) / kBeatSamples};
        setMonotonic(block, startSample + counted_);
        return block;
    }

    /// The same block the transport would pass with nothing rolling: every
    /// range empty at the cursor, so no face of it advances.
    BlockInfo stoppedAt(std::int64_t startSample) const {
        auto block = blockAt(startSample);
        block.playing = false;
        block.beats.end = block.beats.start;
        block.monotonicBeats.end = block.monotonicBeats.start;
        block.seconds.end = block.seconds.start;
        block.monotonicSeconds.end = block.monotonicSeconds.start;
        block.monotonicSamples.end = block.monotonicSamples.start;
        return block;
    }

    static void setMonotonic(BlockInfo& block, std::int64_t startSample) {
        const auto endSample = startSample + kBlockSize;
        block.monotonicSamples = {SamplePosition{startSample}, SamplePosition{endSample}};
        block.monotonicSeconds = {static_cast<double>(startSample) / kSampleRate,
                                  static_cast<double>(endSample) / kSampleRate};
        block.monotonicBeats = {static_cast<double>(startSample) / kBeatSamples,
                                static_cast<double>(endSample) / kBeatSamples};
    }

    void deliver(bool playing, bool counting = false) {
        juce::MidiBuffer arriving;
        for (const auto& event : schedule_)
            if (event.arrival >= arrival_ && event.arrival < arrival_ + kBlockSize)
                arriving.addEvent(event.message, static_cast<int>(event.arrival - arrival_));

        const std::array streams{LiveMidiStream{0, &arriving}};
        const LiveInputBlock input{{}, streams};

        feed_.beginCallback(input, kBlockSize);
        feed_.beginSegment(0, kBlockSize);

        // The order the audio thread runs them in: every handle is advanced
        // over the block before anything reads what its run did.
        auto block = playing ? blockAt(position_) : stoppedAt(position_);
        if (counting) {
            setMonotonic(block, position_ + counted_);
            counted_ += kBlockSize;
        }
        advanceLaunchHandles(handles_, requests_, block);
        recorder_->capture(block, counting, {});

        feed_.endCallback();
        arrival_ += kBlockSize;

        // Only a rolling block moves the timeline the blocks are cut from.
        if (playing)
            position_ += kBlockSize;
    }

    TempoMap tempo_ = flat();

    LiveInputFeed feed_;
    LaunchHandle handle_;
    LaunchHandleFeed handles_;
    LaunchRequestQueue requests_;

    magda::engine::RecordTap tap_{magda::engine::RecordMaterial::midi, {}};
    std::unique_ptr<MidiTakeRecorder> recorder_;

    std::vector<Played> schedule_;

    /// Input samples delivered so far, which the schedule is numbered by.
    std::int64_t arrival_ = 0;

    /// Where the transport has rolled to, which a stopped block leaves alone.
    std::int64_t position_ = 0;

    /// Monotonic samples the count-in has passed without moving the timeline.
    std::int64_t counted_ = 0;
};

}  // namespace

TEST_CASE("A note lands on the beat it was played on", "[engine][io][record][midi][2462]") {
    Rig rig(takeOf());
    rig.schedule({noteOn(kBeatSamples, 60), noteOff(kBeatSamples * 3 / 2, 60)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE_FALSE(take.empty());
    CHECK(take.eventsLost == 0);
    CHECK(take.messagesDropped == 0);

    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].noteNumber == 60);
    CHECK(take.active.notes[0].velocity == 100);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(1.0));
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(0.5));

    // A single pass is an ordinary clip, with no take list.
    CHECK(take.clip.takes.empty());
    CHECK(take.startBeat == 0.0);
    CHECK(take.lengthBeats == Catch::Approx(2.0));
}

TEST_CASE("An explicit empty MIDI source list records no input",
          "[engine][io][record][midi][2553]") {
    auto settings = takeOf();
    settings.sources = std::vector<LiveMidiSourceId>{};

    Rig rig(std::move(settings));
    rig.schedule({noteOn(kBeatSamples, 60, 100, 1, 10), noteOff(kBeatSamples + 500, 60, 1, 10),
                  controller(kBeatSamples + 600, 74, 96, 1, 20),
                  pitchBend(kBeatSamples + 700, 10000, 1, 20)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE_FALSE(take.empty());
    CHECK(take.active.notes.empty());
    CHECK(take.active.cc.empty());
    CHECK(take.active.pitchBend.empty());
}

TEST_CASE("A MIDI take merges each selected input exactly once",
          "[engine][io][record][midi][2553]") {
    auto settings = takeOf();
    settings.sources = std::vector<LiveMidiSourceId>{20, 10, 20, 10};

    Rig rig(std::move(settings));
    rig.schedule({noteOn(kBeatSamples, 60, 100, 1, 10), noteOff(kBeatSamples + 500, 60, 1, 10),
                  noteOn(kBeatSamples + 1000, 64, 90, 1, 20),
                  noteOff(kBeatSamples + 1500, 64, 1, 20),
                  controller(kBeatSamples + 2000, 74, 96, 1, 10),
                  pitchBend(kBeatSamples + 2500, 10000, 1, 20)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 2);
    CHECK(take.active.notes[0].noteNumber == 60);
    CHECK(take.active.notes[1].noteNumber == 64);
    REQUIRE(take.active.cc.size() == 1);
    CHECK(take.active.cc[0].controller == 74);
    REQUIRE(take.active.pitchBend.size() == 1);
    CHECK(take.active.pitchBend[0].value == 10000);
}

TEST_CASE("A MIDI take excludes unselected and audition sources",
          "[engine][io][record][midi][2553]") {
    constexpr LiveMidiSourceId kSelected = 10;
    constexpr LiveMidiSourceId kUnrelated = 30;
    constexpr LiveMidiSourceId kAudition = 99;

    auto settings = takeOf();
    settings.sources = std::vector<LiveMidiSourceId>{kSelected};

    Rig rig(std::move(settings));
    rig.schedule({noteOn(kBeatSamples, 60, 100, 1, kSelected),
                  noteOff(kBeatSamples + 500, 60, 1, kSelected),
                  noteOn(kBeatSamples, 64, 100, 1, kUnrelated),
                  noteOff(kBeatSamples + 500, 64, 1, kUnrelated),
                  noteOn(kBeatSamples, 67, 100, 1, kAudition),
                  noteOff(kBeatSamples + 500, 67, 1, kAudition)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes.front().noteNumber == 60);
}

TEST_CASE("The legacy scalar MIDI source still defaults to every input",
          "[engine][io][record][midi][2553]") {
    auto settings = takeOf();
    REQUIRE_FALSE(settings.sources.has_value());
    REQUIRE(settings.source == kAnyLiveMidiSource);

    Rig rig(std::move(settings));
    rig.schedule({noteOn(kBeatSamples, 60, 100, 1, 10), noteOff(kBeatSamples + 500, 60, 1, 10),
                  noteOn(kBeatSamples + 1000, 64, 100, 1, 20),
                  noteOff(kBeatSamples + 1500, 64, 1, 20)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 2);
    CHECK(take.active.notes[0].noteNumber == 60);
    CHECK(take.active.notes[1].noteNumber == 64);
}

TEST_CASE("A note recorded across a tempo change lands where it was played",
          "[engine][io][record][midi][2462]") {
    // Beat 3 is two beats at 120 and one at 60: one second, then one more.
    constexpr int kBeatThree = 16000;

    Rig rig(takeOf(), halvedAtBeatTwo());
    rig.schedule({noteOn(kBeatThree, 64), noteOff(kBeatThree + 8000, 64)});
    rig.play();
    rig.run(kBeatThree + 8000);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(3.0));

    // A beat is 8000 samples on this side of the change, so the note is one.
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(1.0));
}

TEST_CASE("A note still held when the take ends lasts until it does",
          "[engine][io][record][midi][2462]") {
    Rig rig(takeOf());
    rig.schedule({noteOn(kBeatSamples, 62)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(1.0));
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(1.0));
}

TEST_CASE("A note held across a loop wrap belongs to one pass, once",
          "[engine][io][record][midi][2462]") {
    constexpr int kLoopSamples = kBeatSamples * 4;

    Rig rig(takeOf());
    rig.loop(0.0, 4.0);
    // Down three quarters of a beat before the wrap, up a quarter beat after it.
    rig.schedule({noteOn(kLoopSamples - 3000, 67), noteOff(kLoopSamples + 1000, 67)});
    rig.play();
    rig.run(kLoopSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.clip.takes.size() == 2);

    REQUIRE(take.clip.takes[0].notes.size() == 1);
    CHECK(take.clip.takes[0].notes[0].startBeat == Catch::Approx(3.25));

    // Cut off at the pass end rather than running past it.
    CHECK(take.clip.takes[0].notes[0].lengthBeats == Catch::Approx(0.75));

    // The note off has no note on in this pass, and starts nothing.
    CHECK(take.clip.takes[1].notes.empty());
}

TEST_CASE("Each loop pass is a take, and the clip is loop-aligned",
          "[engine][io][record][midi][2462]") {
    constexpr int kLoopSamples = kBeatSamples * 4;

    Rig rig(takeOf());
    rig.loop(0.0, 4.0);
    rig.schedule({
        noteOn(kBeatSamples, 60),
        noteOff(kBeatSamples + 500, 60),
        noteOn(kLoopSamples + kBeatSamples, 62),
        noteOff(kLoopSamples + kBeatSamples + 500, 62),
        noteOn((kLoopSamples * 2) + kBeatSamples, 64),
        noteOff((kLoopSamples * 2) + kBeatSamples + 500, 64),
    });
    rig.play();
    rig.run(kLoopSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.clip.takes.size() == 3);

    // Every pass positions its notes against its own start: take 0 at beat 0.
    for (const auto& pass : take.clip.takes) {
        REQUIRE(pass.notes.size() == 1);
        CHECK(pass.notes[0].startBeat == Catch::Approx(1.0));
    }

    CHECK(take.clip.takes[0].notes[0].noteNumber == 60);
    CHECK(take.clip.takes[1].notes[0].noteNumber == 62);
    CHECK(take.clip.takes[2].notes[0].noteNumber == 64);

    CHECK(take.startBeat == Catch::Approx(0.0));
    CHECK(take.lengthBeats == Catch::Approx(4.0));
    CHECK(take.passesLost == 0);
}

TEST_CASE("The active take is the last full pass", "[engine][io][record][midi][2462]") {
    constexpr int kLoopSamples = kBeatSamples * 4;

    SECTION("three full passes play the third") {
        Rig rig(takeOf());
        rig.loop(0.0, 4.0);
        rig.schedule({noteOn(100, 60), noteOff(200, 60)});
        rig.play();
        rig.run(kLoopSamples * 3);

        const auto take = rig.finish();
        REQUIRE(take.clip.takes.size() == 3);
        CHECK(take.clip.currentTakeIndex == 2);
    }

    SECTION("a final pass cut short falls back to the one before it") {
        Rig rig(takeOf());
        rig.loop(0.0, 4.0);
        rig.schedule({noteOn(100, 60), noteOff(200, 60)});
        rig.play();
        rig.run((kLoopSamples * 2) + (kLoopSamples / 4));

        const auto take = rig.finish();
        REQUIRE(take.clip.takes.size() == 3);
        CHECK(take.clip.currentTakeIndex == 1);

        // The short pass is still a take, just not the one that plays.
        CHECK(take.active.notes.size() == take.clip.takes[1].notes.size());
    }
}

TEST_CASE("A first pass that did not start on the loop is a lead-in, not a take",
          "[engine][io][record][midi][2462]") {
    constexpr int kLoopSamples = kBeatSamples * 4;

    Rig rig(takeOf());
    rig.loop(0.0, 4.0);
    rig.schedule({
        noteOn(500, 60),
        noteOff(1000, 60),
        noteOn(kBeatSamples * 3, 62),
        noteOff((kBeatSamples * 3) + 500, 62),
    });
    // Two beats in, so the first stretch cannot share the clip start.
    rig.play(2.0);
    rig.run(kLoopSamples * 2);

    const auto take = rig.finish();

    // Three stretches recorded, the lead-in dropped.
    REQUIRE(take.clip.takes.size() == 2);
    CHECK(take.startBeat == Catch::Approx(0.0));
    CHECK(take.lengthBeats == Catch::Approx(4.0));

    // The lead-in's own note is gone with it; what is left starts at the loop.
    for (const auto& pass : take.clip.takes)
        for (const auto& note : pass.notes)
            CHECK(note.noteNumber != 60);
}

TEST_CASE("A take starts where the count-in ends", "[engine][io][record][midi][2462]") {
    Rig rig(takeOf());
    rig.schedule({noteOn(kBeatSamples, 60), noteOff(kBeatSamples + 500, 60),
                  noteOn(kBeatSamples * 3, 64), noteOff((kBeatSamples * 3) + 500, 64)});
    rig.play(0.0, 2.0);
    rig.run(kBeatSamples * 4);

    const auto take = rig.finish();

    // A count-in is time before the play position, so it is not in the take.
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].noteNumber == 64);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(1.0));
    CHECK(take.startBeat == Catch::Approx(0.0));
}

TEST_CASE("A downbeat played just ahead of the take is on its first beat",
          "[engine][io][record][midi][2949]") {
    SECTION("from the end of the count-in") {
        Rig rig(takeOf());
        rig.schedule({noteOn((kBeatSamples * 4) - 200, 60), noteOff((kBeatSamples * 4) + 1800, 60),
                      noteOn(kBeatSamples * 5, 64), noteOff((kBeatSamples * 5) + 500, 64)});
        rig.play(64.0, 4.0);
        rig.run(kBeatSamples * 7);

        const auto take = rig.finish();
        CHECK(take.startBeat == Catch::Approx(64.0));
        REQUIRE(take.active.notes.size() == 2);
        CHECK(take.active.notes[0].noteNumber == 60);
        CHECK(take.active.notes[0].startBeat == Catch::Approx(0.0));
        CHECK(take.active.notes[0].lengthBeats == Catch::Approx(0.45));
        CHECK(take.active.notes[1].startBeat == Catch::Approx(1.0));
    }

    SECTION("stamped there by the latency") {
        Rig rig(takeOf(800));
        rig.schedule({noteOn(400, 60), noteOff(2000, 60)});
        rig.play();
        rig.run(kBeatSamples * 2);

        const auto take = rig.finish();
        REQUIRE(take.active.notes.size() == 1);
        CHECK(take.active.notes[0].startBeat == Catch::Approx(0.0));
    }

    SECTION("but a pickup earlier in the count-in is not") {
        Rig rig(takeOf());
        rig.schedule({noteOn((kBeatSamples * 4) - 2000, 60), noteOff((kBeatSamples * 4) - 1000, 60),
                      noteOn((kBeatSamples * 4) - 1500, 62),
                      noteOff((kBeatSamples * 4) + 400, 62)});
        rig.play(0.0, 4.0);
        rig.run(kBeatSamples * 6);

        const auto take = rig.finish();
        CHECK(take.active.notes.empty());
    }
}

TEST_CASE("An event is placed where it was played, not where it arrived",
          "[engine][io][record][midi][2462]") {
    SECTION("a positive latency moves it earlier and drops what precedes the take") {
        Rig rig(takeOf(1600));
        rig.schedule({noteOn(400, 60), noteOff(600, 60), noteOn(kBeatSamples + 1600, 64),
                      noteOff(kBeatSamples + 2100, 64)});
        rig.play();
        rig.run(kBeatSamples * 2);

        const auto take = rig.finish();
        REQUIRE(take.active.notes.size() == 1);
        CHECK(take.active.notes[0].noteNumber == 64);
        CHECK(take.active.notes[0].startBeat == Catch::Approx(1.0));
    }

    SECTION("a negative adjustment moves it later") {
        Rig rig(takeOf(-800));
        rig.schedule({noteOn(kBeatSamples, 64), noteOff(kBeatSamples + 500, 64)});
        rig.play();
        rig.run(kBeatSamples * 2);

        const auto take = rig.finish();
        REQUIRE(take.active.notes.size() == 1);
        CHECK(take.active.notes[0].startBeat == Catch::Approx(1.2));
    }
}

TEST_CASE("A corrected MIDI take captures its tail without shortening the timeline",
          "[engine][io][record][midi][2751]") {
    constexpr int kAdjustment = 800;
    constexpr int kTimeline = kBeatSamples * 2;

    Rig rig(takeOf(kAdjustment));
    rig.schedule({noteOn(kTimeline + 400, 64), noteOff(kTimeline + 600, 64)});
    rig.play();
    rig.run(kTimeline);
    REQUIRE(rig.recorder().requestPostRoll());
    rig.run(kAdjustment);

    CHECK(rig.recorder().readyToClose());
    const auto take = rig.finish();
    CHECK(take.lengthBeats == Catch::Approx(2.0));
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(1.9));
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(0.05));
}

TEST_CASE("A negative adjustment moves an event across a pass boundary, not the boundary",
          "[engine][io][record][midi][2462]") {
    constexpr int kLoopSamples = kBeatSamples * 4;

    Rig rig(takeOf(-800));
    rig.loop(0.0, 4.0);
    // Arrives 400 before the wrap, which is 400 after it once corrected.
    rig.schedule({noteOn(kLoopSamples - 400, 67), noteOff(kLoopSamples - 200, 67)});
    rig.play();
    rig.run(kLoopSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.clip.takes.size() == 2);
    CHECK(take.clip.takes[0].notes.empty());
    REQUIRE(take.clip.takes[1].notes.size() == 1);
    CHECK(take.clip.takes[1].notes[0].startBeat == Catch::Approx(400.0 / kBeatSamples));

    // Both passes are the loop, rather than the first running long by it.
    CHECK(take.lengthBeats == Catch::Approx(4.0));
}

TEST_CASE("CC and pitch bend survive with their positions", "[engine][io][record][midi][2462]") {
    Rig rig(takeOf());
    rig.schedule({controller(kBeatSamples, 74, 96), pitchBend(kBeatSamples * 3 / 2, 10000)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();

    REQUIRE(take.active.cc.size() == 1);
    CHECK(take.active.cc[0].controller == 74);
    CHECK(take.active.cc[0].value == 96);
    CHECK(take.active.cc[0].beatPosition == Catch::Approx(1.0));
    CHECK(take.active.cc[0].curveType == MidiCurveType::Step);

    REQUIRE(take.active.pitchBend.size() == 1);
    CHECK(take.active.pitchBend[0].value == 10000);
    CHECK(take.active.pitchBend[0].beatPosition == Catch::Approx(1.5));
}

namespace {

/// A member channel's wheel at @p semitones, the way an MPE controller sends it.
Played glideTo(std::int64_t arrival, double semitones, int channel) {
    return pitchBend(arrival, magda::mpe::wheelForSemitones(semitones), channel);
}

}  // namespace

TEST_CASE("An MPE take keeps each member channel's bend on the note played there",
          "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        noteOn(kBeatSamples, 60, 100, 2),
        noteOn(kBeatSamples, 64, 100, 3),
        glideTo(kBeatSamples + 1000, 2.0, 2),
        glideTo(kBeatSamples + 2000, -1.0, 3),
        noteOff(kBeatSamples * 2, 60, 2),
        noteOff(kBeatSamples * 2, 64, 3),
    });
    rig.play();
    rig.run(kBeatSamples * 3);

    const auto take = rig.finish();
    CHECK(take.active.pitchBend.empty());

    REQUIRE(take.active.notes.size() == 2);
    const auto& low =
        take.active.notes[0].noteNumber == 60 ? take.active.notes[0] : take.active.notes[1];
    const auto& high =
        take.active.notes[0].noteNumber == 60 ? take.active.notes[1] : take.active.notes[0];

    REQUIRE(low.pitchExpression.size() == 1);
    CHECK(low.pitchExpression[0].beat == Catch::Approx(0.25));
    CHECK(low.pitchExpression[0].semitones == Catch::Approx(2.0).margin(0.01));

    REQUIRE(high.pitchExpression.size() == 1);
    CHECK(high.pitchExpression[0].beat == Catch::Approx(0.5));
    CHECK(high.pitchExpression[0].semitones == Catch::Approx(-1.0).margin(0.01));
}

TEST_CASE("A bend sent ahead of an MPE note is where the note starts",
          "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        glideTo(kBeatSamples - 10, 3.0, 2),
        noteOn(kBeatSamples, 60, 100, 2),
        noteOff(kBeatSamples * 2, 60, 2),
        noteOn(kBeatSamples * 2, 62, 100, 3),
        noteOff(kBeatSamples * 3, 62, 3),
    });
    rig.play();
    rig.run(kBeatSamples * 4);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 2);
    REQUIRE(take.active.notes[0].pitchExpression.size() == 1);
    CHECK(take.active.notes[0].pitchExpression[0].beat == 0.0);
    CHECK(take.active.notes[0].pitchExpression[0].semitones == Catch::Approx(3.0).margin(0.01));

    // A channel that never left rest leaves its note plain.
    CHECK(take.active.notes[1].pitchExpression.empty());
}

Played pressure(std::int64_t arrival, int value, int channel) {
    return {arrival, juce::MidiMessage::channelPressureChange(channel, value)};
}

TEST_CASE("An MPE take keeps each member channel's timbre and pressure on the note played there",
          "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        noteOn(kBeatSamples, 60, 100, 2),
        noteOn(kBeatSamples, 64, 100, 3),
        controller(kBeatSamples + 1000, 74, 100, 2),
        controller(kBeatSamples + 1000, 1, 90, 2),
        pressure(kBeatSamples + 2000, 90, 3),
        noteOff(kBeatSamples * 2, 60, 2),
        noteOff(kBeatSamples * 2, 64, 3),
    });
    rig.play();
    rig.run(kBeatSamples * 3);

    const auto take = rig.finish();
    CHECK(take.active.channelPressure.empty());

    // Only timbre is an MPE dimension: any other controller stays on the clip.
    REQUIRE(take.active.cc.size() == 1);
    CHECK(take.active.cc[0].controller == 1);

    REQUIRE(take.active.notes.size() == 2);
    const auto& low =
        take.active.notes[0].noteNumber == 60 ? take.active.notes[0] : take.active.notes[1];
    const auto& high =
        take.active.notes[0].noteNumber == 60 ? take.active.notes[1] : take.active.notes[0];

    REQUIRE(low.timbreExpression.size() == 1);
    CHECK(low.timbreExpression[0].beat == Catch::Approx(0.25));
    CHECK(low.timbreExpression[0].value == Catch::Approx(100.0 / 127.0));
    CHECK(low.pressureExpression.empty());

    REQUIRE(high.pressureExpression.size() == 1);
    CHECK(high.pressureExpression[0].beat == Catch::Approx(0.5));
    CHECK(high.pressureExpression[0].value == Catch::Approx(90.0 / 127.0));
    CHECK(high.timbreExpression.empty());
}

TEST_CASE("Timbre sent ahead of an MPE note is where the note starts",
          "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        controller(kBeatSamples - 10, 74, 30, 2),
        noteOn(kBeatSamples, 60, 100, 2),
        noteOn(kBeatSamples, 64, 100, 3),
        noteOff(kBeatSamples * 2, 60, 2),
        noteOff(kBeatSamples * 2, 64, 3),
    });
    rig.play();
    rig.run(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 2);
    const auto& low =
        take.active.notes[0].noteNumber == 60 ? take.active.notes[0] : take.active.notes[1];
    REQUIRE(low.timbreExpression.size() == 1);
    CHECK(low.timbreExpression[0].beat == 0.0);
    CHECK(low.timbreExpression[0].value == Catch::Approx(30.0 / 127.0));
}

TEST_CASE("Timbre and pressure that stay at rest are no expression",
          "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        noteOn(kBeatSamples, 60, 100, 2),
        noteOn(kBeatSamples, 64, 100, 3),
        controller(kBeatSamples + 1000, 74, 64, 2),
        pressure(kBeatSamples + 1000, 0, 3),
        noteOff(kBeatSamples * 2, 60, 2),
        noteOff(kBeatSamples * 2, 64, 3),
    });
    rig.play();
    rig.run(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 2);
    for (const auto& played : take.active.notes) {
        CHECK(played.timbreExpression.empty());
        CHECK(played.pressureExpression.empty());
    }
}

TEST_CASE("A bend that never leaves rest is no glide", "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        noteOn(kBeatSamples, 60, 100, 2),
        noteOn(kBeatSamples, 64, 100, 3),
        pitchBend(kBeatSamples + 1000, magda::mpe::kPitchWheelRest, 2),
        noteOff(kBeatSamples * 2, 60, 2),
        noteOff(kBeatSamples * 2, 64, 3),
    });
    rig.play();
    rig.run(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 2);
    CHECK(take.active.notes[0].pitchExpression.empty());
    CHECK(take.active.notes[1].pitchExpression.empty());
}

TEST_CASE("An MPE take's master channel bend stays on the clip",
          "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        noteOn(kBeatSamples, 60, 100, 2),
        noteOn(kBeatSamples, 64, 100, 3),
        pitchBend(kBeatSamples + 1000, 10000, 1),
        noteOff(kBeatSamples * 2, 60, 2),
        noteOff(kBeatSamples * 2, 64, 3),
    });
    rig.play();
    rig.run(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.active.pitchBend.size() == 1);
    CHECK(take.active.pitchBend[0].value == 10000);
    CHECK(take.active.notes[0].pitchExpression.empty());
    CHECK(take.active.notes[1].pitchExpression.empty());
}

TEST_CASE("A keyboard on one channel other than the first keeps its bend on the clip",
          "[engine][io][record][midi][1571]") {
    Rig rig(takeOf());
    rig.schedule({
        noteOn(kBeatSamples, 60, 100, 5),
        noteOn(kBeatSamples, 64, 100, 5),
        pitchBend(kBeatSamples + 1000, 10000, 5),
        noteOff(kBeatSamples * 2, 60, 5),
        noteOff(kBeatSamples * 2, 64, 5),
    });
    rig.play();
    rig.run(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.active.pitchBend.size() == 1);
    CHECK(take.active.pitchBend[0].value == 10000);
    REQUIRE(take.active.notes.size() == 2);
    CHECK(take.active.notes[0].pitchExpression.empty());
    CHECK(take.active.notes[1].pitchExpression.empty());
}

TEST_CASE("Pressure and program changes are recorded", "[engine][io][record][midi][2462][3412]") {
    Rig rig(takeOf());
    rig.schedule({
        {kBeatSamples, juce::MidiMessage::programChange(1, 7)},
        {kBeatSamples + 100, juce::MidiMessage::channelPressureChange(1, 64)},
        {kBeatSamples + 200, juce::MidiMessage::aftertouchChange(1, 60, 64)},
        noteOn(kBeatSamples + 300, 60),
        noteOff(kBeatSamples + 400, 60),
    });
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    CHECK(take.messagesDropped == 0);

    REQUIRE(take.active.programChanges.size() == 1);
    CHECK(take.active.programChanges[0].program == 7);
    CHECK(take.active.programChanges[0].bankMsb == -1);
    CHECK(take.active.programChanges[0].beatPosition == Catch::Approx(1.0));
    REQUIRE(take.active.channelPressure.size() == 1);
    CHECK(take.active.channelPressure[0].value == 64);
    CHECK(take.active.channelPressure[0].beatPosition == Catch::Approx(1.025));
    REQUIRE(take.active.polyAftertouch.size() == 1);
    CHECK(take.active.polyAftertouch[0].noteNumber == 60);
    CHECK(take.active.polyAftertouch[0].value == 64);
    CHECK(take.active.polyAftertouch[0].beatPosition == Catch::Approx(1.05));

    // What the model does hold is untouched by what it does not.
    CHECK(take.active.notes.size() == 1);
    CHECK(take.eventsLost == 0);
}

TEST_CASE("A bank select before a program change is recorded as its bank",
          "[engine][io][record][midi][3412]") {
    Rig rig(takeOf());
    rig.schedule({
        {kBeatSamples, juce::MidiMessage::controllerEvent(1, 7, 100)},
        {kBeatSamples + 10, juce::MidiMessage::controllerEvent(1, 0, 2)},
        {kBeatSamples + 20, juce::MidiMessage::controllerEvent(1, 32, 5)},
        {kBeatSamples + 30, juce::MidiMessage::programChange(1, 40)},
    });
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.active.programChanges.size() == 1);
    CHECK(take.active.programChanges[0].program == 40);
    CHECK(take.active.programChanges[0].bankMsb == 2);
    CHECK(take.active.programChanges[0].bankLsb == 5);
    REQUIRE(take.active.cc.size() == 1);
    CHECK(take.active.cc[0].controller == 7);
}

TEST_CASE("A note off at zero velocity ends the note", "[engine][io][record][midi][2462]") {
    Rig rig(takeOf());
    rig.schedule({noteOn(kBeatSamples, 60), noteOn(kBeatSamples + 2000, 60, 0)});
    rig.play();
    rig.run(kBeatSamples * 2);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(0.5));
}

TEST_CASE("What a take holds does not depend on when the queue was drained",
          "[engine][io][record][midi][2462]") {
    constexpr int kLoopSamples = kBeatSamples * 4;

    const auto record = [](bool drains) {
        Rig rig(takeOf());
        rig.loop(0.0, 4.0);
        if (drains)
            rig.drainAsItGoes();

        rig.schedule({noteOn(kBeatSamples, 60), noteOff(kBeatSamples + 500, 60),
                      noteOn(kLoopSamples + (kBeatSamples * 2), 62),
                      noteOff(kLoopSamples + (kBeatSamples * 2) + 500, 62)});
        rig.play();
        rig.run(kLoopSamples * 2);
        return rig.finish();
    };

    const auto queued = record(false);
    const auto drained = record(true);

    REQUIRE(queued.clip.takes.size() == drained.clip.takes.size());
    for (std::size_t pass = 0; pass < queued.clip.takes.size(); ++pass)
        CHECK(queued.clip.takes[pass] == drained.clip.takes[pass]);
}

TEST_CASE("Recording does not change what the track hears", "[engine][io][record][midi][2462]") {
    const auto listen = [](bool records) {
        Rig rig(takeOf(), flat(), records);
        rig.schedule({noteOn(kBeatSamples, 60), noteOff(kBeatSamples + 500, 60),
                      controller(kBeatSamples + 700, 74, 96)});
        rig.play();
        rig.run(kBeatSamples * 2);

        if (records)
            (void)rig.finish();

        return rig.heard();
    };

    // A take reads the feed rather than consuming it.
    CHECK(listen(true) == listen(false));
    CHECK_FALSE(listen(false).empty());
}

TEST_CASE("A take that never rolled is empty", "[engine][io][record][midi][2462]") {
    Rig rig(takeOf());
    rig.schedule({noteOn(100, 60), noteOff(200, 60)});
    rig.run(kBeatSamples);

    const auto take = rig.finish();
    CHECK(take.empty());
    CHECK(take.active.notes.empty());
    CHECK(take.clip.takes.empty());
    CHECK(take.lengthBeats == 0.0);
}

TEST_CASE("A slot take begins on the beat its launch was quantized to",
          "[engine][io][record][midi][2464]") {
    // Beat 1 is 32 samples into the block that holds it, so a take starting on
    // the block boundary is a different answer from one starting on the beat.
    SlotRig rig;
    rig.schedule({noteOn(kBeatSamples + 1000, 60), noteOff(kBeatSamples + 1500, 60)});
    rig.launch(1.0);
    rig.runTo(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE_FALSE(take.empty());
    CHECK(take.startBeat == Catch::Approx(1.0));

    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].noteNumber == 60);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(0.25));
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(0.125));
}

TEST_CASE("A note played before the launch instant is not in the slot take",
          "[engine][io][record][midi][2464]") {
    // Both in the block the launch cuts, on the side of it the run had not
    // started on.
    SlotRig rig;
    rig.schedule({noteOn(kBeatSamples - 20, 60), noteOff(kBeatSamples - 10, 60),
                  noteOn(kBeatSamples + 1000, 62), noteOff(kBeatSamples + 1500, 62)});
    rig.launch(1.0);
    rig.runTo(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].noteNumber == 62);
}

TEST_CASE("A run that ends inside a block ends the take there",
          "[engine][io][record][midi][2464]") {
    // Beat 2.5 is 16 samples into its block: one note each side of it.
    SlotRig rig;
    rig.schedule({noteOn(9990, 60), noteOff(9995, 60), noteOn(10010, 64), noteOff(10020, 64)});
    rig.launch(1.0);
    rig.runTo(kBeatSamples * 2);
    rig.stopSlot(2.5);
    rig.runTo(kBeatSamples * 3);

    CHECK_FALSE(rig.recorder().rolling());

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].noteNumber == 60);

    // Beat 1 to beat 2.5, rather than to the end of the block the run ended in.
    CHECK(take.startBeat == Catch::Approx(1.0));
    CHECK(take.lengthBeats == Catch::Approx(1.5));
}

TEST_CASE("A note still down when the run ends is closed where it ended",
          "[engine][io][record][midi][2464]") {
    SlotRig rig;
    rig.schedule({noteOn(kBeatSamples * 2, 62)});
    rig.launch(1.0);
    rig.runTo(kBeatSamples * 2);
    rig.stopSlot(2.5);
    rig.runTo(kBeatSamples * 3);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(1.0));
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(0.5));
}

TEST_CASE("A slot stop asked for while the transport is stopped ends the take",
          "[engine][io][record][midi][2464]") {
    // The block that applies the stop is the only one that reports it, and a
    // stopped transport is where that block is. A take that skipped stopped
    // blocks would keep rolling and record again on the resume.
    SlotRig rig;
    rig.schedule({noteOn(kBeatSamples + 1000, 60), noteOff(kBeatSamples + 1500, 60),
                  noteOn(kBeatSamples * 3, 64), noteOff((kBeatSamples * 3) + 500, 64)});
    rig.launch(1.0);
    rig.runTo(kBeatSamples * 2);

    rig.stopSlot();
    rig.runStopped(4);

    CHECK_FALSE(rig.recorder().rolling());

    rig.runTo(kBeatSamples * 4);

    // The note played after the resume belongs to no run of this slot.
    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].noteNumber == 60);
    CHECK(take.startBeat == Catch::Approx(1.0));
    CHECK(take.lengthBeats == Catch::Approx(1.0));
}

TEST_CASE("A downbeat played just ahead of a slot take opening off a count-in is on its first beat",
          "[engine][io][record][midi][2965]") {
    constexpr int kCountIn = kBeatSamples * 4;

    SlotRig rig;
    rig.schedule({noteOn(kCountIn - 200, 60), noteOff(kCountIn + 1800, 60),
                  noteOn(kCountIn + kBeatSamples, 64), noteOff(kCountIn + kBeatSamples + 500, 64)});
    rig.launch(4.0);
    rig.countIn(kCountIn);
    rig.runTo(kCountIn + (kBeatSamples * 3));

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 2);
    CHECK(take.active.notes[0].noteNumber == 60);
    CHECK(take.active.notes[0].startBeat == Catch::Approx(0.0));
    CHECK(take.active.notes[0].lengthBeats == Catch::Approx(0.45));
    CHECK(take.active.notes[1].startBeat == Catch::Approx(1.0));
}

TEST_CASE("A pickup earlier in a slot's count-in is not in its take",
          "[engine][io][record][midi][2965]") {
    constexpr int kCountIn = kBeatSamples * 4;

    SlotRig rig;
    rig.schedule({noteOn(kCountIn - 2000, 60), noteOff(kCountIn - 1000, 60)});
    rig.launch(4.0);
    rig.countIn(kCountIn);
    rig.runTo(kCountIn + (kBeatSamples * 2));

    CHECK(rig.finish().active.notes.empty());
}

TEST_CASE("A re-launch after the run ended does not extend the take",
          "[engine][io][record][midi][2464]") {
    // Beat 3.5, which is a second run and so a second take.
    constexpr int kRelaunch = kBeatSamples * 7 / 2;

    SlotRig rig;
    rig.schedule({noteOn(kBeatSamples + 1000, 60), noteOff(kBeatSamples + 1500, 60),
                  noteOn(kRelaunch + 1000, 64), noteOff(kRelaunch + 1500, 64)});
    rig.launch(1.0);
    rig.runTo(kBeatSamples * 2);
    rig.stopSlot(2.5);
    rig.runTo(kBeatSamples * 3);
    rig.launch(3.5);
    rig.runTo(kBeatSamples * 5);

    CHECK_FALSE(rig.recorder().rolling());

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 1);
    CHECK(take.active.notes[0].noteNumber == 60);
    CHECK(take.lengthBeats == Catch::Approx(1.5));
}

TEST_CASE("A note is recorded on the rack channel it played, also after a switch mid-take",
          "[engine][io][record][midi][channels][3938]") {
    auto channels = std::make_shared<magda::engine::LiveRackChannels>();
    for (int midi = 1; midi <= 16; ++midi)
        channels->set(midi, 1);
    channels->set(2, 7);
    auto settings = takeOf();
    settings.rackChannels = channels;

    Rig rig(std::move(settings));
    rig.schedule({noteOn(0, 60), noteOn(100, 62, 100, 2), noteOff(kBeatSamples + 100, 60),
                  noteOff(kBeatSamples + 200, 62, 2), noteOn(kBeatSamples + 300, 64),
                  noteOff(kBeatSamples + 900, 64)});
    rig.play();
    rig.run(kBeatSamples);
    channels->set(1, 3);
    rig.run(kBeatSamples);

    const auto take = rig.finish();
    REQUIRE(take.active.notes.size() == 3);
    std::map<int, int> byPitch;
    for (const auto& note : take.active.notes)
        byPitch[note.noteNumber] = note.rackChannel;
    CHECK(byPitch == std::map<int, int>{{60, 1}, {62, 7}, {64, 3}});
}
