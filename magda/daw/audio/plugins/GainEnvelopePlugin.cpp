// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/GainEnvelopePlugin.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace magda::daw::audio {

const char* GainEnvelopePlugin::xmlTypeName = "sidechain";

namespace {

// One-pole smoothing coefficient for a time constant in milliseconds.
// 0 ms returns 1 (instant).
float smoothingCoeff(float ms, double sampleRate) {
    if (ms <= 0.0f)
        return 1.0f;
    return 1.0f - std::exp(-1.0f / (ms * 0.001f * static_cast<float>(sampleRate)));
}

// Upper bound on the reconstructed stair width, and on the idle counter that
// measures it (which would otherwise grow without bound and overflow).
constexpr int kMaxStairSamples = 4096;

/// The shortest fade a trigger's jump takes: long enough not to click.
constexpr float kShortestJumpMs = 0.5f;

/// The slot table. The ids are pinned rather than derived from the names
/// because they key saved state: Fall and Rise were Attack and Release, and "channelMode" is not
/// what a name-derived scheme would make of "Channel Mode".
sdk::ParameterDescriptor slotInfo(int index) {
    sdk::ParameterDescriptor info;
    info.index = index;

    switch (index) {
        case GainEnvelopePlugin::kGainParamIndex:
            // Rests at unity. Depth is the curve's link, not this parameter.
            info.stableId = "gain";
            info.name = "Gain";
            info.minValue = 0.0f;
            info.maxValue = 1.0f;
            info.defaultValue = 1.0f;
            break;

        case GainEnvelopePlugin::kFallParamIndex:
            info.stableId = "attack";
            info.name = "Fall";
            info.unit = "ms";
            info.minValue = 0.0f;
            info.maxValue = 50.0f;
            info.defaultValue = 0.0f;
            break;

        case GainEnvelopePlugin::kRiseParamIndex:
            info.stableId = "release";
            info.name = "Rise";
            info.unit = "ms";
            info.minValue = 0.0f;
            info.maxValue = 500.0f;
            info.defaultValue = 15.0f;
            break;

        case GainEnvelopePlugin::kChannelModeParamIndex:
            info.stableId = "channelMode";
            info.name = "Channel Mode";
            info.scale = ParameterScale::Discrete;
            info.minValue = 0.0f;
            info.maxValue = 1.0f;
            info.defaultValue = 0.0f;
            info.choices = sdk::choicesFromLabels({"Stereo", "Sides"});
            break;

        default:
            break;
    }

    return info;
}

}  // namespace

GainEnvelopePlugin::GainEnvelopePlugin() {
    for (int index = 0; index < kParamCount; ++index) {
        const auto info = slotInfo(index);
        domains_[static_cast<size_t>(index)] = ParameterUtils::domainOf(info);
        values_[static_cast<size_t>(index)] =
            ParameterUtils::realToNormalized(info.defaultValue, ParameterUtils::domainOf(info));
    }
}

sdk::ParameterDescriptor GainEnvelopePlugin::parameterDescriptor(int index) const {
    if (index < 0 || index >= kParamCount)
        return {};
    return slotInfo(index);
}

float GainEnvelopePlugin::parameterValue(int index) const {
    if (index < 0 || index >= kParamCount)
        return 0.0f;
    return values_[static_cast<size_t>(index)];
}

void GainEnvelopePlugin::setParameterValue(int index, float value) {
    if (index < 0 || index >= kParamCount)
        return;
    values_[static_cast<size_t>(index)] = juce::jlimit(0.0f, 1.0f, value);
}

float GainEnvelopePlugin::displayValue(int index) const {
    return ParameterUtils::normalizedToReal(values_[static_cast<size_t>(index)],
                                            domains_[static_cast<size_t>(index)]);
}

void GainEnvelopePlugin::setParameterSegments(int slot,
                                              std::span<const sdk::ParameterSegment> segments) {
    if (segments.empty())
        return;
    setParameterValue(slot, segments.front().startValue);
    if (slot != kGainParamIndex)
        return;
    for (const auto& segment : segments.subspan(1))
        if (knotCount_ < static_cast<int>(knots_.size()))
            knots_[static_cast<size_t>(knotCount_++)] = {segment.startSample, slot,
                                                         segment.startValue};
}

float GainEnvelopePlugin::targetGain() const {
    return displayValue(kGainParamIndex);
}

float GainEnvelopePlugin::fallMs() const {
    // Anti-click floor: at 0 ms the gain has corners.
    return juce::jmax(0.3f, displayValue(kFallParamIndex));
}

void GainEnvelopePlugin::prepare(const DevicePrepareContext& context) {
    sampleRate_ = context.sampleRate;
    frameSamples_ = std::max(1, juce::roundToInt(sampleRate_ / kFramesPerSecond));
    intoFrame_ = 0;
    reset();
}

void GainEnvelopePlugin::reset() {
    currentGain_ = targetGain();
    lastTarget_ = currentGain_;
    rampValue_ = currentGain_;
    rampStep_ = 0.0f;
    rampSamplesLeft_ = 0;
    samplesSinceChange_ = 0;
    jumpSamplesLeft_ = 0;
    knotCount_ = 0;
}

