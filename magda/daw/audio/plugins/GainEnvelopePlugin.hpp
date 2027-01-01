// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <magda/sdk/tap/SampleRing.hpp>
#include <span>
#include <string_view>

#include "core/ParameterUtils.hpp"
#include "plugins/MagdaDevice.hpp"

namespace magda::daw::audio {

/**
 * @brief What the Gain Envelope draws: a ring of frames, kFramesPerSecond of them (#3720).
 *
 * Each frame is the curve's phase (negative while it is not playing), the input's lowest and
 * highest sample, the output's, and the applied gain. writePosition() advances in whole frames
 * of kFrameSize values.
 */
class GainEnvelopeTelemetry : public sdk::SampleRingTelemetry {
  public:
    static constexpr std::string_view kKey = "gain-envelope";
    static constexpr int kFrameSize = 6;
    static constexpr int kFramesPerSecond = 4000;

    std::string_view telemetryKey() const override {
        return kKey;
    }
};

/**
 * @brief A gain stage moved by a bundled curve modulator (#1591, #3720).
 *
 * The curve is the device's own LFO modifier, seeded at creation and linked to `gain`, which it
 * pulls down from 0 dB. The device smooths and applies it. Fall smooths the gain on its way down
 * and at a trigger, Rise on its way up.
 */
class GainEnvelopePlugin : public MagdaDevice, public GainEnvelopeTelemetry {
  public:
    GainEnvelopePlugin();

    /// "sidechain", the name the device was first saved under.
    static const char* xmlTypeName;

    static constexpr int kGainParamIndex = 0;
    static constexpr int kFallParamIndex = 1;
    static constexpr int kRiseParamIndex = 2;
    static constexpr int kChannelModeParamIndex = 3;
    static constexpr int kParamCount = 4;

    enum class ChannelMode { Stereo = 0, Sides };

    static const char* getPluginName() {
        return "Gain Envelope";
    }

    DeviceProperties properties() const override {
        return {
            .pluginId = xmlTypeName,
            .name = getPluginName(),
            .shortName = "GE",
            .deviceVersion = 2,
            .sidechain = {.kind = sdk::SidechainPort::Kind::Audio, .channels = 2},
        };
    }

    void prepare(const DevicePrepareContext& context) override;
    void reset() override;
    void process(DeviceProcessContext& context) override;
    void setCurveClock(const CurveClock& clock) override {
        clock_ = clock;
    }

    int parameterCount() const override {
        return kParamCount;
    }
    sdk::ParameterDescriptor parameterDescriptor(int index) const override;
    float parameterValue(int index) const override;
    void setParameterValue(int index, float value) override;
    void setParameterSegments(int slot, std::span<const sdk::ParameterSegment> segments) override;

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

  private:
    /// A value one of the two curve-driven parameters takes inside the block.
    struct Knot {
        int sample = 0;
        int param = 0;
        float value = 0.0f;
    };

    /// Through the cached domain: a ParameterInfo carries strings that allocate.
    float displayValue(int index) const;
    float targetGain() const;
    /// Aim the ramp at @p target over a stretch of @p numSamples, or jump there @p atTrigger.
    void aimAt(float target, int numSamples, bool atTrigger);
    float fallMs() const;
    void applyGain(DeviceProcessContext& context, int start, int numSamples);
    /// The lowest and highest sample across the channels at each of a chunk's samples.
    struct Extent {
        float low = 0.0f;
        float high = 0.0f;
    };
    static Extent extentAt(const DeviceProcessContext& context, int sample);
    void record(int sample, const Extent& input, const Extent& output, float gain);

    std::array<float, kParamCount> values_{};
    std::array<ParameterUtils::ParameterDomain, kParamCount> domains_{};

    std::array<Knot, 128> knots_{};
    int knotCount_ = 0;
    CurveClock clock_;

    double sampleRate_ = 44100.0;
    float currentGain_ = 1.0f;

    // The curve arrives one value per block. A rising step ramps over the width of the
    // last one, so a recovery is continuous; a falling one ramps inside one block, so a hit is not
    // softened.
    float rampValue_ = 1.0f;
    float rampStep_ = 0.0f;
    int rampSamplesLeft_ = 0;
    /// A trigger's jump: an eased fade from jumpFrom_ to the curve, whichever way it goes.
    int jumpSamples_ = 1;
    int jumpSamplesLeft_ = 0;
    float jumpFrom_ = 1.0f;
    float lastTarget_ = 1.0f;
    int samplesSinceChange_ = 0;

    int frameSamples_ = 12;
    int intoFrame_ = 0;
    std::array<float, kFrameSize> frame_{};
    engine::SampleRing history_{16384};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GainEnvelopePlugin)
};

}  // namespace magda::daw::audio
