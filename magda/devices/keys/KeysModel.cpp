// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "devices/keys/KeysModel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <string>

namespace magda::devices::keys {

namespace {

using sdk::ParameterScale;

sdk::ParameterDescriptor real(const std::string& key, const std::string& name, const char* unit,
                              float lo, float hi, float def,
                              ParameterScale scale = ParameterScale::Linear, float anchor = 0.0f) {
    sdk::ParameterDescriptor d;
    d.stableId = std::string(kPluginId) + "_" + key;
    d.name = name;
    d.unit = unit;
    d.minValue = lo;
    d.maxValue = hi;
    d.defaultValue = def;
    d.scale = scale;
    d.scaleAnchor = anchor;
    d.valueConvention = sdk::ParameterValueConvention::Real;
    return d;
}

sdk::ParameterDescriptor percent(const std::string& key, const std::string& name, float def,
                                 const char* tip) {
    auto d = real(key, name, "%", 0.0f, 100.0f, def);
    d.tooltip = tip;
    return d;
}

std::vector<sdk::ParameterDescriptor> build() {
    std::vector<sdk::ParameterDescriptor> d(static_cast<size_t>(NumParams));
    const auto set = [&d](int slot, sdk::ParameterDescriptor p) {
        p.index = slot;
        d[static_cast<size_t>(slot)] = std::move(p);
    };
    auto model = real("model", "Model", "", 0.0f, 1.0f, 0.0f, ParameterScale::Discrete);
    model.step = 1.0f;
    model.radioChoices = true;
    model.tooltip = "Tine: a struck metal rod, bell-like. Reed: a struck metal strip, more nasal";
    model.choices = {{.id = "0", .label = "Tine", .value = 0.0f},
                     {.id = "1", .label = "Reed", .value = 1.0f}};
    set(Model, model);
    set(Hammer, percent("hammer", "Hammer", 50.0f,
                        "Harder hammers touch the key for less time, so they ring brighter"));
    set(Bell, percent("bell", "Bell", 50.0f,
                      "The level of the key's upper modes: the bell over the note"));
    set(Velocity,
        percent("velocity", "Velocity", 50.0f, "How much of the range a light touch reaches"));
    set(Bark, percent("bark", "Bark", 40.0f,
                      "How far the key swings into its pickup: past it, the pickup growls"));
    set(Voicing, percent("voicing", "Voicing", 50.0f,
                         "The tine's offset from the pickup's centre: centred is hollow and "
                         "bell-like, off it is full"));
    const auto described = [](sdk::ParameterDescriptor p, const char* tip) {
        p.tooltip = tip;
        return p;
    };
    set(Decay,
        described(real("decay", "Decay", "s", 0.5f, 20.0f, 6.0f, ParameterScale::Logarithmic, 4.0f),
                  "How long a held note rings. Higher notes ring for less time"));
    set(Release, described(real("release", "Release", "ms", 20.0f, 1000.0f, 120.0f,
                                ParameterScale::Logarithmic, 150.0f),
                           "How long a note rings after you release the key"));
    set(Variation, percent("variation", "Variation", 30.0f,
                           "How much each key differs in tuning, voicing and decay"));
    set(Tune, described(real("tune", "Tune", "ct", -50.0f, 50.0f, 0.0f),
                        "Shifts every note, in cents. 100 cents is one semitone"));
    set(OutputDb, described(real("output", "Output", "dB", -24.0f, 12.0f, -6.0f),
                            "The output level of the device"));
    return d;
}

/// The force of a raised-cosine hammer of contact @p seconds, at @p hz, against 1 at 0 Hz.
double hammerSpectrum(double hz, double seconds) {
    const double x = hz * seconds;
    if (std::abs(x - 1.0) < 1e-6)
        return 0.5;
    const double sinc = x < 1e-9 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
    return std::abs(sinc / (1.0 - x * x));
}

/// Three numbers in [-1, 1] that belong to a key.
std::array<double, 3> keyNoise(int note) {
    std::uint32_t h = static_cast<std::uint32_t>(note) * 2654435761u + 0x9e3779b9u;
    std::array<double, 3> out{};
    for (auto& v : out) {
        h ^= h >> 15;
        h *= 0x2c1b3c6du;
        h ^= h >> 12;
        h *= 0x297a2d39u;
        h ^= h >> 15;
        v = (h & 0xffffu) / 32767.5 - 1.0;
    }
    return out;
}

}  // namespace

const std::vector<sdk::ParameterDescriptor>& descriptors() {
    static const auto all = build();
    return all;
}

Reals defaults() {
    Reals r{};
    const auto& d = descriptors();
    for (int i = 0; i < NumParams; ++i)
        r[static_cast<size_t>(i)] = d[static_cast<size_t>(i)].defaultValue;
    return r;
}

ModelKind modelOf(const Reals& r) {
    return r[Model] >= 0.5f ? ModelKind::Reed : ModelKind::Tine;
}

KeyVariation variationOf(int note, double variation) {
    const auto n = keyNoise(note);
    const double v = std::clamp(variation, 0.0, 1.0);
    return {.cents = 6.0 * v * n[0], .offset = 0.25 * v * n[1], .decay = 1.0 + 0.3 * v * n[2]};
}

Strike strikeOf(const Reals& r, int note, double velocity, double sampleRate) {
    Strike s;
    s.model = modelOf(r);
    const bool reed = s.model == ModelKind::Reed;
    const auto var = variationOf(note, r[Variation] / 100.0);
    // Velocity's curve: a square at 0, a square root at 100.
    const double gamma = std::pow(2.0, (0.5 - r[Velocity] / 100.0) * 2.0);
    const double v = std::pow(std::clamp(velocity, 0.0, 1.0), gamma);
    const double hardness = r[Hammer] / 100.0;
    s.contact = 0.0055 * std::exp(-2.2 * (0.5 * hardness + 0.5 * v));

    const double f0 = 440.0 * std::pow(2.0, (note - 69 + (r[Tune] + var.cents) / 100.0) / 12.0);
    // A cantilever's modes; the reed's upper ones are weaker and both fall faster up the keys.
    static constexpr std::array<double, kModes> kRatios{1.0, 6.267, 17.55};
    const double bell = 2.0 * r[Bell] / 100.0;
    const std::array<double, kModes> base =
        reed ? std::array<double, kModes>{1.0, 0.2 * bell, 0.05 * bell}
             : std::array<double, kModes>{1.0, 0.35 * bell, 0.12 * bell};
    const double fundamentalT60 =
        r[Decay] * std::pow(2.0, -(note - 60) / 24.0) * var.decay * (reed ? 0.5 : 1.0);
    const std::array<double, kModes> t60{
        fundamentalT60, std::min(fundamentalT60, 0.8 * std::pow(2.0, -(note - 60) / 18.0)),
        std::min(fundamentalT60, 0.15 * std::pow(2.0, -(note - 60) / 18.0))};
    for (int k = 0; k < kModes; ++k) {
        auto& m = s.modes[static_cast<size_t>(k)];
        m.hz = f0 * kRatios[static_cast<size_t>(k)];
        m.t60 = std::max(0.01, t60[static_cast<size_t>(k)]);
        m.level = m.hz < 0.45 * sampleRate
                      ? base[static_cast<size_t>(k)] * hammerSpectrum(m.hz, s.contact)
                      : 0.0;
    }
    const double bark = r[Bark] / 100.0;
    s.swing = v * (reed ? 0.15 + 0.6 * bark : 0.25 + 2.0 * bark);
    s.offset = reed ? 0.0 : 1.2 * r[Voicing] / 100.0 + var.offset;
    s.knock = (reed ? 0.08 : 0.15) * v * (0.5 + hardness);
    s.knockLength = 3.0 * s.contact;
    s.releaseT60 = r[Release] / 1000.0;
    return s;
}

double pickup(ModelKind model, double u, double offset) {
    if (model == ModelKind::Reed) {
        const double gap = std::clamp(u, -0.9, 0.85);
        return 1.0 / (1.0 - gap) - 1.0;
    }
    const double x = u + offset;
    return 1.0 / (1.0 + x * x);
}

}  // namespace magda::devices::keys
