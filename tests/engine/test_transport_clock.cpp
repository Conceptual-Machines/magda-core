// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "transport/TransportClock.hpp"

using magda::engine::SamplePosition;
using magda::engine::TempoMap;
using magda::engine::TransportClock;
using magda::engine::TransportSnapshot;

namespace {

constexpr double kSampleRate = 44100.0;

/// 120 bpm: a beat is half a second, 22050 samples, and a bar is four of them.
constexpr double kSamplesPerBeat = kSampleRate / 2.0;

/// A position on the transport's count, which is what the clock answers in.
SamplePosition at(std::int64_t sample) {
    return SamplePosition{sample};
}

Catch::Approx approx(double value) {
    return Catch::Approx(value).margin(1e-9);
}

/// Playing from a beat, with everything else left alone.
TransportSnapshot playing(double fromBeat, std::uint64_t generation = 1) {
    TransportSnapshot snapshot;
    snapshot.request.generation = generation;
    snapshot.request.playing = true;
    snapshot.request.positionBeat = fromBeat;
    return snapshot;
}

TransportSnapshot stopped(double atBeat, std::uint64_t generation = 1) {
    TransportSnapshot snapshot;
    snapshot.request.generation = generation;
    snapshot.request.positionBeat = atBeat;
    return snapshot;
}

/// Stopping without naming a position: the play state changes and nothing
/// else does.
TransportSnapshot halt(std::uint64_t generation) {
    TransportSnapshot snapshot;
    snapshot.request.generation = generation;
    snapshot.request.locate = false;
    return snapshot;
}

/// Every segment of one callback, as a value the checks can read twice.
struct Rendered {
    std::vector<TransportClock::Segment> segments;

    int totalSamples() const {
        auto total = 0;
        for (const auto& segment : segments)
            total += segment.block.numSamples;
        return total;
    }
};

Rendered advance(TransportClock& clock, const TransportSnapshot& snapshot, int numSamples) {
    Rendered rendered;
    for (const auto& segment : clock.advance(snapshot, kSampleRate, numSamples))
        rendered.segments.push_back(segment);
    return rendered;
}

/// What every callback owes, whatever it did in the middle: the samples the
/// device asked for, each covered once, in order.
void requireCovers(const Rendered& rendered, int numSamples) {
    REQUIRE(rendered.totalSamples() == numSamples);

    auto expected = 0;
    for (const auto& segment : rendered.segments) {
        REQUIRE(segment.startSample == expected);
        expected += segment.block.numSamples;
    }
}

}  // namespace

TEST_CASE("A stopped transport still renders, and stands still", "[engine][transport][clock]") {
    TransportClock clock;
    const auto snapshot = stopped(8.0);

    const auto first = advance(clock, snapshot, 512);
    requireCovers(first, 512);
    REQUIRE(first.segments.size() == 1);

    CHECK(!first.segments[0].block.playing);
    CHECK(first.segments[0].block.beats.start == approx(8.0));
    CHECK(first.segments[0].block.beats.end == approx(8.0));
    CHECK(clock.positionBeats() == approx(8.0));

    // Standing still is not a jump. The block after it continues the one
    // before, which is what keeps a device's tail ringing out into silence.
    const auto second = advance(clock, snapshot, 512);
    CHECK(second.segments[0].block.continuous);
    CHECK(clock.positionBeats() == approx(8.0));
}

TEST_CASE("The cursor moves at the rate the tempo says", "[engine][transport][clock]") {
    TransportClock clock;
    const auto snapshot = playing(0.0);

    const auto block = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat));
    REQUIRE(block.segments.size() == 1);

    CHECK(block.segments[0].block.playing);
    CHECK(block.segments[0].block.beats.start == approx(0.0));
    CHECK(block.segments[0].block.beats.end == approx(1.0));
    CHECK(clock.positionBeats() == approx(1.0));

    // Starting is a jump; carrying on is not.
    CHECK(!block.segments[0].block.continuous);
    CHECK(advance(clock, snapshot, 512).segments[0].block.continuous);
}

TEST_CASE("Punch boundaries cut recording at device samples", "[engine][transport][clock][punch]") {
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.punch = {
        .startBeat = 0.5, .endBeat = 1.0, .punchInEnabled = true, .punchOutEnabled = true};

    const auto block = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 1.5));
    requireCovers(block, static_cast<int>(kSamplesPerBeat * 1.5));
    REQUIRE(block.segments.size() == 3);
    CHECK_FALSE(block.segments[0].insidePunch);
    CHECK(block.segments[0].block.beats.end == approx(0.5));
    CHECK(block.segments[1].insidePunch);
    CHECK(block.segments[1].block.beats.end == approx(1.0));
    CHECK_FALSE(block.segments[2].insidePunch);
}

TEST_CASE("A punch boundary between samples is crossed once", "[engine][transport][clock][punch]") {
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.punch = {
        .startBeat = 0.50001, .endBeat = 2.0, .punchInEnabled = true, .punchOutEnabled = false};

    const auto block = advance(clock, snapshot, 12000);
    requireCovers(block, 12000);
    REQUIRE(block.segments.size() == 2);
    CHECK_FALSE(block.segments[0].insidePunch);
    CHECK(block.segments[1].insidePunch);
    CHECK(block.segments[1].startSample == 11026);

    auto changed = snapshot;
    changed.punch.startBeat = 0.25;
    const auto next = advance(clock, changed, 64);
    REQUIRE(next.segments.size() == 1);
    CHECK(next.segments[0].insidePunch);
}

TEST_CASE("Where the cursor lands does not depend on how the blocks were cut",
          "[engine][transport][clock]") {
    // The cursor is a function of the sample count rather than a sum of steps,
    // so this is exact equality rather than a tolerance: a clock that
    // accumulated per block would drift here and drift more the longer it ran.
    TransportClock whole, pieces;

    const auto snapshot = playing(0.0);
    for (auto i = 0; i < 100; ++i)
        advance(whole, snapshot, 512);

    for (auto i = 0; i < 100; ++i) {
        advance(pieces, snapshot, 128);
        advance(pieces, snapshot, 64);
        advance(pieces, snapshot, 256);
        advance(pieces, snapshot, 64);
    }

    CHECK(whole.positionBeats() == pieces.positionBeats());
}

