// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <string>
#include <vector>

#include "../MidiClipTestAccess.hpp"
#include "clip/ClipSnapshot.hpp"
#include "clip/ClipSnapshotCompiler.hpp"
#include "clip/ClipSnapshotDump.hpp"
#include "clip/ClipSnapshotFeed.hpp"
#include "core/ClipFades.hpp"
#include "core/TimeStretchModes.hpp"
#include "transport/TempoMap.hpp"

using Catch::Approx;
using magda::AudioEvent;
using magda::ClipInfo;
using magda::ClipView;
using magda::FadeCurve;
using magda::engine::ClipLane;
using magda::engine::ClipSnapshot;
using magda::engine::ClipSourceInfo;
using magda::engine::compileClipSnapshot;
using magda::engine::dumpClipSnapshot;
using magda::engine::TempoMap;

namespace {

constexpr magda::TrackId kTrack = 1;
constexpr magda::SourceId kSource = 7;

/// 120 bpm in 4/4 from the beginning: one beat is half a second, which is what
/// every seconds assertion below is counted in.
TempoMap makeTempoMap(double bpm = 120.0) {
    return TempoMap({{0.0, bpm, 0.0f}}, {{0.0, 4, 4}});
}

std::vector<ClipSourceInfo> makeSources() {
    return {ClipSourceInfo{kSource, "/tmp/magda-fixtures/loop.wav", 48000.0, 4.0}};
}

ClipInfo makeAudioClip(magda::ClipId id, double startBeat, double lengthBeats) {
    ClipInfo clip;
    clip.id = id;
    clip.trackId = kTrack;
    clip.view = ClipView::Arrangement;
    clip.name = "Clip " + juce::String(id);
    clip.setAudioContent();

    AudioEvent event;
    event.sourceId = kSource;
    event.interpBpm = 120.0;
    clip.audio().addEvent(event);

    clip.setPlacementBeats(startBeat, lengthBeats);
    return clip;
}

ClipInfo makeMidiClip(magda::ClipId id, double startBeat, double lengthBeats) {
    ClipInfo clip;
    clip.id = id;
    clip.trackId = kTrack;
    clip.view = ClipView::Arrangement;
    clip.name = "Clip " + juce::String(id);
    clip.setMidiContent();
    clip.setPlacementBeats(startBeat, lengthBeats);
    return clip;
}

AudioEvent& eventOf(ClipInfo& clip) {
    return clip.audio().events.front();
}

ClipSnapshot compile(std::vector<ClipInfo> clips, const TempoMap& tempoMap) {
    return compileClipSnapshot({ClipLane{kTrack, std::move(clips)}}, makeSources(), tempoMap);
}

/// What the fixture in the golden test has to compile to, line for line. A diff
/// here is a change in what a track plays.
const std::string kGoldenDump =
    "magda-clip-snapshot v2\n"
    "tempo=a95350905fc122eb tracks=1\n"
    "track 1 audio=2 midi=1 session=0 mode=arrangement\n"
    "  audio clip=1 span=0.000..8.000b 0.000..4.000s fade=0.000/1.000 curve=lin/lin "
    "behaviour=0/0 gain=0.0 pan=0.00 launch=256\n"
    "    event 1 src=7 file=loop.wav rate=48000 span=0.000..8.000b 0.000..4.000s anchor=0 "
    "loop=off stretch=0 speed=1.000 bpm=120.0\n"
    "  audio clip=2 span=6.000..14.000b 3.000..7.000s fade=1.000/0.000 curve=lin/lin "
    "behaviour=0/0 gain=0.0 pan=0.00 launch=256\n"
    "    event 1 src=7 file=loop.wav rate=48000 span=6.000..14.000b 3.000..7.000s anchor=0 "
    "loop=off stretch=0 speed=1.000 bpm=120.0 reversed\n"
    "  midi clip=3 span=0.000..4.000b 0.000..2.000s events=2 on=1 off=1 ctl=0 loop=off "
    "anchor=0.000\n";

const magda::engine::AudioClipPlayback* audioClip(const ClipSnapshot& snapshot, magda::ClipId id) {
    const auto* track = snapshot.find(kTrack);
    if (track == nullptr)
        return nullptr;
    for (const auto& clip : track->audio)
        if (clip.clipId == id)
            return &clip;
    return nullptr;
}

}  // namespace

TEST_CASE("A clip on its own compiles to its placement, in both domains", "[engine][clip]") {
    const auto tempoMap = makeTempoMap();
    const auto snapshot = compile({makeAudioClip(1, 4.0, 8.0)}, tempoMap);

    REQUIRE(snapshot.tracks.size() == 1);
    const auto* clip = audioClip(snapshot, 1);
    REQUIRE(clip != nullptr);

    CHECK(clip->span.beats.start == Approx(4.0));
    CHECK(clip->span.beats.end == Approx(12.0));
    CHECK(clip->span.seconds.start == Approx(2.0));
    CHECK(clip->span.seconds.end == Approx(6.0));
    CHECK(clip->silenced.empty());

    REQUIRE(clip->events.size() == 1);
    const auto& event = clip->events.front();
    CHECK(event.sourceId == kSource);
    CHECK(event.sourceSampleRate == Approx(48000.0));
    CHECK(event.span.seconds.start == Approx(2.0));
    CHECK(event.span.seconds.end == Approx(6.0));
}

TEST_CASE("The seconds come from the tempo map, and say which one", "[engine][clip]") {
    const auto slow = makeTempoMap(60.0);
    const auto fast = makeTempoMap(120.0);

    const auto atSixty = compile({makeAudioClip(1, 4.0, 8.0)}, slow);
    const auto atOneTwenty = compile({makeAudioClip(1, 4.0, 8.0)}, fast);

    CHECK(audioClip(atSixty, 1)->span.seconds.start == Approx(4.0));
    CHECK(audioClip(atOneTwenty, 1)->span.seconds.start == Approx(2.0));

    // The beats did not move, only what they are worth.
    CHECK(audioClip(atSixty, 1)->span.beats.start == Approx(4.0));
    CHECK(atSixty.tempoFingerprint != atOneTwenty.tempoFingerprint);
    CHECK(atSixty.tempoFingerprint == slow.fingerprint());
}

