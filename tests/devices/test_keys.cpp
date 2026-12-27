// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <numbers>
#include <vector>

#include "devices/keys/Keys.hpp"

// Keys: an electric piano by modal synthesis.

using namespace magda;
using namespace magda::devices;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;

class Events final : public sdk::MidiInput {
  public:
    std::vector<sdk::MidiEvent> events;
    int size() const override {
        return static_cast<int>(events.size());
    }
    const sdk::MidiEvent& event(int index) const override {
        return events[static_cast<size_t>(index)];
    }
    bool isAllNotesOff() const override {
        return false;
    }
};

/// A MIDI event at a sample of the whole render.
struct Timed {
    int at = 0;
    sdk::MidiEvent event;
};

void setReal(Keys& device, int slot, float value) {
    device.setParameterValue(
        slot, sdk::realToNormalized(value, sdk::domainOf(device.parameterDescriptor(slot))));
}

Keys& prepared(Keys& device) {
    device.prepare({.sampleRate = kRate, .maximumBlockSize = kBlock});
    return device;
}

std::vector<float> play(Keys& device, int length, const std::vector<Timed>& timed) {
    std::vector<float> left(static_cast<size_t>(length)), right(left.size());
    for (int start = 0; start < length; start += kBlock) {
        const int n = std::min(kBlock, length - start);
        Events events;
        for (const auto& t : timed)
            if (t.at >= start && t.at < start + n) {
                auto e = t.event;
                e.sample = t.at - start;
                events.events.push_back(e);
            }
        float* channels[] = {left.data() + start, right.data() + start};
        sdk::ProcessContext context{.audio = BufferView(channels, 2, n)};
        context.midiIn = &events;
        device.process(context);
    }
    return left;
}

sdk::MidiEvent on(int note, int velocity) {
    return sdk::MidiEvent::noteOn(1, note, velocity, 0);
}
sdk::MidiEvent off(int note) {
    return sdk::MidiEvent::noteOff(1, note, 0, 0);
}
sdk::MidiEvent controller(int number, int value) {
    sdk::MidiEvent e = sdk::MidiEvent::noteOn(1, number, value, 0);
    e.bytes[0] = 0xB0;
    return e;
}
sdk::MidiEvent pedal(bool down) {
    return controller(64, down ? 127 : 0);
}

/// The level at @p hz over [from, to), by Goertzel.
double levelAt(const std::vector<float>& x, double hz, size_t from, size_t to) {
    const double w = 2.0 * std::numbers::pi * hz / kRate, c = 2.0 * std::cos(w);
    double s1 = 0.0, s2 = 0.0;
    for (size_t i = from; i < to; ++i) {
        const double s = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    return std::sqrt(s1 * s1 + s2 * s2 - c * s1 * s2) / static_cast<double>(to - from);
}

double rms(const std::vector<float>& x, size_t from, size_t to) {
    double sum = 0.0;
    for (size_t i = from; i < to; ++i)
        sum += double(x[i]) * x[i];
    return std::sqrt(sum / static_cast<double>(to - from));
}

}  // namespace

TEST_CASE("Keys is silent until a key is struck", "[devices][keys]") {
    Keys device;
    prepared(device);
    CHECK(rms(play(device, 4800, {}), 0, 4800) == 0.0);
}

TEST_CASE("Keys plays a key at its pitch", "[devices][keys]") {
    const int model = GENERATE(0, 1);
    Keys device;
    prepared(device);
    setReal(device, keys::Model, static_cast<float>(model));
    setReal(device, keys::Variation, 0.0f);
    const auto out = play(device, 24000, {{0, on(69, 100)}});
    const double fundamental = levelAt(out, 440.0, 2400, 24000);
    INFO("model " << model);
    CHECK(fundamental > 3.0 * levelAt(out, 415.3, 2400, 24000));
    CHECK(fundamental > 3.0 * levelAt(out, 466.2, 2400, 24000));
    CHECK(rms(out, 2400, 24000) > 0.01);
    CHECK(rms(out, 2400, 24000) < 1.0);
}

TEST_CASE("Keys rings brighter when struck harder", "[devices][keys]") {
    const auto brightness = [](int velocity) {
        Keys device;
        prepared(device);
        setReal(device, keys::Variation, 0.0f);
        const auto out = play(device, 9600, {{0, on(57, velocity)}});
        double upper = 0.0;
        for (int h = 2; h <= 6; ++h)
            upper += levelAt(out, 220.0 * h, 0, 4800);
        return upper / levelAt(out, 220.0, 0, 4800);
    };
    CHECK(brightness(127) > 1.5 * brightness(30));
}

