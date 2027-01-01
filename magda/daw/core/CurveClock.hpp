// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>

namespace magda {

/** @brief The samples a block's triggers restarted a curve at, in order. */
struct CurveRestarts {
    std::array<int, 16> samples{};  ///< As many as a modifier takes notes in a block.
    int count = 0;

    /// Past capacity the newest takes the last place.
    void add(int sample) {
        if (count < static_cast<int>(samples.size()))
            ++count;
        samples[static_cast<unsigned>(count - 1)] = sample;
    }
    /// The last restart at or before @p sample, or -1.
    int lastBefore(int sample) const {
        int last = -1;
        for (int i = 0; i < count && samples[static_cast<unsigned>(i)] <= sample; ++i)
            last = samples[static_cast<unsigned>(i)];
        return last;
    }
};

/**
 * @brief Where a device's own level curve is over one block, for a faceplate that draws the
 *        signal against it (#3720).
 */
struct CurveClock {
    /// Cycle position at the first sample, or negative while the curve is not playing.
    double phaseAtStart = -1.0;
    double phasePerSample = 0.0;
    CurveRestarts restarts;
    bool oneShot = true;
    /// The curve starts at each of @ref restarts itself (ModInfo::sampleAccurate).
    bool sampleAccurate = false;

    /// Cycle position at @p sample, 0 to 1, or -1 while the curve is not playing.
    float phaseAt(int sample) const {
        const int restart = restarts.lastBefore(sample);
        const bool restarted = restart >= 0;
        if (!restarted && phaseAtStart < 0.0)
            return -1.0f;
        const double phase = restarted ? (sample - restart) * phasePerSample
                                       : phaseAtStart + sample * phasePerSample;
        if (phase < 1.0)
            return static_cast<float>(phase);
        return oneShot
                   ? -1.0f
                   : static_cast<float>(phase - static_cast<double>(static_cast<long long>(phase)));
    }
};

}  // namespace magda
