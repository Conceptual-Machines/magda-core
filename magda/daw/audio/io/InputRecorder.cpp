// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "InputRecorder.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace magda {

namespace {

float peakOf(const float* samples, int numSamples) {
    const auto range = juce::FloatVectorOperations::findMinAndMax(samples, numSamples);
    return std::max(-range.getStart(), range.getEnd());
}

/// Where @p physicalChannel sits among the open channels, which the callback packs together.
int callbackIndexOf(const juce::BigInteger& active, int physicalChannel) {
    if (physicalChannel < 0 || !active[physicalChannel])
        return -1;
    int index = 0;
    for (int channel = 0; channel < physicalChannel; ++channel)
        index += active[channel] ? 1 : 0;
    return index;
}

}  // namespace

float InputTake::peak() const {
    return samples.empty() ? 0.0f : peakOf(samples.data(), static_cast<int>(samples.size()));
}

InputRecorder::InputRecorder(AudioIOControl& audio, int physicalChannel, double maxSeconds)
    : audio_(audio), physicalChannel_(physicalChannel), maxSeconds_(maxSeconds) {
    audio_.addCallback(this);
    attached_ = true;
}

InputRecorder::~InputRecorder() {
    finish();
}

InputTake InputRecorder::finish() {
    if (!std::exchange(attached_, false))
        return {};
    audio_.removeCallback(this);
    samples_.resize(static_cast<std::size_t>(written_.load(std::memory_order_acquire)));
    return {std::move(samples_), sampleRate_};
}

double InputRecorder::seconds() const {
    return sampleRate_ > 0.0 ? written_.load(std::memory_order_acquire) / sampleRate_ : 0.0;
}

void InputRecorder::append(const float* input, int numSamples) {
    const int written = written_.load(std::memory_order_relaxed);
    const int count = std::min(numSamples, static_cast<int>(samples_.size()) - written);
    if (count > 0) {
        juce::FloatVectorOperations::copy(samples_.data() + written, input, count);
        level_.store(std::max(level_.load(std::memory_order_relaxed), peakOf(input, count)),
                     std::memory_order_relaxed);
        written_.store(written + count, std::memory_order_release);
    }
    if (count < numSamples)
        ended_.store(true, std::memory_order_release);
}

void InputRecorder::audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs,
                                                     float* const* outputs, int numOutputs,
                                                     int numSamples,
                                                     const juce::AudioIODeviceCallbackContext&) {
    if (!ended_.load(std::memory_order_relaxed) && inputs != nullptr && callbackIndex_ >= 0 &&
        callbackIndex_ < numInputs && inputs[callbackIndex_] != nullptr)
        append(inputs[callbackIndex_], numSamples);

    // The manager sums this into the device output from a buffer it does not
    // clear between callbacks (AudioDeviceManager::audioDeviceIOCallbackInt).
    for (int channel = 0; channel < numOutputs; ++channel)
        if (outputs[channel] != nullptr)
            juce::FloatVectorOperations::clear(outputs[channel], numSamples);
}

void InputRecorder::audioDeviceAboutToStart(juce::AudioIODevice* device) {
    if (device == nullptr || sampleRate_ > 0.0) {
        ended_.store(true, std::memory_order_release);
        return;
    }
    sampleRate_ = device->getCurrentSampleRate();
    callbackIndex_ = callbackIndexOf(device->getActiveInputChannels(), physicalChannel_);
    samples_.resize(static_cast<std::size_t>(std::ceil(sampleRate_ * maxSeconds_)));
    if (callbackIndex_ < 0)
        ended_.store(true, std::memory_order_release);
}

void InputRecorder::audioDeviceStopped() {
    ended_.store(true, std::memory_order_release);
}

}  // namespace magda
