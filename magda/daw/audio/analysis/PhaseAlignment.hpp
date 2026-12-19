// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file PhaseAlignment.hpp
 * @brief The time offset and polarity between two recordings of one source (#3495).
 */

#pragma once

#include <vector>

namespace magda::audio {

/** @brief Where the cross-correlation of two signals peaks. */
struct PhaseAlignment {
    /// Positive when the other signal plays later than the reference; fractional.
    double offsetSamples = 0.0;
    bool inverted = false;
    /// Normalised and signed at the offset found: 1 is identical, -1 identical but inverted.
    double correlation = 0.0;
    /// 1 minus the next-highest peak over the one found; 0 when the peak is at the lag limit.
    double confidence = 0.0;
    /// False when either signal is silent.
    bool valid = false;
};

/**
 * @brief Cross-correlates @p other against @p reference over lags of up to @p maxLagSamples.
 *
 * Both are mono at one rate and start at the same instant. The correlation is summed over
 * FFT blocks, so the cost grows with the length, not with the lag range.
 */
PhaseAlignment findPhaseAlignment(const std::vector<float>& reference,
                                  const std::vector<float>& other, int maxLagSamples);

}  // namespace magda::audio
