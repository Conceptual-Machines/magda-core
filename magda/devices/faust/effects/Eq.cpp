// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "devices/faust/effects/Eq.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace magda::devices::faust {

namespace {

// Bands default to disabled Bell filters. That keeps the inserted EQ neutral
// and avoids spending per-sample CPU on inactive biquads.
struct BandDefaults {
    float enabled;
    float type;
    float freq;
    float q;
};
constexpr BandDefaults kBandDefaults[Eq::kBandCount] = {
    {0.0f, 2.0f, 30.0f, 1.0f},    {0.0f, 2.0f, 100.0f, 1.0f},   {0.0f, 2.0f, 250.0f, 1.0f},
    {0.0f, 2.0f, 800.0f, 1.0f},   {0.0f, 2.0f, 2000.0f, 1.0f},  {0.0f, 2.0f, 5000.0f, 1.0f},
    {0.0f, 2.0f, 10000.0f, 1.0f}, {0.0f, 2.0f, 18000.0f, 1.0f},
};

constexpr float kTwoPi = 6.28318530717958647692f;

using RbjCoeffs = Eq::Coeffs;

RbjCoeffs makeRbj(Eq::BandType type, float f0, float gainDb, float q, float sampleRate) {
    RbjCoeffs out;
    const float safeQ = std::max(0.05f, q);
    const float fc = std::clamp(f0, 1.0f, sampleRate * 0.45f);
    const float w0 = kTwoPi * fc / sampleRate;
    const float cw = std::cos(w0);
    const float sw = std::sin(w0);
    const float alpha = sw / (2.0f * safeQ);

    auto normalise = [&out](float b0, float b1, float b2, float a0, float a1, float a2) {
        const float inv = 1.0f / a0;
        out.b0 = b0 * inv;
        out.b1 = b1 * inv;
        out.b2 = b2 * inv;
        out.a1 = a1 * inv;
        out.a2 = a2 * inv;
    };

    using BandType = Eq::BandType;
    switch (type) {
        case BandType::Highpass:
        case BandType::Highpass24:
            normalise((1.0f + cw) * 0.5f, -(1.0f + cw), (1.0f + cw) * 0.5f, 1.0f + alpha,
                      -2.0f * cw, 1.0f - alpha);
            break;
        case BandType::Lowpass:
        case BandType::Lowpass24:
            normalise((1.0f - cw) * 0.5f, 1.0f - cw, (1.0f - cw) * 0.5f, 1.0f + alpha, -2.0f * cw,
                      1.0f - alpha);
            break;
        case BandType::Bell: {
            const float A = std::pow(10.0f, gainDb / 40.0f);
            normalise(1.0f + alpha * A, -2.0f * cw, 1.0f - alpha * A, 1.0f + alpha / A, -2.0f * cw,
                      1.0f - alpha / A);
            break;
        }
        case BandType::LowShelf: {
            const float A = std::pow(10.0f, gainDb / 40.0f);
            const float shelfAlpha = sw / 1.41421356f;
            const float sqA2 = 2.0f * std::sqrt(A) * shelfAlpha;
            normalise(A * ((A + 1.0f) - (A - 1.0f) * cw + sqA2),
                      2.0f * A * ((A - 1.0f) - (A + 1.0f) * cw),
                      A * ((A + 1.0f) - (A - 1.0f) * cw - sqA2),
                      (A + 1.0f) + (A - 1.0f) * cw + sqA2, -2.0f * ((A - 1.0f) + (A + 1.0f) * cw),
                      (A + 1.0f) + (A - 1.0f) * cw - sqA2);
            break;
        }
        case BandType::HighShelf: {
            const float A = std::pow(10.0f, gainDb / 40.0f);
            const float shelfAlpha = sw / 1.41421356f;
            const float sqA2 = 2.0f * std::sqrt(A) * shelfAlpha;
            normalise(A * ((A + 1.0f) + (A - 1.0f) * cw + sqA2),
                      -2.0f * A * ((A - 1.0f) + (A + 1.0f) * cw),
                      A * ((A + 1.0f) + (A - 1.0f) * cw - sqA2),
                      (A + 1.0f) - (A - 1.0f) * cw + sqA2, 2.0f * ((A - 1.0f) - (A + 1.0f) * cw),
                      (A + 1.0f) - (A - 1.0f) * cw - sqA2);
            break;
        }
        case BandType::Notch:
            normalise(1.0f, -2.0f * cw, 1.0f, 1.0f + alpha, -2.0f * cw, 1.0f - alpha);
            break;
    }
    return out;
}

// Butterworth stage Qs for a 4-pole cascade; the band's Q scales the resonant stage so
// Q 0.707 is flat Butterworth.
constexpr float kButterworth4Q1 = 0.5412f;
constexpr float kButterworth4Q2 = 1.3066f;
constexpr float kButterworth2Q = 0.70711f;

/// A band-pass at unity gain on its centre.
RbjCoeffs makeBandpass(float f0, float q, float sampleRate) {
    const float w0 = kTwoPi * std::clamp(f0, 1.0f, sampleRate * 0.45f) / sampleRate;
    const float alpha = std::sin(w0) / (2.0f * std::max(0.05f, q));
    const float inv = 1.0f / (1.0f + alpha);
    return {.b0 = alpha * inv,
            .b1 = 0.0f,
            .b2 = -alpha * inv,
            .a1 = -2.0f * std::cos(w0) * inv,
            .a2 = (1.0f - alpha) * inv};
}

/// Long enough that switching solo does not click.
constexpr float kSoloFadeSeconds = 0.01f;

float processRbj(float x, const RbjCoeffs& c, Eq::BiquadState& s) {
    const float y = c.b0 * x + c.b1 * s.x1 + c.b2 * s.x2 - c.a1 * s.y1 - c.a2 * s.y2;
    s.x2 = s.x1;
    s.x1 = x;
    s.y2 = s.y1;
    s.y1 = y;
    return y;
}

// Identifier-safe band name used in state ids.
std::string bandIdPrefix(int band) {
    return "band" + std::to_string(band + 1);
}

std::string bandDisplayPrefix(int band) {
    return "Band " + std::to_string(band + 1);
}

}  // namespace

