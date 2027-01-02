// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "../MidiClipTestAccess.hpp"
#include "ClipCallback.hpp"
#include "clip/ClipMidiSource.hpp"
#include "clip/ClipSnapshotCompiler.hpp"
#include "clip/MidiClipCompiler.hpp"
#include "core/ClipArticulations.hpp"
#include "core/NoteTagMessage.hpp"
#include "core/PitchExpressionCurve.hpp"
#include "core/StateSelectMessage.hpp"

/**
 * MIDI clip playback (#2039), on the audio thread.
 *
 * The spine of this file is `Recorder::hanging`. The slice is judged on one
 * property rather than on a message list: a note-off is never emitted for a note
 * the source did not start, and never withheld from one it did. So every test
 * that moves the transport asserts that property, and the ones that also care
 * about a particular message check it on top rather than instead.
 *
 * The rig rolls. A block that skipped to a distant one would be testing a
 * locate, which is a different thing and has its own tests below.
 */

using Catch::Approx;
using magda::ClipInfo;
using magda::MidiCCData;
using magda::MidiChannelPressureData;
using magda::MidiCurveType;
using magda::MidiNote;
using magda::MidiNoteExpressionPoint;
using magda::MidiPitchBendData;
using magda::MidiPitchExpressionPoint;
using magda::MidiPolyAftertouchData;
using magda::MidiProgramChangeData;
using magda::engine::BlockInfo;
using magda::engine::ClipLane;
using magda::engine::ClipMidiSource;
using magda::engine::ClipSnapshot;
using magda::engine::ClipSnapshotFeed;
using magda::engine::compileClipSnapshot;
using magda::engine::compileMidiEvents;
using magda::engine::RenderContext;
using magda::engine::TempoMap;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlockSize = 6000;  ///< a quarter of a beat at 120 bpm
constexpr double kBeatsPerBlock = 0.25;
constexpr magda::TrackId kTrack = 3;

TempoMap makeTempoMap(double bpm = 120.0) {
    return TempoMap({{0.0, bpm, 0.0f}}, {{0.0, 4, 4}});
}

ClipInfo makeMidiClip(magda::ClipId id, double startBeat, double lengthBeats) {
    ClipInfo clip;
    clip.id = id;
    clip.trackId = kTrack;
    clip.view = magda::ClipView::Arrangement;
    clip.setMidiContent();
    clip.setPlacementBeats(startBeat, lengthBeats);
    return clip;
}

MidiNote note(int number, double startBeat, double lengthBeats, int velocity = 100) {
    return MidiNote{number, velocity, startBeat, lengthBeats, 0, {}};
}

/// One message, and where it landed.
struct Captured {
    int block = 0;
    int sample = 0;
    juce::MidiMessage message;

    /// Where this landed on the timeline, in beats.
    double beat() const {
        return (block + static_cast<double>(sample) / kBlockSize) * kBeatsPerBlock;
    }
};

class Recorder {
  public:
    void add(int blockIndex, const juce::MidiBuffer& buffer) {
        for (const auto metadata : buffer)
            captured.push_back(
                Captured{blockIndex, metadata.samplePosition, metadata.getMessage()});
    }

    /**
     * @brief Notes still sounding after everything recorded, as "channel:note".
     *
     * The whole file's assertion. An unmatched note-off is reported too, with a
     * leading '-', because emitting one for a note nobody started is the other
     * half of the same invariant.
     */
    std::vector<std::string> hanging() const {
        // What a receiver actually holds, which is one bit per (channel, note)
        // rather than a count. A pitch struck twice is one sounding note and one
        // note-off silences it, which is exactly why the compile drops the first
        // of two overlapping note-offs.
        std::vector<std::string> sounding;
        std::vector<std::string> spurious;

        for (const auto& entry : captured) {
            const auto& message = entry.message;
            const auto key = std::to_string(message.getChannel()) + ":" +
                             std::to_string(message.getNoteNumber());
            const auto found = std::find(sounding.begin(), sounding.end(), key);

            if (message.isNoteOn()) {
                if (found == sounding.end())
                    sounding.push_back(key);
                continue;
            }

            if (!message.isNoteOff())
                continue;

            if (found == sounding.end())
                spurious.push_back("-" + key);
            else
                sounding.erase(found);
        }

        sounding.insert(sounding.end(), spurious.begin(), spurious.end());
        return sounding;
    }

    template <typename Predicate> std::vector<Captured> ofKind(Predicate&& predicate) const {
        std::vector<Captured> out;
        for (const auto& entry : captured)
            if (predicate(entry.message))
                out.push_back(entry);
        return out;
    }

    std::vector<Captured> noteOns() const {
        return ofKind([](const juce::MidiMessage& m) { return m.isNoteOn(); });
    }
    std::vector<Captured> noteOffs() const {
        return ofKind([](const juce::MidiMessage& m) { return m.isNoteOff(); });
    }
    std::vector<Captured> controllers() const {
        return ofKind([](const juce::MidiMessage& m) { return m.isController(); });
    }
    std::vector<Captured> pitchBends() const {
        return ofKind([](const juce::MidiMessage& m) { return m.isPitchWheel(); });
    }
    std::vector<Captured> channelPressure() const {
        return ofKind([](const juce::MidiMessage& m) { return m.isChannelPressure(); });
    }
    std::vector<Captured> polyAftertouch() const {
        return ofKind([](const juce::MidiMessage& m) { return m.isAftertouch(); });
    }
    std::vector<Captured> programChanges() const {
        return ofKind([](const juce::MidiMessage& m) { return m.isProgramChange(); });
    }

    std::vector<Captured> captured;
};

/// The transport, the snapshot and the source, wired together.
class Rig {
  public:
    Rig() : source_(kTrack, feed_) {
        source_.prepare(RenderContext{kSampleRate, kBlockSize, 2});
    }

    void publish(std::vector<ClipInfo> clips, double bpm = 120.0) {
        publishLane(ClipLane{kTrack, std::move(clips)}, bpm);
    }

    void publishLane(ClipLane lane, double bpm = 120.0) {
        snapshot_ = std::make_shared<const ClipSnapshot>(
            compileClipSnapshot({std::move(lane)}, {}, makeTempoMap(bpm)));
        feed_.publish(snapshot_);
    }

    /// Roll from block @p first to block @p last inclusive. The first block of a
    /// run is discontinuous, which is what starting the transport is.
    void roll(int first, int last, Recorder& into) {
        for (auto index = first; index <= last; ++index) {
            juce::MidiBuffer buffer;
            magda::test::renderBlock(source_, feed_, blockAt(index, index != first || rolling_),
                                     buffer);
            into.add(index, buffer);
            rolling_ = true;
        }
    }

    /// A jump: the next block is discontinuous wherever it lands.
    void locate(int blockIndex, Recorder& into) {
        juce::MidiBuffer buffer;
        magda::test::renderBlock(source_, feed_, blockAt(blockIndex, false), buffer);
        into.add(blockIndex, buffer);
        rolling_ = true;
    }

    void stop(int blockIndex, Recorder& into) {
        auto block = blockAt(blockIndex, true);
        block.playing = false;
        block.beats.end = block.beats.start;
        block.seconds.end = block.seconds.start;

        juce::MidiBuffer buffer;
        magda::test::renderBlock(source_, feed_, block, buffer);
        into.add(blockIndex, buffer);
        rolling_ = false;
    }

    static BlockInfo blockAt(int index, bool continuous) {
        BlockInfo block;
        block.numSamples = kBlockSize;
        block.sampleRate = kSampleRate;
        block.monotonicSamples = {magda::engine::SamplePosition{index * kBlockSize},
                                  magda::engine::SamplePosition{(index + 1) * kBlockSize}};
        block.playing = true;
        block.continuous = continuous;
        block.beats.start = index * kBeatsPerBlock;
        block.beats.end = (index + 1) * kBeatsPerBlock;
        block.seconds.start = block.beats.start * 0.5;
        block.seconds.end = block.beats.end * 0.5;
        return block;
    }

    ClipMidiSource& source() {
        return source_;
    }

  private:
    ClipSnapshotFeed feed_;
    std::shared_ptr<const ClipSnapshot> snapshot_;
    ClipMidiSource source_;
    bool rolling_ = false;
};

/// "Basic 8th Swing" as a time bend, which plays an off-beat late by half of
/// 0.66 over a two-per-beat grid: 0.165 beats.
magda::sdk::sequencer::TimeBend swingBend() {
    return *magda::sdk::sequencer::grooveTimeBend(std::vector<float>{0.0f, 0.66f}, 2, 4.0);
}

/// The blocks one beat spans.
int blockOf(double beat) {
    return static_cast<int>(beat / kBeatsPerBlock);
}

}  // namespace

// =============================================================================
// The compile
// =============================================================================

TEST_CASE("Notes compile to paired edges", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.0, 1.0));
    clip.midiNotes.push_back(note(64, 1.0, 2.0));

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.events.size() == 4);

    CHECK(list.events[0].isNoteOn());
    CHECK(list.events[0].data1 == 60);
    CHECK(list.events[0].endBeat == Approx(1.0));
    CHECK(list.events[1].isNoteOff());
    CHECK(list.events[1].beat == Approx(1.0));

    CHECK(list.longestNoteBeats == Approx(2.0));
    CHECK_FALSE(list.mpe);
}

TEST_CASE("A pitch struck again before it ends loses the first note-off", "[engine][clip][midi]") {
    // Emitting the off would cut the second note short; what ends such a note
    // is the pass or the span it sits in.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.0, 2.0));
    clip.midiNotes.push_back(note(60, 1.0, 1.0));

    const auto list = compileMidiEvents(clip, 0.0);

    auto ons = 0;
    auto offs = 0;
    for (const auto& event : list.events) {
        ons += event.isNoteOn() ? 1 : 0;
        offs += event.isNoteOff() ? 1 : 0;
    }

    CHECK(ons == 2);
    CHECK(offs == 1);

    // The first note has no note-off of its own, and it still sounds until the
    // second one replaces it: a locate inside that stretch has to hear it.
    CHECK(list.events[0].endBeat == Approx(1.0));
}

TEST_CASE("Controllers land before notes at the same instant", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 1.0, 1.0));
    clip.midiCCData.push_back(MidiCCData{74, 40, 1.0, MidiCurveType::Step, 0.0, {}, {}});

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.events.size() == 3);

    // A bank or program change has to reach the synth before the note it
    // configures.
    CHECK(list.events[0].kind() == 0xb0u);
    CHECK(list.events[1].isNoteOn());
}

