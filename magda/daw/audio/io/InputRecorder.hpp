// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file InputRecorder.hpp
 * @brief One input channel into memory, beside the engine and outside the project (#3944).
 */

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <vector>

#include "AudioIOControl.hpp"

namespace magda {

/** @brief Mono audio at the interface's rate. */
struct InputTake {
    std::vector<float> samples;
    double sampleRate = 0.0;

    double seconds() const {
        return sampleRate > 0.0 ? static_cast<double>(samples.size()) / sampleRate : 0.0;
    }
    float peak() const;
};

/**
 * @brief Records one physical input channel from construction until finish().
 *
 * A second callback on the open interface, so the engine keeps playing and recording.
 * Message thread.
 */
class InputRecorder final : private juce::AudioIODeviceCallback {
  public:
    InputRecorder(AudioIOControl& audio, int physicalChannel, double maxSeconds);
    ~InputRecorder() override;

    /** @brief Stop, and hand over what was recorded. */
    InputTake finish();

    double seconds() const;

    /** @brief The highest level since the last call, linear. */
    float takeLevel() {
        return level_.exchange(0.0f, std::memory_order_relaxed);
    }

    /** @brief Nothing more will be recorded: full, or the interface closed or restarted. */
    bool hasEnded() const {
        return ended_.load(std::memory_order_acquire);
    }

  private:
    void audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs,
                                          float* const* outputs, int numOutputs, int numSamples,
                                          const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

    void append(const float* input, int numSamples);

    AudioIOControl& audio_;
    const int physicalChannel_;
    const double maxSeconds_;
    bool attached_ = false;

    // Set before the first callback and then left alone; a restart ends the recording instead.
    std::vector<float> samples_;
    double sampleRate_ = 0.0;
    int callbackIndex_ = -1;

    std::atomic<int> written_{0};
    std::atomic<float> level_{0.0f};
    std::atomic<bool> ended_{false};

    JUCE_DECLARE_NON_COPYABLE(InputRecorder)
};

}  // namespace magda