Eq::Stages Eq::designBand(BandType type, float freq, float gainDb, float q, float sampleRate) {
    Stages stages;
    if (type == BandType::Highpass24 || type == BandType::Lowpass24) {
        stages.count = 2;
        stages.coeffs[0] = makeRbj(type, freq, gainDb, kButterworth4Q1, sampleRate);
        stages.coeffs[1] =
            makeRbj(type, freq, gainDb, q * (kButterworth4Q2 / kButterworth2Q), sampleRate);
        return stages;
    }
    stages.coeffs[0] = makeRbj(type, freq, gainDb, q, sampleRate);
    return stages;
}

Eq::Stages Eq::designSolo(BandType type, float freq, float q, float sampleRate) {
    const auto pass = [&](BandType shape) {
        return designBand(shape, freq, 0.0f, kButterworth2Q, sampleRate);
    };
    switch (type) {
        case BandType::Highpass:
        case BandType::LowShelf:
            return pass(BandType::Lowpass);
        case BandType::Highpass24:
            return pass(BandType::Lowpass24);
        case BandType::Lowpass:
        case BandType::HighShelf:
            return pass(BandType::Highpass);
        case BandType::Lowpass24:
            return pass(BandType::Highpass24);
        case BandType::Bell:
        case BandType::Notch:
            break;
    }
    Stages stages;
    stages.coeffs[0] = makeBandpass(freq, q, sampleRate);
    return stages;
}

void Eq::setSoloBand(int band) {
    soloBand_.store(band >= 0 && band < kBandCount ? band : kNoSolo, std::memory_order_relaxed);
}

Eq::Eq() {
    initEffect();
}