TEST_CASE("Authored pressure events compile in note-safe order", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 1.0, 1.0));
    clip.midiChannelPressureData.push_back(MidiChannelPressureData{80, 1.0});
    clip.midiPolyAftertouchData.push_back(MidiPolyAftertouchData{60, 70, 1.0});

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.events.size() == 4);
    CHECK(list.events[0].kind() == 0xd0u);
    CHECK(list.events[0].data1 == 80);
    CHECK(list.events[1].isNoteOn());
    CHECK(list.events[2].isPolyAftertouch());
    CHECK(list.events[2].data1 == 60);
    CHECK(list.events[2].data2 == 70);
    CHECK(list.controllers.size() == 1);
    CHECK(list.polyAftertouch.size() == 1);
}

TEST_CASE("A program change lands after its bank select and before the note",
          "[engine][clip][midi][3412]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 1.0, 1.0));
    clip.midiProgramChangeData.push_back(MidiProgramChangeData{12, 1, 3, 1.0});

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.events.size() == 5);
    CHECK(list.events[0].kind() == 0xb0u);
    CHECK(list.events[0].data1 == 0);
    CHECK(list.events[0].data2 == 1);
    CHECK(list.events[1].kind() == 0xb0u);
    CHECK(list.events[1].data1 == 32);
    CHECK(list.events[1].data2 == 3);
    CHECK(list.events[2].kind() == 0xc0u);
    CHECK(list.events[2].data1 == 12);
    CHECK(list.events[3].isNoteOn());
}

TEST_CASE("A program change without a bank sends no bank select", "[engine][clip][midi][3412]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiProgramChangeData.push_back(MidiProgramChangeData{5, -1, -1, 0.5});

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.events.size() == 1);
    CHECK(list.events[0].kind() == 0xc0u);
    CHECK(list.events[0].data1 == 5);
}

// =============================================================================
// Densification
// =============================================================================

TEST_CASE("Every densified message changes the value", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiCCData.push_back(MidiCCData{74, 0, 0.0, MidiCurveType::Linear, 0.0, {}, {}});
    clip.midiCCData.push_back(MidiCCData{74, 127, 4.0, MidiCurveType::Linear, 0.0, {}, {}});

    // A millisecond at 120 bpm.
    const auto floorBeats = 0.001 * 120.0 / 60.0;
    const auto list = compileMidiEvents(clip, floorBeats);

    auto previous = -1;
    auto previousBeat = -1.0;
    auto count = 0;

    for (const auto& event : list.events) {
        if (event.kind() != 0xb0u)
            continue;

        ++count;
        CHECK(static_cast<int>(event.data2) != previous);
        if (previous >= 0)
            CHECK(event.beat - previousBeat >= Approx(floorBeats).margin(1e-9));

        previous = event.data2;
        previousBeat = event.beat;
    }

    // 128 distinct values over two seconds, none of them closer than the floor,
    // which the floor never reaches here.
    CHECK(count == 128);
}

TEST_CASE("A curve that barely moves sends almost nothing", "[engine][clip][midi]") {
    // The case the 1/16-beat grid got wrong in one direction: eight bars of ramp
    // through a single unit was 512 near-identical messages.
    auto clip = makeMidiClip(1, 0.0, 32.0);
    clip.midiCCData.push_back(MidiCCData{1, 64, 0.0, MidiCurveType::Linear, 0.0, {}, {}});
    clip.midiCCData.push_back(MidiCCData{1, 65, 32.0, MidiCurveType::Linear, 0.0, {}, {}});

    const auto list = compileMidiEvents(clip, 0.001 * 120.0 / 60.0);
    CHECK(list.events.size() == 2);
}

TEST_CASE("A fast pitch bend is bounded by the floor, not by fourteen bits",
          "[engine][clip][midi]") {
    // The other direction: at 120 bpm a hundred milliseconds is a fifth of a
    // beat, which the grid resolved with three points. Emitting every distinct
    // value would be 16384 messages and 147 KB against a 4096-byte port.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiPitchBendData.push_back(MidiPitchBendData{0, 0.0, MidiCurveType::Linear, 0.0, {}, {}});
    clip.midiPitchBendData.push_back(
        MidiPitchBendData{16383, 0.2, MidiCurveType::Linear, 0.0, {}, {}});

    const auto floorBeats = 0.001 * 120.0 / 60.0;
    const auto list = compileMidiEvents(clip, floorBeats);

    CHECK(list.events.size() > 50);
    CHECK(list.events.size() <= 105);

    for (std::size_t i = 1; i < list.events.size(); ++i)
        CHECK(list.events[i].beat - list.events[i - 1].beat >= Approx(floorBeats).margin(1e-9));
}

TEST_CASE("A constant segment sends one message", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiCCData.push_back(MidiCCData{7, 100, 0.0, MidiCurveType::Linear, 0.0, {}, {}});
    clip.midiCCData.push_back(MidiCCData{7, 100, 4.0, MidiCurveType::Linear, 0.0, {}, {}});

    const auto list = compileMidiEvents(clip, 0.001 * 120.0 / 60.0);
    CHECK(list.events.size() == 1);
}

TEST_CASE("Tension bends the curve the way the editor draws it", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiCCData.push_back(MidiCCData{74, 0, 0.0, MidiCurveType::Linear, 1.0, {}, {}});
    clip.midiCCData.push_back(MidiCCData{74, 127, 4.0, MidiCurveType::Linear, 0.0, {}, {}});

    const auto list = compileMidiEvents(clip, 0.001 * 120.0 / 60.0);

    // Halfway through a tension of 1.0 is t^3, so an eighth of the range rather
    // than half of it: the same formula CurveSnapshot::evaluate uses.
    const auto halfway = std::find_if(list.events.begin(), list.events.end(),
                                      [](const auto& event) { return event.beat >= 2.0; });
    REQUIRE(halfway != list.events.end());
    CHECK(static_cast<int>(halfway->data2) == Approx(127.0 * 0.125).margin(2.0));
}

TEST_CASE("A pitch-bend list entirely at rest is skipped", "[engine][clip][midi]") {
    // A stream of no-op wheel messages is pointless and deadlocks fragile synths
    // (#1193).
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiPitchBendData.push_back(
        MidiPitchBendData{8192, 0.0, MidiCurveType::Step, 0.0, {}, {}});
    clip.midiPitchBendData.push_back(
        MidiPitchBendData{8192, 2.0, MidiCurveType::Step, 0.0, {}, {}});

    CHECK(compileMidiEvents(clip, 0.0).events.empty());
}

// =============================================================================
// MPE
// =============================================================================

TEST_CASE("An MPE note opens with the dimensions the specification asks for",
          "[engine][clip][midi]") {
    // Timbre before the note-on and pressure beside it. The specification asks
    // for them, and a synth that never receives them is left holding whatever
    // the last note on that channel set: a member channel is reused
    // round-robin, so the state would be inherited from another note rather
    // than fresh (#2040).
    auto clip = makeMidiClip(1, 0.0, 4.0);

    auto expressive = note(60, 1.0, 1.0);
    expressive.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0},
                                  MidiPitchExpressionPoint{1.0, 2.0}};
    clip.midiNotes.push_back(expressive);

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.mpe);

    std::optional<std::size_t> timbre;
    std::optional<std::size_t> pressure;
    std::optional<std::size_t> noteOn;

    for (std::size_t i = 0; i < list.events.size(); ++i) {
        const auto& event = list.events[i];
        if (event.beat > 1.0 + 1.0e-9 || event.beat < 1.0 - 1.0e-9)
            continue;
        const auto kind = event.status & 0xf0;
        if (kind == 0xb0 && event.data1 == 74)
            timbre = i;
        if (kind == 0xd0)
            pressure = i;
        if (event.isNoteOn())
            noteOn = i;
    }

    REQUIRE(timbre.has_value());
    REQUIRE(pressure.has_value());
    REQUIRE(noteOn.has_value());

    // Ordered ahead of the note-on, which is what "before" means when both land
    // on one beat.
    CHECK(*timbre < *noteOn);
    CHECK(*pressure < *noteOn);

    // At rest, because this note has a glide and no timbre or pressure.
    CHECK(static_cast<int>(list.events[*timbre].data2) == 64);
    CHECK(static_cast<int>(list.events[*pressure].data1) == 0);

    // On the note's own member channel. On the master's they would configure the
    // zone instead of the note.
    const auto memberChannel = list.events[*noteOn].channel();
    CHECK(list.events[*timbre].channel() == memberChannel);
    CHECK(list.events[*pressure].channel() == memberChannel);
    CHECK(memberChannel >= 2);
}

TEST_CASE("A note's timbre and pressure ride its member channel from where they start",
          "[engine][clip][midi][1571]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);

    auto expressive = note(60, 1.0, 2.0);
    expressive.timbreExpression = {MidiNoteExpressionPoint{0.0, 0.25},
                                   MidiNoteExpressionPoint{2.0, 1.0}};
    expressive.pressureExpression = {MidiNoteExpressionPoint{1.0, 0.5}};
    clip.midiNotes.push_back(expressive);

    const auto list = compileMidiEvents(clip, 0.01);
    REQUIRE(list.mpe);

    int memberChannel = 0;
    std::vector<int> timbres;
    std::vector<int> pressures;
    for (const auto& event : list.events) {
        if (event.isNoteOn())
            memberChannel = event.channel();
        if (event.kind() == 0xb0u && event.data1 == 74)
            timbres.push_back(event.data2);
        if (event.kind() == 0xd0u)
            pressures.push_back(event.data1);
    }

    CHECK(memberChannel >= 2);
    for (const auto& event : list.events)
        if (event.kind() == 0xb0u || event.kind() == 0xd0u)
            CHECK(event.channel() == memberChannel);

    // Timbre opens on its curve and rises along it; pressure, one point, holds.
    REQUIRE(timbres.size() > 2);
    CHECK(timbres.front() == 32);
    CHECK(timbres.back() == 127);
    CHECK(std::ranges::is_sorted(timbres));
    CHECK(pressures == std::vector<int>{64});
}

TEST_CASE("Timbre alone makes a clip MPE", "[engine][clip][midi][1571]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    auto bright = note(60, 0.0, 1.0);
    bright.timbreExpression = {MidiNoteExpressionPoint{0.0, 1.0}};
    clip.midiNotes.push_back(bright);

    const auto list = compileMidiEvents(clip, 0.0);
    CHECK(list.mpe);
}