TEST_CASE("A loop wrap cuts the callback rather than the timeline",
          "[engine][transport][clock][loop]") {
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.loop = {true, 0.0, 1.0};  // one beat: 22050 samples

    // Land 100 samples short of the loop end, then ask for a block that
    // crosses it.
    advance(clock, snapshot, static_cast<int>(kSamplesPerBeat) - 100);

    const auto crossing = advance(clock, snapshot, 512);
    requireCovers(crossing, 512);
    REQUIRE(crossing.segments.size() == 2);

    // Everything up to the loop end, then everything from the loop start. No
    // block straddles the wrap, so nothing downstream has to know it happened.
    CHECK(crossing.segments[0].block.numSamples == 100);
    CHECK(crossing.segments[0].block.beats.end == approx(1.0));
    CHECK(crossing.segments[0].block.continuous);

    CHECK(crossing.segments[1].startSample == 100);
    CHECK(crossing.segments[1].block.numSamples == 412);
    CHECK(crossing.segments[1].block.beats.start == approx(0.0));
    CHECK(!crossing.segments[1].block.continuous);

    // A wrap, which clips chase but no device is panicked for.
    CHECK(!crossing.segments[0].block.wrapped);
    CHECK(crossing.segments[1].block.wrapped);
    CHECK(!crossing.segments[1].block.owesPanic());

    CHECK(clock.loopWrapOverflows() == 0);

    const auto after = advance(clock, snapshot, 512);
    REQUIRE(after.segments.size() == 1);
    CHECK(!after.segments[0].block.wrapped);
}

TEST_CASE("A loop is entered from before it and left where it ends",
          "[engine][transport][clock][loop]") {
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.loop = {true, 2.0, 4.0};

    SECTION("playing into a loop from before it is not a wrap") {
        // Playback starts where it was asked to, two beats before the loop,
        // and runs straight through the loop start: a loop is a place the
        // timeline returns to, not a pen it is put in.
        const auto entering = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 2.5));
        REQUIRE(entering.segments.size() == 1);
        CHECK(entering.segments[0].block.beats.start == approx(0.0));
        CHECK(entering.segments[0].block.beats.end == approx(2.5));

        // Carrying on from there wraps at the end of the loop, not at its
        // start.
        const auto wrapping = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 2));
        REQUIRE(wrapping.segments.size() == 2);
        CHECK(wrapping.segments[0].block.beats.end == approx(4.0));
        CHECK(wrapping.segments[1].block.beats.start == approx(2.0));
    }

    SECTION("a cursor put down past the loop plays on") {
        // The loop catches what reaches its end. It does not collect a
        // playhead that was put down somewhere else entirely, because that
        // would be ignoring where the user pointed.
        auto located = playing(9.0, 2);
        located.loop = snapshot.loop;

        const auto block = advance(clock, located, 512);
        CHECK(block.segments[0].block.beats.start == approx(9.0));
        CHECK(block.segments[0].block.beats.end > 9.0);
    }

    SECTION("a cursor put down on the loop end plays on (#3685)") {
        auto located = playing(4.0, 2);
        located.loop = snapshot.loop;

        const auto block = advance(clock, located, 512);
        REQUIRE(block.segments.size() == 1);
        CHECK(block.segments[0].block.beats.start == approx(4.0));
        CHECK(block.segments[0].block.beats.end > 4.0);
        CHECK(clock.positionBeats() > 4.0);

        const auto next = advance(clock, located, 512);
        REQUIRE(next.segments.size() == 1);
        CHECK(next.segments[0].block.beats.start == approx(block.segments[0].block.beats.end));
        CHECK(next.segments[0].block.continuous);
    }

    SECTION("a cursor put down just before the loop end wraps when it reaches it") {
        auto located = playing(4.0 - 0.25, 2);
        located.loop = snapshot.loop;

        const auto block = advance(clock, located, static_cast<int>(kSamplesPerBeat));
        REQUIRE(block.segments.size() == 2);
        CHECK(block.segments[0].block.beats.end == approx(4.0));
        CHECK(block.segments[1].block.beats.start == approx(2.0));
    }

    SECTION("a loop dragged behind the cursor leaves it playing") {
        advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 3));
        REQUIRE(clock.positionBeats() == approx(3.0));

        // Same generation: nothing was requested, the loop was dragged.
        auto moved = snapshot;
        moved.loop = {true, 0.0, 1.0};

        const auto block = advance(clock, moved, 512);
        CHECK(block.segments[0].block.beats.start == approx(3.0));
        CHECK(block.segments[0].block.continuous);
    }

    SECTION("a loop dragged around the cursor catches it at the new end") {
        advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 3));

        auto moved = snapshot;
        moved.loop = {true, 0.0, 3.5};

        const auto block = advance(clock, moved, static_cast<int>(kSamplesPerBeat));
        REQUIRE(block.segments.size() == 2);
        CHECK(block.segments[0].block.beats.end == approx(3.5));
        CHECK(block.segments[1].block.beats.start == approx(0.0));
        CHECK(!block.segments[1].block.continuous);
    }
}

