// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "devices/keys/Keys.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace magda::devices {

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr double kSilence = 1e-5;
constexpr double kStealSeconds = 0.005;

/// Per-sample decay that falls 60 dB in @p seconds.
double ringOf(double seconds, double sampleRate) {
    return std::pow(10.0, -3.0 / (std::max(1e-3, seconds) * sampleRate));
}

}  // namespace

Keys::Keys() : descriptors_(keys::descriptors()) {
    domains_.reserve(descriptors_.size());
    for (size_t i = 0; i < descriptors_.size(); ++i) {
        domains_.push_back(sdk::domainOf(descriptors_[i]));
        values_[i].store(sdk::realToNormalized(descriptors_[i].defaultValue, domains_[i]),
                         std::memory_order_relaxed);
    }
    latched_ = keys::defaults();
}

sdk::DeviceProperties Keys::properties() const {
    return {.pluginId = keys::kPluginId,
            .name = kName,
            .shortName = kName,
            .takesMidiInput = true,
            .takesAudioInput = false,
            .isSynth = true,
            .producesAudioWithoutInput = true,
            .outputChannelCount = 2};
}

sdk::ParameterDescriptor Keys::parameterDescriptor(int slot) const {
    return slot >= 0 && slot < keys::NumParams ? descriptors_[static_cast<size_t>(slot)]
                                               : sdk::ParameterDescriptor{};
}

float Keys::parameterValue(int slot) const {
    return slot >= 0 && slot < keys::NumParams
               ? values_[static_cast<size_t>(slot)].load(std::memory_order_relaxed)
               : 0.0f;
}

void Keys::setParameterValue(int slot, float normalized) {
    if (slot >= 0 && slot < keys::NumParams)
        values_[static_cast<size_t>(slot)].store(std::clamp(normalized, 0.0f, 1.0f),
                                                 std::memory_order_relaxed);
}

float Keys::real(int slot) const {
    return sdk::normalizedToReal(parameterValue(slot), domains_[static_cast<size_t>(slot)]);
}

keys::Reals Keys::reals() const {
    keys::Reals r{};
    for (int i = 0; i < keys::NumParams; ++i)
        r[static_cast<size_t>(i)] = real(i);
    return r;
}

int Keys::activeVoices() const {
    return static_cast<int>(
        std::count_if(voices_.begin(), voices_.end(), [](const Voice& v) { return v.active; }));
}

void Keys::prepare(const sdk::PrepareContext& context) {
    sampleRate_ = context.sampleRate;
    dcPole_ = std::exp(-kTwoPi * 8.0 / sampleRate_);
    reset();
}

void Keys::reset() {
    for (auto& v : voices_)
        v = Voice{};
    sustain_ = false;
    dcIn_ = dcOut_ = 0.0;
    publishSilence();
}

void Keys::publishSilence() {
    for (int note = 0; note < 128; ++note)
        telemetry_.setKey(note, 0.0f, false);
    telemetry_.setSustain(0.0f);
}