TEST_CASE("A clip with no expression opens no MPE dimensions", "[engine][clip][midi]") {
    // They belong to MPE. A clip that is not MPE plays on channel 1, where the
    // same two messages would be zone configuration rather than note state.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.0, 1.0));

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE_FALSE(list.mpe);

    for (const auto& event : list.events) {
        const auto kind = event.status & 0xf0;
        CHECK(kind != 0xd0);
        CHECK_FALSE((kind == 0xb0 && event.data1 == 74));
    }
}

TEST_CASE("Overlapping expressive notes get their own channels", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);

    auto first = note(60, 0.0, 2.0);
    first.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0},
                             MidiPitchExpressionPoint{2.0, 2.0}};
    auto second = note(64, 0.5, 2.0);

    clip.midiNotes.push_back(first);
    clip.midiNotes.push_back(second);

    const auto list = compileMidiEvents(clip, 0.001 * 120.0 / 60.0);
    REQUIRE(list.mpe);

    std::vector<int> channels;
    for (const auto& event : list.events)
        if (event.isNoteOn())
            channels.push_back(event.channel());

    REQUIRE(channels.size() == 2);
    CHECK(channels[0] != channels[1]);
    for (const auto channel : channels)
        CHECK((channel >= 2 && channel <= 16));

    // Expression rides the note's own channel, densified like any other curve
    // rather than on the sync layer's 1/16 grid.
    auto bends = 0;
    for (const auto& event : list.events)
        if (event.kind() == 0xe0u) {
            ++bends;
            CHECK(event.channel() == channels[0]);
        }

    CHECK(bends > 16);
}

TEST_CASE("A bent glide compiles to the curve the editor drew, not the straight line",
          "[engine][clip][midi]") {
    // #2198. The compiler already densified each segment; what is new is that
    // the value it densifies is a shape. Checked against the linear answer,
    // because a bend that compiles as a line is exactly the bug this replaces.
    constexpr double kTension = 2.0;
    constexpr double kEndSemitones = 12.0;

    auto clip = makeMidiClip(1, 0.0, 8.0);
    auto bent = note(60, 0.0, 4.0);
    bent.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0, kTension},
                            MidiPitchExpressionPoint{4.0, kEndSemitones, 0.0}};
    clip.midiNotes.push_back(bent);

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.mpe);

    // Wheel value -> semitones, through the same +/-48 range the compiler uses.
    const auto semitonesOf = [](const auto& event) {
        const auto value = static_cast<int>(event.data1) | (static_cast<int>(event.data2) << 7);
        return (value - 8192) / 8192.0 * 48.0;
    };

    std::optional<double> atMidpoint;
    std::optional<double> atEnd;
    double nearestToMid = 1.0e9;

    for (const auto& event : list.events) {
        if (event.kind() != 0xe0u)
            continue;
        if (const auto distance = std::abs(event.beat - 2.0); distance < nearestToMid) {
            nearestToMid = distance;
            atMidpoint = semitonesOf(event);
        }
        if (std::abs(event.beat - 4.0) < 1.0e-6)
            atEnd = semitonesOf(event);
    }

    REQUIRE(atMidpoint.has_value());

    // The straight line would read half the travel here. The bend pulls it well
    // below that, and the tolerance is the wheel's own resolution rather than a
    // guess: 48 semitones over 8192 steps.
    const double expected = evaluatePitchExpressionCurve(bent.pitchExpression, 2.0);
    CHECK(*atMidpoint == Approx(expected).margin(48.0 / 8192.0 * 2.0));
    CHECK(*atMidpoint < kEndSemitones * 0.5 - 1.0);

    // ...and it still arrives where the user put the last point.
    REQUIRE(atEnd.has_value());
    CHECK(*atEnd == Approx(kEndSemitones).margin(48.0 / 8192.0 * 2.0));
}

// =============================================================================
// The fold
// =============================================================================

TEST_CASE("A looped clip repeats its notes and ends each pass", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 0.0, 1.0));
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 2.0);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(8.0) - 1, recorder);

    // Four passes of a two-beat loop under an eight-beat clip.
    CHECK(recorder.noteOns().size() == 4);
    CHECK(recorder.hanging().empty());

    const auto ons = recorder.noteOns();
    for (std::size_t i = 0; i < ons.size(); ++i)
        CHECK(ons[i].beat() == Approx(static_cast<double>(i) * 2.0).margin(1e-9));
}

TEST_CASE("A note running past the loop end is cut there", "[engine][clip][midi]") {
    // The note is clipped to the pass and what is left is kept.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.0, 3.0));
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 2.0);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    const auto offs = recorder.noteOffs();
    REQUIRE(offs.size() == 2);

    // On the pass boundary, nudged back one sample so it is not lost to the
    // block that starts there. It is the
    // edge rule: a note-off is where a note's stretch ends, and an edge that
    // has to be heard sounds on the block's last sample rather than on the
    // boundary past it (BlockInfo::soundsAt).
    CHECK(offs[0].beat() == Approx(2.0).margin(kBeatsPerBlock / kBlockSize + 1e-9));
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A note hanging over the loop start is struck at it", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 1.5, 1.0));  // straddles the loop start at 2
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 2.0);
    magda::test::setMidiLoopLength(clip, 2.0);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(6.0) - 1, recorder);

    // The start is before the loop, so content 0..4 plays once (P3); the next pass, at 4,
    // strikes what is left of the note at the loop start.
    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].beat() == Approx(1.5).margin(1e-9));
    CHECK(ons[1].beat() == Approx(4.0).margin(1e-9));
}

TEST_CASE("The anchor phases the loop", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 1.0, 0.5));
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 2.0);
    magda::test::setMidiStart(clip, 1.0);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    // The note sits one beat into a two-beat loop, and the phase moves the read
    // one beat on, so it sounds at the clip's start.
    const auto ons = recorder.noteOns();
    REQUIRE(!ons.empty());
    CHECK(ons.front().beat() == Approx(0.0).margin(1e-9));
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A looped clip whose anchor carries float residue plays its first note",
          "[engine][clip][midi][3683]") {
    // The residue a seconds round trip left in a saved clip at 125 BPM.
    auto clip = makeMidiClip(1, 2.0, 4.0);
    clip.midiNotes.push_back(note(36, 0.0, 0.125));
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 2.0);
    magda::test::setMidiStart(clip, 5.684341886080801e-14);
    REQUIRE(clip.midiFold().anchorBeats == 0.0);

    Rig rig;
    rig.publish({clip});
    Recorder recorder;

    SECTION("rolling into the clip") {
        rig.roll(0, blockOf(6.0) - 1, recorder);
    }
    SECTION("starting at the clip's start") {
        rig.roll(blockOf(2.0), blockOf(6.0) - 1, recorder);
    }

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].beat() == Approx(2.0).margin(1e-9));
    CHECK(ons[1].beat() == Approx(4.0).margin(1e-9));
    CHECK(recorder.hanging().empty());
}

TEST_CASE("The anchor moves the origin of a clip that does not loop", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 2.0, 1.0));
    magda::test::setMidiStart(clip, 2.0);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 1);
    CHECK(ons.front().beat() == Approx(0.0).margin(1e-9));
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A note the anchor puts an ulp from a block edge is still played",
          "[engine][clip][midi][3730]") {
    // Anchored at 0.7, content beat 2.9499999999999997 lies below the content end of the block
    // ending at 2.25, while the same note in timeline beats rounds to 2.25 itself.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 2.9499999999999997, 0.5));
    magda::test::setMidiStart(clip, 0.7);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0), recorder);

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 1);
    // The block before the edge owns it, so it sounds on that block's last sample.
    CHECK(ons.front().beat() == Approx(2.25).margin(kBeatsPerBlock / kBlockSize));
    CHECK(recorder.noteOffs().size() == 1);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("Turning looping off does not shorten the clip", "[engine][clip][midi]") {
    // MidiClip::disableLooping truncates the clip to one loop length, which is
    // why flattening a looped MIDI clip today plays only its first cycle.
    // Nothing here reads a loop as a length: the span is the length.
    auto clip = makeMidiClip(1, 0.0, 8.0);
    for (auto beat = 0.0; beat < 8.0; beat += 2.0)
        clip.midiNotes.push_back(note(60, beat, 1.0));

    clip.loopEnabled = false;
    magda::test::setMidiLoopLength(clip, 2.0);  // a leftover from before it was flattened

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(8.0) - 1, recorder);

    CHECK(recorder.noteOns().size() == 4);
    CHECK(recorder.hanging().empty());
}

// =============================================================================
// Lifetime, which is the slice
// =============================================================================