TEST_CASE("Count-in holds the play position while it counts",
          "[engine][transport][clock][countin][2949]") {
    TransportClock clock;
    auto snapshot = playing(4.0);
    snapshot.request.countInBeats = 2.0;
    snapshot.loop = {true, 4.0, 8.0};

    SECTION("the timeline stands still and only the count runs") {
        const auto opening = advance(clock, snapshot, 512);

        // Nothing before the start is heard: pre-roll is punch-in's job.
        REQUIRE(opening.segments.size() == 1);
        const auto& segment = opening.segments[0];
        CHECK(segment.countingIn);
        CHECK(!segment.block.playing);
        CHECK(segment.block.beats.start == approx(4.0));
        CHECK(segment.block.beats.end == approx(4.0));
        CHECK(segment.count.playing);
        CHECK(segment.count.beats.start == approx(2.0));
        CHECK(clock.positionBeats() == approx(4.0));
    }

    SECTION("the loop does not touch a count-in") {
        auto late = playing(9.0, 2);
        late.request.countInBeats = 4.0;
        late.loop = {true, 0.0, 6.0};

        advance(clock, late, static_cast<int>(kSamplesPerBeat * 3));
        CHECK(clock.positionBeats() == approx(9.0));
    }

    SECTION("the callback is cut where the count-in ends") {
        // Land 100 samples short of the end of the count.
        advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 2) - 100);

        const auto crossing = advance(clock, snapshot, 512);
        requireCovers(crossing, 512);
        REQUIRE(crossing.segments.size() == 2);

        CHECK(crossing.segments[0].countingIn);
        CHECK(crossing.segments[0].block.numSamples == 100);
        CHECK(crossing.segments[0].count.beats.end == approx(4.0));
        CHECK(!crossing.segments[1].countingIn);
        CHECK(crossing.segments[1].block.playing);
        CHECK(crossing.segments[1].block.beats.start == approx(4.0));

        // The timeline starts here rather than continuing anything, and it is
        // a start rather than a jump.
        CHECK(!crossing.segments[1].block.continuous);
        CHECK(crossing.segments[1].block.started);
        CHECK(!crossing.segments[0].block.started);
    }

    SECTION("only the first rolling block is a start") {
        advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 2) + 64);
        const auto next = advance(clock, snapshot, 64);
        CHECK(!next.segments[0].block.started);
    }

    SECTION("the loop takes over once the count-in is done") {
        // Two beats of count, the loop's four beats, and half a beat back
        // inside it.
        const auto rendered = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 6.5));

        REQUIRE(rendered.segments.size() == 3);
        CHECK(clock.positionBeats() == approx(4.5));
    }
}

TEST_CASE("A start is not a jump", "[engine][transport][clock][2949]") {
    TransportClock clock;

    const auto opening = advance(clock, playing(4.0, 1), 64);
    CHECK(!opening.segments[0].block.continuous);
    CHECK(opening.segments[0].block.started);

    // A locate while rolling is the jump a device is panicked for.
    const auto located = advance(clock, playing(8.0, 2), 64);
    CHECK(!located.segments[0].block.continuous);
    CHECK(!located.segments[0].block.started);

    advance(clock, halt(3), 64);
    const auto again = advance(clock, playing(8.0, 4), 64);
    CHECK(again.segments[0].block.started);
}

TEST_CASE("Editing the tempo moves the seconds, not the beat",
          "[engine][transport][clock][tempo]") {
    TransportClock clock;
    const auto snapshot = playing(0.0);

    advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 2));
    REQUIRE(clock.positionBeats() == approx(2.0));

    // Same request, half the tempo. The cursor is on beat 2 and stays there;
    // what changed is how long the next beat takes.
    auto slower = snapshot;
    slower.tempo = TempoMap({{0.0, 60.0, 0.0f}}, {});

    const auto block = advance(clock, slower, static_cast<int>(kSampleRate));
    CHECK(block.segments[0].block.beats.start == approx(2.0));
    CHECK(block.segments[0].block.beats.end == approx(3.0));

    // Not a jump. Nothing about the timeline broke: a beat is where it always
    // was, and only its arrival time moved.
    CHECK(block.segments[0].block.continuous);
}

TEST_CASE("A callback that crosses a tempo step runs straight through it",
          "[engine][transport][clock][tempo]") {
    // 120 held to beat 2, then 60. Two changes at the one beat, which is how a
    // step is written rather than a ramp to it (TempoMap.hpp).
    //
    // The callback used to be cut here, so that everything inside a block sat
    // on one straight line and so that a modifier reading one bpm per block
    // read the right one. Placement goes through the map now (#2336) and a
    // modifier advances by the beats the block covers (#2340), so a step is no
    // longer a reason to end a segment.
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.tempo = TempoMap({{0.0, 120.0, 0.0f}, {2.0, 120.0, 0.0f}, {2.0, 60.0, 0.0f}}, {});

    // A whole beat before the step, so it lands in the middle of the callback.
    advance(clock, snapshot, static_cast<int>(kSamplesPerBeat));

    const auto rendered = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 2));

    requireCovers(rendered, static_cast<int>(kSamplesPerBeat * 2));
    REQUIRE(rendered.segments.size() == 1);

    // One beat at 120 and then half of one at 60. The beats the block covers
    // are the map's answer for it, which is what a modifier reads: the opening
    // tempo alone would have said two.
    CHECK(rendered.segments[0].block.beats.start == approx(1.0));
    CHECK(rendered.segments[0].block.beats.end == approx(2.5));
    CHECK(rendered.segments[0].block.numSamples == static_cast<int>(kSamplesPerBeat * 2));

    // Not a jump. Audio flows straight through a tempo change, so an op that
    // reset here would invent a gap the transport never asked for.
    CHECK(rendered.segments[0].block.continuous);
}

TEST_CASE("One tempo throughout cuts nothing", "[engine][transport][clock][tempo]") {
    // What is left ending a segment is a loop wrap and the end of a count-in. A
    // project at one tempo has neither, so a callback is one segment however
    // long it is.
    TransportClock clock;
    const auto snapshot = playing(0.0);

    const auto rendered = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 8));

    requireCovers(rendered, static_cast<int>(kSamplesPerBeat * 8));
    CHECK(rendered.segments.size() == 1);
}

TEST_CASE("Monotonic samples count what the transport rolled",
          "[engine][transport][clock][samples]") {
    TransportClock clock;
    const auto snapshot = playing(0.0);

    CHECK(clock.monotonicSamples() == at(0));

    const auto first = advance(clock, snapshot, 512);
    CHECK(first.segments[0].block.monotonicSamples.start == at(0));
    CHECK(first.segments[0].block.monotonicSamples.end == at(512));
    CHECK(clock.monotonicSamples() == at(512));

    // Picks up where the last block left off, so two blocks are adjacent on
    // this axis whatever the timeline did between them.
    const auto second = advance(clock, snapshot, 512);
    CHECK(second.segments[0].block.monotonicSamples.start == at(512));
    CHECK(clock.monotonicSamples() == at(1024));
}

