// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/ClipOcclusion.hpp"

/**
 * Tests for what a stacked arrangement clip actually plays (#2003).
 *
 * Clips are never cut to make room for one another: the clip on top owns the
 * span it covers and the one underneath plays what is left, derived from the
 * placements every time. These are pure - no ClipManager, no engine.
 */

using namespace magda;

namespace {

ClipInfo makeClip(ClipId id, double startBeat, double lengthBeats, int stackOrder,
                  ClipType type = ClipType::Audio) {
    ClipInfo clip;
    clip.id = id;
    clip.view = ClipView::Arrangement;
    if (type == ClipType::Audio) {
        clip.setAudioContent();
        // Crossfade joints are opt-in; these tests set the flag where they mean it.
        clip.autoCrossfade = false;
    } else {
        clip.setMidiContent();
    }
    clip.setPlacementBeats(startBeat, lengthBeats);
    clip.stackOrder = stackOrder;
    return clip;
}

}  // namespace

TEST_CASE("occlusion - a clip with nothing over it plays whole", "[clip][occlusion]") {
    const std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 16.0, 8.0, 2)};

    const auto spans = computeAudibleSpans(lane);

    REQUIRE(spans.at(1).audible);
    CHECK(spans.at(1).startBeat == Catch::Approx(0.0));
    CHECK(spans.at(1).lengthBeats == Catch::Approx(8.0));
    REQUIRE(spans.at(2).audible);
    CHECK(spans.at(2).startBeat == Catch::Approx(16.0));
    CHECK(spans.at(2).lengthBeats == Catch::Approx(8.0));
}

TEST_CASE("occlusion - the clip on top takes the span it covers", "[clip][occlusion]") {
    SECTION("covering a tail shortens the clip below") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 4.0, 8.0, 2)};

        const auto spans = computeAudibleSpans(lane);

        REQUIRE(spans.at(1).audible);
        CHECK(spans.at(1).startBeat == Catch::Approx(0.0));
        CHECK(spans.at(1).lengthBeats == Catch::Approx(4.0));
        // The clip on top is untouched.
        CHECK(spans.at(2).lengthBeats == Catch::Approx(8.0));
    }

    SECTION("covering a head moves the start of the clip below") {
        const std::vector<ClipInfo> lane{makeClip(1, 8.0, 8.0, 1), makeClip(2, 4.0, 8.0, 2)};

        const auto spans = computeAudibleSpans(lane);

        REQUIRE(spans.at(1).audible);
        CHECK(spans.at(1).startBeat == Catch::Approx(12.0));
        CHECK(spans.at(1).lengthBeats == Catch::Approx(4.0));
    }

    SECTION("covering end to end silences the clip below") {
        const std::vector<ClipInfo> lane{makeClip(1, 4.0, 4.0, 1), makeClip(2, 0.0, 16.0, 2)};

        const auto spans = computeAudibleSpans(lane);

        CHECK_FALSE(spans.at(1).audible);
        CHECK(spans.at(2).audible);
    }
}

// Geometry alone cannot say who is on top: the same two placements mean
// "dropped a big clip over a small one" or "dropped a small clip onto a big
// one" depending only on which the user placed last.
TEST_CASE("occlusion - stack order decides which clip wins, not size", "[clip][occlusion]") {
    SECTION("the big clip placed last covers the small one") {
        const std::vector<ClipInfo> lane{makeClip(1, 4.0, 4.0, 1), makeClip(2, 0.0, 16.0, 2)};

        const auto spans = computeAudibleSpans(lane);

        CHECK_FALSE(spans.at(1).audible);
        CHECK(spans.at(2).lengthBeats == Catch::Approx(16.0));
    }

    SECTION("the small clip placed last sits on top of the big one") {
        const std::vector<ClipInfo> lane{makeClip(1, 4.0, 4.0, 2), makeClip(2, 0.0, 16.0, 1)};

        const auto spans = computeAudibleSpans(lane);

        CHECK(spans.at(1).audible);
        CHECK(spans.at(1).lengthBeats == Catch::Approx(4.0));
        // The clip below keeps its whole span and reports the hole in the
        // middle of it. A MIDI clip plays around that by leaving out the notes
        // inside it; an audio clip cannot, so ClipManager splits audio before
        // it ever gets here.
        CHECK(spans.at(2).audible);
        CHECK(spans.at(2).lengthBeats == Catch::Approx(16.0));
        REQUIRE(spans.at(2).silenced.size() == 1);
        CHECK(spans.at(2).silenced[0].start.value == Catch::Approx(4.0));
        CHECK(spans.at(2).silenced[0].end.value == Catch::Approx(8.0));
    }
}

