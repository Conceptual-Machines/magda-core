// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "magda/daw/audio/TrackMeters.hpp"

using namespace magda;

TEST_CASE("A meter read drains the ring to its loudest reading", "[meters]") {
    // One reading popped per frame let a reader that slipped a frame stay that
    // far behind for good, and the ring holds eight.
    MeteringBuffer ring;
    ring.pushLevels(3, {.peakL = 0.2f, .peakR = 0.9f});
    ring.pushLevels(3, {.peakL = 0.7f, .peakR = 0.1f});
    ring.pushLevels(3, {.peakL = 0.4f, .peakR = 0.3f});

    MeterData peak;
    REQUIRE(drainPeak(ring, 3, peak));
    CHECK(peak.peakL == 0.7f);
    CHECK(peak.peakR == 0.9f);

    // Nothing is left for the next frame to show late.
    CHECK_FALSE(drainPeak(ring, 3, peak));
}

TEST_CASE("Drained readings combine as one longer reading", "[meters]") {
    MeteringBuffer ring;
    ring.pushLevels(3, {.peakL = 1.2f, .rmsL = 0.6f, .clipped = true});
    ring.pushLevels(3, {.peakL = 0.1f, .rmsL = 0.0f});

    MeterData data;
    REQUIRE(drainPeak(ring, 3, data));
    CHECK(data.rmsL == Catch::Approx(0.6f / std::sqrt(2.0f)));
    CHECK(data.clipped);
}

TEST_CASE("A tap's reading over full scale is marked clipped", "[meters]") {
    engine::LevelTap::Levels levels;
    levels.peak = {0.2f, 1.0f};
    CHECK_FALSE(meterDataOf(levels).clipped);
    levels.peak = {1.01f, 0.2f};
    CHECK(meterDataOf(levels).clipped);
}

TEST_CASE("Two views each see every master reading", "[meters]") {
    MasterHistory history;
    std::uint64_t mixer = 0, inspector = 0;
    MasterLevels seen;
    CHECK_FALSE(history.read(mixer, seen));

    history.push({.levels = {.peakL = 0.9f}, .truePeak = 1.1f});
    REQUIRE(history.read(mixer, seen));
    CHECK(seen.truePeak == 1.1f);

    history.push({.levels = {.peakL = 0.2f}, .truePeak = 0.3f});
    REQUIRE(history.read(mixer, seen));
    CHECK(seen.levels.peakL == 0.2f);
    CHECK(seen.truePeak == 0.3f);
    CHECK_FALSE(history.read(mixer, seen));

    REQUIRE(history.read(inspector, seen));
    CHECK(seen.levels.peakL == 0.9f);
    CHECK(seen.truePeak == 1.1f);
}

TEST_CASE("A view that slept past the master history reads only the newest", "[meters]") {
    MasterHistory history;
    for (int i = 0; i < 20; ++i)
        history.push({.levels = {.peakL = 1.0f - static_cast<float>(i) * 0.05f}});

    std::uint64_t cursor = 0;
    MasterLevels seen;
    REQUIRE(history.read(cursor, seen));
    CHECK(seen.levels.peakL == Catch::Approx(0.05f));
    CHECK_FALSE(history.read(cursor, seen));
}