TEST_CASE("A covered clip plays what the lane leaves it", "[engine][clip]") {
    SECTION("covered end to end, it is not in the snapshot at all") {
        auto under = makeAudioClip(1, 0.0, 4.0);
        auto over = makeAudioClip(2, 0.0, 8.0);
        over.stackOrder = 1;

        const auto snapshot = compile({under, over}, makeTempoMap());
        CHECK(audioClip(snapshot, 1) == nullptr);
        CHECK(audioClip(snapshot, 2) != nullptr);
        // Being covered is what covering means, not a failure to compile.
        CHECK(snapshot.diagnostics.empty());
    }

    SECTION("covered at an edge, the edge pulls in") {
        auto under = makeAudioClip(1, 0.0, 8.0);
        eventOf(under).fadeInSeconds = 3.0;
        eventOf(under).fadeOutSeconds = 1.0;
        auto over = makeAudioClip(2, 4.0, 8.0);
        over.stackOrder = 1;

        const auto snapshot = compile({under, over}, makeTempoMap());
        const auto* clip = audioClip(snapshot, 1);
        REQUIRE(clip != nullptr);
        CHECK(clip->span.beats.start == Approx(0.0));
        CHECK(clip->span.beats.end == Approx(4.0));
        CHECK(clip->span.seconds.end == Approx(2.0));
        CHECK(clip->silenced.empty());
        CHECK(clip->fadeInSeconds == Approx(3.0));
        CHECK(clip->fadeOutSeconds == Approx(1.0));
    }

    SECTION("covered in the middle, an audio clip keeps a hole") {
        auto under = makeAudioClip(1, 0.0, 16.0);
        auto over = makeAudioClip(2, 4.0, 4.0);
        over.stackOrder = 1;

        const auto snapshot = compile({under, over}, makeTempoMap());
        const auto* clip = audioClip(snapshot, 1);
        REQUIRE(clip != nullptr);
        CHECK(clip->span.beats.start == Approx(0.0));
        CHECK(clip->span.beats.end == Approx(16.0));
        REQUIRE(clip->silenced.size() == 1);
        CHECK(clip->silenced.front().beats.start == Approx(4.0));
        CHECK(clip->silenced.front().beats.end == Approx(8.0));
        CHECK(clip->silenced.front().seconds.start == Approx(2.0));
        CHECK(clip->silenced.front().seconds.end == Approx(4.0));

        // The event is NOT cropped with it: the anchor is heard at the event's
        // own start, and moving that would move every read derived from it.
        REQUIRE(clip->events.size() == 1);
        CHECK(clip->events.front().span.beats.start == Approx(0.0));
        CHECK(clip->events.front().span.beats.end == Approx(16.0));
    }

    SECTION("play-through leaves both clips whole") {
        auto under = makeAudioClip(1, 0.0, 8.0);
        auto over = makeAudioClip(2, 4.0, 8.0);
        over.stackOrder = 1;
        under.overlapPlaysBoth = true;  // either side asking is enough

        const auto snapshot = compile({under, over}, makeTempoMap());
        CHECK(audioClip(snapshot, 1)->span.beats.end == Approx(8.0));
        CHECK(audioClip(snapshot, 2)->span.beats.start == Approx(4.0));
    }
}

TEST_CASE("Fades arrive resolved, and a crossfade is two of them", "[engine][clip]") {
    auto left = makeAudioClip(1, 0.0, 8.0);
    auto right = makeAudioClip(2, 6.0, 8.0);
    right.stackOrder = 1;
    left.overlapPlaysBoth = true;
    left.autoCrossfade = true;
    right.autoCrossfade = true;

    const auto snapshot = compile({left, right}, makeTempoMap());

    // Two beats of overlap at 120 bpm is one second, and each clip plays the
    // one curve that is its own.
    CHECK(audioClip(snapshot, 1)->fadeOutSeconds == Approx(1.0));
    CHECK(audioClip(snapshot, 1)->fadeInSeconds == Approx(0.0));
    CHECK(audioClip(snapshot, 2)->fadeInSeconds == Approx(1.0));
    CHECK(audioClip(snapshot, 2)->fadeOutSeconds == Approx(0.0));

    // The same answer the arrangement draws from.
    const std::vector<ClipInfo> lane{left, right};
    CHECK(magda::effectiveFadesIn(lane, 2, 120.0).fadeInSeconds ==
          Approx(audioClip(snapshot, 2)->fadeInSeconds));
}

TEST_CASE("Both halves of a crossfade agree across a tempo change", "[engine][clip]") {
    // 120 bpm until beat 8, 60 bpm after it: the two clips start under
    // different tempos, and the overlap they share sits across the change.
    const TempoMap tempoMap({{0.0, 120.0, 0.0f}, {8.0, 60.0, 0.0f}}, {{0.0, 4, 4}});

    auto left = makeAudioClip(1, 0.0, 10.0);
    auto right = makeAudioClip(2, 6.0, 8.0);
    right.stackOrder = 1;
    left.overlapPlaysBoth = true;
    left.autoCrossfade = true;
    right.autoCrossfade = true;

    const auto snapshot = compile({left, right}, tempoMap);

    // One overlap, one length: beats 6 to 10 through this map, and not
    // whatever the bpm at either clip's start would have priced it at.
    const double overlapSeconds = tempoMap.beatToTime(10.0) - tempoMap.beatToTime(6.0);
    CHECK(audioClip(snapshot, 1)->fadeOutSeconds == Approx(overlapSeconds));
    CHECK(audioClip(snapshot, 2)->fadeInSeconds == Approx(overlapSeconds));

    // Which is not what one bpm reading gives: the fade crosses the change.
    CHECK(overlapSeconds != Approx(4.0 * 60.0 / 120.0));
    CHECK(overlapSeconds != Approx(4.0 * 60.0 / 60.0));

    // And it agrees with the spans it sits inside.
    CHECK(audioClip(snapshot, 2)->span.seconds.start == Approx(tempoMap.beatToTime(6.0)));
    CHECK(audioClip(snapshot, 1)->span.seconds.end == Approx(tempoMap.beatToTime(10.0)));
}