TEST_CASE("occlusion - edges pull in, the middle becomes a hole", "[clip][occlusion]") {
    SECTION("a cover touching an edge shortens the clip rather than holing it") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 16.0, 1), makeClip(2, 12.0, 8.0, 2)};

        const auto spans = computeAudibleSpans(lane);

        CHECK(spans.at(1).lengthBeats == Catch::Approx(12.0));
        CHECK(spans.at(1).silenced.empty());
    }

    SECTION("two clips dropped into the middle leave two holes") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 32.0, 1), makeClip(2, 4.0, 4.0, 2),
                                         makeClip(3, 20.0, 4.0, 3)};

        const auto spans = computeAudibleSpans(lane);

        CHECK(spans.at(1).lengthBeats == Catch::Approx(32.0));
        REQUIRE(spans.at(1).silenced.size() == 2);
        CHECK(spans.at(1).silenced[0].start.value == Catch::Approx(4.0));
        CHECK(spans.at(1).silenced[1].start.value == Catch::Approx(20.0));
    }

    SECTION("abutting covers merge into one hole") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 32.0, 1), makeClip(2, 8.0, 4.0, 2),
                                         makeClip(3, 12.0, 4.0, 3)};

        const auto spans = computeAudibleSpans(lane);

        REQUIRE(spans.at(1).silenced.size() == 1);
        CHECK(spans.at(1).silenced[0].start.value == Catch::Approx(8.0));
        CHECK(spans.at(1).silenced[0].end.value == Catch::Approx(16.0));
    }
}

// AUTO-XFADE shapes an overlap that already plays both; it cannot keep a clip
// alive on its own. Play-through is the only switch that decides (#2003).
TEST_CASE("occlusion - AUTO-XFADE does not decide what plays", "[clip][occlusion][crossfade]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};
    lane[0].autoCrossfade = true;
    lane[1].autoCrossfade = true;

    SECTION("flagged on both, and still a cover") {
        CHECK(computeAudibleSpans(lane).at(1).lengthBeats == Catch::Approx(6.0));
        CHECK(computeBothPlayRanges(lane, 1).empty());
    }

    SECTION("play-through is what opens it up, fades and all") {
        lane[1].overlapPlaysBoth = true;

        CHECK(computeAudibleSpans(lane).at(1).lengthBeats == Catch::Approx(8.0));
        CHECK(computeAudibleSpans(lane).at(2).lengthBeats == Catch::Approx(8.0));
        CHECK(computeBothPlayRanges(lane, 1).size() == 1);
    }

    SECTION("containment follows the same switch") {
        std::vector<ClipInfo> covering{makeClip(1, 4.0, 4.0, 1), makeClip(2, 0.0, 16.0, 2)};
        covering[0].autoCrossfade = true;
        covering[1].autoCrossfade = true;

        CHECK_FALSE(computeAudibleSpans(covering).at(1).audible);

        covering[1].overlapPlaysBoth = true;
        CHECK(computeAudibleSpans(covering).at(1).audible);
        CHECK(computeAudibleSpans(covering).at(1).lengthBeats == Catch::Approx(4.0));
    }
}

