// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compiled/CompiledPluginPresentation.hpp"

#include "compiled/DevicePresentationRegistry.hpp"

namespace magda::daw::ui {

// Per-device presentation specs live next to each curve view (or the
// wrapper if there's no curve view). Add a new compiled plugin by
// writing a getMagdaXxxPresentation() accessor and wiring it in
// builtIns() below.
const CompiledPresentationSpec& getMagdaFilterPresentation();
const CompiledPresentationSpec& getMagdaSaturatorPresentation();
const CompiledPresentationSpec& getMagdaDelayPresentation();
const CompiledPresentationSpec& getMagdaGrainDelayPresentation();
const CompiledPresentationSpec& getMagdaGritPresentation();
const CompiledPresentationSpec& getMagdaMultibandPresentation();
const CompiledPresentationSpec& getMagdaPhaserPresentation();
const CompiledPresentationSpec& getMagdaCompressorPresentation();
const CompiledPresentationSpec& getMagdaModPresentation();
const CompiledPresentationSpec& getMagdaChorusPresentation();
const CompiledPresentationSpec& getMagdaFlangerPresentation();
const CompiledPresentationSpec& getMagdaRingModPresentation();
const CompiledPresentationSpec& getMagdaFreqShiftPresentation();
const CompiledPresentationSpec& getMagdaLimiterPresentation();
const CompiledPresentationSpec& getMagdaClipperPresentation();
const CompiledPresentationSpec& getMagdaReverbPresentation();
const CompiledPresentationSpec& getMagdaEqPresentation();
const CompiledPresentationSpec& getMagdaDimensionPresentation();
const CompiledPresentationSpec& getMagdaPitchPresentation();
const CompiledPresentationSpec& getMagdaBitcrusherPresentation();
const CompiledPresentationSpec& getMagdaGatePresentation();
const CompiledPresentationSpec& getMagdaUtilityPresentation();
const CompiledPresentationSpec& getArpeggiatorPresentation();
const CompiledPresentationSpec& getStrumPresentation();
const CompiledPresentationSpec& getMidiFilterPresentation();
const CompiledPresentationSpec& getMidiKeyPresentation();
const CompiledPresentationSpec& getMagdaKickPresentation();
const CompiledPresentationSpec& getMagdaSnarePresentation();
const CompiledPresentationSpec& getMagdaClapPresentation();
const CompiledPresentationSpec& getMagdaHatPresentation();
const CompiledPresentationSpec& getMagdaTomPresentation();
const CompiledPresentationSpec& getToneGeneratorPresentation();
const CompiledPresentationSpec& getExternalInsertPresentation();
const CompiledPresentationSpec& getKeysPresentation();
const CompiledPresentationSpec& getMagdaPianofortePresentation();

namespace {

// Built on first use, so a lookup from an extension's static initialiser finds them made.
std::span<const CompiledPresentationSpec* const> builtIns() {
    static const CompiledPresentationSpec* const kAllPresentations[] = {
        &getMagdaFilterPresentation(),     &getMagdaSaturatorPresentation(),
        &getMagdaDelayPresentation(),      &getMagdaGrainDelayPresentation(),
        &getMagdaGritPresentation(),       &getMagdaMultibandPresentation(),
        &getMagdaPhaserPresentation(),     &getMagdaCompressorPresentation(),
        &getMagdaModPresentation(),        &getMagdaChorusPresentation(),
        &getMagdaFlangerPresentation(),    &getMagdaRingModPresentation(),
        &getMagdaFreqShiftPresentation(),  &getMagdaLimiterPresentation(),
        &getMagdaClipperPresentation(),    &getMagdaReverbPresentation(),
        &getMagdaEqPresentation(),         &getMagdaDimensionPresentation(),
        &getMagdaPitchPresentation(),      &getMagdaBitcrusherPresentation(),
        &getMagdaGatePresentation(),       &getMagdaUtilityPresentation(),
        &getArpeggiatorPresentation(),     &getStrumPresentation(),
        &getMagdaKickPresentation(),       &getMagdaSnarePresentation(),
        &getMagdaClapPresentation(),       &getMagdaHatPresentation(),
        &getMagdaTomPresentation(),        &getToneGeneratorPresentation(),
        &getExternalInsertPresentation(),  &getKeysPresentation(),
        &getMidiFilterPresentation(),      &getMidiKeyPresentation(),
        &getMagdaPianofortePresentation(),
    };
    return {kAllPresentations, std::size(kAllPresentations)};
}

}  // namespace

std::vector<const CompiledPresentationSpec*> getAllCompiledPresentations() {
    return allPresentationsWith(builtIns());
}

const CompiledPresentationSpec* findCompiledPresentation(const juce::String& pluginId) {
    return findPresentationIn(builtIns(), pluginId);
}

}  // namespace magda::daw::ui