TEST_CASE("A stopped transport rolls no samples", "[engine][transport][clock][samples]") {
    // A stopped block still renders, so tails ring out, but nothing played:
    // the count stands still for the same reason the timeline does.
    TransportClock clock;

    advance(clock, playing(0.0), 512);
    REQUIRE(clock.monotonicSamples() == at(512));

    const auto rendered = advance(clock, halt(2), 512);

    CHECK(rendered.segments[0].block.monotonicSamples.start == at(512));
    CHECK(rendered.segments[0].block.monotonicSamples.end == at(512));
    CHECK(clock.monotonicSamples() == at(512));
}

TEST_CASE("Nothing that moves the cursor moves the sample count",
          "[engine][transport][clock][samples]") {
    // The point of the axis. A wrap takes the timeline back and a locate puts
    // it anywhere, and neither is a thing that unplays a sample.
    TransportClock clock;

    auto looping = playing(0.0);
    looping.loop = {true, 0.0, 1.0};

    // Several beats' worth at 120 bpm, so the loop wraps more than once.
    constexpr auto kSamples = static_cast<int>(kSamplesPerBeat * 3);

    const auto wrapped = advance(clock, looping, kSamples);
    requireCovers(wrapped, kSamples);

    // Cut into pieces by the wraps, and the pieces are adjacent: the count
    // carries across a boundary the timeline does not.
    for (std::size_t i = 1; i < wrapped.segments.size(); ++i)
        CHECK(wrapped.segments[i].block.monotonicSamples.start ==
              wrapped.segments[i - 1].block.monotonicSamples.end);

    CHECK(clock.monotonicSamples() == at(kSamples));

    // A locate backwards, which is where a beat-counting axis would go back.
    const auto located = advance(clock, playing(0.0, 2), 512);

    CHECK(located.segments[0].block.monotonicSamples.start == at(kSamples));
    CHECK(clock.monotonicSamples() == at(kSamples + 512));
}

TEST_CASE("A request is applied once", "[engine][transport][clock]") {
    TransportClock clock;
    const auto snapshot = playing(2.0);

    advance(clock, snapshot, 512);
    const auto second = advance(clock, snapshot, 512);

    // Republishing the same request does not drag the cursor back to where
    // playback started, which is what would happen if the position were read
    // every block rather than the generation.
    CHECK(second.segments[0].block.beats.start > 2.0);
    CHECK(second.segments[0].block.continuous);

    SECTION("a new one relocates and says so") {
        const auto located = advance(clock, playing(16.0, 2), 512);
        CHECK(located.segments[0].block.beats.start == approx(16.0));
        CHECK(!located.segments[0].block.continuous);
    }

    SECTION("stopping where the cursor already is is not a jump") {
        const auto at = clock.positionBeats();
        const auto halted = advance(clock, stopped(at, 3), 512);

        CHECK(!halted.segments[0].block.playing);
        CHECK(halted.segments[0].block.continuous);
    }
}

TEST_CASE("Stopping does not have to say where", "[engine][transport][clock]") {
    TransportClock clock;

    advance(clock, playing(0.0), 512);
    advance(clock, playing(0.0), 512);
    const auto at = clock.positionBeats();

    // The publisher cannot name where the cursor is: whatever it read from
    // positionBeats() is a callback out of date by the time the request lands.
    // Naming a stale position would step the cursor back and read as a jump,
    // so a stop says nothing about position at all.
    const auto halted = advance(clock, halt(2), 512);

    CHECK(!halted.segments[0].block.playing);
    CHECK(halted.segments[0].block.beats.start == approx(at));
    CHECK(clock.positionBeats() == approx(at));
    CHECK(halted.segments[0].block.continuous);

    SECTION("and playing again from there does not have to either") {
        auto resumed = halt(3);
        resumed.request.playing = true;

        const auto block = advance(clock, resumed, 512);
        CHECK(block.segments[0].block.beats.start == approx(at));

        // Starting is a jump wherever it starts from.
        CHECK(!block.segments[0].block.continuous);
    }
}

TEST_CASE("A change of sample rate keeps the position it was given", "[engine][transport][clock]") {
    TransportClock clock;
    const auto snapshot = playing(0.0);

    clock.advance(snapshot, kSampleRate, static_cast<int>(kSamplesPerBeat));
    REQUIRE(clock.positionBeats() == approx(1.0));

    // The anchor is a position in seconds, which survives the device changing
    // under it; the sample count taken at the old rate does not.
    clock.advance(snapshot, 48000.0, 24000);
    CHECK(clock.positionBeats() == approx(2.0));
}

TEST_CASE("A loop too short to render is reported, not silently dropped",
          "[engine][transport][clock][loop]") {
    TransportClock clock;
    auto snapshot = playing(0.0);

    // Around ten samples of loop, against a callback of five hundred: more
    // wraps than there are segments to render them as.
    snapshot.loop = {true, 0.0, 10.0 / kSamplesPerBeat};

    const auto block = advance(clock, snapshot, 512);

    // The callback is still covered exactly. What is lost is the wrapping, and
    // the count is what says so.
    requireCovers(block, 512);
    CHECK(clock.loopWrapOverflows() > 0);

    SECTION("including one whose end is not a sample away from its start") {
        // Short enough that the wrap lands where it started: the count of
        // samples to the loop end comes back zero however many times the
        // cursor is put back at the top. Without that zero reaching the
        // fallback, the callback renders straight through with nothing
        // counted, and the cursor ends past the end where no later callback
        // will wrap it.
        TransportClock tiny;
        auto degenerate = playing(0.0);
        degenerate.loop = {true, 0.0, 0.005 / kSamplesPerBeat};

        const auto first = advance(tiny, degenerate, 512);
        requireCovers(first, 512);
        CHECK(tiny.loopWrapOverflows() == 1);

        const auto second = advance(tiny, degenerate, 512);
        requireCovers(second, 512);
        CHECK(second.segments[0].block.beats.start == approx(0.0));
        CHECK(tiny.loopWrapOverflows() == 2);
    }

    SECTION("and it costs one callback, not every callback after it") {
        // Rendering the remainder straight through leaves the cursor past the
        // loop end, which is also where a cursor located beyond the loop sits.
        // Without putting it back, the next callback would read it as one that
        // was put there on purpose and never wrap again.
        const auto next = advance(clock, snapshot, 512);

        requireCovers(next, 512);
        CHECK(next.segments.size() > 1);
        CHECK(next.segments[0].block.beats.start == approx(0.0));
    }
}