// A clip switched off by hand (#1736) plays nothing, so it has nothing to
// impose on the clip below it.
TEST_CASE("occlusion - a disabled clip covers nothing", "[clip][occlusion]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 4.0, 8.0, 2)};
    lane[1].enabled = false;

    const auto spans = computeAudibleSpans(lane);

    CHECK(spans.at(1).audible);
    CHECK(spans.at(1).lengthBeats == Catch::Approx(8.0));
}

// Stacking three deep: each clip only answers to the ones above it.
TEST_CASE("occlusion - covers accumulate down the stack", "[clip][occlusion]") {
    const std::vector<ClipInfo> lane{makeClip(1, 0.0, 16.0, 1), makeClip(2, 12.0, 8.0, 2),
                                     makeClip(3, 8.0, 8.0, 3)};

    const auto spans = computeAudibleSpans(lane);

    // 3 is on top and whole; 2 loses its head to 3; 1 loses its tail to both.
    CHECK(spans.at(3).lengthBeats == Catch::Approx(8.0));
    CHECK(spans.at(2).startBeat == Catch::Approx(16.0));
    CHECK(spans.at(2).lengthBeats == Catch::Approx(4.0));
    CHECK(spans.at(1).startBeat == Catch::Approx(0.0));
    CHECK(spans.at(1).lengthBeats == Catch::Approx(8.0));
}

// The hatch says "two clips are sounding here", so it appears exactly where
// play-through is in effect - on both clips of the pair, and nowhere else.
TEST_CASE("occlusion - the hatch marks what plays together", "[clip][occlusion]") {
    SECTION("touching edges are not an overlap") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 8.0, 8.0, 2)};

        CHECK(computeBothPlayRanges(lane, 2).empty());
        CHECK(computeBothPlayRanges(lane, 1).empty());
        CHECK(computeAudibleSpans(lane).at(1).lengthBeats == Catch::Approx(8.0));
        CHECK(computeAudibleSpans(lane).at(1).silenced.empty());
    }

    SECTION("a gap between them") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 12.0, 8.0, 2)};
        lane[1].overlapPlaysBoth = true;

        CHECK(computeBothPlayRanges(lane, 2).empty());
        CHECK(computeBothPlayRanges(lane, 1).empty());
    }

    SECTION("an overlap that plays only the top clip is not marked") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};

        CHECK(computeBothPlayRanges(lane, 1).empty());
        CHECK(computeBothPlayRanges(lane, 2).empty());
    }

    SECTION("one that plays both is marked on both clips, over what they share") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};
        lane[0].overlapPlaysBoth = true;

        for (ClipId id : {ClipId{1}, ClipId{2}}) {
            const auto shared = computeBothPlayRanges(lane, id);
            REQUIRE(shared.size() == 1);
            CHECK(shared[0].start.value == Catch::Approx(6.0));
            CHECK(shared[0].end.value == Catch::Approx(8.0));
        }
    }
}

// The body of a clip goes translucent only where it stands on a clip that is
// still heard - otherwise there is nothing left to show.
TEST_CASE("occlusion - a clip shows through what it does not silence", "[clip][occlusion]") {
    SECTION("a plain cover shows nothing through") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};

        CHECK(computeShowThroughRanges(lane, 2).empty());
    }

    SECTION("playing through does") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};
        lane[1].overlapPlaysBoth = true;

        const auto showing = computeShowThroughRanges(lane, 2);
        REQUIRE(showing.size() == 1);
        CHECK(showing[0].start.value == Catch::Approx(6.0));
        CHECK(showing[0].end.value == Catch::Approx(8.0));
    }

    SECTION("AUTO-XFADE on its own does not") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};
        lane[0].autoCrossfade = true;
        lane[1].autoCrossfade = true;

        CHECK(computeShowThroughRanges(lane, 2).empty());
    }

    SECTION("the clip underneath asking makes the one on top show it through") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};
        lane[0].overlapPlaysBoth = true;

        CHECK(computeShowThroughRanges(lane, 2).size() == 1);
    }

    SECTION("and the clip underneath shows nothing through, being underneath") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};
        lane[1].overlapPlaysBoth = true;

        CHECK(computeShowThroughRanges(lane, 1).empty());
    }
}

