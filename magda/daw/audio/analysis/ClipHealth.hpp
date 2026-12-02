// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ClipHealth.hpp
 * @brief What a recording holds that the mix cannot fix: clipping, DC offset, noise (#3496).
 */

#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace magda::audio {

/** @brief A region, in seconds from the start of the analysed audio. */
struct HealthSpan {
    double start = 0.0;
    double end = 0.0;
};

struct ClipHealthResult {
    /// The highest sample, in dBFS; -120 for digital silence.
    double peakDb = -120.0;
    /// The largest channel mean, in dBFS; -120 when there is none.
    double dcOffsetDb = -120.0;
    /// The level of the quietest tenth of the audio, in dBFS. Empty when the take has no gaps
    /// 20 dB under its loud parts, or only digital silence in them.
    std::optional<double> noiseFloorDb;
    /// Runs of 3 or more samples at full scale, merged when under 50 ms apart.
    std::vector<HealthSpan> clipped;
    std::int64_t clippedSamples = 0;
    double durationSeconds = 0.0;
};

/** @brief Streams audio in, reports on finish(). */
class ClipHealthAnalyser {
  public:
    ClipHealthAnalyser(double sampleRate, int numChannels);

    void process(const float* const* channels, int numSamples);
    ClipHealthResult finish();

  private:
    struct Run {
        std::int64_t start = 0;
        std::int64_t length = 0;
    };

    void closeRun(Run& run, std::int64_t end);
    void closeFrame();

    double rate_;
    int numChannels_;
    int frameSamples_;
    std::int64_t position_ = 0;
    float peak_ = 0.0f;
    std::vector<double> sums_;
    std::vector<Run> runs_;
    std::vector<std::pair<std::int64_t, std::int64_t>> clippedRuns_;
    std::int64_t clippedSamples_ = 0;
    double framePower_ = 0.0;
    int frameCount_ = 0;
    std::vector<double> frameDb_;
};

}  // namespace magda::audio