void Keys::noteOn(int note, double velocity) {
    // The same key struck again, or the oldest voice past the polyphony, fades out under the
    // new one in a slot of its own.
    const double fadeStep = 1.0 / (kStealSeconds * sampleRate_);
    const auto playing = [](const Voice& v) { return v.active && v.fadeStep == 0.0; };
    for (auto& v : voices_)
        if (playing(v) && v.note == note)
            v.fadeStep = fadeStep;
    if (std::count_if(voices_.begin(), voices_.end(), playing) >= kVoices) {
        // Released voices go first, then the oldest.
        Voice* victim = nullptr;
        for (auto& v : voices_)
            if (playing(v) && (victim == nullptr || std::pair(!v.released, v.age) <
                                                        std::pair(!victim->released, victim->age)))
                victim = &v;
        victim->fadeStep = fadeStep;
    }
    auto target =
        std::find_if(voices_.begin(), voices_.end(), [](const Voice& v) { return !v.active; });
    if (target == voices_.end()) {
        // Every slot holds a tail: the quietest gives way.
        target = std::min_element(voices_.begin(), voices_.end(),
                                  [](const Voice& a, const Voice& b) { return a.fade < b.fade; });
    }
    auto& v = *target;
    v = Voice{};
    v.active = v.down = true;
    v.note = note;
    v.age = ++clock_;
    v.strike = keys::strikeOf(latched_, note, velocity, sampleRate_);
    for (int k = 0; k < keys::kModes; ++k) {
        const auto& m = v.strike.modes[static_cast<size_t>(k)];
        const double w = kTwoPi * m.hz / sampleRate_;
        v.cosw[static_cast<size_t>(k)] = std::cos(w);
        v.sinw[static_cast<size_t>(k)] = std::sin(w);
        v.re[static_cast<size_t>(k)] = m.level;
        v.ring[static_cast<size_t>(k)] = ringOf(m.t60, sampleRate_);
        v.damped[static_cast<size_t>(k)] =
            ringOf(std::min(m.t60, v.strike.releaseT60), sampleRate_);
    }
    v.struck = std::max(1e-9, v.strike.modes[0].level);
    v.attackCoef = 1.0 - std::exp(-1.0 / (0.5 * v.strike.contact * sampleRate_));
    v.previous = keys::pickup(v.strike.model, 0.0, v.strike.offset);
    // The tine's pickup reads change, which grows with frequency: this holds the keys level.
    v.scale = v.strike.model == keys::ModelKind::Tine
                  ? sampleRate_ / (kTwoPi * std::max(20.0, v.strike.modes[0].hz))
                  : 1.0;
    v.knockLeft = static_cast<int>(v.strike.knockLength * 4.0 * sampleRate_);
    v.knockLevel = v.strike.knock;
    v.knockFall = ringOf(v.strike.knockLength * 3.0, sampleRate_);
    v.knockFilter.setCoefficients(
        sdk::biquad::bandPass(sampleRate_, std::min(1200.0, 0.4 * sampleRate_), 0.9));
}

void Keys::release(Voice& v) {
    v.released = true;
    v.ring = v.damped;
}

void Keys::noteOff(int note) {
    for (auto& v : voices_)
        if (v.active && v.down && v.note == note) {
            v.down = false;
            if (sustain_)
                v.sustained = true;
            else
                release(v);
        }
}

void Keys::handleMidi(const sdk::MidiEvent& event) {
    if (event.isNoteOn()) {
        noteOn(event.noteNumber(), event.velocity() / 127.0);
    } else if (event.isNoteOff()) {
        noteOff(event.noteNumber());
    } else if (event.isController()) {
        const int cc = event.data1();
        if (cc == 64) {
            sustain_ = event.data2() >= 64;
            if (!sustain_)
                for (auto& v : voices_)
                    if (v.active && v.sustained) {
                        v.sustained = false;
                        release(v);
                    }
        } else if (cc == 120) {
            for (auto& v : voices_)
                v.active = false;
            dcIn_ = dcOut_ = 0.0;
        } else if (cc == 123) {
            // Lifts every key; the pedal, if down, still holds them.
            for (auto& v : voices_)
                if (v.active && v.down) {
                    v.down = false;
                    if (sustain_)
                        v.sustained = true;
                    else
                        release(v);
                }
        }
    }
}

double Keys::tick(Voice& v) {
    v.attack += v.attackCoef * (1.0 - v.attack);
    double x = 0.0;
    for (size_t k = 0; k < keys::kModes; ++k) {
        const double re = v.re[k], im = v.im[k];
        v.re[k] = v.ring[k] * (re * v.cosw[k] - im * v.sinw[k]);
        v.im[k] = v.ring[k] * (re * v.sinw[k] + im * v.cosw[k]);
        x += v.im[k];
    }
    const double reading =
        keys::pickup(v.strike.model, v.strike.swing * x * v.attack, v.strike.offset);
    double out =
        v.strike.model == keys::ModelKind::Tine ? (v.previous - reading) * v.scale : reading;
    v.previous = reading;
    if (v.knockLeft > 0) {
        --v.knockLeft;
        noise_ = noise_ * 1664525u + 1013904223u;
        const double white = static_cast<double>(noise_ >> 8) / 8388608.0 - 1.0;
        out += v.knockLevel * v.knockFilter.process(white);
        v.knockLevel *= v.knockFall;
    }
    if (v.fadeStep > 0.0) {
        v.fade -= v.fadeStep;
        if (v.fade <= 0.0)
            v.active = false;
        out *= std::max(0.0, v.fade);
    }
    return out;
}