// Playing through is a per-clip switch, and it works the same for audio and for
// MIDI - unlike the crossfade, which needs two waveforms (#2003).
TEST_CASE("occlusion - a clip set to play through is not covered", "[clip][occlusion]") {
    // Either side can ask. The clip you reach for when something goes quiet is
    // the one that went quiet, which is the one underneath - making the covering
    // clip the sole owner meant ticking it there did nothing at all (#2003).
    SECTION("the clip underneath asking is enough") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 16.0, 1), makeClip(2, 4.0, 4.0, 2)};
        lane[0].overlapPlaysBoth = true;

        CHECK(computeAudibleSpans(lane).at(1).silenced.empty());
        CHECK(computeAudibleSpans(lane).at(1).lengthBeats == Catch::Approx(16.0));
    }

    SECTION("and so is the clip on top asking") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 16.0, 1), makeClip(2, 4.0, 4.0, 2)};
        lane[1].overlapPlaysBoth = true;

        const auto spans = computeAudibleSpans(lane);
        CHECK(spans.at(1).lengthBeats == Catch::Approx(16.0));
        CHECK(spans.at(1).silenced.empty());
    }

    SECTION("neither: the top one takes the span it covers") {
        const std::vector<ClipInfo> lane{makeClip(1, 0.0, 16.0, 1), makeClip(2, 4.0, 4.0, 2)};

        REQUIRE(computeAudibleSpans(lane).at(1).silenced.size() == 1);
    }

    SECTION("MIDI clips use the same switch, from either side") {
        std::vector<ClipInfo> lane{makeClip(1, 0.0, 16.0, 1, ClipType::MIDI),
                                   makeClip(2, 4.0, 4.0, 2, ClipType::MIDI)};
        REQUIRE(computeAudibleSpans(lane).at(1).silenced.size() == 1);

        lane[1].overlapPlaysBoth = true;
        CHECK(computeAudibleSpans(lane).at(1).silenced.empty());

        lane[1].overlapPlaysBoth = false;
        lane[0].overlapPlaysBoth = true;
        CHECK(computeAudibleSpans(lane).at(1).silenced.empty());
    }
}

// A clip that swallows another whole draws no fade of its own - it has no edge
// inside the clip below it. What it does instead is show through: the swallowed
// clip is still heard, so it is still seen, and it draws the fades it plays
// (#2003).
TEST_CASE("occlusion - a clip that swallows another shows it through",
          "[clip][occlusion][crossfade]") {
    std::vector<ClipInfo> lane{makeClip(1, 4.0, 4.0, 1), makeClip(2, 0.0, 16.0, 2)};
    lane[0].autoCrossfade = true;
    lane[1].autoCrossfade = true;
    lane[1].overlapPlaysBoth = true;

    const auto showing = computeShowThroughRanges(lane, 2);
    REQUIRE(showing.size() == 1);
    CHECK(showing[0].start.value == Catch::Approx(4.0));
    CHECK(showing[0].end.value == Catch::Approx(8.0));

    SECTION("without play-through it is a cover, and covers show nothing") {
        const std::vector<ClipInfo> unflagged{makeClip(1, 4.0, 4.0, 1), makeClip(2, 0.0, 16.0, 2)};

        CHECK(computeShowThroughRanges(unflagged, 2).empty());
    }
}