std::vector<SlotInfo> Eq::slotInfos() const {
    std::vector<SlotInfo> infos(kHostSlotCount);
    // Per-band slots.
    for (int band = 0; band < kBandCount; ++band) {
        const auto& defaults = kBandDefaults[band];
        const std::string prefix = bandDisplayPrefix(band);

        const int enabledSlot = bandSlot(band, kBandEnabledOffset);
        infos[enabledSlot] = {.name = prefix + " Enabled",
                              .scale = sdk::ParameterScale::Boolean,
                              .minValue = 0.0f,
                              .maxValue = 1.0f,
                              .defaultValue = defaults.enabled};

        const int typeSlot = bandSlot(band, kBandTypeOffset);
        infos[typeSlot] = {
            .name = prefix + " Type",
            .scale = sdk::ParameterScale::Discrete,
            .minValue = 0.0f,
            .maxValue = static_cast<float>(kBandTypeCount - 1),
            .defaultValue = defaults.type,
            .choices = {"HP", "LowShelf", "Bell", "HighShelf", "LP", "Notch", "HP 24", "LP 24"}};

        const int freqSlot = bandSlot(band, kBandFreqOffset);
        infos[freqSlot] = {.name = prefix + " Freq",
                           .unit = "Hz",
                           .scale = sdk::ParameterScale::Logarithmic,
                           .minValue = 20.0f,
                           .maxValue = 20000.0f,
                           .defaultValue = defaults.freq,
                           .scaleAnchor = 1000.0f};

        const int gainSlot = bandSlot(band, kBandGainOffset);
        infos[gainSlot] = {.name = prefix + " Gain",
                           .unit = "dB",
                           .scale = sdk::ParameterScale::Linear,
                           .minValue = -24.0f,
                           .maxValue = 24.0f,
                           .defaultValue = 0.0f};

        const int qSlot = bandSlot(band, kBandQOffset);
        infos[qSlot] = {.name = prefix + " Q",
                        .scale = sdk::ParameterScale::Logarithmic,
                        .minValue = 0.1f,
                        .maxValue = 10.0f,
                        .defaultValue = defaults.q,
                        .scaleAnchor = 1.0f};
    }

    infos[kOutputSlot] = {.name = "Output",
                          .unit = "dB",
                          .scale = sdk::ParameterScale::Linear,
                          .minValue = -24.0f,
                          .maxValue = 12.0f,
                          .defaultValue = 0.0f};

    return infos;
}

std::string Eq::slotId(int slotIndex) const {
    // Pinned: these ids key saved state, and the default scheme would not make
    // "band3_filter_type" of "Band 3 Type".
    if (slotIndex < 0 || slotIndex > kOutputSlot)
        return {};
    if (slotIndex == kOutputSlot)
        return "magda_eq_output";

    static const char* kRoleSuffix[kSlotsPerBand] = {"enabled", "filter_type", "freq", "gain", "q"};
    return "magda_eq_" + bandIdPrefix(slotIndex / kSlotsPerBand) + "_" +
           kRoleSuffix[slotIndex % kSlotsPerBand];
}

sdk::RestoreResult Eq::restoreState(const sdk::StateNode& state) {
    curveCollapsed_ = state.getBool(kCurveCollapsedKey, true);
    return sdk::RestoreResult::success();
}

void Eq::setCurveCollapsed(bool collapsed) {
    curveCollapsed_ = collapsed;

    // The toggle is the device's own state: the model's document has no other way to learn it.
    if (auto* reportTo = host()) {
        sdk::StateNode state;
        state.setBool(kCurveCollapsedKey, collapsed);
        reportTo->stateChanged(std::move(state));
    }
}

Eq::BandSnapshot Eq::getBandSnapshot(int band) const {
    BandSnapshot snapshot;
    if (band < 0 || band >= kBandCount)
        return snapshot;

    snapshot.enabled = slotDisplayValue(bandSlot(band, kBandEnabledOffset)) >= 0.5f;
    const int typeIndex =
        std::clamp(static_cast<int>(std::lround(slotDisplayValue(bandSlot(band, kBandTypeOffset)))),
                   0, kBandTypeCount - 1);
    snapshot.type = static_cast<BandType>(typeIndex);
    snapshot.freq = slotDisplayValue(bandSlot(band, kBandFreqOffset));
    snapshot.gainDb = slotDisplayValue(bandSlot(band, kBandGainOffset));
    snapshot.q = slotDisplayValue(bandSlot(band, kBandQOffset));
    return snapshot;
}

void Eq::onPrepare(double, int maximumBlockSize) {
    for (auto& bandStates : biquadStates_)
        bandStates.clear();
}

void Eq::onRelease() {
    for (auto& bandStates : biquadStates_)
        bandStates.clear();
}

void Eq::onReset() {
    for (auto& bandStates : biquadStates_)
        for (auto& state : bandStates)
            state = {};
    soloMix_ = 0.0f;
}