TEST_CASE("Fades that outrun their clip are scaled to fit it", "[engine][clip]") {
    auto clip = makeAudioClip(1, 0.0, 2.0);  // one second at 120 bpm
    eventOf(clip).fadeInSeconds = 3.0;
    eventOf(clip).fadeOutSeconds = 1.0;

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* compiled = audioClip(snapshot, 1);
    REQUIRE(compiled != nullptr);
    CHECK(compiled->fadeInSeconds + compiled->fadeOutSeconds == Approx(1.0));
    CHECK(compiled->fadeInSeconds == Approx(0.75));
    CHECK(compiled->fadeOutSeconds == Approx(0.25));
}

TEST_CASE("Every event keeps its own fades, not just the primary", "[engine][clip]") {
    auto clip = makeAudioClip(1, 0.0, 8.0);
    eventOf(clip).lengthBeats = 4.0;
    eventOf(clip).fadeInSeconds = 0.5;
    eventOf(clip).fadeOutSeconds = 0.25;
    eventOf(clip).fadeInType = static_cast<int>(FadeCurve::Concave);

    AudioEvent second;
    second.sourceId = kSource;
    second.interpBpm = 120.0;
    second.startBeat = 4.0;
    second.lengthBeats = 4.0;
    second.fadeInSeconds = 0.125;
    second.fadeOutSeconds = 1.5;
    second.fadeInType = static_cast<int>(FadeCurve::SCurve);
    second.fadeOutBehaviour = 1;  // speed ramp
    clip.audio().addEvent(second);

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* compiled = audioClip(snapshot, 1);
    REQUIRE(compiled != nullptr);
    REQUIRE(compiled->events.size() == 2);

    CHECK(compiled->events[0].fadeInSeconds == Approx(0.5));
    CHECK(compiled->events[0].fadeOutSeconds == Approx(0.25));
    CHECK(compiled->events[0].fadeInCurve == FadeCurve::Concave);

    // The event the clip-level pair says nothing about.
    CHECK(compiled->events[1].fadeInSeconds == Approx(0.125));
    CHECK(compiled->events[1].fadeOutSeconds == Approx(1.5));
    CHECK(compiled->events[1].fadeInCurve == FadeCurve::SCurve);
    CHECK(compiled->events[1].fadeOutBehaviour == 1);

    // The clip's own edges still play the primary event's, resolved.
    CHECK(compiled->fadeInSeconds == Approx(0.5));
    CHECK(compiled->fadeOutSeconds == Approx(0.25));
    CHECK(compiled->fadeInCurve == FadeCurve::Concave);
}

TEST_CASE("A clip that does not belong to the lane cannot cover one that does", "[engine][clip]") {
    SECTION("a session clip sitting on top of an arrangement clip") {
        auto arrangement = makeAudioClip(1, 0.0, 8.0);
        auto session = makeAudioClip(2, 0.0, 8.0);
        session.view = ClipView::Session;
        session.stackOrder = 1;

        const auto snapshot = compile({arrangement, session}, makeTempoMap());
        const auto* clip = audioClip(snapshot, 1);
        REQUIRE(clip != nullptr);
        CHECK(clip->span.beats.start == Approx(0.0));
        CHECK(clip->span.beats.end == Approx(8.0));
        CHECK(clip->silenced.empty());
        CHECK(snapshot.diagnostics.size() == 1);
    }

    SECTION("a clip from another track sitting on top of it") {
        auto mine = makeAudioClip(1, 0.0, 16.0);
        auto stranger = makeAudioClip(2, 4.0, 4.0);
        stranger.trackId = kTrack + 1;
        stranger.stackOrder = 1;

        const auto snapshot = compile({mine, stranger}, makeTempoMap());
        const auto* clip = audioClip(snapshot, 1);
        REQUIRE(clip != nullptr);
        CHECK(clip->span.beats.end == Approx(16.0));
        // The hole it would have punched is not there.
        CHECK(clip->silenced.empty());
        CHECK(snapshot.diagnostics.size() == 1);
    }
}

TEST_CASE("A clip's own fade and its curve survive the compile", "[engine][clip]") {
    auto clip = makeAudioClip(1, 0.0, 8.0);
    eventOf(clip).fadeInSeconds = 0.75;
    eventOf(clip).fadeOutSeconds = 0.25;
    eventOf(clip).fadeInType = static_cast<int>(FadeCurve::SCurve);
    eventOf(clip).fadeOutType = static_cast<int>(FadeCurve::Convex);
    eventOf(clip).fadeOutBehaviour = 1;  // speed ramp

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* compiled = audioClip(snapshot, 1);
    REQUIRE(compiled != nullptr);
    CHECK(compiled->fadeInSeconds == Approx(0.75));
    CHECK(compiled->fadeOutSeconds == Approx(0.25));
    CHECK(compiled->fadeInCurve == FadeCurve::SCurve);
    CHECK(compiled->fadeOutCurve == FadeCurve::Convex);
    CHECK(compiled->fadeOutBehaviour == 1);
}

