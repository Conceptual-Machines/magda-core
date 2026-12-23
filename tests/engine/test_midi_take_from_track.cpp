// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_basics/juce_audio_basics.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "EngineSessionScaffold.hpp"
#include "exec/EngineSession.hpp"
#include "io/MidiTakeRecorder.hpp"
#include "tap/RecordTap.hpp"
#include "tap/TrackMidiTap.hpp"
#include "transport/TempoMap.hpp"
#include "transport/TransportState.hpp"

// A track whose MIDI input is another track records the MIDI that track hands it (#3797).

using namespace magda;
using namespace magda::engine;

namespace {

constexpr double kSampleRate = 8000.0;
constexpr int kBlockSize = 64;
constexpr int kNumChannels = 2;
constexpr TrackId kSource = 1;
constexpr TrackId kRecorder = 2;
constexpr TakeKey kTakeKey{kRecorder, RecordMaterial::midi};

/// A note every kNoteEvery samples of the block clock, kNoteLength long, off the block grid.
constexpr std::int64_t kNoteEvery = 200;
constexpr std::int64_t kNoteAt = 10;
constexpr std::int64_t kNoteLength = 100;

/// The source track's clips: the pitch says which note it is, so a take that drops or repeats one
/// shows it.
class ClockSource final : public EngineMidiSource {
  public:
    void render(const BlockInfo& block, juce::MidiBuffer& out) override {
        if (!block.playing)
            return;
        for (int i = 0; i < block.numSamples; ++i) {
            const auto at = block.monotonicSamples.start.sample + i;
            const auto pitch = static_cast<int>(at / kNoteEvery);
            if (at % kNoteEvery == kNoteAt)
                out.addEvent(juce::MidiMessage::noteOn(1, pitch, (juce::uint8)100), i);
            else if (at % kNoteEvery == kNoteAt + kNoteLength)
                out.addEvent(juce::MidiMessage::noteOff(1, pitch), i);
        }
    }
};

class Factory final : public RuntimeStateFactory {
  public:
    std::unique_ptr<EngineMidiSource> createClipMidiSource(TrackId trackId) override {
        return trackId == kSource ? std::make_unique<ClockSource>() : nullptr;
    }
};

struct Setup {
    int renderAhead = 0;
    int playedBefore = 0;
    bool throughMidiOut = false;
    InputMonitorMode monitor = InputMonitorMode::Off;
    bool sourceMuted = false;
    /// What an input recorded beside the track's MIDI is corrected by.
    int latency = 0;
};

/// Records @p numSamples of track 2, whose MIDI input is track 1.
RecordedMidiTake recordFromTrack(const Setup& setup, int numSamples) {
    Factory factory;
    EngineSession session(factory);
    if (setup.renderAhead > 0)
        session.setRenderAhead(setup.renderAhead, false);

    auto source = test::makeTrack(kSource);
    source.muted = setup.sourceMuted;
    if (setup.throughMidiOut)
        source.midiOutputDevice = "track:" + juce::String(kRecorder);
    auto recorder = test::makeTrack(kRecorder);
    recorder.midiInputDevice = "track:" + juce::String(kSource);
    recorder.inputMonitor = setup.monitor;
    recorder.recordArmed = true;
    const RenderContext context{kSampleRate, kBlockSize, kNumChannels};
    REQUIRE(
        test::publishProject(session, {source, recorder}, test::makeMaster(), context).published);

    auto* tap =
        setup.throughMidiOut ? session.midiOutTap(kSource) : session.midiInputTap(kRecorder);
    REQUIRE(tap != nullptr);

    TransportSnapshot transport;
    transport.tempo = engine::TempoMap({{0.0, 120.0, 0.0f}}, {{0.0, 4, 4}});
    transport.request.generation = 1;
    transport.request.playing = true;
    transport.request.locate = true;
    session.publishTransport(transport);

    juce::AudioBuffer<float> out(kNumChannels, kBlockSize);
    const auto run = [&](int samples) {
        for (int done = 0; done < samples; done += kBlockSize) {
            session.process(kBlockSize, out);
            session.renderAheadOnce();
        }
    };
    run(setup.playedBefore);

    session.startTake(kTakeKey, {}, [&](RecordTap& recordTap) {
        MidiTakeRecorderSettings settings;
        settings.trackInputs = {tap};
        settings.latencySamples = setup.latency;
        return std::make_unique<MidiTakeRecorder>(session.liveInputs(), recordTap, settings);
    });
    CHECK(tap->held());
    run(numSamples);

    if (setup.latency > 0) {
        (void)session.stopTakeAfterPostRoll(kTakeKey);
        run(setup.latency + kBlockSize);
    }
    auto closed = session.stopTake(kTakeKey);
    auto* take = dynamic_cast<MidiTakeRecorder*>(closed.take.get());
    REQUIRE(take != nullptr);
    auto recorded = take->finish(transport.tempo);
    closed.take.reset();
    CHECK_FALSE(tap->held());
    return recorded;
}

/// Every note the source played in the @p numSamples after @p from, once, where it was played.
void requireEveryNote(const RecordedMidiTake& take, std::int64_t from, std::int64_t numSamples) {
    const auto beats = [](std::int64_t samples) {
        return static_cast<double>(samples) / kSampleRate * 2.0;
    };
    std::vector<std::int64_t> starts;
    for (auto at = kNoteAt; at < from + numSamples; at += kNoteEvery)
        if (at >= from)
            starts.push_back(at);

    REQUIRE_FALSE(starts.empty());
    REQUIRE(take.active.notes.size() == starts.size());
    for (std::size_t i = 0; i < starts.size(); ++i) {
        const auto& note = take.active.notes[i];
        CHECK(note.noteNumber == static_cast<int>(starts[i] / kNoteEvery));
        CHECK(note.startBeat == Catch::Approx(beats(starts[i] - from)).margin(1.0e-6));
        if (starts[i] + kNoteLength < from + numSamples)
            CHECK(note.lengthBeats == Catch::Approx(beats(kNoteLength)).margin(1.0e-6));
    }
}

BlockInfo blockAt(std::int64_t start) {
    BlockInfo block;
    block.numSamples = kBlockSize;
    block.monotonicSamples = {{start}, {start + kBlockSize}};
    return block;
}

std::vector<juce::MidiMessage> readBlock(const TrackMidiTap& tap, std::int64_t start) {
    juce::MidiBuffer out;
    tap.read({start}, kBlockSize, out);
    std::vector<juce::MidiMessage> messages;
    for (const auto metadata : out)
        messages.push_back(metadata.getMessage().withTimeStamp(metadata.samplePosition));
    return messages;
}

}  // namespace