void Keys::render(float* const* out, int channels, int start, int n) {
    for (int i = start; i < start + n; ++i) {
        double sum = 0.0;
        for (auto& v : voices_)
            if (v.active)
                sum += tick(v);
        // The reed's pickup is one-sided, so its offset is blocked.
        const double y = sum - dcIn_ + dcPole_ * dcOut_;
        dcIn_ = sum;
        dcOut_ = y;
        for (int ch = 0; ch < channels; ++ch)
            out[ch][i] = static_cast<float>(y * outputGain_);
    }
}

void Keys::process(sdk::ProcessContext& context) {
    float* const* out = context.audio.channels();
    const int channels = std::min(context.audio.numChannels(), 2);
    const int numSamples = context.numSamples();
    for (int c = 0; c < context.audio.numChannels(); ++c)
        std::fill_n(out[c], numSamples, 0.0f);
    if (channels < 1)
        return;
    latched_ = reals();
    outputGain_ = std::pow(10.0, latched_[keys::OutputDb] / 20.0);

    int pos = 0;
    if (context.midiIn != nullptr) {
        if (context.midiIn->isAllNotesOff()) {
            // The host's panic: the pedal is let go with the keys.
            sustain_ = false;
            for (auto& v : voices_)
                if (v.active) {
                    v.down = v.sustained = false;
                    release(v);
                }
        }
        for (int i = 0; i < context.midiIn->size(); ++i) {
            const auto& event = context.midiIn->event(i);
            const int at = std::clamp(static_cast<int>(event.sample), pos, numSamples);
            if (at > pos) {
                render(out, channels, pos, at - pos);
                pos = at;
            }
            handleMidi(event);
        }
    }
    if (pos < numSamples)
        render(out, channels, pos, numSamples - pos);

    report();
}

// Frees the voices that have fallen silent, then reports each key to the faceplate.
void Keys::report() {
    // A voice is over once its modes and its knock have fallen below hearing.
    for (auto& v : voices_) {
        if (!v.active || v.knockLeft > 0 || v.attack < 0.5)
            continue;
        double level = 0.0;
        for (size_t k = 0; k < keys::kModes; ++k)
            level = std::max(level, std::hypot(v.re[k], v.im[k]));
        if (level * v.strike.swing < kSilence)
            v.active = false;
    }
    std::array<float, 128> levels{};
    std::array<bool, 128> down{};
    for (const auto& v : voices_) {
        if (!v.active || v.note < 0 || v.note > 127)
            continue;
        const auto key = static_cast<size_t>(v.note);
        const double ring = std::hypot(v.re[0], v.im[0]) / v.struck;
        levels[key] =
            std::max(levels[key], static_cast<float>(std::clamp(ring, 0.0, 1.0) * v.fade));
        down[key] = down[key] || v.down;
    }
    for (int note = 0; note < 128; ++note)
        telemetry_.setKey(note, levels[static_cast<size_t>(note)], down[static_cast<size_t>(note)]);
    telemetry_.setSustain(sustain_ ? 1.0f : 0.0f);
}

sdk::DeviceTelemetry* Keys::telemetry(std::string_view key) {
    return key == keys::KeysTelemetry::kKey ? &telemetry_ : nullptr;
}

const sdk::DeviceTelemetry* Keys::telemetry(std::string_view key) const {
    return key == keys::KeysTelemetry::kKey ? &telemetry_ : nullptr;
}

}  // namespace magda::devices