TEST_CASE("A captured audio window compiles its source envelope", "[engine][clip]") {
    auto clip = makeAudioClip(1, 10.0, 2.0);
    clip.audio().envelopeWindow = magda::ClipPlacement{-4.0, 8.0};
    eventOf(clip).fadeInSeconds = 1.5;
    eventOf(clip).fadeOutSeconds = 1.5;

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* compiled = audioClip(snapshot, 1);
    REQUIRE(compiled != nullptr);
    REQUIRE(compiled->envelope.has_value());
    CHECK(compiled->span.beats.start == Approx(10.0));
    CHECK(compiled->span.beats.end == Approx(12.0));
    CHECK(compiled->envelope->beats.start == Approx(6.0));
    CHECK(compiled->envelope->beats.end == Approx(14.0));
    CHECK(compiled->fadeInSeconds == Approx(1.5));
    CHECK(compiled->fadeOutSeconds == Approx(1.5));
    CHECK(dumpClipSnapshot(snapshot).find("envelope=6.000..14.000b 3.000..7.000s") !=
          std::string::npos);
}

TEST_CASE("An event's gain envelope reaches the engine as it was drawn", "[engine][clip]") {
    auto clip = makeAudioClip(1, 0.0, 8.0);
    eventOf(clip).gainEnvelope.points.push_back({.id = 1, .beatPosition = 0.5, .value = 0.2});
    eventOf(clip).gainEnvelope.points.push_back({.id = 2, .beatPosition = 2.0, .value = 0.8});

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* compiled = audioClip(snapshot, 1);
    REQUIRE(compiled != nullptr);
    CHECK(compiled->events.front().gainEnvelope == eventOf(clip).gainEnvelope);
    CHECK(dumpClipSnapshot(snapshot).find("gainEnvelope=2") != std::string::npos);
}

TEST_CASE("Clip volume and gain reach the engine summed, as earlier versions applied them",
          "[engine][clip]") {
    auto clip = makeAudioClip(1, 0.0, 8.0);
    clip.volumeDB = -6.0f;
    clip.gainDB = 2.0f;
    clip.pan = -0.5f;
    eventOf(clip).gainDB = 1.5f;

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* compiled = audioClip(snapshot, 1);
    REQUIRE(compiled != nullptr);
    CHECK(compiled->gainDb == Approx(-4.0f));
    CHECK(compiled->pan == Approx(-0.5f));
    // The event's own trim stays under the clip's, rather than being folded in.
    CHECK(compiled->events.front().gainDb == Approx(1.5f));
}

TEST_CASE("The stretch mode compiled is the one that runs", "[engine][clip]") {
    auto clip = makeAudioClip(1, 0.0, 8.0);
    eventOf(clip).timeStretchMode = magda::time_stretch_mode::kDisabled;
    eventOf(clip).autoTempo = true;

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* compiled = audioClip(snapshot, 1);
    REQUIRE(compiled != nullptr);
    // Off plus beat mode still stretches, which is what the model already says
    // and what the UI already shows.
    CHECK(compiled->events.front().timeStretchMode == magda::time_stretch_mode::kSignalsmith);
    CHECK(compiled->events.front().autoTempo);
}

TEST_CASE("What will not sound says so, and what is merely covered does not", "[engine][clip]") {
    SECTION("a disabled clip is skipped without comment") {
        auto clip = makeAudioClip(1, 0.0, 8.0);
        clip.enabled = false;

        const auto snapshot = compile({clip}, makeTempoMap());
        CHECK(snapshot.tracks.empty());
        CHECK(snapshot.diagnostics.empty());
    }

    SECTION("a session clip in an arrangement lane is reported") {
        auto clip = makeAudioClip(1, 0.0, 8.0);
        clip.view = ClipView::Session;

        const auto snapshot = compile({clip}, makeTempoMap());
        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("session clip") != std::string::npos);
    }

    SECTION("an unresolvable source is reported, and takes the clip with it") {
        auto clip = makeAudioClip(1, 0.0, 8.0);
        eventOf(clip).sourceId = 99;

        const auto snapshot = compile({clip}, makeTempoMap());
        // Nothing left to read, so nothing to carry: the same shape a clip with
        // no events at all comes out as, rather than an empty entry that would
        // cost a voice to discover.
        CHECK(audioClip(snapshot, 1) == nullptr);
        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("source table") != std::string::npos);
    }

    SECTION("an event that plays backwards over a source of unknown length is reported") {
        // Playing backwards reads the file from its far end, so where that end
        // is has to be known. Forwards does not care what is behind it.
        auto clip = makeAudioClip(1, 0.0, 8.0);
        eventOf(clip).reversed = true;

        const std::vector<ClipSourceInfo> unmeasured{
            ClipSourceInfo{kSource, "/tmp/magda-fixtures/loop.wav", 48000.0, 0.0}};

        const auto snapshot =
            compileClipSnapshot({ClipLane{kTrack, {clip}}}, unmeasured, makeTempoMap());

        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("turn about") != std::string::npos);
    }

    SECTION("an audio clip with no events is reported the same way") {
        auto clip = makeAudioClip(1, 0.0, 8.0);
        clip.audio().events.clear();

        const auto snapshot = compile({clip}, makeTempoMap());
        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("no events") != std::string::npos);
    }

    SECTION("a clip that belongs to another track is reported") {
        auto clip = makeAudioClip(1, 0.0, 8.0);
        clip.trackId = kTrack + 1;

        const auto snapshot = compile({clip}, makeTempoMap());
        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
    }
}