TEST_CASE("A track whose MIDI input is another track records that track's MIDI",
          "[engine][record][3797]") {
    SECTION("rendered at the callback, unmonitored") {
        requireEveryNote(recordFromTrack({}, 1024), 0, 1024);
    }

    SECTION("monitored") {
        requireEveryNote(recordFromTrack({.monitor = InputMonitorMode::In}, 1024), 0, 1024);
    }

    SECTION("rendered ahead of the callback") {
        requireEveryNote(recordFromTrack({.renderAhead = 3}, 1024), 0, 1024);
    }

    SECTION("started while playing, over blocks rendered before it started") {
        requireEveryNote(recordFromTrack({.renderAhead = 3, .playedBefore = 512}, 1024), 512, 1024);
    }

    SECTION("carried by the source's MIDI Out instead") {
        requireEveryNote(recordFromTrack({.renderAhead = 3, .throughMidiOut = true}, 1024), 0,
                         1024);
    }

    SECTION("beside an input that owes latency") {
        requireEveryNote(
            recordFromTrack({.renderAhead = 3, .playedBefore = 512, .latency = 150}, 1024), 512,
            1024);
    }

    SECTION("a muted source's MIDI Out hands over nothing") {
        const auto take = recordFromTrack({.throughMidiOut = true, .sourceMuted = true}, 1024);
        CHECK(take.recorded);
        CHECK(take.active.notes.empty());
    }
}

TEST_CASE("A track MIDI tap keeps a block rendered again once", "[engine][record][3797]") {
    TrackMidiTap tap;
    juce::MidiBuffer first;
    first.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 5);
    tap.write(first, 0, false, blockAt(0));

    juce::MidiBuffer discarded;
    discarded.addEvent(juce::MidiMessage::noteOn(1, 61, (juce::uint8)100), 1);
    tap.write(discarded, 0, false, blockAt(kBlockSize));
    tap.write(discarded, 0, false, blockAt(2 * kBlockSize));

    juce::MidiBuffer again;
    again.addEvent(juce::MidiMessage::noteOn(1, 62, (juce::uint8)100), 2);
    tap.write(again, 0, false, blockAt(kBlockSize));

    CHECK(readBlock(tap, 0).size() == 1);
    const auto second = readBlock(tap, kBlockSize);
    REQUIRE(second.size() == 1);
    CHECK(second[0].getNoteNumber() == 62);
    CHECK(second[0].getTimeStamp() == 2.0);
    CHECK(readBlock(tap, 2 * kBlockSize).empty());
}

TEST_CASE("A discarded block's note-off leaves the note down", "[engine][record][3797]") {
    TrackMidiTap tap;
    juce::MidiBuffer on;
    on.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0);
    tap.write(on, 0, false, blockAt(0));

    juce::MidiBuffer off;
    off.addEvent(juce::MidiMessage::noteOff(1, 60), 7);
    tap.write(off, 0, false, blockAt(kBlockSize));
    tap.write({}, 0, true, blockAt(kBlockSize));

    const auto ended = readBlock(tap, kBlockSize);
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].isNoteOff());
    CHECK(ended[0].getTimeStamp() == 0.0);
}

TEST_CASE("A track MIDI tap moves channels and ends held notes on a panic",
          "[engine][record][3797]") {
    TrackMidiTap tap;
    juce::MidiBuffer notes;
    notes.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0);
    notes.addEvent(juce::MidiMessage::noteOn(1, 64, (juce::uint8)100), 0);
    notes.addEvent(juce::MidiMessage::noteOff(1, 64), 9);
    tap.write(notes, 3, false, blockAt(0));
    for (const auto& message : readBlock(tap, 0))
        CHECK(message.getChannel() == 3);

    tap.write({}, 3, true, blockAt(kBlockSize));
    const auto ended = readBlock(tap, kBlockSize);
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].isNoteOff());
    CHECK(ended[0].getNoteNumber() == 60);
    CHECK(ended[0].getChannel() == 3);
}