void GainEnvelopePlugin::aimAt(float target, int numSamples, bool atTrigger) {
    if (atTrigger) {
        // The curve's own start, which the gain reaches in exactly Fall.
        rampValue_ = lastTarget_ = target;
        rampSamplesLeft_ = 0;
        samplesSinceChange_ = 0;
        const float jumpMs = juce::jmax(kShortestJumpMs, displayValue(kFallParamIndex));
        jumpSamples_ = juce::jmax(1, juce::roundToInt(jumpMs * 0.001 * sampleRate_));
        jumpSamplesLeft_ = jumpSamples_;
        jumpFrom_ = currentGain_;
    } else if (target != lastTarget_) {
        const bool falling = target < rampValue_;
        const int width =
            falling ? numSamples
                    : juce::jmax(numSamples, juce::jmin(kMaxStairSamples, samplesSinceChange_));
        rampStep_ = (target - rampValue_) / static_cast<float>(width);
        rampSamplesLeft_ = width;
        samplesSinceChange_ = 0;
        lastTarget_ = target;
    }
    samplesSinceChange_ = juce::jmin(samplesSinceChange_ + numSamples, kMaxStairSamples);
}

void GainEnvelopePlugin::process(DeviceProcessContext& context) {
    const int numSamples = context.numSamples();
    const auto knots = std::span{knots_}.first(static_cast<size_t>(std::exchange(knotCount_, 0)));
    if (numSamples <= 0)
        return;
    std::ranges::sort(knots, {}, &Knot::sample);

    int start = 0;
    for (size_t next = 0; start < numSamples;) {
        const int end =
            next < knots.size() ? juce::jlimit(start, numSamples, knots[next].sample) : numSamples;
        if (end > start) {
            aimAt(targetGain(), end - start, clock_.sampleAccurate && clock_.restart == start);
            applyGain(context, start, end - start);
            start = end;
        }
        if (start < numSamples)
            for (; next < knots.size() && knots[next].sample <= start; ++next)
                setParameterValue(knots[next].param, knots[next].value);
    }
}

void GainEnvelopePlugin::applyGain(DeviceProcessContext& context, int start, int numSamples) {
    const float fallCoeff = smoothingCoeff(fallMs(), sampleRate_);
    // Floored like Fall: the loudest corner is where a recovery reaches full level.
    const float riseCoeff =
        smoothingCoeff(juce::jmax(5.0f, displayValue(kRiseParamIndex)), sampleRate_);

    const int numChannels = context.audio.numChannels();
    const auto* channels = context.audio.channels();
    const bool sidesOnly = juce::roundToInt(displayValue(kChannelModeParamIndex)) ==
                               static_cast<int>(ChannelMode::Sides) &&
                           numChannels >= 2;
    const int firstPlainChannel = sidesOnly ? 2 : 0;
    const bool records = !context.isRendering;

    static constexpr int kGainChunk = 256;
    float gains[kGainChunk];
    Extent inputs[kGainChunk];
    float gain = currentGain_;

    for (int done = 0; done < numSamples;) {
        const int chunk = std::min(numSamples - done, kGainChunk);
        const int offset = start + done;

        for (int i = 0; i < chunk; ++i) {
            if (rampSamplesLeft_ > 0) {
                rampValue_ += rampStep_;
                --rampSamplesLeft_;
                if (rampSamplesLeft_ == 0)
                    rampValue_ = lastTarget_;  // land exactly, no float drift
            }
            if (jumpSamplesLeft_ > 0) {
                --jumpSamplesLeft_;
                const float done =
                    1.0f - static_cast<float>(jumpSamplesLeft_) / static_cast<float>(jumpSamples_);
                gain = jumpFrom_ + done * done * (3.0f - 2.0f * done) * (rampValue_ - jumpFrom_);
            } else {
                gain += (rampValue_ < gain ? fallCoeff : riseCoeff) * (rampValue_ - gain);
            }
            gains[i] = gain;
        }

        if (records)
            for (int i = 0; i < chunk; ++i)
                inputs[i] = extentAt(context, offset + i);

        if (sidesOnly) {
            float* left = channels[0] + offset;
            float* right = channels[1] + offset;
            for (int i = 0; i < chunk; ++i) {
                const float mid = 0.5f * (left[i] + right[i]);
                const float side = 0.5f * (left[i] - right[i]) * gains[i];
                left[i] = mid + side;
                right[i] = mid - side;
            }
        }

        for (int ch = firstPlainChannel; ch < numChannels; ++ch)
            juce::FloatVectorOperations::multiply(channels[ch] + offset, gains, chunk);

        if (records)
            for (int i = 0; i < chunk; ++i)
                record(offset + i, inputs[i], extentAt(context, offset + i), gains[i]);

        done += chunk;
    }

    currentGain_ = gain;
}

GainEnvelopePlugin::Extent GainEnvelopePlugin::extentAt(const DeviceProcessContext& context,
                                                        int sample) {
    Extent extent;
    for (int ch = 0; ch < std::min(context.audio.numChannels(), 2); ++ch) {
        const float value = context.audio.channels()[ch][sample];
        extent = ch == 0 ? Extent{value, value}
                         : Extent{std::min(extent.low, value), std::max(extent.high, value)};
    }
    return extent;
}

void GainEnvelopePlugin::record(int sample, const Extent& input, const Extent& output, float gain) {
    if (intoFrame_ == 0)
        frame_ = {clock_.phaseAt(sample), input.low, input.high, output.low, output.high, gain};
    frame_[1] = std::min(frame_[1], input.low);
    frame_[2] = std::max(frame_[2], input.high);
    frame_[3] = std::min(frame_[3], output.low);
    frame_[4] = std::max(frame_[4], output.high);
    frame_[5] = gain;
    if (++intoFrame_ >= frameSamples_) {
        history_.write(frame_.data(), kFrameSize);
        intoFrame_ = 0;
    }
}

}  // namespace magda::daw::audio
