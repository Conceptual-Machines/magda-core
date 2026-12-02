// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cmath>
#include <deque>
#include <optional>

#include "MaskingDetector.hpp"

namespace magda::daw::audio {

/** @brief One track's band energy averaged over each recent pass, by the pass's clock (#3502). */
class PassBands {
  public:
    using Bands = std::array<float, kNumMaskingBands>;

    static constexpr std::size_t kPassesKept = 3;
    static constexpr double kClockTolerance = 1.0e-4;

    /// Add one capture's bands to the pass that began at @p clock.
    void fold(double clock, const Bands& bandsDb) {
        if (passes_.empty() || std::abs(passes_.back().clock - clock) > kClockTolerance) {
            passes_.push_back({.clock = clock});
            if (passes_.size() > kPassesKept)
                passes_.pop_front();
        }
        auto& pass = passes_.back();
        for (std::size_t b = 0; b < bandsDb.size(); ++b)
            pass.power[b] += std::pow(10.0, bandsDb[b] / 10.0);
        ++pass.captures;
    }

    /// The power mean of the captures folded into the pass that began at @p clock.
    std::optional<Bands> find(double clock) const {
        for (const auto& pass : passes_) {
            if (std::abs(pass.clock - clock) > kClockTolerance || pass.captures == 0)
                continue;
            Bands bandsDb{};
            for (std::size_t b = 0; b < bandsDb.size(); ++b)
                bandsDb[b] = static_cast<float>(10.0 * std::log10(pass.power[b] / pass.captures));
            return bandsDb;
        }
        return std::nullopt;
    }

  private:
    struct Pass {
        double clock = 0.0;
        std::array<double, kNumMaskingBands> power{};
        int captures = 0;
    };
    std::deque<Pass> passes_;
};

}  // namespace magda::daw::audio
