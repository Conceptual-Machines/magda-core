// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/MonitorCorrectionPlugin.hpp"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace magda::daw::audio {

namespace {

constexpr int kChannels = static_cast<int>(monitor::kSpeakers);
constexpr double kFadeSeconds = 0.03;
/// How long a new stage runs unheard, so its filters and tail have the programme in them.
constexpr double kBandWarmUpSeconds = 0.1;
constexpr double kLongestWarmUpSeconds = 0.5;
/// The convolution's first partition, which keeps it at no latency of its own.
constexpr int kConvolutionHead = 1024;

/** @brief One section's memory, in transposed direct form II. */
struct SectionState {
    double z1 = 0.0;
    double z2 = 0.0;

    double process(const monitor::Biquad& section, double input) {
        const double output = (section.b0 * input) + z1;
        z1 = (section.b1 * input) - (section.a1 * output) + z2;
        z2 = (section.b2 * input) - (section.a2 * output);
        return output;
    }
};

}  // namespace

/**
 * @brief One correction at one sample rate, and the uncorrected signal that goes with it.
 *
 * Built whole on the message thread; the audio thread only runs it.
 */
class MonitorCorrectionPlugin::Stage {
  public:
    Stage(const monitor::Correction* correction, double sampleRate, int maxBlock)
        : corrects_(correction != nullptr && !correction->isEmpty()) {
        if (!corrects_)
            return;
        correction_ = monitor::prepareCorrection(*correction, sampleRate);
        for (std::size_t i = 0; i < monitor::kSpeakers; ++i)
            sections_[i].resize(correction_.speakers[i].sections.size());

        warmUp_ = static_cast<int>(kBandWarmUpSeconds * sampleRate);
        if (correction_.usesConvolution())
            loadImpulseResponses(sampleRate, maxBlock);
        dry_.setSize(kChannels, correction_.latencySamples + maxBlock);
        dry_.clear();
    }

    int latencySamples() const {
        return correction_.latencySamples;
    }
    int warmUpSamples() const {
        return warmUp_;
    }

    void clear() {
        if (convolution_ != nullptr)
            convolution_->reset();
        for (auto& speaker : sections_)
            std::ranges::fill(speaker, SectionState{});
        dry_.clear();
    }

    /// Writes @p mix of the corrected signal over the rest of the uncorrected one.
    void process(const juce::AudioBuffer<float>& input, juce::AudioBuffer<float>& output,
                 const std::vector<float>& mix, int numSamples) {
        for (int channel = 0; channel < kChannels; ++channel)
            output.copyFrom(channel, 0, input, channel, 0, numSamples);
        if (!corrects_)
            return;

        if (convolution_ != nullptr) {
            juce::dsp::AudioBlock<float> block(output.getArrayOfWritePointers(), kChannels,
                                               static_cast<std::size_t>(numSamples));
            convolution_->process(juce::dsp::ProcessContextReplacing<float>(block));
        }
        for (int channel = 0; channel < kChannels; ++channel) {
            filter(channel, output.getWritePointer(channel), numSamples);
            blendDry(channel, input.getReadPointer(channel), output.getWritePointer(channel), mix,
                     numSamples);
        }
    }

    Stage* next = nullptr;  ///< In the retired list.