TEST_CASE("A MIDI clip carries its events, its loop and its time bend", "[engine][clip]") {
    auto clip = makeMidiClip(1, 0.0, 8.0);
    clip.midiNotes.push_back(magda::MidiNote{60, 100, 0.0, 1.0, 0, {}});
    clip.midiNotes.push_back(magda::MidiNote{64, 90, 1.0, 1.0, 0, {}});
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 0.0);
    magda::test::setMidiLoopLength(clip, 4.0);
    magda::test::setMidiStart(clip, 0.5);
    clip.timeBend = magda::sdk::sequencer::makeTimeBend(magda::sdk::sequencer::TimeBendShape::Rush);
    clip.timeBend.on = true;
    clip.timeBend.bars = 2;

    const auto snapshot = compile({clip}, makeTempoMap());
    const auto* track = snapshot.find(kTrack);
    REQUIRE(track != nullptr);
    REQUIRE(track->midi.size() == 1);

    const auto& midi = track->midi.front();
    // Two notes are four messages: the model's lists are compiled into what
    // they play rather than carried for the audio thread to interpret.
    CHECK(midi.events.events.size() == 4);
    CHECK(midi.fold.loops());
    CHECK(midi.fold.loopLengthBeats == Approx(4.0));
    CHECK(midi.fold.anchorBeats == Approx(0.5));

    // The bend is carried with its cycle in the project's 4/4.
    CHECK(midi.bend == clip.timeBend);
    CHECK(midi.bendCycleBeats == Approx(8.0));
    CHECK(track->audio.empty());
}

TEST_CASE("A MIDI clip covered in the middle keeps the hole", "[engine][clip]") {
    auto under = makeMidiClip(1, 0.0, 16.0);
    auto over = makeMidiClip(2, 4.0, 4.0);
    over.stackOrder = 1;

    const auto snapshot = compile({under, over}, makeTempoMap());
    const auto* track = snapshot.find(kTrack);
    REQUIRE(track != nullptr);
    REQUIRE(track->midi.size() == 2);

    const auto& covered = track->midi.front();
    CHECK(covered.clipId == 1);
    REQUIRE(covered.silenced.size() == 1);
    CHECK(covered.silenced.front().beats.start == Approx(4.0));
    CHECK(covered.silenced.front().beats.end == Approx(8.0));
}

TEST_CASE("Compiling is deterministic whatever order the lane is held in", "[engine][clip]") {
    const auto tempoMap = makeTempoMap();
    auto first = makeAudioClip(1, 8.0, 4.0);
    auto second = makeAudioClip(2, 0.0, 4.0);
    auto third = makeMidiClip(3, 4.0, 4.0);

    const auto forwards = compile({first, second, third}, tempoMap);
    const auto backwards = compile({third, second, first}, tempoMap);

    CHECK(dumpClipSnapshot(forwards) == dumpClipSnapshot(backwards));

    // Sorted by where they start, whatever order they arrived in.
    const auto* track = forwards.find(kTrack);
    REQUIRE(track != nullptr);
    REQUIRE(track->audio.size() == 2);
    CHECK(track->audio[0].clipId == 2);
    CHECK(track->audio[1].clipId == 1);
}

TEST_CASE("A track with nothing to play is not in the snapshot", "[engine][clip]") {
    const auto snapshot = compileClipSnapshot({ClipLane{kTrack, {}}, ClipLane{kTrack + 1, {}}},
                                              makeSources(), makeTempoMap());
    CHECK(snapshot.tracks.empty());
    CHECK(snapshot.find(kTrack) == nullptr);
}

TEST_CASE("Tracks are found by id, not by position", "[engine][clip]") {
    const auto tempoMap = makeTempoMap();
    std::vector<ClipLane> lanes;
    for (magda::TrackId id : {5, 2, 9}) {
        auto clip = makeAudioClip(id * 10, 0.0, 4.0);
        clip.trackId = id;
        lanes.push_back(ClipLane{id, {clip}});
    }

    const auto snapshot = compileClipSnapshot(lanes, makeSources(), tempoMap);
    REQUIRE(snapshot.tracks.size() == 3);
    CHECK(snapshot.tracks[0].trackId == 2);
    CHECK(snapshot.find(9) != nullptr);
    CHECK(snapshot.find(9)->audio.front().clipId == 90);
    CHECK(snapshot.find(7) == nullptr);
}

TEST_CASE("The feed hands the audio thread what was last published", "[engine][clip]") {
    magda::engine::ClipSnapshotFeed feed;

    // Outside a block nothing is pinned, which is what a source reached between
    // callbacks reads.
    CHECK(feed.live() == nullptr);

    {
        const magda::engine::ClipSnapshotFeed::BlockScope block(feed);
        // Nothing published: a track with nothing to play, not an error, and
        // no track to have a state.
        CHECK(feed.live() == nullptr);
        CHECK(feed.sections() == nullptr);
        CHECK(feed.holdFor(kTrack, magda::engine::BlockInfo{}) == nullptr);
    }

    feed.publish(std::make_shared<const ClipSnapshot>(
        compile({makeAudioClip(1, 0.0, 4.0)}, makeTempoMap())));
    {
        const magda::engine::ClipSnapshotFeed::BlockScope block(feed);
        REQUIRE(feed.live() != nullptr);
        REQUIRE(feed.live()->find(kTrack) != nullptr);
        CHECK(feed.live()->find(kTrack)->audio.front().clipId == 1);
    }

    CHECK(feed.live() == nullptr);

    feed.publish(std::make_shared<const ClipSnapshot>(
        compile({makeAudioClip(2, 0.0, 4.0)}, makeTempoMap())));
    {
        const magda::engine::ClipSnapshotFeed::BlockScope block(feed);
        REQUIRE(feed.live() != nullptr);
        CHECK(feed.live()->find(kTrack)->audio.front().clipId == 2);
    }
}

