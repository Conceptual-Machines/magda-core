// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <memory>

#include "TestAudioEngine.hpp"
#include "magda/daw/audio/analysis/PassBands.hpp"
#include "magda/daw/audio/analysis/TrackMeasurementTap.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/TrackMeasurementManager.hpp"

/// @file Leases that measure every track per pass, and the bands kept for each pass (#3502).

using namespace magda;
using daw::audio::PassBands;

namespace {

class FakeTap final : public daw::audio::TrackMeasurementTap {
  public:
    void setMeasurementEnabled(bool shouldMeasure) override {
        measuring = shouldMeasure;
    }
    sdk::LevelsSnapshot getSnapshot() const override {
        return levels;
    }
    std::optional<sdk::LevelsSnapshot> getPassSnapshot(double) const override {
        return std::nullopt;
    }
    std::optional<double> currentPassClock() const override {
        return passClock;
    }
    void setSpectrumCaptureEnabled(bool shouldCapture) noexcept override {
        capturing = shouldCapture;
    }
    void getMaskingBandsDb(std::array<float, daw::audio::kNumMaskingBands>& out) const override {
        out.fill(-60.0f);
    }
    std::size_t readLatestSpectrumSamples(float*, int) const noexcept override {
        return 0;
    }
    std::size_t spectrumSamplesWritten() const noexcept override {
        return 0;
    }
    double getSampleRate() const noexcept override {
        return 48000.0;
    }

    bool measuring = false;
    bool capturing = false;
    std::optional<double> passClock;
    sdk::LevelsSnapshot levels;
};

class TapEngine final : public test::TestAudioEngine {
  public:
    daw::audio::TrackMeasurementTap* ensureTrackMeasurementTap(TrackId trackId) override {
        auto& tap = taps[trackId];
        if (tap == nullptr)
            tap = std::make_unique<FakeTap>();
        return tap.get();
    }
    daw::audio::TrackMeasurementTap* trackMeasurementTap(TrackId trackId) const override {
        const auto found = taps.find(trackId);
        return found != taps.end() ? found->second.get() : nullptr;
    }
    void removeTrackMeasurementTap(TrackId trackId) override {
        taps.erase(trackId);
    }

    std::map<TrackId, std::unique_ptr<FakeTap>> taps;
};

}  // namespace

TEST_CASE("Pass bands average each pass's captures apart", "[analysis][measure-tap]") {
    PassBands passes;
    PassBands::Bands loud{};
    loud.fill(-10.0f);
    PassBands::Bands quiet{};
    quiet.fill(-40.0f);

    passes.fold(1.0, loud);
    passes.fold(1.0, loud);
    passes.fold(2.0, quiet);

    REQUIRE(passes.find(1.0).has_value());
    CHECK((*passes.find(1.0))[5] == Catch::Approx(-10.0f).margin(1e-4));
    CHECK((*passes.find(2.0))[5] == Catch::Approx(-40.0f).margin(1e-4));
    CHECK_FALSE(passes.find(3.0).has_value());

    passes.fold(3.0, quiet);
    passes.fold(4.0, quiet);
    CHECK_FALSE(passes.find(1.0).has_value());
    CHECK(passes.find(2.0).has_value());
}

TEST_CASE("A measurement lease arms every track and its capture until released",
          "[analysis][measure-tap]") {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    // Aux tracks take no MIDI input, so the engine starts no MIDI monitoring for them.
    const auto kick = tracks.createTrack("Kick", TrackType::Aux);
    const auto bass = tracks.createTrack("Bass", TrackType::Aux);
    tracks.createTrack("Divider", TrackType::Separator);
    TapEngine engine;
    tracks.setAudioEngine(&engine);
    auto& measurement = TrackMeasurementManager::getInstance();

    measurement.acquireLease("agent");
    REQUIRE(engine.taps.size() == 3);
    REQUIRE(engine.taps.count(kick) == 1);
    REQUIRE(engine.taps.count(bass) == 1);
    REQUIRE(engine.taps.count(MASTER_TRACK_ID) == 1);
    CHECK(engine.taps[kick]->measuring);
    CHECK(engine.taps[kick]->capturing);
    CHECK(engine.taps[MASTER_TRACK_ID]->measuring);
    CHECK_FALSE(engine.taps[MASTER_TRACK_ID]->capturing);

    SECTION("a consumer's track stays armed after the lease goes") {
        measurement.setGlobalEnabled(true);
        measurement.setTrackEnabled(kick, true);
        measurement.releaseLease("agent");
        CHECK(engine.taps.count(kick) == 1);
        CHECK(engine.taps.count(bass) == 0);
        CHECK_FALSE(engine.taps[kick]->capturing);
        measurement.setTrackEnabled(kick, false);
        measurement.setGlobalEnabled(false);
    }
    SECTION("the last lease released drops every tap") {
        measurement.acquireLease("other");
        measurement.releaseLease("agent");
        CHECK(engine.taps.size() == 3);
        measurement.releaseLease("other");
        CHECK(engine.taps.empty());
        CHECK_FALSE(measurement.isLeased());
    }

    measurement.releaseLease("agent");
    tracks.clearAllTracks();
    tracks.setAudioEngine(nullptr);
}

TEST_CASE("A measured track reads live only while its pass plays", "[analysis][measure-tap]") {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    const auto kick = tracks.createTrack("Kick", TrackType::Aux);
    TapEngine engine;
    tracks.setAudioEngine(&engine);
    auto& measurement = TrackMeasurementManager::getInstance();
    CHECK_FALSE(measurement.getLiveSnapshot(kick).has_value());

    measurement.acquireLease("agent");
    auto& tap = *engine.taps[kick];
    tap.levels.valid = true;
    tap.levels.momentaryLufs = -14.0f;
    CHECK_FALSE(measurement.getLiveSnapshot(kick).has_value());

    tap.passClock = 3.0;
    const auto live = measurement.getLiveSnapshot(kick);
    REQUIRE(live.has_value());
    CHECK(live->momentaryLufs == -14.0f);

    measurement.releaseLease("agent");
    CHECK_FALSE(measurement.getLiveSnapshot(kick).has_value());
    tracks.clearAllTracks();
    tracks.setAudioEngine(nullptr);
}

TEST_CASE("Reading meters measures loudness for a minute past the last read",
          "[analysis][measure-tap][3627]") {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    const auto kick = tracks.createTrack("Kick", TrackType::Aux);
    TapEngine engine;
    tracks.setAudioEngine(&engine);
    auto& measurement = TrackMeasurementManager::getInstance();

    const auto renewedAt = juce::Time::getMillisecondCounter();
    measurement.renewLoudnessLease("meters.read");
    REQUIRE(engine.taps.count(kick) == 1);
    REQUIRE(engine.taps.count(MASTER_TRACK_ID) == 1);
    CHECK(engine.taps[kick]->measuring);
    CHECK_FALSE(engine.taps[kick]->capturing);
    CHECK_FALSE(measurement.isLeased());

    measurement.expireLoudnessLeases(renewedAt);
    CHECK(engine.taps.count(kick) == 1);
    measurement.expireLoudnessLeases(renewedAt + TrackMeasurementManager::kLoudnessLeaseMs + 1000);
    CHECK(engine.taps.empty());

    tracks.clearAllTracks();
    tracks.setAudioEngine(nullptr);
}
