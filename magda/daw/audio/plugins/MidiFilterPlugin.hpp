// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "core/ParameterUtils.hpp"
#include "plugins/MidiMagdaDevice.hpp"
#include "plugins/MidiNoteDisplay.hpp"
#include "plugins/MidiNoteRules.hpp"

namespace magda::daw::audio {

/**
 * @brief MIDI Filter: passes or blocks MIDI by note range, velocity, channel and message kind,
 *        and shows what it sees on its monitor (#3756).
 *
 * A note-off follows its note-on, so a note that passed always ends.
 */
class MidiFilterPlugin : public MidiMagdaDevice {
  public:
    MidiFilterPlugin();

    static const char* getPluginName() {
        return "MIDI Filter";
    }
    static const char* xmlTypeName;

    /// FROZEN slot order: saved links address these by index.
    enum ParamIndex {
        kNoteLow = 0,
        kNoteHigh,
        kVelocityLow,
        kVelocityHigh,
        kChannel,
        kNotes,  // the message kinds follow midi_rules::MessageKind's order
        kControllers,
        kPitchBend,
        kPressure,
        kProgram,
        kOther,
        kNumParams
    };

    /// One message the filter saw. Sysex keeps only its length.
    struct MonitorEntry {
        std::array<std::uint8_t, 3> bytes{};
        std::uint8_t numBytes = 0;
        std::uint32_t longSize = 0;
        bool passed = false;
    };
    static constexpr int kMonitorCapacity = 256;

    DeviceProperties properties() const override {
        return {
            .pluginId = xmlTypeName,
            .name = getPluginName(),
            .shortName = "MIDI Filter",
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
    float parameterValue(int index) const override;
    void setParameterValue(int index, float value) override;

    /// Message thread: moves what the monitor queue holds into @p out, oldest first.
    int readMonitor(std::span<MonitorEntry> out);

  private:
    int displayIndex(int index) const;
    void monitor(const sdk::MidiEvent& event, bool passed);

    std::array<float, kNumParams> values_{};
    std::array<ParameterUtils::ParameterDomain, kNumParams> domains_{};
    midi_rules::HeldNotes held_;
    MidiNoteDisplay noteDisplay_;
    midi_rules::FilterSettings appliedFilter_;  ///< What the held notes were judged by.

    juce::AbstractFifo monitorFifo_{kMonitorCapacity};
    std::array<MonitorEntry, kMonitorCapacity> monitorEntries_{};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiFilterPlugin)
};

}  // namespace magda::daw::audio