TEST_CASE("A track keeps its playback state across a republish", "[engine][clip][session]") {
    magda::engine::ClipSnapshotFeed feed;

    feed.publish(std::make_shared<const ClipSnapshot>(
        compile({makeAudioClip(1, 0.0, 4.0)}, makeTempoMap())));

    const magda::engine::TrackSectionState* first = nullptr;
    {
        const magda::engine::ClipSnapshotFeed::BlockScope block(feed);
        REQUIRE(feed.sections() != nullptr);
        first = feed.sections()->find(kTrack);
        REQUIRE(first != nullptr);
        CHECK(feed.holdFor(kTrack, magda::engine::BlockInfo{}) == &first->hold);
        CHECK(feed.holdFor(kTrack + 1, magda::engine::BlockInfo{}) == nullptr);
    }

    // An edit to what the track plays is not a reason to forget what mode the
    // block before ran under (#2490).
    feed.publish(std::make_shared<const ClipSnapshot>(
        compile({makeAudioClip(2, 0.0, 4.0)}, makeTempoMap())));
    {
        const magda::engine::ClipSnapshotFeed::BlockScope block(feed);
        CHECK(feed.sections()->find(kTrack) == first);
    }

    // A track the snapshot stops naming loses its state with it.
    feed.publish(std::make_shared<const ClipSnapshot>(ClipSnapshot{}));
    {
        const magda::engine::ClipSnapshotFeed::BlockScope block(feed);
        CHECK(feed.sections()->find(kTrack) == nullptr);
    }
}

TEST_CASE("The dump is the snapshot's golden surface", "[engine][clip]") {
    auto left = makeAudioClip(1, 0.0, 8.0);
    auto right = makeAudioClip(2, 6.0, 8.0);
    right.stackOrder = 1;
    left.overlapPlaysBoth = true;
    left.autoCrossfade = true;
    right.autoCrossfade = true;
    eventOf(right).reversed = true;

    auto midi = makeMidiClip(3, 0.0, 4.0);
    midi.midiNotes.push_back(magda::MidiNote{60, 100, 0.0, 1.0, 0, {}});

    const auto snapshot = compile({left, right, midi}, makeTempoMap());
    const auto text = dumpClipSnapshot(snapshot);

    // Nothing in here may depend on the machine that ran it: the file is its
    // name rather than its path, and every number is fixed precision.
    CHECK(text.find("/tmp/") == std::string::npos);

    INFO(text);
    CHECK(text == kGoldenDump);
}

namespace {

/// A lane whose session slots are @p slots, with nothing in its arrangement.
ClipSnapshot compileSession(std::vector<ClipInfo> slots, const TempoMap& tempoMap) {
    ClipLane lane;
    lane.trackId = kTrack;
    lane.session = std::move(slots);
    return compileClipSnapshot({lane}, makeSources(), tempoMap);
}

/// An audio clip in a scene, with the leftover placement a session clip really
/// carries: nothing writes startBeat for one, so it is whatever it was.
ClipInfo makeSessionClip(magda::ClipId id, int sceneIndex, double startBeat, double lengthBeats) {
    auto clip = makeAudioClip(id, startBeat, lengthBeats);
    clip.view = ClipView::Session;
    clip.sceneIndex = sceneIndex;
    return clip;
}

}  // namespace

// A loop dropped at the project tempo carries the file's seconds as its
// placement; once interpreted, its cycle is the region (#2674).
TEST_CASE("A session slot's cycle is its loop region, not its placement",
          "[engine][clip][session]") {
    auto clip = makeSessionClip(1, 0, 0.0, 10.971);
    clip.loopEnabled = true;
    auto& event = eventOf(clip);
    event.interpBpm = 175.0;
    event.interpTotalBeats = 16.0;
    event.autoTempo = true;
    event.loopStartSamples = 0;
    event.setLoopLengthBeats(16.0);

    const auto snapshot = compileSession({clip}, makeTempoMap());
    REQUIRE(snapshot.tracks.size() == 1);
    const auto* slot = snapshot.tracks.front().slot(0);
    REQUIRE(slot != nullptr);
    CHECK(slot->lengthBeats == Catch::Approx(16.0));
    REQUIRE(slot->loopBeats.has_value());
    CHECK(*slot->loopBeats == Catch::Approx(16.0));
    REQUIRE(slot->audio.size() == 1);
    CHECK(slot->audio.front().span.beats.length() == Catch::Approx(16.0));

    // Material duration alone does not enable handle retriggering.
    clip.loopEnabled = false;
    const auto nonLooping = compileSession({clip}, makeTempoMap());
    REQUIRE(nonLooping.tracks.size() == 1);
    const auto* nonLoopingSlot = nonLooping.tracks.front().slot(0);
    REQUIRE(nonLoopingSlot != nullptr);
    CHECK(nonLoopingSlot->lengthBeats > 0.0);
    CHECK_FALSE(nonLoopingSlot->loopBeats.has_value());
}

TEST_CASE("A MIDI session slot plays its start before the loop once", "[engine][clip][session]") {
    auto clip = makeMidiClip(1, 0.0, 16.0);
    clip.view = ClipView::Session;
    clip.sceneIndex = 0;
    clip.loopEnabled = true;
    magda::MidiClipEdit::restore(clip, 0.0, 4.0, 4.0);

    const auto snapshot = compileSession({clip}, makeTempoMap());
    REQUIRE(snapshot.tracks.size() == 1);
    const auto* slot = snapshot.tracks.front().slot(0);
    REQUIRE(slot != nullptr);
    CHECK(slot->lengthBeats == Catch::Approx(8.0));
    REQUIRE(slot->loopBeats.has_value());
    CHECK(*slot->loopBeats == Catch::Approx(4.0));
    CHECK(slot->loopFromBeats == Catch::Approx(4.0));
    REQUIRE(slot->midi.size() == 1);
    CHECK(slot->midi.front().span.beats.length() == Catch::Approx(8.0));
}