TEST_CASE("The monotonic beat counts what was rolled through, not where the cursor is",
          "[engine][transport][clock][monotonic]") {
    // The third face of the instant (#2300). Beats say where the material is,
    // seconds say how much audio went by, and this says how much musical time
    // the transport has actually run through. A queued launch names a position
    // in this domain because it is the only one a loop cannot take back.
    TransportClock clock;

    SECTION("it advances with the timeline while nothing wraps") {
        const auto snapshot = playing(0.0);
        const auto block = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat) * 2);

        REQUIRE(block.segments.size() == 1);
        CHECK(block.segments[0].block.monotonicBeats.start == approx(0.0));
        CHECK(block.segments[0].block.monotonicBeats.end == approx(2.0));
        CHECK(clock.monotonicBeat() == approx(2.0));
    }

    SECTION("a loop wrap takes the timeline back and leaves this alone") {
        auto snapshot = playing(0.0);
        snapshot.loop = {true, 0.0, 2.0};

        // Five beats of playing through a two-beat loop. The cursor has been
        // round twice and is a beat into its third pass; this has counted
        // every beat of it. Five rather than six so the cursor lands inside
        // the loop rather than exactly on its end, which is where a wrap has
        // been decided but not yet taken.
        for (auto i = 0; i < 5; ++i)
            advance(clock, snapshot, static_cast<int>(kSamplesPerBeat));

        CHECK(clock.positionBeats() == approx(1.0));
        CHECK(clock.monotonicBeat() == approx(5.0));
    }

    SECTION("it never goes backwards across a wrap inside one callback") {
        auto snapshot = playing(0.0);
        snapshot.loop = {true, 0.0, 1.0};

        // A callback long enough to wrap: the timeline segments run 0->1 then
        // 0->..., and the monotonic ones have to run on end to end.
        const auto block = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat) * 2);
        REQUIRE(block.segments.size() >= 2);

        auto previous = -1.0;
        for (const auto& segment : block.segments) {
            CHECK(segment.block.monotonicBeats.start >= previous);
            CHECK(segment.block.monotonicBeats.end >= segment.block.monotonicBeats.start);
            previous = segment.block.monotonicBeats.end;
        }

        CHECK(clock.monotonicBeat() == approx(2.0));
    }

    SECTION("a locate moves the cursor and does not rewind this") {
        advance(clock, playing(8.0, 1), static_cast<int>(kSamplesPerBeat));
        CHECK(clock.monotonicBeat() == approx(1.0));

        // Back to the top of the timeline, which is a jump the cursor takes
        // and this does not: a launch queued for two beats from now must not
        // be satisfied by somebody seeking.
        advance(clock, playing(0.0, 2), static_cast<int>(kSamplesPerBeat));

        CHECK(clock.positionBeats() == approx(1.0));
        CHECK(clock.monotonicBeat() == approx(2.0));
    }

    SECTION("a stopped block does not advance it") {
        advance(clock, playing(0.0, 1), static_cast<int>(kSamplesPerBeat));
        const auto rolled = clock.monotonicBeat();

        const auto block = advance(clock, halt(2), 512);
        REQUIRE(block.segments.size() == 1);

        CHECK(block.segments[0].block.monotonicBeats.start == approx(rolled));
        CHECK(block.segments[0].block.monotonicBeats.end == approx(rolled));
        CHECK(clock.monotonicBeat() == approx(rolled));
    }

    SECTION("it does not depend on how the callbacks were cut") {
        TransportClock whole, pieces;
        const auto snapshot = playing(0.0);

        for (auto i = 0; i < 100; ++i)
            advance(whole, snapshot, 512);

        for (auto i = 0; i < 100; ++i) {
            advance(pieces, snapshot, 128);
            advance(pieces, snapshot, 64);
            advance(pieces, snapshot, 256);
            advance(pieces, snapshot, 64);
        }

        CHECK(whole.monotonicBeat() == approx(pieces.monotonicBeat()));
    }
}