TEST_CASE("drop preview - a plain drop trims what the clip lands on (#3664)", "[clip][occlusion]") {
    auto left = makeClip(1, 0.0, 8.0, 1);
    auto right = makeClip(2, 6.0, 8.0, 2);
    left.overlapPlaysBoth = right.overlapPlaysBoth = true;  // kept by an earlier Cmd drop
    left.autoCrossfade = right.autoCrossfade = true;
    std::vector<ClipInfo> lane{left, right, makeClip(3, 20.0, 4.0, 3), makeClip(4, 30.0, 2.0, 4)};
    lane[3].setPlacementBeats(28.0, 2.0);

    previewDropOutcome(lane, {2}, false);

    CHECK(computeBothPlayRanges(lane, 2).empty());
    CHECK(computeBothPlayRanges(lane, 1).empty());
    const auto* trimmed = &*std::ranges::find(lane, ClipId{1}, &ClipInfo::id);
    CHECK(trimmed->placement.lengthBeats == Catch::Approx(6.0));
}

TEST_CASE("drop preview - a clip covered whole is gone, one landed in is split",
          "[clip][occlusion]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 16.0, 1), makeClip(2, 4.0, 4.0, 2),
                               makeClip(3, 20.0, 2.0, 3)};
    lane[2].setPlacementBeats(5.0, 2.0);

    previewDropOutcome(lane, {2}, false);

    CHECK(std::ranges::find(lane, ClipId{3}, &ClipInfo::id) == lane.end());
    const auto* head = &*std::ranges::find(lane, ClipId{1}, &ClipInfo::id);
    CHECK(head->placement.lengthBeats == Catch::Approx(4.0));
    const auto tail = std::ranges::find(lane, INVALID_CLIP_ID, &ClipInfo::id);
    REQUIRE(tail != lane.end());
    CHECK(tail->placement.startBeat == Catch::Approx(8.0));
    CHECK(tail->placement.lengthBeats == Catch::Approx(8.0));
}

TEST_CASE("drop preview - under Cmd the overlap plays both and audio crossfades",
          "[clip][occlusion]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};

    previewDropOutcome(lane, {2}, true);

    CHECK(lane[0].placement.lengthBeats == Catch::Approx(8.0));
    CHECK(lane[0].autoCrossfade);
    CHECK(lane[1].autoCrossfade);
    REQUIRE(computeBothPlayRanges(lane, 2).size() == 1);
}

TEST_CASE("drop preview - clips placed together never trim each other", "[clip][occlusion]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};

    previewDropOutcome(lane, {1, 2}, false);

    CHECK(lane[0].placement.lengthBeats == Catch::Approx(8.0));
    CHECK(lane[1].placement.lengthBeats == Catch::Approx(8.0));
}

TEST_CASE("drop preview - a move keeps the crossfade it already had", "[clip][occlusion]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 5.0, 8.0, 2)};
    lane[0].overlapPlaysBoth = lane[1].overlapPlaysBoth = true;

    previewDropOutcome(lane, {2}, false, {1});

    CHECK(lane[0].placement.lengthBeats == Catch::Approx(8.0));
    REQUIRE(computeBothPlayRanges(lane, 2).size() == 1);
}

TEST_CASE("drop preview - a second clip dropped in trims the first one's tail",
          "[clip][occlusion]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 20.0, 1), makeClip(2, 4.0, 4.0, 2),
                               makeClip(3, 12.0, 4.0, 3)};

    previewDropOutcome(lane, {2, 3}, false);

    double covered = 0.0;
    for (const auto& clip : lane)
        if (clip.id == 1 || clip.id == INVALID_CLIP_ID)
            covered += clip.placement.lengthBeats;
    CHECK(covered == Catch::Approx(12.0));  // [0,4] [8,12] [16,20]
}

TEST_CASE("drop preview - clips dropped together under Cmd don't play through each other",
          "[clip][occlusion]") {
    std::vector<ClipInfo> lane{makeClip(1, 0.0, 8.0, 1), makeClip(2, 6.0, 8.0, 2)};

    previewDropOutcome(lane, {1, 2}, true);

    CHECK_FALSE(lane[0].overlapPlaysBoth);
    CHECK_FALSE(lane[1].overlapPlaysBoth);
}