TEST_CASE("Nothing is left hanging by anything the transport does", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 16.0);
    clip.midiNotes.push_back(note(60, 0.0, 8.0));  // long enough to straddle everything
    clip.midiNotes.push_back(note(67, 1.0, 6.0));
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 4.0);

    // Every section ends by stopping, because that is what a transport does and
    // because a roll that simply stops being asked for blocks is not one: notes
    // sounding when the last block was rendered are still sounding, correctly.
    Rig rig;
    rig.publish({clip});
    Recorder recorder;

    SECTION("rolling through wraps") {
        rig.roll(0, blockOf(16.0) - 1, recorder);
    }

    SECTION("a locate forwards") {
        rig.roll(0, blockOf(2.0), recorder);
        rig.locate(blockOf(9.5), recorder);
        rig.roll(blockOf(9.5) + 1, blockOf(16.0) - 1, recorder);
    }

    SECTION("a locate backwards") {
        rig.roll(0, blockOf(9.5), recorder);
        rig.locate(blockOf(1.5), recorder);
        rig.roll(blockOf(1.5) + 1, blockOf(4.0), recorder);
    }

    SECTION("a stop mid-note") {
        rig.roll(0, blockOf(2.0), recorder);
    }

    SECTION("a swap that deletes the clip") {
        rig.roll(0, blockOf(2.0), recorder);
        rig.publish({});
        rig.roll(blockOf(2.0) + 1, blockOf(3.0), recorder);
    }

    SECTION("a swap that moves the note") {
        rig.roll(0, blockOf(2.0), recorder);

        auto moved = clip;
        moved.midiNotes.front() = note(72, 0.0, 8.0);
        rig.publish({moved});

        rig.roll(blockOf(2.0) + 1, blockOf(6.0), recorder);
    }

    SECTION("a span that ends mid-note") {
        auto shortened = clip;
        shortened.setPlacementBeats(0.0, 3.0);
        shortened.loopEnabled = false;
        rig.publish({shortened});
        rig.roll(0, blockOf(6.0), recorder);
    }

    rig.stop(blockOf(20.0), recorder);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A note that begins and ends inside one block is ended by its own off",
          "[engine][clip][midi]") {
    // Walking note-offs as a separate phase from note-ons put a note's off
    // before its own on whenever both fell in one callback: the off found
    // nothing active, was skipped, and the note stayed sounding until a
    // boundary. MidiBuffer can sort the output; it cannot repair the active
    // list. So note edges are walked in list order.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.5, 0.05));  // a fifth of a block long

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    // Only as far as the note, so a span end cannot cover for a missing off.
    rig.roll(0, blockOf(1.0), recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    REQUIRE(recorder.noteOffs().size() == 1);
    CHECK(recorder.noteOffs().front().beat() > recorder.noteOns().front().beat());
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A note swung past its loop pass does not outlive it", "[engine][clip][midi]") {
    // The walk's own filter is the block, not the pass, so a note near the
    // window end whose groove pushes it past the wrap would be emitted after the
    // pass-end note-offs had already run. In sample order the off precedes the
    // on and the receiver keeps a note the active list has forgotten.
    // The loop length is deliberately not a whole number of blocks, so the wrap
    // falls inside a block rather than on its edge: with the wrap on a boundary
    // the block's own range filter hides the escape, and the bug does not
    // reproduce. The note is then within the swing's reach of that wrap, and
    // 1.35 grooves to about 1.466, past the pass end at 1.4.
    auto clip = makeMidiClip(1, 0.0, 6.0);
    clip.midiNotes.push_back(note(60, 1.35, 0.02));
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 1.4);
    clip.timeBend = swingBend();

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(6.0) - 1, recorder);

    // On message order rather than on the bitset, because a looped clip
    // re-strikes the same pitch next pass and the bitset would resolve.
    auto sounding = 0;
    for (const auto& entry : recorder.captured) {
        if (entry.message.isNoteOn())
            ++sounding;
        else if (entry.message.isNoteOff())
            --sounding;

        CHECK(sounding >= 0);
        CHECK(sounding <= 1);
    }

    CHECK(recorder.hanging().empty());
}

TEST_CASE("A swung note-off past its loop pass is held back to the wrap", "[engine][clip][midi]") {
    // The mirror of the note-on case. Emitting the off past the wrap clears the
    // active entry, so the pass-end cleanup finds nothing to end: the note rings
    // into the next pass and the stray off is left to cut whatever starts there.
    // Same reason the loop length is not a whole number of blocks.
    auto clip = makeMidiClip(1, 0.0, 6.0);
    clip.midiNotes.push_back(note(60, 1.0, 0.35));  // ends at 1.35, grooves past 1.4
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 1.4);
    clip.timeBend = swingBend();

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(6.0) - 1, recorder);

    // Never two notes at once, and never an off before its on.
    auto sounding = 0;
    for (const auto& entry : recorder.captured) {
        if (entry.message.isNoteOn())
            ++sounding;
        else if (entry.message.isNoteOff())
            --sounding;

        CHECK(sounding >= 0);
        CHECK(sounding <= 1);
    }

    // Every note begins and ends inside one pass, which is what the pass-end
    // cleanup is owed and what emitting the off past the wrap would break.
    const auto ons = recorder.noteOns();
    const auto offs = recorder.noteOffs();
    REQUIRE(ons.size() == offs.size());

    for (std::size_t i = 0; i < ons.size(); ++i) {
        const auto pass = std::floor(ons[i].beat() / 1.4);
        CHECK(offs[i].beat() > ons[i].beat());
        CHECK(offs[i].beat() <= Approx((pass + 1.0) * 1.4).margin(1e-9));
    }

    CHECK(recorder.hanging().empty());
}

TEST_CASE("A swung note a swap strikes still ends where its swing ends it",
          "[engine][clip][midi][3726]") {
    // A swung note carries its end with it, since no note-off in the list says where it is.
    // One struck by a swap, here a pitch changed while it sounds, must carry it too.
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(64, 0.5, 0.4));  // swung to 0.665, ends at 1.065
    clip.timeBend = swingBend();

    Rig rig;
    rig.publish({clip});
    Recorder recorder;
    rig.roll(0, blockOf(0.8), recorder);

    auto moved = clip;
    moved.midiNotes.front() = note(65, 0.5, 0.4);
    rig.publish({moved});
    rig.roll(blockOf(0.8) + 1, blockOf(4.0), recorder);

    const auto offs = recorder.ofKind(
        [](const juce::MidiMessage& m) { return m.isNoteOff() && m.getNoteNumber() == 65; });
    REQUIRE(offs.size() == 1);
    CHECK(offs.front().beat() == Approx(1.065).margin(1.0e-3));
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A swap that hands a sounding pitch to another clip does not hang it",
          "[engine][clip][midi]") {
    // The reconcile agrees on the owner as well as the pitch. A bare
    // (channel, note) mask calls this settled, leaves the note registered to the
    // clip that is gone, and the new clip's own note-off is then rejected for
    // coming from the wrong owner.
    auto first = makeMidiClip(1, 0.0, 8.0);
    first.midiNotes.push_back(note(60, 0.0, 6.0));

    Rig rig;
    rig.publish({first});

    Recorder recorder;
    rig.roll(0, blockOf(2.0), recorder);
    REQUIRE(recorder.noteOns().size() == 1);

    // Same pitch, same instant, a different clip.
    auto second = makeMidiClip(2, 0.0, 8.0);
    second.midiNotes.push_back(note(60, 0.0, 6.0));
    rig.publish({second});

    // Past the note's own end, so the assertion is about the second clip's own
    // note-off being accepted rather than about a stop cleaning up after it.
    rig.roll(blockOf(2.0) + 1, blockOf(6.0), recorder);

    // Handed over: the first clip's note ended, the second clip's started, and
    // the second clip's own off was legal when it came.
    CHECK(recorder.noteOns().size() == 2);
    CHECK(recorder.noteOffs().size() == 2);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A pitch struck again while it sounds is released before the new note-on",
          "[engine][clip][midi][3729]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.0, 2.0));
    clip.midiNotes.push_back(note(60, 1.0, 1.0));

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0), recorder);

    std::vector<std::string> sequence;
    for (const auto& entry : recorder.captured) {
        if (entry.message.isNoteOn())
            sequence.push_back("on@" + std::to_string(entry.beat()));
        else if (entry.message.isNoteOff())
            sequence.push_back("off@" + std::to_string(entry.beat()));
    }

    CHECK(sequence ==
          std::vector<std::string>{"on@" + std::to_string(0.0), "off@" + std::to_string(1.0),
                                   "on@" + std::to_string(1.0), "off@" + std::to_string(2.0)});
    CHECK(recorder.hanging().empty());
}

TEST_CASE("Locating into a note whose off was dropped still hears it", "[engine][clip][midi]") {
    // A note whose pitch is struck again before it ends has its note-off dropped
    // at compile time, and it goes on sounding until the retrigger replaces it.
    // Treating the missing off as "never sounding" plays silence where playback
    // would have been holding the note.
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 0.0, 4.0));
    clip.midiNotes.push_back(note(60, 3.0, 2.0));  // retriggers the first at 3

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.locate(blockOf(1.5), recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    CHECK(recorder.noteOns().front().message.getNoteNumber() == 60);

    rig.roll(blockOf(1.5) + 1, blockOf(8.0), recorder);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A clip covered in the middle ends its notes at the hole's edge",
          "[engine][clip][midi]") {
    auto under = makeMidiClip(1, 0.0, 16.0);
    under.midiNotes.push_back(note(60, 0.0, 1.0));
    under.midiNotes.push_back(note(62, 5.0, 1.0));   // inside the hole
    under.midiNotes.push_back(note(64, 12.0, 1.0));  // after it

    auto over = makeMidiClip(2, 4.0, 4.0);
    over.stackOrder = 1;

    Rig rig;
    rig.publish({under, over});

    Recorder recorder;
    rig.roll(0, blockOf(16.0) - 1, recorder);

    // A note starting inside a hole does not sound; MIDI plays around a hole
    // rather than being cut by it.
    std::vector<int> sounded;
    for (const auto& entry : recorder.noteOns())
        sounded.push_back(entry.message.getNoteNumber());

    CHECK(std::find(sounded.begin(), sounded.end(), 62) == sounded.end());
    CHECK(std::find(sounded.begin(), sounded.end(), 60) != sounded.end());
    CHECK(std::find(sounded.begin(), sounded.end(), 64) != sounded.end());
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A note ringing into a hole keeps ringing and still ends", "[engine][clip][midi]") {
    auto under = makeMidiClip(1, 0.0, 16.0);
    under.midiNotes.push_back(note(60, 3.0, 3.0));  // starts before the hole, ends inside it

    auto over = makeMidiClip(2, 4.0, 4.0);
    over.stackOrder = 1;

    Rig rig;
    rig.publish({under, over});

    Recorder recorder;
    rig.roll(0, blockOf(10.0), recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    REQUIRE(recorder.noteOffs().size() == 1);

    // The off lands where the note ends, inside the hole. A hole is a reason
    // for a note not to start and never a reason for one not to end.
    CHECK(recorder.noteOffs().front().beat() == Approx(6.0).margin(kBeatsPerBlock));
    CHECK(recorder.hanging().empty());
}

// =============================================================================
// Chase
// =============================================================================

TEST_CASE("Locating into a note strikes it", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 0.0, 6.0));

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.locate(blockOf(3.0), recorder);

    // Seeking into a sustained pad has to sound, or it is silence until the
    // next note.
    REQUIRE(recorder.noteOns().size() == 1);
    CHECK(recorder.noteOns().front().message.getNoteNumber() == 60);

    rig.roll(blockOf(3.0) + 1, blockOf(8.0), recorder);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("Locating past a controller sets it", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiCCData.push_back(MidiCCData{74, 0, 0.0, MidiCurveType::Linear, 0.0, {}, {}});
    clip.midiCCData.push_back(MidiCCData{74, 127, 4.0, MidiCurveType::Linear, 0.0, {}, {}});

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.locate(blockOf(2.0), recorder);

    const auto controllers = recorder.controllers();
    REQUIRE(!controllers.empty());

    // Halfway up a linear ramp. Because the compile emits on value change, the
    // last event before the instant IS the current value rather than a grid
    // point up to a sixteenth of a beat stale.
    CHECK(static_cast<int>(controllers.front().message.getControllerValue()) ==
          Approx(63.0).margin(2.0));
}

