// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <memory>
#include <vector>

#include "monitor/CorrectionProfiles.hpp"
#include "plugins/MagdaDevice.hpp"

namespace magda::daw::audio {

/**
 * @brief Corrects the monitors, at the very end of the master's output (#3831).
 *
 * The correction comes from this machine's profiles and never from the project, so the device
 * has no state and no parameters. The plan runs it behind the point captures and meters read.
 * It takes its bypass itself, and fades to an uncorrected signal just as loud and as late.
 */
class MonitorCorrectionPlugin final : public MagdaDevice,
                                      private monitor::CorrectionProfiles::Listener {
  public:
    static const char* xmlTypeName;
    static const char* getPluginName() {
        return "Monitor Correction";
    }

    explicit MonitorCorrectionPlugin(
        monitor::CorrectionProfiles& profiles = monitor::CorrectionProfiles::getInstance());
    ~MonitorCorrectionPlugin() override;

    DeviceProperties properties() const override {
        return {
            .pluginId = xmlTypeName,
            .name = getPluginName(),
            .shortName = "MonCorr",
        };
    }

    void prepare(const DevicePrepareContext& context) override;
    void release() override;
    void reset() override;
    void process(DeviceProcessContext& context) override;
    void setBypassed(bool bypassed) override;

    int latencySamples() const override {
        return latency_.load(std::memory_order_relaxed);
    }
    bool latencyMovesWhilePrepared() const override {
        return true;
    }

  private:
    class Stage;

    void monitorCorrectionChanged() override;

    std::unique_ptr<Stage> buildStage() const;
    void discardStages();
    void collectRetired();

    // Audio thread.
    void takePending();
    void retireCurrent();
    void processChunk(float* const* channels, int numChannels, int numSamples);

    monitor::CorrectionProfiles& profiles_;
    /// The correction being heard, or built for the audio thread to take.
    std::shared_ptr<const monitor::Correction> correction_;
    double sampleRate_ = 0.0;
    int maxBlock_ = 0;
    bool prepared_ = false;
    std::atomic<int> latency_{0};

    /// Handed over by the message thread. Owned by whoever exchanged it out.
    std::atomic<Stage*> pending_{nullptr};
    /// Stages the audio thread is done with, for the message thread to free.
    std::atomic<Stage*> retired_{nullptr};

    // Audio thread only, once prepared.
    Stage* current_ = nullptr;
    Stage* incoming_ = nullptr;
    int warmUpLeft_ = 0;
    int fadePosition_ = 0;
    int fadeLength_ = 1;
    float correctedMix_ = 1.0f;
    bool bypassed_ = false;
    bool mixSettled_ = false;  ///< False until the first block, which starts where bypass is.

    juce::AudioBuffer<float> input_;
    juce::AudioBuffer<float> currentOut_;
    juce::AudioBuffer<float> incomingOut_;
    std::vector<float> mix_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MonitorCorrectionPlugin)
};

}  // namespace magda::daw::audio
