// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "exec/RenderContext.hpp"
#include "tap/MeasureTap.hpp"

/// @file A track's loudness kept per pass the transport plays (#3502).

using magda::ConstBufferView;
using magda::engine::BlockInfo;
using magda::engine::MeasureTap;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 4800;  // a tenth of a second, one gating block

/// Feeds a tap one block at a time on one clock, as the executor does.
class Feed {
  public:
    explicit Feed(MeasureTap& tap) : tap_(tap) {}

    /// @p blocks blocks at @p level from @p beat, a beat per block.
    void play(double beat, int blocks, float level, double rate = kRate) {
        for (int i = 0; i < blocks; ++i)
            write(level, true, {beat + i, beat + i + 1.0}, rate);
    }

    void stop(int blocks) {
        for (int i = 0; i < blocks; ++i)
            write(0.5f, false, {0.0, 0.0}, kRate);
    }

    double clock() const {
        return clock_;
    }

  private:
    void write(float level, bool playing, magda::engine::BeatRange beats, double rate) {
        std::vector<float> samples(kBlock, level);
        const std::array<const float*, 2> channels{samples.data(), samples.data()};
        BlockInfo info;
        info.numSamples = kBlock;
        info.sampleRate = rate;
        info.playing = playing;
        info.beats = beats;
        const double length = playing ? kBlock / rate : 0.0;
        info.monotonicSeconds = {clock_, clock_ + length};
        tap_.write(ConstBufferView(channels.data(), 2, kBlock), info);
        clock_ += length;
    }

    MeasureTap& tap_;
    double clock_ = 10.0;
};

}  // namespace

TEST_CASE("A measure tap measures nothing until armed", "[engine][measure-tap]") {
    MeasureTap tap;
    Feed feed(tap);
    feed.play(0.0, 10, 0.5f);
    CHECK_FALSE(tap.latest().has_value());

    tap.arm(kRate);
    feed.play(10.0, 10, 0.5f);
    REQUIRE(tap.latest().has_value());
    CHECK(tap.latest()->levels.valid);
}

TEST_CASE("A measure tap keeps each pass apart and finds it by its clock",
          "[engine][measure-tap]") {
    MeasureTap tap;
    tap.arm(kRate);
    Feed feed(tap);

    const auto first = feed.clock();
    feed.play(0.0, 40, 0.5f);
    const auto second = feed.clock();
    feed.play(0.0, 40, 0.05f);  // the loop wraps back to beat 0

    const auto loud = tap.find(first);
    const auto quiet = tap.find(second);
    REQUIRE(loud.has_value());
    REQUIRE(quiet.has_value());
    CHECK_FALSE(loud->open);
    CHECK(quiet->open);
    CHECK(loud->levels.samplePeakDb == Catch::Approx(-6.02).margin(0.01));
    CHECK(quiet->levels.samplePeakDb == Catch::Approx(-26.02).margin(0.01));
    CHECK(loud->levels.integratedLufs > quiet->levels.integratedLufs + 15.0f);
    CHECK(tap.latest()->clockStart == second);

    SECTION("a stop closes the pass and measures nothing") {
        feed.stop(20);
        const auto stopped = tap.find(second);
        REQUIRE(stopped.has_value());
        CHECK_FALSE(stopped->open);
        CHECK(stopped->levels.samplePeakDb == quiet->levels.samplePeakDb);
        CHECK(stopped->levels.integratedLufs == quiet->levels.integratedLufs);
    }
    SECTION("a fourth pass takes the oldest one's place") {
        feed.play(0.0, 10, 0.5f);
        feed.play(0.0, 10, 0.5f);
        CHECK_FALSE(tap.find(first).has_value());
        CHECK(tap.find(second).has_value());
    }
}

TEST_CASE("A measure tap skips blocks at another rate until armed at it", "[engine][measure-tap]") {
    MeasureTap tap;
    tap.arm(kRate);
    Feed feed(tap);
    feed.play(0.0, 10, 0.5f, 96000.0);
    CHECK_FALSE(tap.latest().has_value());

    tap.arm(96000.0);
    feed.play(10.0, 10, 0.5f, 96000.0);
    REQUIRE(tap.latest().has_value());
    CHECK(tap.sampleRate() == 96000.0);
}

TEST_CASE("A re-armed measure tap starts a pass", "[engine][measure-tap]") {
    MeasureTap tap;
    tap.arm(kRate);
    Feed feed(tap);
    const auto first = feed.clock();
    feed.play(0.0, 10, 0.5f);
    tap.disarm();
    feed.play(10.0, 10, 0.5f);
    tap.arm(kRate);
    const auto resumed = feed.clock();
    feed.play(20.0, 10, 0.5f);

    CHECK(tap.find(first).has_value());
    REQUIRE(tap.latest().has_value());
    CHECK(tap.latest()->clockStart == resumed);
}
