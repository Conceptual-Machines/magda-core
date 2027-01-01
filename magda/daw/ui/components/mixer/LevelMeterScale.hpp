// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <cmath>

#include "magda/sdk/meter/MeterModel.hpp"

/// MAGDA's meter scale, the SDK default (docs/meter.md in magda-sdk).
namespace magda::level_meter_scale {

inline constexpr sdk::MeterScale scale{};

static constexpr float minDb = scale.minDb;
static constexpr float maxDb = scale.maxDb;
static constexpr float meterCurveExponent = scale.curveExponent;

inline float gainToDb(float gain) {
    return scale.gainToDb(gain);
}

inline float dbToMeterPos(float db) {
    return scale.dbToPosition(db);
}

inline float meterPosToDb(float pos) {
    return scale.positionToDb(pos);
}

/// A held peak for a readout: one decimal, or -inf.
inline juce::String peakText(float gain) {
    const auto db = gainToDb(gain);
    if (db <= minDb)
        return "-inf";
    return {std::abs(db) < 0.05f ? 0.0f : db, 1};
}

inline double dbFillProportion(double db) {
    return static_cast<double>(dbToMeterPos(static_cast<float>(db)));
}

}  // namespace magda::level_meter_scale
