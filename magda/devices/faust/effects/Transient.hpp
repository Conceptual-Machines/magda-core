// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <magda/sdk/tap/SampleRing.hpp>
#include <string_view>
#include <vector>

#include "devices/faust/CompiledEffect.hpp"
#include "devices/faust/effects/TransientTelemetry.hpp"

namespace magda::devices::faust {

/** @brief Compiled-Faust transient shaper: attack and sustain gain that ignores the input's level.
 */
class Transient : public CompiledEffect, public TransientTelemetry {
  public:
    static constexpr const char* xmlTypeName = "magda_transient";

    Transient();

    static constexpr int kAttackSlot = 0;
    static constexpr int kSustainSlot = 1;
    static constexpr int kSpeedSlot = 2;
    static constexpr int kOutputSlot = 3;
    static constexpr int kMixSlot = 4;
    static constexpr int kClipGuardSlot = 5;
    static constexpr int kHostSlotCount = 6;

    std::string devicePluginId() const override {
        return xmlTypeName;
    }
    std::string deviceName() const override {
        return "Transient";
    }

    sdk::DeviceTelemetry* telemetry(std::string_view key) override {
        return key == kKey ? this : nullptr;
    }
    const sdk::DeviceTelemetry* telemetry(std::string_view key) const override {
        return key == kKey ? this : nullptr;
    }
    std::size_t writePosition() const override {
        return history_.writePosition();
    }
    std::size_t readLatest(float* dest, int numSamples) const override {
        return history_.readLatest(dest, numSamples);
    }

  protected:
    ::dsp* createEngineDsp(int engineIndex) const override;
    std::vector<SlotInfo> slotInfos() const override;
    const char* slotIdPrefix() const override {
        return "magda_transient_";
    }
    void onPrepare(double sampleRate, int maximumBlockSize) override;
    void processAudio(sdk::ProcessContext& context) override;

  private:
    void recordInput(const sdk::ProcessContext& context);
    void recordOutput(const sdk::ProcessContext& context);

    /// Samples one telemetry frame covers.
    int frameSamples_ = 24;
    int intoFrame_ = 0;
    std::array<float, kFrameSize> frame_{};
    /// The input's magnitude, held across compute(), which overwrites the audio.
    std::vector<float> inputPeaks_;
    engine::SampleRing history_{8192};
};

}  // namespace magda::devices::faust