TEST_CASE("Keys' dampers stop a released key; the pedal holds it", "[devices][keys]") {
    const auto tail = [](bool pedalDown) {
        Keys device;
        prepared(device);
        std::vector<Timed> events{{0, on(60, 100)}, {4800, off(60)}};
        if (pedalDown)
            events.insert(events.begin(), {0, pedal(true)});
        const auto out = play(device, 48000, events);
        return rms(out, 24000, 48000);
    };
    CHECK(tail(true) > 100.0 * tail(false));
}

TEST_CASE("Keys' All Notes Off lifts the keys and leaves the pedal down", "[devices][keys]") {
    const auto tail = [](bool pedalDown) {
        Keys device;
        prepared(device);
        std::vector<Timed> events{{0, on(60, 100)}, {4800, controller(123, 0)}};
        if (pedalDown)
            events.insert(events.begin(), {0, pedal(true)});
        const auto out = play(device, 48000, events);
        return rms(out, 24000, 48000);
    };
    CHECK(tail(true) > 100.0 * tail(false));
}

TEST_CASE("Keys' All Sound Off is silent at once", "[devices][keys]") {
    Keys device;
    prepared(device);
    setReal(device, keys::Model, 1.0f);
    const auto out = play(device, 9600, {{0, on(48, 127)}, {4800, controller(120, 0)}});
    CHECK(device.activeVoices() == 0);
    CHECK(rms(out, 4800, 9600) == 0.0);
}

TEST_CASE("Keys fades a stolen voice instead of cutting it", "[devices][keys]") {
    const auto render = [](int first, int last) {
        Keys device;
        prepared(device);
        setReal(device, keys::Variation, 0.0f);
        std::vector<Timed> events;
        for (int i = first; i <= last; ++i)
            events.push_back({i == Keys::kVoices ? 4800 : 0, on(40 + i, 100)});
        return play(device, 6000, events);
    };
    // With the 33rd key, the first is stolen; without it, all keep ringing. The difference is
    // the stolen key going away, which must start from nothing, not jump.
    const auto stolen = render(0, Keys::kVoices);
    const auto kept = render(0, Keys::kVoices - 1);
    const auto added = render(Keys::kVoices, Keys::kVoices);
    double step = 0.0, size = 0.0, previous = 0.0;
    for (size_t i = 4790; i < 5400; ++i) {
        const double d = double(stolen[i]) - kept[i] - added[i];
        if (i >= 4800 && i < 4806)
            step = std::max(step, std::abs(d - previous));
        size = std::max(size, std::abs(d));
        previous = d;
    }
    CHECK(size > 0.0);
    CHECK(step < 0.05 * size);
}

TEST_CASE("Keys frees its voices and holds to its polyphony", "[devices][keys]") {
    Keys device;
    prepared(device);
    std::vector<Timed> events;
    for (int i = 0; i < 40; ++i) {
        events.push_back({i * 10, on(36 + i, 90)});
        events.push_back({4800 + i, off(36 + i)});
    }
    const auto out = play(device, 96000, events);
    CHECK(std::all_of(out.begin(), out.end(), [](float v) { return std::isfinite(v); }));
    CHECK(device.activeVoices() == 0);

    play(device, 2400, events);
    CHECK(device.activeVoices() <= Keys::kVoices);
}

TEST_CASE("Keys' keys each keep their own variation", "[devices][keys]") {
    CHECK(keys::variationOf(60, 0.0).cents == 0.0);
    CHECK(keys::variationOf(60, 1.0).cents == keys::variationOf(60, 1.0).cents);
    CHECK(keys::variationOf(60, 1.0).cents != keys::variationOf(61, 1.0).cents);
    CHECK(std::abs(keys::variationOf(61, 1.0).cents) <= 6.0);
}

TEST_CASE("Keys reports its keys held, ringing and the pedal", "[devices][keys]") {
    Keys device;
    prepared(device);
    play(device, 4800, {{0, pedal(true)}, {0, on(60, 100)}, {2400, off(60)}});
    const auto* t =
        dynamic_cast<const keys::KeysTelemetry*>(device.telemetry(keys::KeysTelemetry::kKey));
    REQUIRE(t != nullptr);
    CHECK(t->sustain() == 1.0f);
    CHECK_FALSE(t->down(60));
    CHECK(t->level(60) > 0.1f);
    CHECK(t->level(60) <= 1.0f);
    CHECK(t->level(61) == 0.0f);
    play(device, 256, {{0, on(64, 100)}});
    CHECK(t->down(64));
}