TEST_CASE("Locating into a note chases authored pressure", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 0.0, 6.0));
    clip.midiChannelPressureData.push_back(MidiChannelPressureData{80, 1.0});
    clip.midiPolyAftertouchData.push_back(MidiPolyAftertouchData{60, 70, 1.5});

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.locate(blockOf(3.0), recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    REQUIRE(recorder.channelPressure().size() == 1);
    CHECK(recorder.channelPressure().front().message.getChannelPressureValue() == 80);
    REQUIRE(recorder.polyAftertouch().size() == 1);
    CHECK(recorder.polyAftertouch().front().message.getNoteNumber() == 60);
    CHECK(recorder.polyAftertouch().front().message.getAfterTouchValue() == 70);
}

TEST_CASE("A locate past a program change sends the bank and program it chose",
          "[engine][clip][midi][3412]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiProgramChangeData.push_back(MidiProgramChangeData{7, -1, -1, 0.0});
    clip.midiProgramChangeData.push_back(MidiProgramChangeData{12, 2, -1, 2.0});
    clip.midiNotes.push_back(note(60, 3.0, 1.0));

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.locate(blockOf(2.5), recorder);

    REQUIRE(recorder.programChanges().size() == 1);
    CHECK(recorder.programChanges().front().message.getProgramChangeNumber() == 12);
    REQUIRE(recorder.controllers().size() == 1);
    CHECK(recorder.controllers().front().message.getControllerNumber() == 0);
    CHECK(recorder.controllers().front().message.getControllerValue() == 2);

    // The bank select reaches the synth before the program it belongs to.
    const auto bank = std::ranges::find_if(
        recorder.captured, [](const auto& entry) { return entry.message.isController(); });
    const auto program = std::ranges::find_if(
        recorder.captured, [](const auto& entry) { return entry.message.isProgramChange(); });
    CHECK(bank < program);
}

TEST_CASE("Locating into an expressive note reconstructs its bend on its own channel",
          "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    auto expressive = note(60, 0.0, 6.0);
    expressive.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0},
                                  MidiPitchExpressionPoint{6.0, 12.0}};
    clip.midiNotes.push_back(expressive);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.locate(blockOf(3.0), recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    const auto channel = recorder.noteOns().front().message.getChannel();
    CHECK(channel >= 2);  // a member channel, not the master

    // The bend is a controller stream like any other, so the chase delivers it
    // structurally: halfway up a six-beat glide to twelve semitones is six, and
    // the wheel is centre plus half of the fixed 48-semitone range times that.
    const auto bends = recorder.pitchBends();
    REQUIRE(!bends.empty());
    CHECK(bends.front().message.getChannel() == channel);
    CHECK(bends.front().message.getPitchWheelValue() ==
          Approx(8192.0 + 8191.0 * 6.0 / 48.0).margin(64.0));

    // And its pressure, which a synth holds per channel exactly as it holds the
    // wheel. A member channel is reused round robin, so a note located into on
    // a channel still carrying another note's pressure inherits it: the same
    // staleness the compile emits a resting value at every note start to avoid,
    // arriving by the one door that did not check.
    const auto pressures =
        recorder.ofKind([](const juce::MidiMessage& m) { return m.isChannelPressure(); });
    REQUIRE(!pressures.empty());
    CHECK(pressures.front().message.getChannel() == channel);
    CHECK(pressures.front().message.getChannelPressureValue() == 0);

    rig.roll(blockOf(3.0) + 1, blockOf(8.0), recorder);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A locate asks where a note sounds, not where it was written", "[engine][clip][midi]") {
    // A locate landing between a note's written onset and its swung one must not
    // start it early.
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 0.5, 2.0));
    clip.timeBend = swingBend();

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    // Onto the written onset, which the swing has already moved off. The chase
    // runs at the block's start and the walk covers the rest of it, so reading
    // raw beats would strike the note twice: once at 0.5 because the raw list
    // says it is sounding, and once at its swung 0.665.
    rig.locate(blockOf(0.5), recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    CHECK(recorder.noteOns().front().beat() ==
          Approx(0.5 + 0.5 * 0.66 / 2.0).margin(kBeatsPerBlock / kBlockSize + 1e-9));

    rig.roll(blockOf(0.5) + 1, blockOf(8.0), recorder);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A reused MPE channel does not inherit the last note's bend", "[engine][clip][midi]") {
    // Once any note has expression every note takes a member channel, so a plain
    // note can land on one an expressive note left bent. Fifteen expressive
    // notes first, because there are fifteen member channels and reuse only
    // begins once every one of them has been used.
    auto clip = makeMidiClip(1, 0.0, 64.0);

    for (auto i = 0; i < 15; ++i) {
        auto bent = note(40 + i, i * 1.0, 0.5);
        bent.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0},
                                MidiPitchExpressionPoint{0.5, 12.0}};
        clip.midiNotes.push_back(bent);
    }

    clip.midiNotes.push_back(note(64, 20.0, 1.0));  // plain, onto a channel left bent

    const auto list = compileMidiEvents(clip, 0.001 * 120.0 / 60.0);
    REQUIRE(list.mpe);

    // Find the plain note's on, and the last wheel written to its channel before
    // it. It has to be centre, or the note plays a whole tone sharp.
    std::size_t plainOn = 0;
    for (std::size_t i = 0; i < list.events.size(); ++i)
        if (list.events[i].isNoteOn() && list.events[i].data1 == 64)
            plainOn = i;

    REQUIRE(plainOn > 0);

    auto wheel = -1;
    for (std::size_t i = 0; i < plainOn; ++i) {
        const auto& event = list.events[i];
        if (event.kind() == 0xe0u && event.channel() == list.events[plainOn].channel())
            wheel = event.data1 | (event.data2 << 7);
    }

    CHECK(wheel == 8192);
}

TEST_CASE("A locate past a hole chases the value that survived it", "[engine][clip][midi]") {
    // Playback suppresses a controller inside a silenced stretch, so what the
    // synth is holding past the hole is the value from before it. Chasing the
    // last event outright would set one the listener never got.
    auto under = makeMidiClip(1, 0.0, 16.0);
    under.midiCCData.push_back(MidiCCData{74, 10, 1.0, MidiCurveType::Step, 0.0, {}, {}});
    under.midiCCData.push_back(MidiCCData{74, 100, 5.0, MidiCurveType::Step, 0.0, {}, {}});

    auto over = makeMidiClip(2, 4.0, 4.0);  // covers the second event
    over.stackOrder = 1;

    Rig rig;
    rig.publish({under, over});

    Recorder recorder;
    rig.locate(blockOf(9.0), recorder);

    REQUIRE(recorder.controllers().size() == 1);
    CHECK(recorder.controllers().front().message.getControllerValue() == 10);
}

TEST_CASE("A locate does not resurrect a note whose onset a hole swallowed",
          "[engine][clip][midi]") {
    auto under = makeMidiClip(1, 0.0, 16.0);
    under.midiNotes.push_back(note(60, 5.0, 5.0));  // starts inside the hole, ends past it

    auto over = makeMidiClip(2, 4.0, 4.0);
    over.stackOrder = 1;

    Rig rig;
    rig.publish({under, over});

    Recorder recorder;
    // Past the hole, but still inside the note. It never sounded, so it is not
    // sounding now: startNote tests the instant it is asked about, which is the
    // locate's position here rather than the onset.
    rig.locate(blockOf(9.0), recorder);

    CHECK(recorder.noteOns().empty());

    rig.roll(blockOf(9.0) + 1, blockOf(12.0), recorder);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A reused MPE channel still drops the earlier same-pitch note-off",
          "[engine][clip][midi]") {
    // The overlap rule asks which channel a later note will land on, so the
    // channels have to be assigned before it runs. Reading them mid-assignment
    // saw the default and never fired, which only bites once more than fifteen
    // overlapping notes force a member channel to be reused.
    auto clip = makeMidiClip(1, 0.0, 16.0);

    auto expressive = note(60, 0.0, 1.0);
    expressive.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0},
                                  MidiPitchExpressionPoint{1.0, 1.0}};
    clip.midiNotes.push_back(expressive);  // the shortest, so it frees first

    for (auto i = 0; i < 14; ++i)
        clip.midiNotes.push_back(note(70 + i, 0.0, 8.0));

    // Every member channel is busy when this starts, so it takes the one that
    // frees earliest, which is the first note's, and it is the same pitch.
    clip.midiNotes.push_back(note(60, 0.5, 6.0));

    const auto list = compileMidiEvents(clip, 0.001 * 120.0 / 60.0);
    REQUIRE(list.mpe);

    auto ons = 0;
    auto offs = 0;
    for (const auto& event : list.events) {
        if (event.data1 != 60)
            continue;
        ons += event.isNoteOn() ? 1 : 0;
        offs += event.isNoteOff() ? 1 : 0;
    }

    REQUIRE(ons == 2);
    CHECK(offs == 1);
}

TEST_CASE("Locating into a hole strikes nothing", "[engine][clip][midi]") {
    auto under = makeMidiClip(1, 0.0, 16.0);
    under.midiNotes.push_back(note(60, 0.0, 10.0));

    auto over = makeMidiClip(2, 4.0, 4.0);
    over.stackOrder = 1;

    Rig rig;
    rig.publish({under, over});

    Recorder recorder;
    rig.locate(blockOf(6.0), recorder);

    CHECK(recorder.noteOns().empty());
    CHECK(recorder.hanging().empty());
}

// =============================================================================
// Swing, as a time bend (#3044)
// =============================================================================

TEST_CASE("Swing moves a note and leaves a controller alone", "[engine][clip][midi]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.5, 0.25));
    clip.midiCCData.push_back(MidiCCData{74, 40, 0.5, MidiCurveType::Step, 0.0, {}, {}});
    clip.timeBend = swingBend();

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    REQUIRE(recorder.controllers().size() == 1);

    // The off-beat is late by half of 0.66 over a two-per-beat grid; the
    // controller is where it was written.
    CHECK(recorder.noteOns().front().beat() ==
          Approx(0.5 + 0.5 * 0.66 / 2.0).margin(kBeatsPerBlock));
    CHECK(recorder.controllers().front().beat() == Approx(0.5).margin(1e-9));
    CHECK(recorder.hanging().empty());
}

