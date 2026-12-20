// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "../MidiClipTestAccess.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/engine/clip/MidiEventList.hpp"

/**
 * @file test_midi_fold_invariants.cpp
 * @brief Random MIDI clips through every edit that moves where content sounds: the engine,
 *        the painters and the editors read one fold, and each edit keeps what is heard.
 */

using namespace magda;
using Catch::Approx;

namespace {

constexpr double kBpm = 120.0;
constexpr double kEps = 1.0e-6;

/// A stretch of one note as heard on the timeline.
struct Heard {
    int pitch = 0;
    double start = 0.0;
    double end = 0.0;

    bool operator<(const Heard& other) const {
        return std::tie(start, pitch, end) < std::tie(other.start, other.pitch, other.end);
    }
};

/// What a clip plays, as the painters and flatten read it: each note clipped to its pass.
std::vector<Heard> heard(const ClipInfo& clip) {
    std::vector<Heard> out;
    forEachPlayedRange(clip.midiFold(), clip.placement.lengthBeats,
                       [&](const MidiFoldPass& pass, double from, double to) {
                           const double zero =
                               clip.placement.startBeat + pass.timelineOfContentZero;
                           for (const auto& note : clip.midiNotes) {
                               const double start = std::max(note.startBeat, from);
                               const double end = std::min(note.startBeat + note.lengthBeats, to);
                               if (start < end)
                                   out.push_back({note.noteNumber, zero + start, zero + end});
                           }
                       });
    return out;
}

/// Joins pieces of one note that a split or a pass boundary cut, so cuts compare equal.
std::vector<Heard> joined(std::vector<Heard> pieces) {
    std::sort(pieces.begin(), pieces.end());
    std::vector<Heard> out;
    for (const auto& piece : pieces) {
        auto same = std::find_if(out.begin(), out.end(), [&](const Heard& h) {
            return h.pitch == piece.pitch && std::abs(h.end - piece.start) < kEps;
        });
        if (same != out.end())
            same->end = piece.end;
        else
            out.push_back(piece);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<Heard> within(const std::vector<Heard>& notes, double from, double to,
                          double shift = 0.0) {
    std::vector<Heard> out;
    for (const auto& note : notes) {
        const double start = std::max(note.start, from);
        const double end = std::min(note.end, to);
        if (start < end - kEps)
            out.push_back({note.pitch, start + shift, end + shift});
    }
    return joined(out);
}

void requireSame(const std::vector<Heard>& actual, const std::vector<Heard>& expected) {
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i) {
        REQUIRE(actual[i].pitch == expected[i].pitch);
        REQUIRE(actual[i].start == Approx(expected[i].start).margin(kEps));
        REQUIRE(actual[i].end == Approx(expected[i].end).margin(kEps));
    }
}

/// Note-ons the engine sends across the clip, folded block by block.
std::vector<std::pair<double, int>> engineNoteOns(const ClipInfo& clip, double blockBeats) {
    std::vector<std::pair<double, int>> out;
    const auto fold = clip.midiFold();
    const double end = clip.placement.endBeat();
    for (double t = clip.placement.startBeat; t < end - kEps; t += blockBeats) {
        MidiFoldPass passes[kMaxFoldPassesPerBlock];
        const int count = foldBlock(fold, t, std::min(t + blockBeats, end), end, passes);
        for (int i = 0; i < count; ++i) {
            const auto& pass = passes[i];
            const double from = std::max(pass.contentStart, pass.windowStart);
            const double to = std::min(pass.contentEnd, pass.windowEnd);
            for (const auto& note : clip.midiNotes)
                if (note.startBeat >= from && note.startBeat < to)
                    out.emplace_back(pass.timelineOfContentZero + note.startBeat, note.noteNumber);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

/// The painters' note-ons: pieces that begin where their note begins.
std::vector<std::pair<double, int>> paintedNoteOns(const ClipInfo& clip) {
    std::vector<std::pair<double, int>> out;
    forEachPlayedRange(clip.midiFold(), clip.placement.lengthBeats,
                       [&](const MidiFoldPass& pass, double from, double to) {
                           const double zero =
                               clip.placement.startBeat + pass.timelineOfContentZero;
                           for (const auto& note : clip.midiNotes)
                               if (note.startBeat >= from && note.startBeat < to)
                                   out.emplace_back(zero + note.startBeat, note.noteNumber);
                       });
    std::sort(out.begin(), out.end());
    return out;
}

double quantized(std::mt19937& rng, double lo, double hi) {
    std::uniform_int_distribution<int> steps(0, static_cast<int>((hi - lo) * 4.0));
    return lo + steps(rng) * 0.25;
}

/// A clip with ten separated notes of distinct pitch, looped or not, read from anywhere.
ClipInfo randomClip(std::mt19937& rng, TrackId track) {
    ClipInfo clip;
    clip.id = 500;
    clip.trackId = track;
    clip.view = ClipView::Arrangement;
    clip.setMidiContent();
    clip.setPlacementBeats(quantized(rng, 0.0, 40.0), quantized(rng, 1.0, 24.0));
    clip.loopEnabled = std::uniform_int_distribution<int>(0, 1)(rng) == 1;
    magda::test::setMidiLoopStart(clip, quantized(rng, 0.0, 6.0));
    magda::test::setMidiLoopLength(clip, quantized(rng, 2.0, 8.0));
    // A looped start stays before the loop end (P4).
    const auto fold = clip.midiFold();
    magda::test::setMidiStart(clip, clip.loopEnabled
                                        ? fold.loopStartBeats +
                                              quantized(rng, -10.0, fold.loopLengthBeats - 0.25)
                                        : quantized(rng, -4.0, 8.0));
    for (int i = 0; i < 10; ++i) {
        MidiNote note;
        note.noteNumber = 40 + i;
        note.velocity = 100;
        note.startBeat = i + quantized(rng, 0.0, 0.25);
        note.lengthBeats = quantized(rng, 0.25, 0.75);
        clip.midiNotes.push_back(note);
    }
    return clip;
}

std::string describe(const ClipInfo& clip) {
    std::ostringstream out;
    out << "start=" << clip.placement.startBeat << " length=" << clip.placement.lengthBeats
        << " loop=" << clip.loopEnabled << " loopStart=" << clip.midiFold().loopStartBeats
        << " loopLength=" << clip.midiFold().loopLengthBeats
        << " anchor=" << clip.midiFold().anchorBeats;
    return out.str();
}

const ClipInfo& live(ClipId id) {
    const auto* clip = ClipManager::getInstance().getClip(id);
    REQUIRE(clip != nullptr);
    return *clip;
}

struct Fixture {
    TrackId track;
    std::mt19937 rng{20261214};

    Fixture() {
        ClipManager::getInstance().clearAllClips();
        TrackManager::getInstance().clearAllTracks();
        track = TrackManager::getInstance().createTrack("MIDI");
    }

    ~Fixture() {
        ClipManager::getInstance().clearAllClips();
        TrackManager::getInstance().clearAllTracks();
    }

    ClipId place(const ClipInfo& clip) {
        ClipManager::getInstance().clearAllClips();
        ClipManager::getInstance().restoreClip(clip);
        return clip.id;
    }
};

constexpr int kClips = 300;

}  // namespace

TEST_CASE("The engine, the painters and the editors read one MIDI fold", "[clip][midi][fold]") {
    Fixture fixture;
    for (int n = 0; n < kClips; ++n) {
        const auto clip = randomClip(fixture.rng, fixture.track);
        INFO(describe(clip));

        for (const double block : {0.37, 1.0, 5.0})
            REQUIRE(engineNoteOns(clip, block) == paintedNoteOns(clip));

        for (double t = clip.placement.startBeat; t < clip.placement.endBeat(); t += 0.37) {
            MidiFoldPass passes[kMaxFoldPassesPerBlock];
            REQUIRE(foldBlock(clip.midiFold(), t, t + kEps, clip.placement.endBeat(), passes) >= 1);
            const double content = contentBeatAt(clip.midiFold(), t);
            REQUIRE(passes[0].contentStart == Approx(content).margin(kEps));

            const auto editor = ClipOperations::contentBeatAtTimelineBeat(clip, t, kBpm);
            REQUIRE(editor.has_value());
            REQUIRE(*editor == Approx(content).margin(kEps));
            REQUIRE(ClipOperations::timelineBeatForContentBeat(clip, content, t, kBpm) ==
                    Approx(t).margin(kEps));
        }

        // The arrangement's loop lines (V1) sit where the engine and painters start a pass.
        const auto fold = clip.midiFold();
        std::vector<double> lines;
        forEachLoopReturn(fold, clip.placement.lengthBeats, [&](double at) {
            lines.push_back(at);
            const double t = clip.placement.startBeat + at;
            REQUIRE(contentBeatAt(fold, t) == Approx(fold.loopStartBeats).margin(kEps));
            MidiFoldPass passes[kMaxFoldPassesPerBlock];
            REQUIRE(foldBlock(fold, t, t + kEps, clip.placement.endBeat(), passes) >= 1);
            REQUIRE(passes[0].startsPass);
        });
        std::vector<double> passStarts;
        forEachPlayedRange(fold, clip.placement.lengthBeats,
                           [&](const MidiFoldPass& pass, double from, double) {
                               const double at = pass.timelineOfContentZero + from;
                               if (at > kEps && pass.startsPass)
                                   passStarts.push_back(at);
                           });
        REQUIRE(passStarts.size() == lines.size());
        for (size_t i = 0; i < lines.size(); ++i)
            REQUIRE(passStarts[i] == Approx(lines[i]).margin(kEps));
    }
}

TEST_CASE("Turning a MIDI clip's loop on and off keeps its first pass", "[clip][midi][fold]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();
    for (int n = 0; n < kClips; ++n) {
        auto clip = randomClip(fixture.rng, fixture.track);
        INFO(describe(clip));
        const bool startLooped = clip.loopEnabled;
        const ClipId id = fixture.place(clip);
        const auto& placed = live(id);
        const double start = placed.placement.startBeat;
        const auto before = joined(heard(placed));
        const double anchorBefore = contentBeatAt(placed.midiFold(), start);

        cm.setClipLoopEnabled(id, !startLooped, kBpm);
        REQUIRE(contentBeatAt(live(id).midiFold(), start) == Approx(anchorBefore).margin(kEps));

        // Until the loop wraps, the clip plays exactly what it did.
        const auto& looped = startLooped ? clip : live(id);
        const double firstWrap = start + looped.midiFold().loopStartBeats +
                                 looped.midiFold().loopLengthBeats - anchorBefore;
        const double until = std::min(placed.placement.endBeat(), firstWrap);
        requireSame(within(heard(live(id)), start, until), within(before, start, until));

        // Toggled back, the clip plays exactly what it did (L3).
        cm.setClipLoopEnabled(id, startLooped, kBpm);
        requireSame(joined(heard(live(id))), before);
    }
}

TEST_CASE("Splitting a MIDI clip anywhere keeps every note where it sounded",
          "[clip][midi][fold]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();
    for (int n = 0; n < kClips; ++n) {
        const auto clip = randomClip(fixture.rng, fixture.track);
        INFO(describe(clip));
        if (clip.placement.lengthBeats < 0.5)
            continue;
        const ClipId id = fixture.place(clip);
        const auto before = joined(heard(live(id)));

        const double at = clip.placement.startBeat +
                          quantized(fixture.rng, 0.25, clip.placement.lengthBeats - 0.25);
        INFO("split at " << at);
        const ClipId right = cm.splitClipAtBeat(id, at, kBpm);
        REQUIRE(right != INVALID_CLIP_ID);

        auto after = heard(live(id));
        const auto rightHeard = heard(live(right));
        after.insert(after.end(), rightHeard.begin(), rightHeard.end());
        requireSame(joined(after), before);
    }
}

TEST_CASE("Pasting a MIDI clip or a range of one plays what was copied", "[clip][midi][fold]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();
    for (int n = 0; n < kClips; ++n) {
        const auto clip = randomClip(fixture.rng, fixture.track);
        INFO(describe(clip));
        const ClipId id = fixture.place(clip);
        const auto& source = live(id);
        const auto before = joined(heard(source));
        const double start = source.placement.startBeat;
        const double end = source.placement.endBeat();
        const double target = end + 16.0;

        cm.copyToClipboard({id});
        auto pasted = cm.pasteFromClipboardBeats(target, fixture.track, ClipView::Arrangement);
        REQUIRE(pasted.size() == 1);
        requireSame(joined(heard(live(pasted.front()))),
                    within(before, start, end, target - start));
        cm.deleteClip(pasted.front());

        const double from =
            start + quantized(fixture.rng, 0.0, source.placement.lengthBeats - 0.25);
        const double to = std::min(end, from + quantized(fixture.rng, 0.25, 12.0));
        INFO("range " << from << ".." << to);
        cm.copyBeatRangeToClipboard(from, to, {fixture.track}, kBpm);
        pasted = cm.pasteFromClipboardBeats(target, fixture.track, ClipView::Arrangement);
        REQUIRE(pasted.size() == 1);
        requireSame(joined(heard(live(pasted.front()))), within(before, from, to, target - from));
    }
}

TEST_CASE("Trimming and flattening a MIDI clip keep what plays", "[clip][midi][fold]") {
    Fixture fixture;
    for (int n = 0; n < kClips; ++n) {
        auto clip = randomClip(fixture.rng, fixture.track);
        INFO(describe(clip));
        const auto before = joined(heard(clip));
        const double end = clip.placement.endBeat();

        // Left edge in to a random point, then back out past the original start.
        const double trimTo = quantized(fixture.rng, 0.25, clip.placement.lengthBeats);
        INFO("trim to " << trimTo);
        auto trimmed = clip;
        ClipOperations::resizeContainerFromLeftBeats(trimmed, trimTo, kBpm);
        requireSame(joined(heard(trimmed)), within(before, end - trimTo, end));

        // Back out to the original start, and past it, where only what was before it is new.
        // A start before the loop comes back only if the trim stayed in that first stretch.
        const auto fold = clip.midiFold();
        const bool startInLoop = !fold.loops() || fold.anchorBeats >= fold.loopStartBeats;
        const bool trimInPreRoll =
            clip.placement.lengthBeats - trimTo < fold.loopStartBeats - fold.anchorBeats;
        if (startInLoop || trimInPreRoll) {
            auto restored = trimmed;
            ClipOperations::resizeContainerFromLeftBeats(restored, clip.placement.lengthBeats,
                                                         kBpm);
            requireSame(joined(heard(restored)), before);
            auto widened = trimmed;
            ClipOperations::resizeContainerFromLeftBeats(widened,
                                                         (clip.placement.lengthBeats + 2.0), kBpm);
            requireSame(within(heard(widened), clip.placement.startBeat, end), before);
        }

        auto flattened = clip;
        ClipOperations::flattenMidiClip(flattened);
        REQUIRE_FALSE(flattened.loopEnabled);
        requireSame(joined(heard(flattened)), before);
    }
}
