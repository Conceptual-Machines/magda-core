// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace magda {

/**
 * @brief Where a device's own level curve is over one block, for a faceplate that draws the
 *        signal against it (#3720).
 */
struct CurveClock {
    /// Cycle position at the first sample, or negative while the curve is not playing.
    double phaseAtStart = -1.0;
    double phasePerSample = 0.0;
    /// The sample the block's last trigger restarted the curve at, or -1.
    int restart = -1;
    bool oneShot = true;
    /// The curve starts at @ref restart itself (ModInfo::sampleAccurate).
    bool sampleAccurate = false;

    /// Cycle position at @p sample, 0 to 1, or -1 while the curve is not playing.
    float phaseAt(int sample) const {
        const bool restarted = restart >= 0 && sample >= restart;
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
