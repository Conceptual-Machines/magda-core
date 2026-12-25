// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "MagdaCompiledPolyInstrument.hpp"

namespace magda::daw::audio::compiled {

/**
 * @brief Compiled-Faust modal grand piano (the "Pianoforte" device).
 *
 * Contributed DSP: stiff-string modes per voice, then one sympathetic-string and
 * soundboard stage over the summed voices. Authorship and licences are in the .dsp headers.
 */
class MagdaPianoforteCompiledPlugin : public MagdaCompiledPolyInstrument {
  public:
    static const char* xmlTypeName;

    static constexpr int kSustainSlot = 0;

    MagdaPianoforteCompiledPlugin();

    juce::String devicePluginId() const override {
        return xmlTypeName;
    }
    juce::String deviceName() const override {
        return "Pianoforte";
    }

    void process(DeviceProcessContext& context) override;
    DeviceTelemetry* telemetry(std::string_view key) override;
    const DeviceTelemetry* telemetry(std::string_view key) const override;

  protected:
    ::dsp* createVoiceDsp() const override;
    ::dsp* createMixDsp() const override;
    std::vector<HostSlotInfo> voiceSlotInfos() const override;
    std::vector<HostSlotInfo> slotInfos() const override;
    const char* slotIdPrefix() const override {
        return "magda_pianoforte_";
    }
    int sustainSlot() const override {
        return kSustainSlot;
    }
    /// A voice costs about 1.5% of an M-series core; the pedal keeps many sounding.
    int numVoices() const override {
        return 24;
    }

  private:
    devices::keys::KeysTelemetry keys_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MagdaPianoforteCompiledPlugin)
};

}  // namespace magda::daw::audio::compiled