TEST_CASE("A session slot is compiled at the origin, whatever its placement says",
          "[engine][clip][session]") {
    // The leftover beat is the point: the scene index is a session clip's
    // position and nothing writes the placement, so a slot compiled from what
    // the field happens to hold would start wherever the clip last was in the
    // arrangement (#2301).
    const auto snapshot = compileSession({makeSessionClip(1, 2, 18.5, 8.0)}, makeTempoMap());

    REQUIRE(snapshot.tracks.size() == 1);
    const auto& track = snapshot.tracks.front();

    CHECK(track.audio.empty());
    REQUIRE(track.session.size() == 1);

    const auto* slot = track.slot(2);
    REQUIRE(slot != nullptr);
    CHECK(slot->sceneIndex == 2);
    CHECK(slot->lengthBeats == Catch::Approx(8.0));

    REQUIRE(slot->audio.size() == 1);
    CHECK(slot->audio.front().span.beats.start == Catch::Approx(0.0));
    CHECK(slot->audio.front().span.beats.end == Catch::Approx(8.0));
}

TEST_CASE("A session slot compiles through the arrangement's own path", "[engine][clip][session]") {
    // The reason slots are compiled by recursing rather than by a second
    // implementation: a clip dragged from a slot onto the timeline has to sound
    // the same, so there is one answer about fades, events and stretch.
    const auto tempoMap = makeTempoMap();

    const auto asSlot = compileSession({makeSessionClip(1, 0, 18.5, 8.0)}, tempoMap);
    const auto asClip = compile({makeAudioClip(1, 0.0, 8.0)}, tempoMap);

    REQUIRE(asSlot.tracks.size() == 1);
    REQUIRE(asClip.tracks.size() == 1);

    const auto* slot = asSlot.tracks.front().slot(0);
    REQUIRE(slot != nullptr);
    REQUIRE(slot->audio.size() == 1);
    REQUIRE(asClip.tracks.front().audio.size() == 1);

    const auto& fromSlot = slot->audio.front();
    const auto& fromLane = asClip.tracks.front().audio.front();

    CHECK(fromSlot.span.beats.start == Catch::Approx(fromLane.span.beats.start));
    CHECK(fromSlot.span.beats.end == Catch::Approx(fromLane.span.beats.end));
    CHECK(fromSlot.events.size() == fromLane.events.size());
    REQUIRE(!fromSlot.events.empty());
    CHECK(fromSlot.events.front().span.seconds.start ==
          Catch::Approx(fromLane.events.front().span.seconds.start));
}

TEST_CASE("Slots are found by scene and kept in scene order", "[engine][clip][session]") {
    const auto snapshot =
        compileSession({makeSessionClip(3, 5, 0.0, 4.0), makeSessionClip(1, 0, 0.0, 4.0),
                        makeSessionClip(2, 2, 0.0, 4.0)},
                       makeTempoMap());

    REQUIRE(snapshot.tracks.size() == 1);
    const auto& track = snapshot.tracks.front();
    REQUIRE(track.session.size() == 3);

    CHECK(track.session[0].sceneIndex == 0);
    CHECK(track.session[1].sceneIndex == 2);
    CHECK(track.session[2].sceneIndex == 5);

    CHECK(track.slot(2) != nullptr);
    CHECK(track.slot(5) != nullptr);

    // A scene nobody filled is not a slot, rather than an empty one a launch
    // would have to check before binding.
    CHECK(track.slot(1) == nullptr);
    CHECK(track.slot(9) == nullptr);
}

TEST_CASE("What a session lane will not play says so", "[engine][clip][session]") {
    SECTION("an arrangement clip in a session lane is reported") {
        auto clip = makeAudioClip(1, 0.0, 8.0);  // left as Arrangement

        const auto snapshot = compileSession({clip}, makeTempoMap());
        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("arrangement clip") != std::string::npos);
    }

    SECTION("a session clip in no scene is reported") {
        const auto snapshot = compileSession({makeSessionClip(1, -1, 0.0, 8.0)}, makeTempoMap());
        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("no scene") != std::string::npos);
    }

    SECTION("a disabled slot is skipped without comment") {
        auto clip = makeSessionClip(1, 0, 0.0, 8.0);
        clip.enabled = false;

        const auto snapshot = compileSession({clip}, makeTempoMap());
        CHECK(snapshot.tracks.empty());
        CHECK(snapshot.diagnostics.empty());
    }
}

TEST_CASE("A track carrying both views keeps them apart", "[engine][clip][session]") {
    ClipLane lane;
    lane.trackId = kTrack;
    lane.clips.push_back(makeAudioClip(1, 0.0, 8.0));
    lane.session.push_back(makeSessionClip(2, 0, 0.0, 4.0));

    const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());

    REQUIRE(snapshot.tracks.size() == 1);
    const auto& track = snapshot.tracks.front();

    // Both, because they are not alternatives: which one sounds is decided at
    // launch rather than at compile.
    REQUIRE(track.audio.size() == 1);
    CHECK(track.audio.front().clipId == 1);
    REQUIRE(track.session.size() == 1);
    REQUIRE(track.slot(0)->audio.size() == 1);
    CHECK(track.slot(0)->audio.front().clipId == 2);
    CHECK(snapshot.diagnostics.empty());
}

TEST_CASE("A lane's playback mode reaches the track, and defaults to Arrangement (#2485)",
          "[engine][clip]") {
    ClipLane lane;
    lane.trackId = kTrack;
    lane.clips.push_back(makeAudioClip(1, 0.0, 4.0));

    SECTION("default") {
        const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());
        REQUIRE(snapshot.tracks.size() == 1);
        CHECK(snapshot.tracks.front().playbackMode == magda::TrackPlaybackMode::Arrangement);
        CHECK(dumpClipSnapshot(snapshot).find("mode=arrangement") != std::string::npos);
    }

    SECTION("session") {
        lane.playbackMode = magda::TrackPlaybackMode::Session;
        const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());
        REQUIRE(snapshot.tracks.size() == 1);
        CHECK(snapshot.tracks.front().playbackMode == magda::TrackPlaybackMode::Session);
        CHECK(dumpClipSnapshot(snapshot).find("mode=session") != std::string::npos);
    }
}