TEST_CASE("The monotonic seconds count rendered time, not converted beats",
          "[engine][transport][clock][monotonic]") {
    // The fourth face (#2324), and the one a run measures its own length in.
    // The alternative was asking a tempo map how far apart two beats are, and a
    // map answers where a beat is.
    TransportClock clock;

    /// The seconds a whole number of samples lasts, which is what this counts.
    const auto secondsOf = [](int samples) { return samples / kSampleRate; };

    SECTION("it advances by the samples rendered") {
        const auto snapshot = playing(0.0);
        const auto block = advance(clock, snapshot, 512);

        REQUIRE(block.segments.size() == 1);
        CHECK(block.segments[0].block.monotonicSeconds.start == approx(0.0));
        CHECK(block.segments[0].block.monotonicSeconds.end == approx(secondsOf(512)));
        CHECK(clock.monotonicSeconds() == approx(secondsOf(512)));
    }

    SECTION("a tempo edit changes the beats and not this") {
        auto fast = playing(0.0);
        auto slow = playing(0.0);
        slow.tempo = TempoMap({{0.0, 60.0, 0.0f}}, {});

        advance(clock, fast, 4096);
        const auto afterFast = clock.monotonicSeconds();

        advance(clock, slow, 4096);

        // Half the musical time and the same wall-clock time: same samples.
        CHECK(afterFast == approx(secondsOf(4096)));
        CHECK(clock.monotonicSeconds() == approx(secondsOf(8192)));
    }

    SECTION("a loop wrap takes the timeline back and leaves this alone") {
        auto snapshot = playing(0.0);
        snapshot.loop = {true, 0.0, 2.0};

        for (auto i = 0; i < 5; ++i)
            advance(clock, snapshot, static_cast<int>(kSamplesPerBeat));

        CHECK(clock.positionBeats() == approx(1.0));
        CHECK(clock.monotonicSeconds() == approx(secondsOf(static_cast<int>(kSamplesPerBeat) * 5)));
    }

    SECTION("it never goes backwards across a wrap inside one callback") {
        auto snapshot = playing(0.0);
        snapshot.loop = {true, 0.0, 1.0};

        const auto block = advance(clock, snapshot, static_cast<int>(kSamplesPerBeat) * 2);
        REQUIRE(block.segments.size() >= 2);

        auto previous = -1.0;
        auto rendered = 0;
        for (const auto& segment : block.segments) {
            CHECK(segment.block.monotonicSeconds.start >= previous);
            CHECK(segment.block.monotonicSeconds.end >= segment.block.monotonicSeconds.start);
            previous = segment.block.monotonicSeconds.end;
            rendered += segment.block.numSamples;
        }

        // Exactly the callback: the pieces share the samples out, none twice.
        CHECK(clock.monotonicSeconds() == approx(secondsOf(rendered)));
    }

    SECTION("a locate moves the cursor and does not rewind this") {
        advance(clock, playing(8.0, 1), static_cast<int>(kSamplesPerBeat));
        advance(clock, playing(0.0, 2), static_cast<int>(kSamplesPerBeat));

        CHECK(clock.positionBeats() == approx(1.0));
        CHECK(clock.monotonicSeconds() == approx(secondsOf(static_cast<int>(kSamplesPerBeat) * 2)));
    }

    SECTION("a count-in is time the transport rolled through") {
        auto snapshot = playing(0.0);
        snapshot.request.countInBeats = 2.0;

        advance(clock, snapshot, static_cast<int>(kSamplesPerBeat) * 3);

        // The timeline holds through a count-in, but time still passes.
        CHECK(clock.monotonicSeconds() == approx(secondsOf(static_cast<int>(kSamplesPerBeat) * 3)));
    }

    SECTION("a stopped block does not advance it") {
        advance(clock, playing(0.0, 1), static_cast<int>(kSamplesPerBeat));
        const auto rolled = clock.monotonicSeconds();

        const auto block = advance(clock, halt(2), 512);
        REQUIRE(block.segments.size() == 1);

        CHECK(block.segments[0].block.monotonicSeconds.start == approx(rolled));
        CHECK(block.segments[0].block.monotonicSeconds.end == approx(rolled));
        CHECK(clock.monotonicSeconds() == approx(rolled));
    }

    SECTION("it does not depend on how the callbacks were cut") {
        TransportClock whole, pieces;
        const auto snapshot = playing(0.0);

        for (auto i = 0; i < 100; ++i)
            advance(whole, snapshot, 512);

        for (auto i = 0; i < 100; ++i) {
            advance(pieces, snapshot, 128);
            advance(pieces, snapshot, 64);
            advance(pieces, snapshot, 256);
            advance(pieces, snapshot, 64);
        }

        CHECK(whole.monotonicSeconds() == approx(pieces.monotonicSeconds()));
    }
}

TEST_CASE("The sync point pairs the cursor with the monotonic count",
          "[engine][transport][clock][launch]") {
    TransportClock clock;
    const auto snapshot = playing(0.0);

    // Two beats in: the cursor and the count agree, because nothing has moved
    // the cursor yet.
    advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 2));

    const auto rolled = clock.syncPoint();
    CHECK(rolled.beat == approx(2.0));
    CHECK(rolled.monotonicBeat == approx(2.0));
    CHECK(rolled.beat == approx(clock.positionBeats()));

    // A boundary ahead of the cursor is that far ahead on the count too: the
    // pairing is an offset, not a conversion.
    CHECK(rolled.monotonicAt(4.0) == approx(4.0));
}

TEST_CASE("A loop wrap leaves the sync point's two faces a loop apart",
          "[engine][transport][clock][launch][loop]") {
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.loop = {true, 0.0, 1.0};

    // Three passes and a bit, so the count is three beats past the cursor.
    advance(clock, snapshot, static_cast<int>(kSamplesPerBeat * 3.5));

    const auto wrapped = clock.syncPoint();
    CHECK(wrapped.beat == approx(0.5));
    CHECK(wrapped.monotonicBeat == approx(3.5));

    // The pair is what makes this answerable at all: the next bar line is a
    // timeline beat, and what the launcher queues is a monotonic one. Reading
    // the cursor from this block and the count from the one before would put
    // the launch a whole pass in the past.
    CHECK(wrapped.monotonicAt(1.0) == approx(4.0));
    CHECK(wrapped.monotonicAt(wrapped.beat) == approx(wrapped.monotonicBeat));
}

TEST_CASE("A stopped transport publishes the cursor it stands on",
          "[engine][transport][clock][launch]") {
    TransportClock clock;

    advance(clock, stopped(8.0), 512);

    // A launch asked for while stopped is quantized against this, so the
    // cursor has to be the one the transport would start from.
    const auto standing = clock.syncPoint();
    CHECK(standing.beat == approx(8.0));
    CHECK(standing.monotonicBeat == approx(0.0));
}

TEST_CASE("A loop whose end is not a whole sample away still wraps",
          "[engine][transport][clock][loop]") {
    // Four beats at 175 bpm and 48 kHz is 65828.57 samples. Rounding the cut
    // up put one sample past the loop end into the block, and the wrap then
    // took the cursor for one put there on purpose and let it run (#2691).
    constexpr double kRate = 48000.0;
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.tempo = TempoMap(
        {magda::engine::TempoChange{.startBeat = 0.0, .bpm = 175.0}},
        {magda::engine::TimeSignatureChange{.startBeat = 0.0, .numerator = 4, .denominator = 4}});
    snapshot.loop = {true, 0.0, 4.0};

    const auto samplesPerBeat = kRate * 60.0 / 175.0;
    const auto blocks = static_cast<int>(std::ceil(12.5 * samplesPerBeat / 512.0));
    auto wraps = 0;
    for (auto block = 0; block < blocks; ++block) {
        for (const auto& segment : clock.advance(snapshot, kRate, 512)) {
            REQUIRE(segment.block.beats.end <= 4.0 + 1.0e-9);
            if (block > 0 && !segment.block.continuous)
                ++wraps;
        }
        REQUIRE(clock.positionBeats() < 4.0 + 1.0e-9);
    }
    CHECK(wraps == 3);
    CHECK(clock.loopWrapOverflows() == 0);
}

