// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipHealth.hpp"

#include <algorithm>
#include <cmath>

namespace magda::audio {
namespace {

constexpr float kFullScale = 0.999f;  // 16-bit full scale is 32767/32768
constexpr int kMinClippedRun = 3;
constexpr double kMergeSeconds = 0.05;
constexpr double kFrameSeconds = 0.05;
constexpr double kSilenceDb = -120.0;
constexpr double kGapBelowLoudDb = 20.0;

double toDb(double amplitude) {
    return amplitude > 1.0e-6 ? 20.0 * std::log10(amplitude) : kSilenceDb;
}

double percentile(std::vector<double> values, double fraction) {
    const auto index = static_cast<std::size_t>(fraction * static_cast<double>(values.size() - 1));
    std::ranges::nth_element(values, values.begin() + static_cast<std::ptrdiff_t>(index));
    return values[index];
}

}  // namespace

ClipHealthAnalyser::ClipHealthAnalyser(double sampleRate, int numChannels)
    : rate_(sampleRate),
      numChannels_(std::max(1, numChannels)),
      frameSamples_(std::max(1, static_cast<int>(std::lround(sampleRate * kFrameSeconds)))),
      sums_(static_cast<std::size_t>(numChannels_), 0.0),
      runs_(static_cast<std::size_t>(numChannels_)) {}

void ClipHealthAnalyser::process(const float* const* channels, int numSamples) {
    for (int i = 0; i < numSamples; ++i, ++position_) {
        double power = 0.0;
        for (int ch = 0; ch < numChannels_; ++ch) {
            const float x = channels[ch][i];
            const float magnitude = std::abs(x);
            peak_ = std::max(peak_, magnitude);
            sums_[static_cast<std::size_t>(ch)] += x;
            power += static_cast<double>(x) * x;
            auto& run = runs_[static_cast<std::size_t>(ch)];
            if (magnitude >= kFullScale) {
                if (run.length++ == 0)
                    run.start = position_;
            } else {
                closeRun(run, position_);
            }
        }
        framePower_ += power / numChannels_;
        if (++frameCount_ == frameSamples_)
            closeFrame();
    }
}

void ClipHealthAnalyser::closeRun(Run& run, std::int64_t end) {
    if (run.length >= kMinClippedRun) {
        clippedRuns_.emplace_back(run.start, end);
        clippedSamples_ += run.length;
    }
    run.length = 0;
}

void ClipHealthAnalyser::closeFrame() {
    frameDb_.push_back(toDb(std::sqrt(framePower_ / frameCount_)));
    framePower_ = 0.0;
    frameCount_ = 0;
}

ClipHealthResult ClipHealthAnalyser::finish() {
    for (auto& run : runs_)
        closeRun(run, position_);
    if (frameCount_ > 0)
        closeFrame();

    ClipHealthResult result;
    result.durationSeconds = static_cast<double>(position_) / rate_;
    result.peakDb = toDb(peak_);
    result.clippedSamples = clippedSamples_;
    if (position_ > 0) {
        double offset = 0.0;
        for (const double sum : sums_)
            offset = std::max(offset, std::abs(sum / static_cast<double>(position_)));
        result.dcOffsetDb = toDb(offset);
    }

    std::ranges::sort(clippedRuns_);
    const auto merge = static_cast<std::int64_t>(std::llround(kMergeSeconds * rate_));
    std::vector<std::pair<std::int64_t, std::int64_t>> merged;
    for (const auto& run : clippedRuns_) {
        if (!merged.empty() && run.first - merged.back().second <= merge)
            merged.back().second = std::max(merged.back().second, run.second);
        else
            merged.push_back(run);
    }
    for (const auto& [start, end] : merged)
        result.clipped.push_back(
            {static_cast<double>(start) / rate_, static_cast<double>(end) / rate_});

    std::vector<double> heard;
    for (const double db : frameDb_)
        if (db > kSilenceDb)
            heard.push_back(db);
    if (heard.size() >= 2) {
        const double floor = percentile(heard, 0.10);
        if (percentile(heard, 0.95) - floor >= kGapBelowLoudDb)
            result.noiseFloorDb = floor;
    }
    return result;
}

}  // namespace magda::audio