TEST_CASE("Time bend dynamics scale a note's velocity as it plays, swung or not",
          "[engine][clip][midi]") {
    for (const bool swung : {false, true}) {
        auto clip = makeMidiClip(1, 0.0, 4.0);
        clip.midiNotes.push_back(note(60, 0.0, 0.2));
        clip.midiNotes.push_back(note(62, 0.25, 0.2));
        if (swung)
            clip.timeBend = swingBend();
        // A sixteenth grid: the note at 0.25 is step 1.
        auto& dynamics = clip.timeBend.dynamics.emplace();
        dynamics.on = true;
        dynamics.values[0][1] = 0.5f;

        Rig rig;
        rig.publish({clip});
        Recorder recorder;
        rig.roll(0, blockOf(1.0), recorder);

        const auto ons = recorder.noteOns();
        REQUIRE(ons.size() == 2);
        CHECK(ons[0].message.getVelocity() == 100);
        CHECK(ons[1].message.getVelocity() == 50);
    }
}

TEST_CASE("Swing is anchored to the project grid, not to the clip", "[engine][clip][midi]") {
    // A clip dragged half a beat does not take its swing with it: the clip's
    // content start is added before grooving and the clip's start subtracted
    // after (MidiNote::getPlaybackBeats).
    const auto displacementOf = [](double clipStart) {
        auto clip = makeMidiClip(1, clipStart, 4.0);
        clip.midiNotes.push_back(note(60, 0.0, 0.25));
        clip.timeBend = swingBend();

        Rig rig;
        rig.publish({clip});
        Recorder recorder;
        rig.roll(blockOf(clipStart), blockOf(clipStart + 4.0) - 1, recorder);

        REQUIRE(recorder.noteOns().size() == 1);
        return recorder.noteOns().front().beat() - clipStart;
    };

    constexpr auto oneSample = kBeatsPerBlock / kBlockSize;

    // On the beat, the grid step's own lateness is zero, so nothing moves.
    CHECK(displacementOf(1.0) == Approx(0.0).margin(oneSample + 1e-9));

    // Half a beat later the note sits on the swung step instead: late by half of
    // 0.66 over a two-per-beat grid.
    CHECK(displacementOf(1.5) == Approx(0.5 * 0.66 / 2.0).margin(oneSample + 1e-9));
}

TEST_CASE("An odd-length loop swings each pass differently", "[engine][clip][midi]") {
    // The case that decided groove runs at emit time rather than at compile
    // time. A 1.5-beat loop under a per-beat template starts its second pass on
    // the off-beat, so timeline anchoring and alike-passes cannot both hold.
    auto clip = makeMidiClip(1, 0.0, 6.0);
    clip.midiNotes.push_back(note(60, 0.0, 0.25));
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 1.5);
    clip.timeBend = swingBend();

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(6.0) - 1, recorder);

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 4);

    // Passes start at 0, 1.5, 3 and 4.5. The first and third sit on a beat and
    // do not move; the second and fourth sit on an off-beat and are swung.
    constexpr auto oneSample = kBeatsPerBlock / kBlockSize;
    constexpr auto swung = 0.5 * 0.66 / 2.0;

    CHECK(ons[0].beat() == Approx(0.0).margin(oneSample + 1e-9));
    CHECK(ons[2].beat() == Approx(3.0).margin(oneSample + 1e-9));
    CHECK(ons[1].beat() == Approx(1.5 + swung).margin(oneSample + 1e-9));
    CHECK(ons[3].beat() == Approx(4.5 + swung).margin(oneSample + 1e-9));

    CHECK(recorder.hanging().empty());
}

TEST_CASE("A swung note-off never precedes its own note-on", "[engine][clip][midi]") {
    // A short note just before a fully swung off-beat: its written end is past the off-beat.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.45, 0.1));
    clip.timeBend = *magda::sdk::sequencer::grooveTimeBend(std::vector<float>{0.0f, 1.0f}, 2, 4.0);

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    REQUIRE(recorder.noteOffs().size() == 1);
    CHECK(recorder.noteOffs().front().beat() >= recorder.noteOns().front().beat());
    CHECK(recorder.hanging().empty());
}

// =============================================================================
// The budget
// =============================================================================

TEST_CASE("An overflowing block reports rather than growing the buffer", "[engine][clip][midi]") {
    // Far more than the port holds: about 450 short messages fit.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    for (auto i = 0; i < 900; ++i)
        clip.midiNotes.push_back(note(36 + (i % 60), 0.0 + i * 0.0001, 0.05));

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    // One block past the span's end, because an off the full block could not fit
    // is owed to the next one rather than dropped.
    rig.roll(0, blockOf(4.0), recorder);

    CHECK(rig.source().droppedEvents() > 0);
    // What did go out is still paired, which is the point: drops fall on
    // note-ons, and a note-on that is dropped never comes to owe an off.
    CHECK(recorder.hanging().empty());
}

TEST_CASE("Offs owed by a full block arrive in the next one", "[engine][clip][midi]") {
    // Every note ends at the same instant, so one block owes hundreds of offs.
    auto clip = makeMidiClip(1, 0.0, 4.0);
    for (auto i = 0; i < 120; ++i)
        clip.midiNotes.push_back(note(20 + i, 0.0, 1.0));

    Rig rig;
    rig.publish({clip});

    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    CHECK(recorder.hanging().empty());
}

TEST_CASE("A note inside a ramp is placed where the map puts it", "[engine][clip][midi][2336]") {
    // The consumer half of #2336's placement rule, and the evidence for #2333.
    // A ramp is baked into constant-tempo sections, and between two of them the
    // slope changes as surely as it does at a step: over this one, a beat the
    // map puts at sample 256 of a block lands at sample 93 on the line between
    // the block's own two ends.
    //
    // The transport does not hand out a block that spans a boundary today,
    // because it cuts at every one. This block is built by hand so the
    // assertion holds whatever the clock decides about cutting: what places a
    // note is the map, not the block's shape.
    const TempoMap ramp({{0.0, 20.0, 0.0f}, {1.0, 300.0, 0.0f}}, {});

    // Either side of the baked boundary at 0.75, which is where the slope
    // changes: the map cuts a ramp four ways to the beat.
    auto clip = makeMidiClip(1, 0.0, 8.0);
    for (const auto beat : {0.6, 0.7, 0.8})
        clip.midiNotes.push_back(note(60, beat, 0.02));

    ClipSnapshotFeed feed;
    const auto snapshot = std::make_shared<const ClipSnapshot>(
        compileClipSnapshot({ClipLane{kTrack, {clip}}}, {}, ramp));
    feed.publish(snapshot);

    // Long enough to hold all three notes and to cross that boundary, which is
    // what makes the block's own line and the map two different answers.
    const auto from = ramp.beatToTime(0.5);
    const auto to = ramp.beatToTime(0.85);
    const auto samples = static_cast<int>(std::lround((to - from) * kSampleRate));

    ClipMidiSource source(kTrack, feed);
    source.prepare(RenderContext{kSampleRate, samples, 2});

    BlockInfo block;
    block.numSamples = samples;
    block.sampleRate = kSampleRate;
    block.playing = true;
    block.continuous = true;
    block.seconds.start = from;
    block.seconds.end = to;
    block.beats.start = ramp.timeToBeat(block.seconds.start);
    block.beats.end = ramp.timeToBeat(block.seconds.end);
    block.monotonicBeats = block.beats;
    block.monotonicSeconds = block.seconds;
    block.tempo = &ramp;

    juce::MidiBuffer buffer;
    magda::test::renderBlock(source, feed, block, buffer);

    Recorder recorder;
    recorder.add(0, buffer);

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 3);

    auto index = std::size_t{0};
    auto worstOnTheLine = 0.0;

    for (const auto beat : {0.6, 0.7, 0.8}) {
        const auto exact = (ramp.beatToTime(beat) - block.seconds.start) * kSampleRate;

        // Where the block's own two ends would have put it, which is what the
        // conversion used to do and what the section cut exists to keep honest.
        const auto onTheLine =
            ((beat - block.beats.start) / block.beats.length()) * block.numSamples;

        worstOnTheLine = std::max(worstOnTheLine, std::abs(onTheLine - exact));

        CHECK(std::abs(static_cast<double>(ons[index].sample) - exact) <= 1.0);
        ++index;
    }

    // And this is a block where the two answers differ, or the case above
    // would pass on a block that could not tell them apart.
    CHECK(worstOnTheLine > 1.0);
}

TEST_CASE("Adjacent notes release before retriggering at fractional sample positions",
          "[midi][playback][adjacent-note-edges]") {
    ClipSnapshotFeed feed;
    ClipMidiSource source(kTrack, feed);
    constexpr double rate = 44100.0;
    constexpr int frames = 512;
    source.prepare(RenderContext{rate, frames, 2});
    std::vector<ClipInfo> clips;
    SECTION("adjacent notes in one clip") {
        auto clip = makeMidiClip(99, 0.0, 0.5);
        for (int i = 0; i < 8; ++i)
            clip.midiNotes.push_back(note(25, i * 0.0625, 0.0625));
        clips.push_back(clip);
    }
    SECTION("a held note retriggers at a loop boundary") {
        auto clip = makeMidiClip(99, 0.0, 0.5);
        clip.midiNotes.push_back(note(25, 0.0, 1.0));
        clip.loopEnabled = true;
        magda::test::setMidiLoopStart(clip, 0.0);
        magda::test::setMidiLoopLength(clip, 0.0625);
        clips.push_back(clip);
    }
    SECTION("a held note retriggers in the next clip") {
        for (int i = 0; i < 8; ++i) {
            auto clip = makeMidiClip(99 + i, i * 0.0625, 0.0625);
            clip.midiNotes.push_back(note(25, 0.0, 1.0));
            clips.push_back(clip);
        }
    }
    feed.publish(std::make_shared<const ClipSnapshot>(
        compileClipSnapshot({ClipLane{kTrack, clips}}, {}, makeTempoMap())));

    bool held = false;
    int ons = 0;
    int offs = 0;
    int previousOffSample = -1;
    for (int start = 0; start < 12000; start += frames) {
        BlockInfo block;
        block.numSamples = frames;
        block.sampleRate = rate;
        block.playing = true;
        block.continuous = start != 0;
        block.monotonicSamples = {magda::engine::SamplePosition{start},
                                  magda::engine::SamplePosition{start + frames}};
        block.seconds = {start / rate, (start + frames) / rate};
        block.beats = {block.seconds.start * 2.0, block.seconds.end * 2.0};
        juce::MidiBuffer midi;
        magda::test::renderBlock(source, feed, block, midi);
        for (const auto event : midi) {
            const auto message = event.getMessage();
            const int at = start + event.samplePosition;
            CAPTURE(at, ons, offs);
            if (message.isNoteOn()) {
                CHECK_FALSE(held);
                if (ons > 0)
                    CHECK(previousOffSample == at);
                held = true;
                ++ons;
            } else if (message.isNoteOff()) {
                CHECK(held);
                held = false;
                previousOffSample = at;
                ++offs;
            }
        }
    }
    CHECK(ons == 8);
    CHECK(offs == 8);
    CHECK_FALSE(held);
}

