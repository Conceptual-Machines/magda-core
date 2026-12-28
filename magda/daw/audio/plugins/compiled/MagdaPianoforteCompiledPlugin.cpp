// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugins/compiled/MagdaPianoforteCompiledPlugin.hpp"

#include "core/ParameterInfo.hpp"
#include "faust/dsp/dsp.h"
#include "faust/gui/UI.h"
#include "faust/gui/meta.h"
#include "magda_pianoforte.generated.cpp"
#include "magda_pianoforte_resonance.generated.cpp"
#include "plugins/compiled/CompiledPluginRegistry.hpp"

namespace magda::daw::audio::compiled {

const char* MagdaPianoforteCompiledPlugin::xmlTypeName = "magda_pianoforte";

MagdaPianoforteCompiledPlugin::MagdaPianoforteCompiledPlugin() {
    initInstrument();
}

void MagdaPianoforteCompiledPlugin::process(DeviceProcessContext& context) {
    MagdaCompiledPolyInstrument::process(context);
    reportKeys(keys_, context.numSamples());
}

DeviceTelemetry* MagdaPianoforteCompiledPlugin::telemetry(std::string_view key) {
    return key == devices::keys::KeysTelemetry::kKey ? &keys_ : nullptr;
}

const DeviceTelemetry* MagdaPianoforteCompiledPlugin::telemetry(std::string_view key) const {
    return key == devices::keys::KeysTelemetry::kKey ? &keys_ : nullptr;
}

::dsp* MagdaPianoforteCompiledPlugin::createVoiceDsp() const {
    return new MagdaPianoforteDsp();
}

::dsp* MagdaPianoforteCompiledPlugin::createMixDsp() const {
    return new MagdaPianoforteResonanceDsp();
}

std::vector<MagdaPianoforteCompiledPlugin::HostSlotInfo>
MagdaPianoforteCompiledPlugin::voiceSlotInfos() const {
    using magda::ParameterScale;
    const auto linear = [](const char* name, float min, float max, float defaultValue,
                           const char* tooltip) {
        return HostSlotInfo{.name = name,
                            .scale = ParameterScale::Linear,
                            .minValue = min,
                            .maxValue = max,
                            .defaultValue = defaultValue,
                            .tooltip = tooltip};
    };
    return {
        linear("Sustain", 0.0f, 1.0f, 0.0f,
               "Sustain: lifts the dampers, as the pedal does. The higher of this and the pedal "
               "applies"),
        linear("Hammer", 0.0f, 1.0f, 0.5f,
               "Hammer: the hardness of the hammers. Harder hammers sound brighter"),
        linear("Brightness", 0.0f, 1.0f, 0.5f, "Brightness: the level of the high overtones"),
        linear("Dynamics", 0.0f, 1.0f, 0.5f,
               "Dynamics: how strongly the note velocity changes the sound"),
        linear("Key Noise", 0.0f, 1.0f, 0.28f, "Key Noise: the level of the felt and key sounds"),
        linear("Unison", 0.0f, 1.0f, 0.45f, "Unison: the detuning between the strings of one note"),
        linear("Stiffness", 0.45f, 1.75f, 1.0f,
               "Stiffness: the stiffness of the strings. Higher values make the overtones less "
               "harmonic"),
        linear("Stretch", 0.0f, 1.0f, 0.65f,
               "Stretch: tunes the low notes lower and the high notes higher, as on a real piano"),
        linear("Decay", 0.65f, 1.55f, 1.0f, "Decay: how long the strings ring"),
        linear("Damper", 0.0f, 1.0f, 0.48f, "Damper: the time the dampers take to stop a string"),
        linear("Duplex", 0.0f, 1.0f, 0.24f,
               "Duplex: the level of the short string ends, which have no dampers"),
        linear("Soundboard", 0.0f, 1.0f, 0.4f, "Soundboard: the level of the soundboard"),
        linear("Width", 0.0f, 1.0f, 0.62f, "Width: the stereo width of the keyboard"),
        {.name = "Octave",
         .scale = ParameterScale::Discrete,
         .minValue = 0.0f,
         .maxValue = 4.0f,
         .defaultValue = 2.0f,
         .choices = {"-2", "-1", "0", "+1", "+2"},
         .tooltip = "Octave: shifts every note by octaves"},
        linear("Sympathetic", 0.0f, 1.0f, 0.45f,
               "Sympathetic: how loud the other strings ring along while the pedal is down"),
    };
}

std::vector<MagdaPianoforteCompiledPlugin::HostSlotInfo> MagdaPianoforteCompiledPlugin::slotInfos()
    const {
    // The voices leave the dsp hot, so Gain only turns them down.
    auto infos = MagdaCompiledPolyInstrument::slotInfos();
    auto& gain = infos.back();
    gain.minValue = -36.0f;
    gain.maxValue = 0.0f;
    gain.defaultValue = 0.0f;
    gain.tooltip = "Gain: the output level of the piano";
    return infos;
}

const CompiledPluginSpec& getMagdaPianoforteSpec() {
    static const CompiledPluginSpec kSpec{
        .pluginId = MagdaPianoforteCompiledPlugin::xmlTypeName,
        .displayName = "Pianoforte",
        .browserCategory = "Synth",
        .description = "Modal grand piano: stiff-string partials with beating unisons, felt "
                       "dampers, key noise, and a shared sympathetic-string and soundboard stage. "
                       "No samples. Sustain follows the pedal (CC 64).",
        .createDevice = [](const DevicePluginCreationContext&) -> std::unique_ptr<MagdaDevice> {
            return std::make_unique<MagdaPianoforteCompiledPlugin>();
        },
        .isInstrument = true,
    };
    return kSpec;
}

}  // namespace magda::daw::audio::compiled
