// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

/**
 * @brief Constant-tempo beats/seconds conversions
 */
namespace magda::TimelineUtils {

/**
 * Convert beats to seconds
 * @param beats Number of beats
 * @param bpm Tempo in beats per minute
 * @return Time in seconds
 */
inline double beatsToSeconds(double beats, double bpm) {
    if (bpm <= 0) {
        return 0.0;
    }
    return beats * 60.0 / bpm;
}

/**
 * Convert seconds to beats
 * @param seconds Time in seconds
 * @param bpm Tempo in beats per minute
 * @return Number of beats
 */
inline double secondsToBeats(double seconds, double bpm) {
    if (bpm <= 0) {
        return 0.0;
    }
    return seconds * bpm / 60.0;
}

}  // namespace magda::TimelineUtils