TEST_CASE("The active note list walks what sounds by channel, then pitch", "[midi][clip][2786]") {
    // The order note-offs go out in when a clip ends, which decides which voice a synth frees
    // first; walking the sounding bits instead of every entry must not change it.
    magda::engine::ActiveNoteList notes;
    CHECK_FALSE(notes.any());

    notes.start({16, 127}, 3, 0.0);
    notes.start({2, 64}, 3, 0.0);
    notes.start({1, 100}, 4, 0.0);
    notes.start({2, 0}, 3, 0.0);
    notes.start({1, 63}, 3, 0.0);
    notes.start({1, 64}, 3, 0.0);
    notes.clear({1, 64});

    std::vector<std::pair<int, int>> walked;
    notes.forEach([&walked](const magda::engine::NoteKey& key) {
        walked.emplace_back(key.channel, key.note);
    });

    CHECK(walked ==
          std::vector<std::pair<int, int>>{{1, 63}, {1, 100}, {2, 0}, {2, 64}, {16, 127}});
    CHECK(notes.any());

    for (const auto& [channel, note] : walked)
        notes.clear({channel, note});
    CHECK_FALSE(notes.any());
}

// =============================================================================
// Time bend (#3044)
// =============================================================================

namespace {

magda::sdk::sequencer::TimeBend bendOf(magda::sdk::sequencer::TimeBendShape shape) {
    auto bend = magda::sdk::sequencer::makeTimeBend(shape);
    bend.on = true;
    return bend;
}

/// Four quarter notes, C D E F, a bar long.
ClipInfo fourQuarters(double clipLength = 8.0) {
    auto clip = makeMidiClip(1, 0.0, clipLength);
    for (int i = 0; i < 4; ++i)
        clip.midiNotes.push_back(note(60 + 2 * i, static_cast<double>(i), 0.5));
    return clip;
}

}  // namespace

TEST_CASE("A bend that reads backwards plays the bar in reverse",
          "[engine][clip][midi][timebend]") {
    auto clip = fourQuarters(4.0);
    clip.timeBend = bendOf(magda::sdk::sequencer::TimeBendShape::Backwards);

    Rig rig;
    rig.publish({clip});
    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    // The bar's last beat plays first; its first beat waits for the next bar's downbeat.
    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 3);
    CHECK(ons[0].message.getNoteNumber() == 66);
    CHECK(ons[0].beat() == Approx(1.0).margin(1e-3));
    CHECK(ons[1].message.getNoteNumber() == 64);
    CHECK(ons[2].message.getNoteNumber() == 62);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A bend that goes there and back strikes each note twice",
          "[engine][clip][midi][timebend]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 1.0, 0.25));
    clip.timeBend = bendOf(magda::sdk::sequencer::TimeBendShape::ThereAndBack);

    Rig rig;
    rig.publish({clip});
    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].beat() == Approx(0.5).margin(1e-3));
    CHECK(ons[1].beat() == Approx(3.5).margin(1e-3));
    CHECK(recorder.noteOffs().size() == 2);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A bend that holds plays nothing, then everything it held",
          "[engine][clip][midi][timebend]") {
    auto clip = fourQuarters(4.0);
    clip.timeBend = bendOf(magda::sdk::sequencer::TimeBendShape::HoldThenCatchUp);

    Rig rig;
    rig.publish({clip});
    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 4);
    for (const auto& on : ons)
        CHECK(on.beat() >= 2.0 - 1e-3);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A bent looped clip ends every note it strikes inside its pass",
          "[engine][clip][midi][timebend]") {
    auto clip = fourQuarters(12.0);
    clip.midiNotes.push_back(note(72, 2.9, 0.8));  // runs past the 3-beat loop end
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 3.0);
    clip.timeBend = bendOf(magda::sdk::sequencer::TimeBendShape::RushThenDrag);
    clip.timeBend.cycles = 3;

    Rig rig;
    rig.publish({clip});
    Recorder recorder;
    rig.roll(0, blockOf(12.0) - 1, recorder);

    auto sounding = 0;
    for (const auto& entry : recorder.captured) {
        if (entry.message.isNoteOn())
            ++sounding;
        else if (entry.message.isNoteOff())
            --sounding;
        CHECK(sounding >= 0);
    }
    CHECK(recorder.noteOns().size() > 8);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("Locating into a bent note strikes it", "[engine][clip][midi][timebend]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 3.0, 2.0));
    // Backwards over one bar reads beat 3 at beat 1, so the note sounds from 1 to 3.
    clip.timeBend = bendOf(magda::sdk::sequencer::TimeBendShape::Backwards);

    Rig rig;
    rig.publish({clip});
    Recorder recorder;
    rig.locate(blockOf(2.0), recorder);

    REQUIRE(recorder.noteOns().size() == 1);
    CHECK(recorder.noteOns().front().message.getNoteNumber() == 60);

    rig.roll(blockOf(2.0) + 1, blockOf(8.0), recorder);
    CHECK(recorder.hanging().empty());
}

// =============================================================================
// Events extensions add (#3640)
// =============================================================================

namespace {

magda::GeneratedMidiEvent generatedNote(int number, double beat, double lengthBeats) {
    return {beat, 0x90, static_cast<std::uint8_t>(number), 100, lengthBeats};
}

magda::GeneratedMidiEvent generatedController(int controller, int value, double beat) {
    return {beat, 0xb0, static_cast<std::uint8_t>(controller), static_cast<std::uint8_t>(value),
            0.0};
}

}  // namespace

TEST_CASE("Generated events sort with the clip's own and are marked",
          "[engine][clip][midi][3640]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 1.0, 1.0));

    auto list = compileMidiEvents(clip, 0.0);
    magda::engine::addGeneratedEvents(
        list, {generatedNote(67, 2.0, 1.5), generatedController(74, 90, 1.0)});
    REQUIRE(list.events.size() == 5);

    // The controller lands before the authored note at the same beat.
    CHECK(list.events[0].kind() == 0xb0u);
    CHECK(list.events[0].generated);
    CHECK(list.events[1].isNoteOn());
    CHECK_FALSE(list.events[1].generated);

    // A generated note gets its note-off from its length.
    CHECK(list.events[3].isNoteOn());
    CHECK(list.events[3].generated);
    CHECK(list.events[3].endBeat == Approx(3.5));
    CHECK(list.events[4].isNoteOff());
    CHECK(list.events[4].generated);
    CHECK(list.events[4].beat == Approx(3.5));
    CHECK(list.longestNoteBeats == Approx(1.5));

    // The controller is chased like an authored one.
    REQUIRE(list.controllers.size() == 1);
    CHECK(list.controllers.front().controller == 74);
}

TEST_CASE("A generated note-off or zero-length note is dropped", "[engine][clip][midi][3640]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    auto list = compileMidiEvents(clip, 0.0);
    magda::engine::addGeneratedEvents(list, {generatedNote(60, 0.0, 0.0), {1.0, 0x80, 60, 0, 0.0}});
    CHECK(list.events.empty());
}

TEST_CASE("Generated notes play on every loop pass", "[engine][clip][midi][3640]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 2.0);

    ClipLane lane{kTrack, {clip}};
    lane.generatedMidi[clip.id] = {generatedNote(62, 0.5, 1.0)};

    Rig rig;
    rig.publishLane(lane);

    Recorder recorder;
    rig.roll(0, blockOf(8.0) - 1, recorder);

    const auto ons = recorder.noteOns();
    REQUIRE(ons.size() == 4);
    for (std::size_t i = 0; i < ons.size(); ++i) {
        CHECK(ons[i].message.getNoteNumber() == 62);
        CHECK(ons[i].beat() == Approx(0.5 + static_cast<double>(i) * 2.0).margin(1e-9));
    }
    CHECK(recorder.hanging().empty());
}

TEST_CASE("Locating into a generated note strikes it", "[engine][clip][midi][3640]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    ClipLane lane{kTrack, {clip}};
    lane.generatedMidi[clip.id] = {generatedNote(64, 0.0, 6.0), generatedController(1, 50, 1.0)};

    Rig rig;
    rig.publishLane(lane);

    Recorder recorder;
    rig.locate(blockOf(3.0), recorder);
    REQUIRE(recorder.noteOns().size() == 1);
    CHECK(recorder.noteOns().front().message.getNoteNumber() == 64);
    REQUIRE(recorder.controllers().size() == 1);
    CHECK(recorder.controllers().front().message.getControllerValue() == 50);

    rig.roll(blockOf(3.0) + 1, blockOf(8.0), recorder);
    CHECK(recorder.hanging().empty());
}

TEST_CASE("A session slot plays its clip's generated events", "[engine][clip][midi][3640]") {
    auto clip = makeMidiClip(5, 0.0, 4.0);
    clip.view = magda::ClipView::Session;
    clip.sceneIndex = 0;

    ClipLane lane;
    lane.trackId = kTrack;
    lane.session.push_back(clip);
    lane.generatedMidi[clip.id] = {generatedNote(60, 1.0, 1.0)};

    const auto snapshot = compileClipSnapshot({lane}, {}, makeTempoMap());
    REQUIRE(snapshot.tracks.size() == 1);
    REQUIRE(snapshot.tracks.front().session.size() == 1);
    const auto& midi = snapshot.tracks.front().session.front().midi;
    REQUIRE(midi.size() == 1);
    REQUIRE(midi.front().events.events.size() == 2);
    CHECK(midi.front().events.events.front().generated);
}

TEST_CASE("A generated keyswitch plays before a note on its beat", "[engine][clip][midi][3640]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 1.0, 1.0));

    auto list = compileMidiEvents(clip, 0.0);
    magda::engine::addGeneratedEvents(list, {generatedNote(24, 1.0, 0.25)});

    REQUIRE(list.events.size() == 4);
    REQUIRE(list.events[0].isNoteOn());
    CHECK(list.events[0].generated);
    CHECK(list.events[0].data1 == 24);
    CHECK(list.events[1].isNoteOn());
    CHECK(list.events[1].data1 == 60);
}

