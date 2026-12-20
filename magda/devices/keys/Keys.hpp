// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <magda/sdk/device/Device.hpp>
#include <magda/sdk/dsp/Biquad.hpp>
#include <vector>

#include "devices/keys/KeysModel.hpp"
#include "devices/keys/KeysTelemetry.hpp"

namespace magda::devices {

/**
 * @brief Keys: an electric piano by modal synthesis, tine or reed. JUCE-free.
 *
 * Each voice is a struck key: its modes ring from the hammer's strike, shaped by the hammer's
 * contact, and the pickup reads their sum through its curve. Notes land on their own samples;
 * the sustain pedal holds released keys.
 */
class Keys final : public sdk::Device {
  public:
    static constexpr const char* xmlTypeName = keys::kPluginId;
    static constexpr const char* kName = "Keys";
    static constexpr int kVoices = 32;
    /// Slots beyond the polyphony, where stolen voices fade out.
    static constexpr int kTails = 8;

    Keys();

    sdk::DeviceProperties properties() const override;
    void prepare(const sdk::PrepareContext& context) override;
    void reset() override;
    void process(sdk::ProcessContext& context) override;

    int parameterCount() const override {
        return keys::NumParams;
    }
    sdk::ParameterDescriptor parameterDescriptor(int slot) const override;
    float parameterValue(int slot) const override;
    void setParameterValue(int slot, float normalized) override;

    sdk::DeviceTelemetry* telemetry(std::string_view key) override;
    const sdk::DeviceTelemetry* telemetry(std::string_view key) const override;

    float real(int slot) const;
    keys::Reals reals() const;
    /// Voices sounding, for tests.
    int activeVoices() const;

  private:
    struct Voice {
        bool active = false, down = false, sustained = false, released = false;
        int note = -1;
        std::uint64_t age = 0;
        keys::Strike strike;
        std::array<double, keys::kModes> re{}, im{}, cosw{}, sinw{}, ring{}, damped{};
        double attack = 0.0, attackCoef = 0.0;
        double previous = 0.0, scale = 1.0, struck = 1.0;
        int knockLeft = 0;
        double knockLevel = 0.0, knockFall = 0.0;
        sdk::Biquad<double> knockFilter;
        double fade = 1.0, fadeStep = 0.0;
    };

    void noteOn(int note, double velocity);
    void noteOff(int note);
    void release(Voice& voice);
    void render(float* const* out, int channels, int start, int n);
    double tick(Voice& voice);
    void handleMidi(const sdk::MidiEvent& event);
    void report();
    void publishSilence();

    std::vector<sdk::ParameterDescriptor> descriptors_;
    std::vector<sdk::ParameterDomain> domains_;
    std::array<std::atomic<float>, keys::NumParams> values_;

    double sampleRate_ = 48000.0;
    keys::Reals latched_{};
    std::array<Voice, kVoices + kTails> voices_{};
    std::uint64_t clock_ = 0;
    std::uint32_t noise_ = 0x12345678u;
    bool sustain_ = false;
    double dcIn_ = 0.0, dcOut_ = 0.0, dcPole_ = 0.0;
    double outputGain_ = 0.5;
    keys::KeysTelemetry telemetry_;
};

}  // namespace magda::devices