TEST_CASE("A carried locate the clock already took is not taken again",
          "[engine][transport][2786]") {
    // The host carries a locate the callback has not acknowledged into the next request, and the
    // callback can take the original in between. Taking the carried copy too would step the
    // cursor back to where it started and play that stretch twice.
    TransportClock clock;

    auto located = playing(8.0, 1);
    located.request.locateId = 7;
    advance(clock, located, 512);
    const auto after = clock.positionBeats();
    REQUIRE(after == approx(8.0 + 512.0 / kSamplesPerBeat));

    auto carried = playing(8.0, 2);
    carried.request.locateId = 7;
    advance(clock, carried, 512);
    CHECK(clock.positionBeats() == approx(after + 512.0 / kSamplesPerBeat));

    // A new locate to the same place is a new id, and is taken.
    auto again = playing(8.0, 3);
    again.request.locateId = 8;
    advance(clock, again, 512);
    CHECK(clock.positionBeats() == approx(8.0 + 512.0 / kSamplesPerBeat));
}

TEST_CASE("A copy of the clock's core predicts its blocks and publishes nothing",
          "[engine][transport][clock][1898]") {
    // The render-ahead runs a copy forward over the callbacks to come (#1898): what it predicts
    // has to be what the clock then does, and running it must not move the playhead.
    TransportClock clock;
    auto snapshot = playing(0.0);
    snapshot.loop = {true, 0.0, 1.0};
    advance(clock, snapshot, 512);

    auto ahead = clock.core();
    std::vector<magda::engine::ClockCore::Segment> predicted;
    for (int callback = 0; callback < 100; ++callback)
        for (const auto& segment : ahead.advance(snapshot, kSampleRate, 512))
            predicted.push_back(segment);
    CHECK(clock.positionBeats() == approx(clock.core().positionBeat()));
    CHECK(ahead.positionBeat() != approx(clock.positionBeats()));

    std::vector<TransportClock::Segment> actual;
    for (int callback = 0; callback < 100; ++callback)
        for (const auto& segment : advance(clock, snapshot, 512).segments)
            actual.push_back(segment);

    REQUIRE(actual.size() == predicted.size());
    CHECK(actual.size() > 100);  // the loop wrapped inside callbacks
    for (std::size_t i = 0; i < actual.size(); ++i) {
        const auto& a = actual[i];
        const auto& p = predicted[i];
        CHECK(a.block.numSamples == p.block.numSamples);
        CHECK(a.block.playing == p.block.playing);
        CHECK(a.block.started == p.block.started);
        CHECK(a.block.continuous == p.block.continuous);
        CHECK(a.block.beats.start == p.block.beats.start);
        CHECK(a.block.beats.end == p.block.beats.end);
        CHECK(a.block.seconds.start == p.block.seconds.start);
        CHECK(a.block.seconds.end == p.block.seconds.end);
        CHECK(a.block.monotonicBeats.start == p.block.monotonicBeats.start);
        CHECK(a.block.monotonicBeats.end == p.block.monotonicBeats.end);
        CHECK(a.block.monotonicSeconds.end == p.block.monotonicSeconds.end);
        CHECK(a.block.monotonicSamples.start == p.block.monotonicSamples.start);
        CHECK(a.block.monotonicSamples.end == p.block.monotonicSamples.end);
        CHECK(a.startSample == p.startSample);
        CHECK(a.countingIn == p.countingIn);
        CHECK(a.insidePunch == p.insidePunch);
    }
    CHECK(clock.positionBeats() == approx(ahead.positionBeat()));
}

// ---------------------------------------------------------------------------
// Following an external session's phase: Ableton Link (#3188).
// ---------------------------------------------------------------------------

namespace {

using magda::engine::PhaseReference;

Rendered advance(TransportClock& clock, const TransportSnapshot& snapshot, int numSamples,
                 const PhaseReference& phase) {
    Rendered rendered;
    for (const auto& segment : clock.advance(snapshot, kSampleRate, numSamples, &phase))
        rendered.segments.push_back(segment);
    return rendered;
}

}  // namespace

TEST_CASE("A start waits for the session to reach the cursor's phase",
          "[engine][transport][clock][link]") {
    TransportClock clock;

    // The session is a beat into its bar and the cursor is on a downbeat: three beats to wait.
    const auto rendered = advance(clock, playing(0.0), 70000, {.beat = 1.0, .quantum = 4.0});
    requireCovers(rendered, 70000);
    REQUIRE(rendered.segments.size() == 2);

    const auto& wait = rendered.segments[0];
    CHECK(wait.waitingForPhase);
    CHECK(!wait.block.playing);
    CHECK(wait.block.numSamples == static_cast<int>(3 * kSamplesPerBeat));
    CHECK(wait.block.beats.start == approx(0.0));
    CHECK(wait.block.beats.end == approx(0.0));

    const auto& start = rendered.segments[1];
    CHECK(!start.waitingForPhase);
    CHECK(start.block.playing);
    CHECK(start.block.started);
    CHECK(!start.block.continuous);
    CHECK(start.block.beats.start == approx(0.0));
}

TEST_CASE("A start already in phase rolls at once", "[engine][transport][clock][link]") {
    TransportClock clock;
    const auto rendered = advance(clock, playing(6.0), 512, {.beat = 10.0, .quantum = 4.0});
    REQUIRE(rendered.segments.size() == 1);
    CHECK(rendered.segments[0].block.playing);
    CHECK(!clock.isWaitingForPhase());
}

TEST_CASE("Stopping while waiting gives the wait up", "[engine][transport][clock][link]") {
    TransportClock clock;
    advance(clock, playing(0.0), 512, {.beat = 1.0, .quantum = 4.0});
    REQUIRE(clock.isWaitingForPhase());

    advance(clock, halt(2), 512, {.beat = 1.1, .quantum = 4.0});
    CHECK(!clock.isWaitingForPhase());
    CHECK(!clock.isPlaying());
}

