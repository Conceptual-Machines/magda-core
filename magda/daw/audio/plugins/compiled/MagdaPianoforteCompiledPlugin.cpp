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
    const auto linear = [](const char* name, float min, float max, float defaultValue) {
        return HostSlotInfo{.name = name,
                            .scale = ParameterScale::Linear,
                            .minValue = min,
                            .maxValue = max,
                            .defaultValue = defaultValue};
    };
    return {
        linear("Sustain", 0.0f, 1.0f, 0.0f),
        linear("Hammer", 0.0f, 1.0f, 0.5f),
        linear("Brightness", 0.0f, 1.0f, 0.5f),
        linear("Dynamics", 0.0f, 1.0f, 0.5f),
        linear("Key Noise", 0.0f, 1.0f, 0.28f),
        linear("Unison", 0.0f, 1.0f, 0.45f),
        linear("Stiffness", 0.45f, 1.75f, 1.0f),
        linear("Stretch", 0.0f, 1.0f, 0.65f),
        linear("Decay", 0.65f, 1.55f, 1.0f),
        linear("Damper", 0.0f, 1.0f, 0.48f),
        linear("Duplex", 0.0f, 1.0f, 0.24f),
        linear("Soundboard", 0.0f, 1.0f, 0.4f),
        linear("Width", 0.0f, 1.0f, 0.62f),
        {.name = "Octave",
         .scale = ParameterScale::Discrete,
         .minValue = 0.0f,
         .maxValue = 4.0f,
         .defaultValue = 2.0f,
         .choices = {"-2", "-1", "0", "+1", "+2"}},
        linear("Sympathetic", 0.0f, 1.0f, 0.45f),
    };
}

std::vector<MagdaPianoforteCompiledPlugin::HostSlotInfo> MagdaPianoforteCompiledPlugin::slotInfos()
    const {
    // The voices leave the dsp hot, so Gain takes the range of the original Level control.
    auto infos = MagdaCompiledPolyInstrument::slotInfos();
    auto& gain = infos.back();
    gain.minValue = -36.0f;
    gain.maxValue = 0.0f;
    gain.defaultValue = -18.0f;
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
