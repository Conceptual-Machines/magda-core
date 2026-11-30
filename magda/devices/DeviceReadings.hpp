// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <magda/sdk/telemetry/Telemetry.hpp>
#include <string_view>
#include <utility>
#include <vector>

namespace magda::devices {

/// One figure a device measures while it plays, such as its gain reduction in dB.
struct DeviceReading {
    std::string_view name;
    std::string_view unit;
    float value = 0.0f;
};

/**
 * @brief The figures a device keeps for its faceplate, for any reader (#3491).
 *
 * Each read returns the latest block's values off the atomics the audio thread writes,
 * so it is lock-free and holds no peak.
 */
class ReadingsTelemetry final : public sdk::DeviceTelemetry {
  public:
    static constexpr std::string_view kKey = "readings";
    using Read = std::function<std::vector<DeviceReading>()>;

    explicit ReadingsTelemetry(Read read) : read_(std::move(read)) {}

    std::string_view telemetryKey() const override {
        return kKey;
    }

    std::vector<DeviceReading> readings() const {
        return read_();
    }

  private:
    Read read_;
};

}  // namespace magda::devices
