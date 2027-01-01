// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "devices/faust/effects/Transient.hpp"

#include <algorithm>
#include <cmath>

#include "faust/dsp/dsp.h"
#include "faust/gui/UI.h"
#include "faust/gui/meta.h"
#include "magda_transient.generated.cpp"

namespace magda::devices::faust {

Transient::Transient() {
    initEffect();
}

::dsp* Transient::createEngineDsp(int) const {
    return new MagdaTransientDsp();
}

std::vector<SlotInfo> Transient::slotInfos() const {
    using sdk::ParameterScale;
    std::vector<SlotInfo> infos(kHostSlotCount);
    infos[kAttackSlot] = {.name = "Attack",
                          .unit = "%",
                          .scale = ParameterScale::Linear,
                          .minValue = -100.0f,
                          .maxValue = 100.0f,
                          .defaultValue = 0.0f};
    infos[kSustainSlot] = {.name = "Sustain",
                           .unit = "%",
                           .scale = ParameterScale::Linear,
                           .minValue = -100.0f,
                           .maxValue = 100.0f,
                           .defaultValue = 0.0f};
    infos[kSpeedSlot] = {.name = "Speed",
                         .unit = "ms",
                         .scale = ParameterScale::Logarithmic,
                         .minValue = 2.0f,
                         .maxValue = 100.0f,
                         .defaultValue = 20.0f,
                         .scaleAnchor = 20.0f};
    infos[kOutputSlot] = {.name = "Output",
                          .unit = "dB",
                          .scale = ParameterScale::Linear,
                          .minValue = -24.0f,
                          .maxValue = 24.0f,
                          .defaultValue = 0.0f};
    infos[kMixSlot] = {.name = "Mix",
                       .scale = ParameterScale::Linear,
                       .minValue = 0.0f,
                       .maxValue = 1.0f,
                       .defaultValue = 1.0f};
    infos[kClipGuardSlot] = {.name = "Clip Guard",
                             .scale = ParameterScale::Discrete,
                             .minValue = 0.0f,
                             .maxValue = 1.0f,
                             .defaultValue = 0.0f,
                             .choices = {"Off", "On"}};
    return infos;
}

void Transient::onPrepare(double sampleRate, int maximumBlockSize) {
    frameSamples_ = std::max(1, static_cast<int>(std::lround(sampleRate / kFramesPerSecond)));
    intoFrame_ = 0;
    frame_ = {};
    inputPeaks_.assign(static_cast<size_t>(std::max(0, maximumBlockSize)), 0.0f);
}

void Transient::processAudio(sdk::ProcessContext& context) {
    // The dsp's two gain outputs must not land on a wider host's third and fourth channels.
    const auto whole = context.audio;
    context.audio =
        BufferView(whole.channels(), std::min(whole.numChannels(), 2), whole.numFrames());

    const bool records = !context.isRendering && context.audio.numChannels() > 0 &&
                         context.numSamples() <= static_cast<int>(inputPeaks_.size());
    if (records)
        recordInput(context);
    CompiledEffect::processAudio(context);
    if (records)
        recordOutput(context);

    context.audio = whole;
}

void Transient::recordInput(const sdk::ProcessContext& context) {
    for (int i = 0; i < context.numSamples(); ++i) {
        float peak = 0.0f;
        for (int channel = 0; channel < context.audio.numChannels(); ++channel)
            peak = std::max(peak, std::abs(context.audio.channel(channel)[i]));
        inputPeaks_[static_cast<size_t>(i)] = peak;
    }
}

void Transient::recordOutput(const sdk::ProcessContext& context) {
    const float* attackDb = engineOutput(2);
    const float* sustainDb = engineOutput(3);
    for (int i = 0; i < context.numSamples(); ++i) {
        frame_[0] = std::max(frame_[0], inputPeaks_[static_cast<size_t>(i)]);
        for (int channel = 0; channel < context.audio.numChannels(); ++channel)
            frame_[1] = std::max(frame_[1], std::abs(context.audio.channel(channel)[i]));
        frame_[2] = attackDb[i];
        frame_[3] = sustainDb[i];
        if (++intoFrame_ >= frameSamples_) {
            history_.write(frame_.data(), kFrameSize);
            intoFrame_ = 0;
            frame_ = {};
        }
    }
}

}  // namespace magda::devices::faust