TEST_CASE("A generated note under a clip note of its pitch does not cut it",
          "[engine][clip][midi][3640]") {
    SECTION("the generated note first") {
        auto clip = makeMidiClip(1, 0.0, 8.0);
        clip.midiNotes.push_back(note(60, 1.0, 3.0));
        ClipLane lane{kTrack, {clip}};
        lane.generatedMidi[clip.id] = {generatedNote(60, 0.0, 2.0)};

        auto list = compileMidiEvents(clip, 0.0);
        magda::engine::addGeneratedEvents(list, lane.generatedMidi[clip.id]);
        std::vector<double> offs;
        for (const auto& event : list.events)
            if (event.isNoteOff())
                offs.push_back(event.beat);
        REQUIRE(offs.size() == 1);
        CHECK(offs.front() == Approx(4.0));
        CHECK(list.events.front().endBeat == Approx(1.0));

        Rig rig;
        rig.publishLane(lane);
        Recorder recorder;
        rig.roll(0, blockOf(8.0) - 1, recorder);
        CHECK(recorder.hanging().empty());
        REQUIRE(recorder.noteOffs().size() == 1);
        CHECK(recorder.noteOffs().front().beat() == Approx(4.0).margin(1e-9));
    }

    SECTION("the clip note first") {
        auto clip = makeMidiClip(1, 0.0, 8.0);
        clip.midiNotes.push_back(note(60, 0.0, 4.0));
        ClipLane lane{kTrack, {clip}};
        lane.generatedMidi[clip.id] = {generatedNote(60, 1.0, 1.0)};

        Rig rig;
        rig.publishLane(lane);
        Recorder recorder;
        rig.roll(0, blockOf(8.0) - 1, recorder);
        CHECK(recorder.hanging().empty());
        REQUIRE(recorder.noteOffs().size() == 1);
        CHECK(recorder.noteOffs().front().beat() == Approx(2.0).margin(1e-9));
    }
}

TEST_CASE("A device's state is selected before the notes, and again on a locate",
          "[engine][clip][midi][3885]") {
    constexpr auto kSelect = magda::GeneratedMidiEvent::kStateSelect;
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(note(60, 4.0, 1.0));
    ClipLane lane{kTrack, {clip}};
    lane.generatedMidi[clip.id] = {{0.0, kSelect, 1, 0, 0.0, 700},
                                   {0.0, kSelect, 3, 0, 0.0, 701},
                                   {4.0, kSelect, 2, 0, 0.0, 700}};
    Rig rig;
    rig.publishLane(lane);

    const auto selects = [](const Recorder& recorder) {
        std::vector<std::pair<int, int>> out;
        for (const auto& entry : recorder.captured)
            if (const auto select = magda::StateSelectMessage::parse(
                    entry.message.getRawData(), entry.message.getRawDataSize()))
                out.emplace_back(select->device, select->state);
        return out;
    };
    using Selects = std::vector<std::pair<int, int>>;

    Recorder played;
    rig.roll(0, blockOf(8.0) - 1, played);
    CHECK(selects(played) == Selects{{700, 1}, {701, 3}, {700, 2}});
    const auto on = std::ranges::find_if(
        played.captured, [](const auto& entry) { return entry.message.isNoteOn(); });
    CHECK(on == played.captured.end() - 2);

    // Each device's own last state, not only the latest one.
    Recorder located;
    rig.locate(blockOf(6.0), located);
    auto chased = selects(located);
    std::ranges::sort(chased);
    CHECK(chased == Selects{{700, 2}, {701, 3}});
}

TEST_CASE("Each loop pass starts on the articulation held at the loop's start",
          "[engine][clip][midi][3885]") {
    auto clip = makeMidiClip(1, 0.0, 12.0);
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 2.0);
    magda::test::setMidiLoopLength(clip, 4.0);
    clip.extensionLanes[magda::articulations::kLaneId] = {{0.0, juce::var("Legato")},
                                                          {4.0, juce::var("Staccato")}};
    magda::TrackInfo track;
    track.articulationSet.articulations = {
        {"Legato", magda::ArticulationSwitch::KeySwitch, 24, 100},
        {"Staccato", magda::ArticulationSwitch::KeySwitch, 25, 100}};

    ClipLane lane{kTrack, {clip}};
    lane.generatedMidi[clip.id] = magda::articulations::playbackEvents(clip, track);
    Rig rig;
    rig.publishLane(lane);

    // Which key is down at each beat, whichever pass it falls in.
    const auto entry = clip.midiFold().anchorBeats;
    for (int beat = 0; beat < 12; ++beat) {
        CAPTURE(beat, entry);
        Recorder recorder;
        rig.roll(0, blockOf(beat + 0.5), recorder);
        int down = -1;
        for (const auto& event : recorder.captured)
            if (event.message.isNoteOn())
                down = event.message.getNoteNumber();
            else if (event.message.isNoteOff() && event.message.getNoteNumber() == down)
                down = -1;
        double content = entry + beat;
        while (content >= 6.0)
            content -= 4.0;
        CHECK(down == (content < 4.0 ? 24 : 25));
        rig.stop(blockOf(beat + 0.5) + 1, recorder);
        CHECK(recorder.hanging().empty());
    }
}

TEST_CASE("A muted note is not played", "[engine][clip][midi][3771]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.0, 1.0));
    auto muted = note(64, 1.0, 1.0);
    muted.muted = true;
    clip.midiNotes.push_back(muted);

    const auto list = compileMidiEvents(clip, 0.0);
    REQUIRE(list.events.size() == 2);
    CHECK(list.events[0].data1 == 60);
    CHECK(list.events[1].data1 == 60);
}

TEST_CASE("A muted glide does not put the clip on MPE channels", "[engine][clip][midi][3771]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes.push_back(note(60, 0.0, 1.0));
    auto glide = note(64, 1.0, 1.0);
    glide.pitchExpression = {MidiPitchExpressionPoint{0.0, 0.0},
                             MidiPitchExpressionPoint{1.0, 2.0}};
    glide.muted = true;
    clip.midiNotes.push_back(glide);

    CHECK_FALSE(compileMidiEvents(clip, 0.0).mpe);
}

// =============================================================================
// Multichannel racks (#3938)
// =============================================================================

namespace {

MidiNote channelNote(int pitch, double startBeat, double lengthBeats, int rackChannel) {
    auto out = note(pitch, startBeat, lengthBeats);
    out.rackChannel = rackChannel;
    return out;
}

/// Each note-on and note-off as it reaches the rack: on or off, the channel its tag names, pitch.
std::vector<std::tuple<bool, int, int>> taggedNotes(const Recorder& recorder) {
    std::vector<std::tuple<bool, int, int>> out;
    std::optional<magda::NoteTagMessage> tag;
    for (const auto& entry : recorder.captured) {
        const auto& message = entry.message;
        if (const auto read =
                magda::NoteTagMessage::parse(message.getRawData(), message.getRawDataSize())) {
            tag = read;
            continue;
        }
        if (!message.isNoteOnOrOff())
            continue;
        const bool isTagged = tag && tag->isFor(message.getChannel(), message.getNoteNumber());
        out.emplace_back(message.isNoteOn(), isTagged ? tag->value : -1, message.getNoteNumber());
        tag.reset();
    }
    return out;
}

/// The channels of @p lane's notes left sounding, by pitch and channel.
std::vector<std::pair<int, int>> soundingAfter(const Recorder& recorder) {
    std::vector<std::pair<int, int>> sounding;
    for (const auto& [on, channel, pitch] : taggedNotes(recorder)) {
        const auto key = std::pair{pitch, channel};
        if (on)
            sounding.push_back(key);
        else if (const auto found = std::ranges::find(sounding, key); found != sounding.end())
            sounding.erase(found);
        else
            sounding.emplace_back(-pitch, channel);
    }
    return sounding;
}

}  // namespace

TEST_CASE("The same pitch on two rack channels sounds twice and ends twice",
          "[engine][clip][midi][channels][3938]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes = {channelNote(60, 0.0, 4.0, 1), channelNote(60, 1.0, 1.0, 2),
                      channelNote(64, 1.0, 1.0, 2)};
    ClipLane lane{kTrack, {clip}};
    lane.rackChannels = {1, 2};
    Rig rig;
    rig.publishLane(lane);
    Recorder recorder;
    rig.roll(0, blockOf(8.0) - 1, recorder);

    const auto played = taggedNotes(recorder);
    CHECK(soundingAfter(recorder).empty());
    CHECK(std::ranges::count(played, std::tuple{true, 1, 60}) == 1);
    CHECK(std::ranges::count(played, std::tuple{true, 2, 60}) == 1);
    CHECK(std::ranges::count(played, std::tuple{true, 2, 64}) == 1);

    // The note of channel 2 ends at 2 and leaves the one of channel 1 sounding until 4.
    std::vector<double> offs;
    for (const auto& entry : recorder.noteOffs())
        if (entry.message.getNoteNumber() == 60)
            offs.push_back(entry.beat());
    REQUIRE(offs.size() == 2);
    CHECK(offs[0] == Approx(2.0).margin(1e-9));
    CHECK(offs[1] == Approx(4.0).margin(1e-9));
}

TEST_CASE("A locate inside a chord of two rack channels ends both",
          "[engine][clip][midi][channels][3938]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes = {channelNote(60, 0.0, 4.0, 1), channelNote(60, 0.0, 4.0, 2)};
    ClipLane lane{kTrack, {clip}};
    lane.rackChannels = {1, 2};
    Rig rig;
    rig.publishLane(lane);
    Recorder recorder;
    rig.roll(0, blockOf(1.0), recorder);
    CHECK(soundingAfter(recorder).size() == 2);
    rig.locate(blockOf(6.0), recorder);
    CHECK(soundingAfter(recorder).empty());
}

TEST_CASE("A note without a rack channel plays without a tag",
          "[engine][clip][midi][channels][3938]") {
    auto clip = makeMidiClip(1, 0.0, 4.0);
    clip.midiNotes = {channelNote(60, 0.0, 1.0, 0)};
    Rig rig;
    rig.publishLane(ClipLane{kTrack, {clip}});
    Recorder recorder;
    rig.roll(0, blockOf(4.0) - 1, recorder);
    REQUIRE(recorder.captured.size() == 2);
    CHECK(recorder.captured[0].message.isNoteOn());
    CHECK(recorder.captured[1].message.isNoteOff());
}
