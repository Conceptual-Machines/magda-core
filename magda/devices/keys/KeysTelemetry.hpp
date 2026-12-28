// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <magda/sdk/telemetry/Telemetry.hpp>
#include <string_view>

namespace magda::devices::keys {

/**
 * @brief What a keyboard faceplate (Keys, Pianoforte) reads off the audio thread: each key's ring
 * and whether it is held, and the sustain pedal.
 */
class KeysTelemetry final : public sdk::DeviceTelemetry {
  public:
    static constexpr std::string_view kKey = "keys";

    std::string_view telemetryKey() const override {
        return kKey;
    }

    // Audio thread, once a block.
    void setKey(int note, float level, bool down) {
        level_[static_cast<size_t>(note)].store(level, std::memory_order_relaxed);
        down_[static_cast<size_t>(note)].store(down, std::memory_order_relaxed);
    }
    void setSustain(float position) {
        sustain_.store(position, std::memory_order_relaxed);
    }

    // Any thread.
    /// How much of its strike a key still rings, 0 to 1.
    float level(int note) const {
        return level_[static_cast<size_t>(note)].load(std::memory_order_relaxed);
    }
    bool down(int note) const {
        return down_[static_cast<size_t>(note)].load(std::memory_order_relaxed);
    }
    /// The pedal, 0 (up) to 1 (down).
    float sustain() const {
        return sustain_.load(std::memory_order_relaxed);
    }

  private:
    std::array<std::atomic<float>, 128> level_{};
    std::array<std::atomic<bool>, 128> down_{};
    std::atomic<float> sustain_{0.0f};
};

}  // namespace magda::devices::keys
