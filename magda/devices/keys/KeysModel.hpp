// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <magda/sdk/device/ParameterDescriptor.hpp>
#include <vector>

namespace magda::devices::keys {

/**
 * @brief Keys' parameters and what a key makes of them, shared by the device and its panel.
 *
 * An electric piano by modal synthesis: a hammer strikes a tine or a reed, a few decaying modes
 * ring, and a pickup reads them through its curve.
 */
inline constexpr const char* kPluginId = "keys";

enum Param {
    Model,
    Hammer,
    Bell,
    Velocity,
    Bark,
    Voicing,
    Decay,
    Release,
    Variation,
    Tune,
    OutputDb,
    NumParams
};

/// Tine: a magnetic pickup reads its swing. Reed: an electrostatic one reads its gap.
enum class ModelKind { Tine, Reed };

inline constexpr int kModes = 3;

using Reals = std::array<float, NumParams>;

/// One mode of a struck key: frequency, level after the strike, and time to fall 60 dB.
struct Mode {
    double hz = 0.0, level = 0.0, t60 = 1.0;
};

/// What a key plays at a velocity: its modes, the hammer's contact, and its pickup.
struct Strike {
    ModelKind model = ModelKind::Tine;
    std::array<Mode, kModes> modes{};
    /// The hammer's contact, in seconds: shorter when harder, so brighter.
    double contact = 0.002;
    /// The swing into the pickup, in pickup widths, and the tine's offset from its centre.
    double swing = 0.5, offset = 0.5;
    /// The hammer's knock: level and length in seconds.
    double knock = 0.0, knockLength = 0.004;
    double releaseT60 = 0.12;
};

const std::vector<sdk::ParameterDescriptor>& descriptors();
Reals defaults();
ModelKind modelOf(const Reals& reals);

/** @brief Key @p note struck at @p velocity (0 to 1), below Nyquist at @p sampleRate. */
Strike strikeOf(const Reals& reals, int note, double velocity, double sampleRate);

/**
 * @brief The pickup's reading of a swing @p u (in pickup widths) at @p offset.
 *
 * Tine: the flux through a magnetic pickup, highest with the tine over its centre; the output is
 * its change. Reed: the inverse of the gap to an electrostatic plate, so it rises steeply as the
 * reed nears it.
 */
double pickup(ModelKind model, double u, double offset);

/** @brief A key's own detune in cents, voicing shift and decay scale, from @p variation (0 to 1).
 */
struct KeyVariation {
    double cents = 0.0, offset = 0.0, decay = 1.0;
};
KeyVariation variationOf(int note, double variation);

}  // namespace magda::devices::keys