  private:
    void loadImpulseResponses(double sampleRate, int maxBlock) {
        const auto length =
            std::max(correction_.speakers[0].taps.size(), correction_.speakers[1].taps.size());
        juce::AudioBuffer<float> impulse(kChannels, static_cast<int>(length));
        impulse.clear();
        for (int channel = 0; channel < kChannels; ++channel) {
            const auto& taps = correction_.speakers[static_cast<std::size_t>(channel)].taps;
            impulse.copyFrom(channel, 0, taps.data(), static_cast<int>(taps.size()));
        }
        warmUp_ = std::max(warmUp_, std::min(static_cast<int>(length),
                                             static_cast<int>(kLongestWarmUpSeconds * sampleRate)));

        convolution_ = std::make_unique<juce::dsp::Convolution>(
            juce::dsp::Convolution::NonUniform{kConvolutionHead}, *loader_);
        convolution_->loadImpulseResponse(
            std::move(impulse), sampleRate, juce::dsp::Convolution::Stereo::yes,
            juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
        // Loads what is waiting before it returns, so the first block already convolves.
        convolution_->prepare({sampleRate, static_cast<juce::uint32>(maxBlock),
                               static_cast<juce::uint32>(kChannels)});
    }

    void filter(int channel, float* samples, int numSamples) {
        const auto& sections = correction_.speakers[static_cast<std::size_t>(channel)].sections;
        auto& states = sections_[static_cast<std::size_t>(channel)];
        for (int i = 0; i < numSamples; ++i) {
            double value = samples[i];
            for (std::size_t s = 0; s < sections.size(); ++s)
                value = states[s].process(sections[s], value);
            samples[i] = static_cast<float>(value * correction_.trim);
        }
    }

    void blendDry(int channel, const float* input, float* output, const std::vector<float>& mix,
                  int numSamples) {
        const int latency = correction_.latencySamples;
        auto* delayed = dry_.getWritePointer(channel);
        std::copy_n(input, numSamples, delayed + latency);
        for (int i = 0; i < numSamples; ++i) {
            const float corrected = mix[static_cast<std::size_t>(i)];
            output[i] = (output[i] * corrected) +
                        (delayed[i] * correction_.bypassGain * (1.0f - corrected));
        }
        std::copy(delayed + numSamples, delayed + numSamples + latency, delayed);
    }

    bool corrects_ = false;
    monitor::PreparedCorrection correction_;
    std::array<std::vector<SectionState>, monitor::kSpeakers> sections_;
    /// Outlives the convolution, which loads through it.
    juce::SharedResourcePointer<juce::dsp::ConvolutionMessageQueue> loader_;
    std::unique_ptr<juce::dsp::Convolution> convolution_;
    juce::AudioBuffer<float> dry_;
    int warmUp_ = 0;
};

const char* MonitorCorrectionPlugin::xmlTypeName = "magda_monitor_correction";

MonitorCorrectionPlugin::MonitorCorrectionPlugin(monitor::CorrectionProfiles& profiles)
    : profiles_(profiles) {}

MonitorCorrectionPlugin::~MonitorCorrectionPlugin() {
    release();
}

void MonitorCorrectionPlugin::prepare(const DevicePrepareContext& context) {
    release();
    sampleRate_ = context.sampleRate;
    maxBlock_ = std::max(1, context.maximumBlockSize);
    fadeLength_ = std::max(1, static_cast<int>(kFadeSeconds * sampleRate_));
    for (auto* buffer : {&input_, &currentOut_, &incomingOut_})
        buffer->setSize(kChannels, maxBlock_);
    mix_.assign(static_cast<std::size_t>(maxBlock_), 1.0f);
    mixSettled_ = false;

    correction_ = profiles_.current();
    current_ = buildStage().release();
    latency_.store(current_->latencySamples(), std::memory_order_relaxed);
    prepared_ = true;
    profiles_.addListener(this);
}

void MonitorCorrectionPlugin::release() {
    if (!prepared_)
        return;
    prepared_ = false;
    profiles_.removeListener(this);
    discardStages();
}

void MonitorCorrectionPlugin::reset() {
    if (current_ != nullptr)
        current_->clear();
    if (incoming_ != nullptr)
        incoming_->clear();
}

void MonitorCorrectionPlugin::setBypassed(bool bypassed) {
    bypassed_ = bypassed;
}

std::unique_ptr<MonitorCorrectionPlugin::Stage> MonitorCorrectionPlugin::buildStage() const {
    return std::make_unique<Stage>(correction_.get(), sampleRate_, maxBlock_);
}

void MonitorCorrectionPlugin::monitorCorrectionChanged() {
    collectRetired();
    const auto wanted = profiles_.current();
    if (wanted == correction_)
        return;
    correction_ = wanted;
    auto stage = buildStage();
    latency_.store(stage->latencySamples(), std::memory_order_relaxed);
    // One the audio thread never took comes back here.
    const std::unique_ptr<Stage> unheard(
        pending_.exchange(stage.release(), std::memory_order_acq_rel));
}

void MonitorCorrectionPlugin::discardStages() {
    const std::unique_ptr<Stage> pending(pending_.exchange(nullptr, std::memory_order_acq_rel));
    const std::unique_ptr<Stage> current(std::exchange(current_, nullptr));
    const std::unique_ptr<Stage> incoming(std::exchange(incoming_, nullptr));
    collectRetired();
}

void MonitorCorrectionPlugin::collectRetired() {
    auto* stage = retired_.exchange(nullptr, std::memory_order_acq_rel);
    while (stage != nullptr) {
        const std::unique_ptr<Stage> finished(stage);
        stage = finished->next;
    }
}

void MonitorCorrectionPlugin::takePending() {
    if (incoming_ != nullptr)
        return;
    incoming_ = pending_.exchange(nullptr, std::memory_order_acq_rel);
    if (incoming_ == nullptr)
        return;
    warmUpLeft_ = incoming_->warmUpSamples();
    fadePosition_ = 0;
}

void MonitorCorrectionPlugin::retireCurrent() {
    current_->next = retired_.load(std::memory_order_relaxed);
    while (!retired_.compare_exchange_weak(current_->next, current_, std::memory_order_release,
                                           std::memory_order_relaxed)) {
    }
    current_ = std::exchange(incoming_, nullptr);
}

void MonitorCorrectionPlugin::process(DeviceProcessContext& context) {
    const int numChannels = std::min(kChannels, context.audio.numChannels());
    if (current_ == nullptr || numChannels <= 0)
        return;

    for (int start = 0; start < context.audio.numFrames(); start += maxBlock_) {
        float* channels[kChannels] = {};
        for (int channel = 0; channel < numChannels; ++channel)
            channels[channel] = context.audio.channel(channel) + start;
        processChunk(channels, numChannels, std::min(maxBlock_, context.audio.numFrames() - start));
    }
}

void MonitorCorrectionPlugin::processChunk(float* const* channels, int numChannels,
                                           int numSamples) {
    takePending();

    const float target = bypassed_ ? 0.0f : 1.0f;
    if (!std::exchange(mixSettled_, true))
        correctedMix_ = target;
    const float step = 1.0f / static_cast<float>(fadeLength_);
    for (int i = 0; i < numSamples; ++i) {
        correctedMix_ = target > correctedMix_ ? std::min(target, correctedMix_ + step)
                                               : std::max(target, correctedMix_ - step);
        mix_[static_cast<std::size_t>(i)] = correctedMix_;
    }

    // A mono output plays the left speaker's correction.
    for (int channel = 0; channel < kChannels; ++channel)
        input_.copyFrom(channel, 0, channels[std::min(channel, numChannels - 1)], numSamples);

    current_->process(input_, currentOut_, mix_, numSamples);
    if (incoming_ != nullptr) {
        incoming_->process(input_, incomingOut_, mix_, numSamples);
        const int silent = std::min(warmUpLeft_, numSamples);
        warmUpLeft_ -= silent;
        for (int i = silent; i < numSamples; ++i) {
            fadePosition_ = std::min(fadePosition_ + 1, fadeLength_);
            const float gain = static_cast<float>(fadePosition_) * step;
            for (int channel = 0; channel < kChannels; ++channel) {
                auto& sample = currentOut_.getWritePointer(channel)[i];
                sample += (incomingOut_.getReadPointer(channel)[i] - sample) * gain;
            }
        }
        if (fadePosition_ >= fadeLength_)
            retireCurrent();
    }

    for (int channel = 0; channel < numChannels; ++channel)
        juce::FloatVectorOperations::copy(channels[channel], currentOut_.getReadPointer(channel),
                                          numSamples);
}

}  // namespace magda::daw::audio