TEST_CASE("Drift is measured, small drift left for the tempo map, a large one jumped",
          "[engine][transport][clock][link]") {
    TransportClock clock;
    const auto start = playing(0.0);
    advance(clock, start, 512, {.beat = 0.0, .quantum = 4.0});
    const auto at = clock.positionBeats();

    SECTION("a few milliseconds is reported and the cursor carries on") {
        // 0.01 beat at 120 bpm is 5 ms, inside the jump threshold.
        const auto rendered = advance(clock, start, 512, {.beat = at + 0.01, .quantum = 4.0});
        CHECK(clock.phaseError() == Catch::Approx(0.01).margin(1e-6));
        CHECK(rendered.segments[0].block.beats.start == approx(at));
        CHECK(rendered.segments[0].block.continuous);
    }

    SECTION("further out, the cursor jumps into phase") {
        const auto rendered = advance(clock, start, 512, {.beat = at + 0.2, .quantum = 4.0});
        CHECK(rendered.segments[0].block.beats.start == approx(at + 0.2));
        CHECK(!rendered.segments[0].block.continuous);
        CHECK(clock.phaseError() == approx(0.0));
    }

    SECTION("across the bar line, the short way round") {
        const auto rendered =
            advance(clock, start, 512, {.beat = at - 0.005 + 4.0, .quantum = 4.0});
        CHECK(clock.phaseError() == Catch::Approx(-0.005).margin(1e-6));
        CHECK(rendered.segments[0].block.beats.start == approx(at));
    }
}

TEST_CASE("Without a session there is nothing to measure", "[engine][transport][clock][link]") {
    TransportClock clock;
    advance(clock, playing(0.0), 512);
    CHECK(std::isnan(clock.phaseError()));
    CHECK(!clock.isWaitingForPhase());
}

TEST_CASE("A start that joins jumps into a session just past it",
          "[engine][transport][clock][3190]") {
    TransportClock clock;

    SECTION("a session ahead is joined where it is") {
        const auto rendered =
            advance(clock, playing(0.0), 512, {.beat = 0.1, .quantum = 4.0, .joinsOnStart = true});
        REQUIRE(rendered.segments.size() == 1);
        CHECK(rendered.segments[0].block.playing);
        CHECK(rendered.segments[0].block.beats.start == approx(0.1));
        CHECK(!clock.isWaitingForPhase());
    }

    SECTION("a session still behind is waited for") {
        const auto rendered = advance(clock, playing(0.0), 70000,
                                      {.beat = 3.9, .quantum = 4.0, .joinsOnStart = true});
        REQUIRE(rendered.segments.size() == 2);
        CHECK(rendered.segments[0].waitingForPhase);
        CHECK(rendered.segments[0].block.numSamples ==
              static_cast<int>(std::llround(0.1 * kSamplesPerBeat)));
        CHECK(rendered.segments[1].block.beats.start == approx(0.0));
    }
}

TEST_CASE("A loop wrap cuts the callback again at each delayed input",
          "[engine][clock][pdc][input-time]") {
    TransportClock clock;
    auto snapshot = playing(1.0 - 8.0 / kSamplesPerBeat);
    snapshot.loop = {true, 0.0, 1.0};
    const int delays[] = {5, 17, 80};
    const auto segments = clock.advance(snapshot, kSampleRate, 40, nullptr, delays);
    REQUIRE(segments.size() == 4);
    CHECK(segments[0].block.numSamples == 8);
    CHECK(segments[1].block.wrapped);
    CHECK(segments[1].block.numSamples == 5);
    CHECK(segments[2].block.continuous);
    CHECK(segments[2].block.numSamples == 12);
    CHECK(segments[3].block.continuous);
    CHECK(segments[3].block.numSamples == 15);

    const auto next = clock.advance(snapshot, kSampleRate, 64, nullptr, delays);
    REQUIRE(next.size() == 2);
    CHECK(next[0].block.numSamples == 48);
    CHECK(next[1].block.numSamples == 16);
}

TEST_CASE("Delayed cuts leave the transport's own boundaries intact", "[engine][clock][pdc]") {
    TransportClock clock, reference;
    auto snapshot = playing(1.0 - 8.0 / 24000);
    snapshot.loop = {true, 0.0, 1.0};
    std::vector<int> delays;
    for (int i = 1; i <= 31; ++i)
        delays.push_back(24 * i);

    SECTION("a long loop") {}
    SECTION("another real wrap inside the callback") {
        snapshot.loop.startBeat = 1.0 - 800.0 / 24000;
    }
    const auto expected = reference.advance(snapshot, 48000, 1024);
    const auto actual = clock.advance(snapshot, 48000, 1024, nullptr, delays);
    CHECK(clock.loopWrapOverflows() == 0);
    CHECK(clock.positionBeats() == approx(reference.positionBeats()));
    CHECK(clock.monotonicSamples() == reference.monotonicSamples());
    CHECK(actual.size() > expected.size());
    for (const auto& segment : expected)
        if (segment.block.wrapped)
            CHECK(std::ranges::any_of(actual, [&](const auto& part) {
                return part.block.wrapped && part.startSample == segment.startSample;
            }));
}

TEST_CASE("Turning looping off keeps a wrap already in flight", "[engine][clock][pdc]") {
    TransportClock clock;
    auto snapshot = playing(1.0 - 8.0 / kSamplesPerBeat);
    snapshot.loop = {true, 0.0, 1.0};
    const int delays[] = {80};
    clock.advance(snapshot, kSampleRate, 40, nullptr, delays);
    snapshot.loop = {};
    const auto next = clock.advance(snapshot, kSampleRate, 64, nullptr, delays);
    REQUIRE(next.size() == 2);
    CHECK(next[0].block.numSamples == 48);
    CHECK(next[1].block.continuous);
    CHECK(clock.advance(snapshot, kSampleRate, 64, nullptr, delays).size() == 1);
}