void Eq::processAudio(sdk::ProcessContext& context) {
    // No Faust engine: RBJ biquads, whose coefficient maths the curve view shares.
    const int numSamples = context.numSamples();
    const int hostChannels = context.audio.numChannels();
    if (hostChannels <= 0)
        return;

    for (auto& bandStates : biquadStates_)
        if (static_cast<int>(bandStates.size()) < hostChannels * 2)
            bandStates.resize(static_cast<size_t>(hostChannels * 2));

    const auto sampleRate = static_cast<float>(currentSampleRate());
    std::array<bool, kBandCount> bandEnabled{};
    std::array<Stages, kBandCount> stages{};
    for (int band = 0; band < kBandCount; ++band) {
        const auto snapshot = getBandSnapshot(band);
        bandEnabled[static_cast<size_t>(band)] = snapshot.enabled;
        if (!snapshot.enabled) {
            auto& states = biquadStates_[static_cast<size_t>(band)];
            std::fill(states.begin(), states.end(), BiquadState{});
            continue;
        }
        stages[static_cast<size_t>(band)] =
            designBand(snapshot.type, snapshot.freq, snapshot.gainDb, snapshot.q, sampleRate);
        // A band dropping to one stage clears the other, so a later 24 dB/oct starts clean.
        if (stages[static_cast<size_t>(band)].count == 1) {
            auto& states = biquadStates_[static_cast<size_t>(band)];
            for (size_t i = 1; i < states.size(); i += 2)
                states[i] = {};
        }
    }

    const int solo = context.isRendering ? kNoSolo : soloBand();
    if (solo != kNoSolo)
        heardSolo_ = solo;
    if (context.isRendering)
        soloMix_ = 0.0f;
    const float soloTarget = solo != kNoSolo ? 1.0f : 0.0f;
    const float soloStep = 1.0f / std::max(1.0f, kSoloFadeSeconds * sampleRate);
    const bool soloRuns = soloMix_ > 0.0f || soloTarget > 0.0f;
    auto& soloStates = biquadStates_[kBandCount];
    Stages soloStages;
    if (soloRuns) {
        const auto band = getBandSnapshot(heardSolo_);
        soloStages = designSolo(band.type, band.freq, band.q, sampleRate);
    }
    for (size_t i = 0; i < soloStates.size(); ++i)
        if (!soloRuns || static_cast<int>(i % 2) >= soloStages.count)
            soloStates[i] = {};

    const float outputGain = std::pow(10.0f, slotDisplayValue(kOutputSlot) / 20.0f);

    preSpectrumTap_.writeDownmix(context.audio);

    // A fast high-Q sweep can go non-finite, hence the sanitising pass. The enabled bands are
    // compacted once per block.
    std::array<int, kBandCount> activeBands{};
    int activeBandCount = 0;
    for (int band = 0; band < kBandCount; ++band)
        if (bandEnabled[static_cast<size_t>(band)])
            activeBands[static_cast<size_t>(activeBandCount++)] = band;

    const float mixAtStart = soloMix_;
    for (int channel = 0; channel < hostChannels; ++channel) {
        float* out = context.audio.channel(channel);
        float mix = mixAtStart;
        for (int i = 0; i < numSamples; ++i) {
            const float input = out[i];
            float sample = input;
            for (int active = 0; active < activeBandCount; ++active) {
                const auto band = static_cast<size_t>(activeBands[static_cast<size_t>(active)]);
                const auto& cascade = stages[band];
                for (int stage = 0; stage < cascade.count; ++stage)
                    sample =
                        processRbj(sample, cascade.coeffs[static_cast<size_t>(stage)],
                                   biquadStates_[band][static_cast<size_t>(channel * 2 + stage)]);
            }
            // The bands keep running under a solo, so leaving it returns to a settled EQ.
            if (soloRuns) {
                float heard = input;
                for (int stage = 0; stage < soloStages.count; ++stage)
                    heard = processRbj(heard, soloStages.coeffs[static_cast<size_t>(stage)],
                                       soloStates[static_cast<size_t>(channel * 2 + stage)]);
                mix = std::clamp(mix + (soloTarget > 0.0f ? soloStep : -soloStep), 0.0f, 1.0f);
                sample += (heard - sample) * mix;
            }
            out[i] = sanitise(sample * outputGain);
        }
        soloMix_ = mix;
    }
    postSpectrumTap_.writeDownmix(context.audio);
}

}  // namespace magda::devices::faust