TEST_CASE("A session slot is in the dump, in the arrangement's own detail",
          "[engine][clip][session]") {
    // The dump is the snapshot's canonical surface, so a session slot has to be
    // in it at the same detail an arrangement clip is. Printing only the count
    // would let two materially different session snapshots compare identical,
    // which is the one thing this file exists to prevent.
    const auto snapshot = compileSession({makeSessionClip(1, 3, 18.5, 8.0)}, makeTempoMap());
    const auto text = dumpClipSnapshot(snapshot);

    INFO(text);

    CHECK(text.find("track 1 audio=0 midi=0 session=1 mode=arrangement") != std::string::npos);
    CHECK(text.find("slot scene=3 length=8.000b audio=1 midi=0") != std::string::npos);

    // The slot's own material, not just its header: the clip, its span at the
    // origin, and the event underneath it with the source it reads.
    CHECK(text.find("audio clip=1 span=0.000..8.000b") != std::string::npos);
    CHECK(text.find("event 1 src=7 file=loop.wav") != std::string::npos);

    CHECK(text.find("/tmp/") == std::string::npos);
}

TEST_CASE("Two session snapshots that differ do not dump alike", "[engine][clip][session]") {
    const auto tempoMap = makeTempoMap();

    const auto inScene0 =
        dumpClipSnapshot(compileSession({makeSessionClip(1, 0, 0.0, 8.0)}, tempoMap));
    const auto inScene4 =
        dumpClipSnapshot(compileSession({makeSessionClip(1, 4, 0.0, 8.0)}, tempoMap));
    const auto shorter =
        dumpClipSnapshot(compileSession({makeSessionClip(1, 0, 0.0, 4.0)}, tempoMap));

    // The same clip in a different slot, and the same slot at a different
    // length. Both were invisible before the dump carried the session.
    CHECK(inScene0 != inScene4);
    CHECK(inScene0 != shorter);
}

TEST_CASE("An armed empty slot is a record target of its own (#2464)", "[engine][clip][session]") {
    // An empty slot is the only kind you can record into, and it needs an entry
    // in the snapshot to get a launch handle at all.
    ClipLane lane;
    lane.trackId = kTrack;
    lane.session.push_back(makeSessionClip(1, 0, 0.0, 4.0));
    lane.session.push_back(makeSessionClip(2, 4, 0.0, 4.0));
    lane.recordSlots = {2};

    const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());

    REQUIRE(snapshot.tracks.size() == 1);
    const auto& track = snapshot.tracks.front();
    REQUIRE(track.session.size() == 3);

    // Sorted in among the slots that hold clips, not appended behind them.
    CHECK(track.session[0].sceneIndex == 0);
    CHECK(track.session[1].sceneIndex == 2);
    CHECK(track.session[2].sceneIndex == 4);

    const auto* slot = track.slot(2);
    REQUIRE(slot != nullptr);
    CHECK(slot->recordTarget);
    CHECK(slot->audio.empty());
    CHECK(slot->midi.empty());

    CHECK_FALSE(track.slot(0)->recordTarget);
    CHECK_FALSE(track.slot(4)->recordTarget);
    CHECK(snapshot.diagnostics.empty());
}

TEST_CASE("A track whose only content is a record target is still a track (#2464)",
          "[engine][clip][session]") {
    ClipLane lane;
    lane.trackId = kTrack;
    lane.recordSlots = {1};

    const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());

    REQUIRE(snapshot.tracks.size() == 1);
    const auto& track = snapshot.tracks.front();
    CHECK(track.audio.empty());
    CHECK(track.midi.empty());
    REQUIRE(track.session.size() == 1);
    CHECK(track.session.front().sceneIndex == 1);
    CHECK(track.session.front().recordTarget);
}

TEST_CASE("A scene armed twice is one record target (#2464)", "[engine][clip][session]") {
    ClipLane lane;
    lane.trackId = kTrack;
    lane.recordSlots = {2, 2};

    const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());

    REQUIRE(snapshot.tracks.size() == 1);
    REQUIRE(snapshot.tracks.front().session.size() == 1);
    CHECK(snapshot.tracks.front().session.front().sceneIndex == 2);
    CHECK(snapshot.tracks.front().session.front().recordTarget);
    CHECK(snapshot.diagnostics.empty());
}

TEST_CASE("What a record target cannot be says so (#2464)", "[engine][clip][session]") {
    SECTION("an armed slot that already holds a clip is left alone") {
        ClipLane lane;
        lane.trackId = kTrack;
        lane.session.push_back(makeSessionClip(1, 3, 0.0, 4.0));
        lane.recordSlots = {3};

        const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());

        REQUIRE(snapshot.tracks.size() == 1);
        const auto& track = snapshot.tracks.front();
        REQUIRE(track.session.size() == 1);

        const auto* slot = track.slot(3);
        REQUIRE(slot != nullptr);
        CHECK_FALSE(slot->recordTarget);
        REQUIRE(slot->audio.size() == 1);
        CHECK(slot->audio.front().clipId == 1);

        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("already holds a clip") != std::string::npos);
    }

    SECTION("an armed slot in no scene is reported") {
        ClipLane lane;
        lane.trackId = kTrack;
        lane.recordSlots = {-1};

        const auto snapshot = compileClipSnapshot({lane}, makeSources(), makeTempoMap());

        CHECK(snapshot.tracks.empty());
        REQUIRE(snapshot.diagnostics.size() == 1);
        CHECK(snapshot.diagnostics.front().find("no scene") != std::string::npos);
    }
}
