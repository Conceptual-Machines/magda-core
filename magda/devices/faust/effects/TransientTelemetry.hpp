// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <magda/sdk/telemetry/Telemetry.hpp>
#include <string_view>

namespace magda::devices::faust {

/**
 * @brief What the Transient draws: a ring of frames, kFramesPerSecond of them.
 *
 * Each frame is input peak, output peak, attack gain in dB, sustain gain in dB. writePosition()
 * advances in whole frames of kFrameSize values.
 */
class TransientTelemetry : public sdk::SampleRingTelemetry {
  public:
    static constexpr std::string_view kKey = "transient";
    static constexpr int kFrameSize = 4;
    static constexpr int kFramesPerSecond = 2000;

    std::string_view telemetryKey() const override {
        return kKey;
    }
};

}  // namespace magda::devices::faust
