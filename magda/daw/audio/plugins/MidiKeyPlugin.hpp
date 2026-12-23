// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "core/ParameterUtils.hpp"
#include "plugins/MidiMagdaDevice.hpp"
#include "plugins/MidiNoteDisplay.hpp"
#include "plugins/MidiNoteRules.hpp"

namespace magda::daw::audio {

/**
 * @brief MIDI Key: fits notes to a root and scale, then moves them by scale steps, semitones and
 *        octaves (#3756).
 *
 * Everything else passes through. A note-off goes out at the pitch its note-on did, so a change
 * while a note is held leaves no note hanging.
 */
class MidiKeyPlugin : public MidiMagdaDevice {
  public:
    MidiKeyPlugin();

    static const char* getPluginName() {
        return "Key";
    }
    static const char* xmlTypeName;

    /// FROZEN slot order: saved links address these by index.
    enum ParamIndex { kRoot = 0, kScale, kOutOfScale, kSteps, kSemitones, kOctaves, kNumParams };

    DeviceProperties properties() const override {
        return {
            .pluginId = xmlTypeName,
            .name = getPluginName(),
            .shortName = "Key",
            .takesMidiInput = true,
            .producesMidi = true,
            .forwardsMidiInput = true,
        };
    }

    void reset() override;
    void process(DeviceProcessContext& context) override;

    MidiNoteDisplay* noteDisplay() override {
        return &noteDisplay_;
    }

    int parameterCount() const override {
        return kNumParams;
    }
    sdk::ParameterDescriptor parameterDescriptor(int index) const override;

    /// Message thread: the pitch classes the device is sounding, as bits 0 (C) to 11 (B).
    std::uint16_t soundingPitchClasses() const {
        return sounding_.load(std::memory_order_relaxed);
    }
    float parameterValue(int index) const override;
    void setParameterValue(int index, float value) override;

  private:
    int displayIndex(int index) const;

    std::array<float, kNumParams> values_{};
    std::array<ParameterUtils::ParameterDomain, kNumParams> domains_{};
    midi_rules::HeldNotes held_;
    MidiNoteDisplay noteDisplay_;
    midi_rules::KeySettings appliedKey_;  ///< What the held notes are keyed by.
    int appliedScale_ = 0;
    std::atomic<std::uint16_t> sounding_{0};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiKeyPlugin)
};

}  // namespace magda::daw::audio
