// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <magda/sdk/lockfree/MeteringBuffer.hpp>
#include <magda/sdk/tap/LevelTap.hpp>

#include "midi/MidiActivityMonitor.hpp"

/**
 * @file TrackMeters.hpp
 * @brief What the UI reads about each track's level and MIDI activity (#2579).
 */

namespace magda {

/// A tap's reading as the views take it.
inline MeterData meterDataOf(const engine::LevelTap::Levels& levels) {
    return {.peakL = levels.peak[0],
            .peakR = levels.peak[1],
            .rmsL = levels.rms[0],
            .rmsR = levels.rms[1],
            .clipped = levels.loudest() > 1.0f};
}

/// The same back, for the SDK meter model.
inline engine::LevelTap::Levels levelsOf(const MeterData& data) {
    return {.peak = {data.peakL, data.peakR}, .rms = {data.rmsL, data.rmsR}, .truePeak = {}};
}

/// Several readings as one: the loudest peak, and the RMS over all of them.
class MeterReadings {
  public:
    void add(const MeterData& reading) {
        sum_.peakL = std::max(sum_.peakL, reading.peakL);
        sum_.peakR = std::max(sum_.peakR, reading.peakR);
        squaresL_ += reading.rmsL * reading.rmsL;
        squaresR_ += reading.rmsR * reading.rmsR;
        sum_.clipped |= reading.clipped;
        ++count_;
    }

    bool empty() const {
        return count_ == 0;
    }

    MeterData combined() const {
        auto data = sum_;
        if (count_ > 0) {
            data.rmsL = std::sqrt(squaresL_ / static_cast<float>(count_));
            data.rmsR = std::sqrt(squaresR_ / static_cast<float>(count_));
        }
        return data;
    }

  private:
    MeterData sum_;
    float squaresL_ = 0.0f, squaresR_ = 0.0f;
    int count_ = 0;
};

/// Every reading @p ring holds for @p trackId, combined. Popping one
/// per frame lets a reader that slips a frame show levels that late from then on.
inline bool drainPeak(MeteringBuffer& ring, TrackId trackId, MeterData& peak) {
    MeterData reading;
    MeterReadings readings;
    while (ring.popLevels(trackId, reading))
        readings.add(reading);
    if (readings.empty())
        return false;

    peak = readings.combined();
    return true;
}

/// A master reading: its levels, and its loudest channel's true peak (#3906).
struct MasterLevels {
    MeterData levels;
    float truePeak = 0.0f;
};

/**
 * @brief The master's last readings, for any number of views.
 *
 * Each view keeps its own cursor, so none takes a reading another was owed and none misses one
 * between its frames. Message thread on both sides.
 */
class MasterHistory {
  public:
    void push(const MasterLevels& reading) {
        readings_[static_cast<std::size_t>(count_++ % kSize)] = reading;
    }

    /// What arrived since @p cursor, combined; only the newest for a view that slept longer
    /// than the history. False when nothing did.
    bool read(std::uint64_t& cursor, MasterLevels& out) const {
        if (cursor == count_)
            return false;
        if (count_ - cursor > kSize)
            cursor = count_ - 1;

        MeterReadings readings;
        out.truePeak = 0.0f;
        for (; cursor != count_; ++cursor) {
            const auto& reading = readings_[static_cast<std::size_t>(cursor % kSize)];
            readings.add(reading.levels);
            out.truePeak = std::max(out.truePeak, reading.truePeak);
        }
        out.levels = readings.combined();
        return true;
    }

  private:
    static constexpr std::uint64_t kSize = 8;
    std::array<MasterLevels, kSize> readings_;
    std::uint64_t count_ = 0;
};

/**
 * @brief Per-track level and MIDI-activity data, fed at frame rate by whichever
 * engine renders.
 *
 * The mixer, the arrangement, the session strips and recording preview have independent rings: a
 * read drains one, so two views sharing a ring would split the readings between
 * them, and a hidden view's timer still runs. Remote reads need
 * the latest value even after a long idle period, so they use atomics instead
 * of a ring that stops accepting writes when it fills.
 */
struct TrackMeters {
    MeteringBuffer mixer, arrangement, session, recording;
    struct LatestLevel {
        std::atomic<float> peakL{0.0f}, peakR{0.0f};
        std::atomic<bool> clipped{false}, available{false};
        std::atomic<juce::uint32> publishedAtMs{0};
    };
    std::array<LatestLevel, MeteringBuffer::kMaxTracks> remoteLatest;
    MasterHistory master;
    std::atomic<float> masterPeakL{0.0f};
    std::atomic<float> masterPeakR{0.0f};
    std::atomic<bool> masterPublished{false};
    std::atomic<juce::uint32> masterPublishedAtMs{0};
    std::atomic<float> outputPeakL{0.0f};
    std::atomic<float> outputPeakR{0.0f};
    std::atomic<float> outputTruePeak{0.0f};
    std::atomic<bool> outputPublished{false};
    MidiActivityMonitor midiActivity;

    void setRemotePeak(TrackId id, const MeterData& data) {
        if (id < 0 || id >= MeteringBuffer::kMaxTracks)
            return;
        auto& level = remoteLatest[static_cast<size_t>(id)];
        level.peakL.store(data.peakL, std::memory_order_relaxed);
        level.peakR.store(data.peakR, std::memory_order_relaxed);
        level.clipped.store(data.clipped, std::memory_order_relaxed);
        level.publishedAtMs.store(juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
        level.available.store(true, std::memory_order_release);
    }

    void clearRemotePeaks() {
        for (auto& level : remoteLatest)
            level.available.store(false, std::memory_order_release);
        clearMasterPeak();
        clearOutputPeak();
    }

    /// The master strip's level. MASTER_TRACK_ID is negative, so it can't live
    /// in a ring keyed by TrackId.
    void setMasterLevels(const MasterLevels& reading) {
        master.push(reading);
        masterPeakL.store(reading.levels.peakL, std::memory_order_relaxed);
        masterPeakR.store(reading.levels.peakR, std::memory_order_relaxed);
        masterPublishedAtMs.store(juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
        masterPublished.store(true, std::memory_order_release);
    }

    float getMasterPeakL() const {
        return masterPeakL.load(std::memory_order_relaxed);
    }

    float getMasterPeakR() const {
        return masterPeakR.load(std::memory_order_relaxed);
    }

    bool hasMasterPeak() const {
        return masterPublished.load(std::memory_order_acquire);
    }
    void clearMasterPeak() {
        masterPublished.store(false, std::memory_order_release);
    }

    /// What the output select lets through, master or audition source (#3081). Published only
    /// while one is compiled.
    void setOutputLevels(const MasterLevels& reading) {
        outputPeakL.store(reading.levels.peakL, std::memory_order_relaxed);
        outputPeakR.store(reading.levels.peakR, std::memory_order_relaxed);
        outputTruePeak.store(reading.truePeak, std::memory_order_relaxed);
        outputPublished.store(true, std::memory_order_release);
    }
    float getOutputPeakL() const {
        return outputPeakL.load(std::memory_order_relaxed);
    }
    float getOutputPeakR() const {
        return outputPeakR.load(std::memory_order_relaxed);
    }
    float getOutputTruePeak() const {
        return outputTruePeak.load(std::memory_order_relaxed);
    }
    bool hasOutputPeak() const {
        return outputPublished.load(std::memory_order_acquire);
    }
    void clearOutputPeak() {
        outputPublished.store(false, std::memory_order_release);
    }
};

}  // namespace magda
