// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <memory>
#include <vector>

#include "../EngineSessionScaffold.hpp"
#include "core/TrackManager.hpp"
#include "magda/daw/audio/plugins/DeviceCatalogParameters.hpp"
#include "magda/daw/audio/plugins/GainEnvelopePlugin.hpp"
#include "magda/daw/audio/plugins/engine/EngineMagdaDevice.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

/**
 * @file test_gain_envelope_triggers.cpp
 * @brief The Gain Envelope through a live session (#3720): what starts its curve, and when.
 */

using namespace magda;
using daw::audio::GainEnvelopePlugin;

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 512;
constexpr TrackId kTrack = 1;
constexpr TrackId kOther = 2;
constexpr DeviceId kToneId = 5;
constexpr DeviceId kEnvelopeId = 7;
constexpr DeviceId kHitsId = 9;

/// Plays one level throughout.
class Tone final : public engine::EngineDevice {
  public:
    explicit Tone(const float* level) : level_(level) {}
    void process(engine::DeviceBlock& block) override {
        block.audio.fill(*level_);
    }

  private:
    const float* level_;
};

/// Plays what the test wrote for the block, then silence.
class Hits final : public engine::EngineDevice {
  public:
    explicit Hits(std::vector<float>* samples) : samples_(samples) {}
    void process(engine::DeviceBlock& block) override {
        for (std::size_t channel = 0; channel < block.audio.getNumChannels(); ++channel)
            for (std::size_t i = 0; i < block.audio.getNumSamples(); ++i)
                block.audio.getChannelPointer(channel)[i] =
                    i < samples_->size() ? (*samples_)[i] : 0.0f;
        samples_->clear();
    }

  private:
    std::vector<float>* samples_;
};

struct Script {
    test::ScriptedMidi ownNotes, otherNotes;
    std::vector<float> hits;
    float tone = 0.25f;
};

class Factory final : public engine::RuntimeStateFactory {
  public:
    explicit Factory(Script& script) : script_(script) {}

    std::unique_ptr<engine::EngineDevice> createDevice(engine::DeviceKey key) override {
        if (key == engine::DeviceKey{kToneId})
            return std::make_unique<Tone>(&script_.tone);
        if (key == engine::DeviceKey{kHitsId})
            return std::make_unique<Hits>(&script_.hits);
        return std::make_unique<daw::audio::engine_adapter::EngineMagdaDevice>(
            std::make_unique<GainEnvelopePlugin>(), false);
    }
    std::unique_ptr<engine::NoteOnTap> createNoteOnTap(const engine::OpKey& key) override {
        return key.role == engine::OpRole::ModulationTap ? std::make_unique<engine::NoteOnTap>()
                                                         : nullptr;
    }
    std::unique_ptr<engine::EngineMidiSource> createMidiInput(TrackId) override {
        return nullptr;
    }
    std::unique_ptr<engine::EngineMidiSource> createClipMidiSource(TrackId track) override {
        return std::make_unique<test::ScriptedMidiSource>(track == kTrack ? &script_.ownNotes
                                                                          : &script_.otherNotes);
    }

  private:
    Script& script_;
};

DeviceInfo plainDevice(DeviceId id) {
    DeviceInfo device;
    device.id = id;
    device.name = "Source";
    device.deviceType = DeviceType::Effect;
    device.mods = createDefaultMods(0);
    return device;
}

/// The seeded device with a curve that sits at @p level until its last instant.
DeviceInfo envelopeAt(float level) {
    DeviceInfo device;
    device.id = kEnvelopeId;
    device.pluginId = GainEnvelopePlugin::xmlTypeName;
    device.name = "Gain Envelope";
    device.format = PluginFormat::Internal;
    device.deviceType = DeviceType::Effect;
    daw::audio::applyDeviceDeclaration(device);
    TrackManager::seedGainEnvelopeModIfMissing(device,
                                               ChainNodePath::topLevelDevice(kTrack, kEnvelopeId));
    device.mods[0].tempoSync = false;
    device.mods[0].rate = 10.0f;
    device.mods[0].curvePoints = {{0.0f, level}, {0.99f, level}, {1.0f, 1.0f}};
    return device;
}

struct Rig {
    explicit Rig(DeviceInfo envelope) : factory(script), session(factory) {
        auto track = test::makeTrack(kTrack);
        track.volume = 1.0f;
        track.chain.fxChainElements.push_back(makeDeviceElement(plainDevice(kToneId)));
        track.chain.fxChainElements.push_back(makeDeviceElement(std::move(envelope)));
        auto other = test::makeTrack(kOther);
        other.volume = 0.0f;
        other.chain.fxChainElements.push_back(makeDeviceElement(plainDevice(kHitsId)));
        tracks = {track, other};
        REQUIRE(test::publishProject(session, tracks, test::makeMaster(), {kSampleRate, kBlock, 2})
                    .published);
    }

    std::vector<float> render() {
        juce::AudioBuffer<float> output(2, kBlock);
        session.process(kBlock, output);
        return {output.getReadPointer(0), output.getReadPointer(0) + kBlock};
    }

    /// The first sample that moved away from the tone's own level, or -1.
    int firstChange() {
        const auto heard = render();
        for (int i = 0; i < kBlock; ++i)
            if (heard[static_cast<std::size_t>(i)] != script.tone)
                return i;
        return -1;
    }

    Script script;
    std::vector<TrackInfo> tracks;
    Factory factory;
    engine::EngineSession session;
};

SidechainConfig from(TrackId track, SidechainConfig::Type type) {
    SidechainConfig sidechain;
    sidechain.type = type;
    sidechain.sourceTrackId = track;
    sidechain.tapPoint = ModTapPoint::PostFx;  // the hits play from the track's own chain
    return sidechain;
}

void hitAt(std::vector<float>& samples, int at, float level = 0.5f) {
    samples.resize(static_cast<std::size_t>(std::max(at + 1, static_cast<int>(samples.size()))));
    samples[static_cast<std::size_t>(at)] = level;
}

juce::MidiMessage noteOn() {
    return juce::MidiMessage::noteOn(1, 60, 1.0f);
}

}  // namespace

TEST_CASE("Each trigger starts the gain curve at its own sample", "[gain-envelope][triggers]") {
    const int at = GENERATE(0, 1, 137, kBlock - 1);
    CAPTURE(at);

    SECTION("the track's own notes") {
        Rig rig(envelopeAt(0.0f));
        REQUIRE(rig.firstChange() == -1);
        rig.script.ownNotes.pending.addEvent(noteOn(), at);
        CHECK(rig.firstChange() == at);
    }
    SECTION("another track's notes") {
        auto device = envelopeAt(0.0f);
        device.sidechain = from(kOther, SidechainConfig::Type::MIDI);
        Rig rig(device);
        rig.script.ownNotes.pending.addEvent(noteOn(), 3);
        REQUIRE(rig.firstChange() == -1);
        rig.script.otherNotes.pending.addEvent(noteOn(), at);
        CHECK(rig.firstChange() == at);
    }
    SECTION("another track's audio") {
        auto device = envelopeAt(0.0f);
        device.mods[0].triggerMode = LFOTriggerMode::Audio;
        device.sidechain = from(kOther, SidechainConfig::Type::Audio);
        Rig rig(device);
        REQUIRE(rig.firstChange() == -1);
        hitAt(rig.script.hits, at);
        CHECK(rig.firstChange() == at);
    }
}

TEST_CASE("The device's own audio starts the gain curve", "[gain-envelope][triggers]") {
    auto device = envelopeAt(0.0f);
    device.mods[0].triggerMode = LFOTriggerMode::Audio;
    Rig rig(device);
    rig.script.tone = 0.01f;
    REQUIRE(rig.firstChange() == -1);
    rig.script.tone = 0.25f;
    CHECK(rig.firstChange() == 0);
}

TEST_CASE("Audio under the threshold starts nothing, and one hit starts it once",
          "[gain-envelope][triggers]") {
    auto device = envelopeAt(0.0f);
    device.mods[0].triggerMode = LFOTriggerMode::Audio;
    device.mods[0].rate = 200.0f;  // a 240 sample curve, back at 0 dB well inside the hold
    device.mods[0].audioHoldMs = 50.0f;
    device.sidechain = from(kOther, SidechainConfig::Type::Audio);
    Rig rig(device);

    hitAt(rig.script.hits, 100, 0.09f);
    REQUIRE(rig.firstChange() == -1);

    hitAt(rig.script.hits, 100);
    REQUIRE(rig.firstChange() == 100);
    // Let the gain settle, with the key ringing inside the hold.
    const auto settled = [&rig] {
        const auto heard = rig.render();
        return std::abs(heard.back() - rig.script.tone) < 0.02f;
    };
    float lowest = 1.0f;
    for (int block = 0; block < 12; ++block) {
        hitAt(rig.script.hits, 10);
        const auto heard = rig.render();
        lowest = std::min(lowest, heard.back());
    }
    CHECK(settled());
    CHECK(lowest > 0.0f);

    for (int block = 0; block < 8; ++block)
        rig.render();
    const auto before = rig.render().back();
    hitAt(rig.script.hits, 50);
    const auto again = rig.render();
    CHECK(again[49] == Catch::Approx(before).margin(1e-3));
    // Fall is at its shortest: the hit is all but silent 4 ms on.
    CHECK(again[50 + 192] < before * 0.05f);
}

TEST_CASE("With Hold at 0 a sustained sound starts the curve once", "[gain-envelope][triggers]") {
    auto device = envelopeAt(0.0f);
    device.mods[0].triggerMode = LFOTriggerMode::Audio;
    device.mods[0].rate = 200.0f;
    device.mods[0].audioHoldMs = 0.0f;
    Rig rig(device);
    for (int block = 0; block < 12; ++block)
        rig.render();
    CHECK(rig.render().back() == Catch::Approx(rig.script.tone).margin(0.01));
}

TEST_CASE("Each of a block's triggers reaches the curve within Fall", "[gain-envelope][triggers]") {
    auto device = envelopeAt(0.0f);
    for (auto& parameter : device.parameters)
        if (parameter.paramIndex == GainEnvelopePlugin::kFallParamIndex)
            parameter.currentValue = 1.0f;
    Rig rig(device);
    rig.script.ownNotes.pending.addEvent(noteOn(), 100);
    rig.script.ownNotes.pending.addEvent(noteOn(), 400);
    const auto heard = rig.render();
    CHECK(heard[99] == rig.script.tone);
    CHECK(heard[100 + 48] == Catch::Approx(0.0f).margin(1e-4));
    CHECK(heard[400 + 48] == Catch::Approx(0.0f).margin(1e-4));
}

TEST_CASE("With retrigger off a playing curve ignores the next note", "[gain-envelope][triggers]") {
    const bool retrigger = GENERATE(true, false);
    CAPTURE(retrigger);
    auto device = envelopeAt(0.0f);
    device.mods[0].retrigger = retrigger;
    // Silence for the first fifth, then 0 dB, which the rise has reached by block 8.
    device.mods[0].curvePoints = {{0.0f, 0.0f}, {0.2f, 0.0f}, {0.21f, 1.0f}, {1.0f, 1.0f}};
    Rig rig(device);
    rig.script.ownNotes.pending.addEvent(noteOn(), 0);
    // 4800 samples to the cycle: block 8 is past the recovery and before the end.
    for (int block = 0; block < 8; ++block)
        rig.render();
    REQUIRE(rig.render().back() > 0.2f);
    rig.script.ownNotes.pending.addEvent(noteOn(), 0);
    CHECK((rig.render().back() < 0.05f) == retrigger);
}

TEST_CASE("A trigger's jump takes exactly Fall", "[gain-envelope][triggers]") {
    const auto [start, end] =
        GENERATE(std::pair{0.0f, 1.0f}, std::pair{1.0f, 0.0f}, std::pair{0.2f, 0.7f});
    CAPTURE(start, end);
    auto device = envelopeAt(start);
    device.mods[0].curvePoints = {{0.0f, start}, {0.5f, start}, {0.51f, end}, {1.0f, end}};
    for (auto& info : device.parameters)
        if (info.paramIndex == GainEnvelopePlugin::kFallParamIndex)
            info.currentValue = 1.0f;
    Rig rig(device);
    rig.script.ownNotes.pending.addEvent(noteOn(), 0);
    // The curve is over by block 10 and holds its end.
    for (int block = 0; block < 20; ++block)
        rig.render();
    REQUIRE(rig.render().back() / rig.script.tone == Catch::Approx(end).margin(1e-2));

    rig.script.ownNotes.pending.addEvent(noteOn(), 100);
    const auto heard = rig.render();
    const auto gainAt = [&](int sample) {
        return heard[static_cast<std::size_t>(sample)] / rig.script.tone;
    };
    // Half way there after half of Fall, and on the curve once it is over.
    CHECK(gainAt(99) == Catch::Approx(end).margin(1e-2));
    CHECK(gainAt(100 + 23) == Catch::Approx(0.5f * (start + end)).margin(1e-2));
    CHECK(gainAt(100 + 47) == Catch::Approx(start).margin(1e-4));
    CHECK(gainAt(100 + 240) == Catch::Approx(start).margin(1e-4));
}

TEST_CASE("The top of the gain curve is 0 dB", "[gain-envelope][triggers]") {
    const auto [level, expectedDb] =
        GENERATE(std::pair{1.0f, 0.0f}, std::pair{0.5f, -6.0206f}, std::pair{0.25f, -12.0412f});
    CAPTURE(level);
    Rig rig(envelopeAt(level));
    rig.script.ownNotes.pending.addEvent(noteOn(), 0);
    for (int block = 0; block < 4; ++block)
        rig.render();
    const float gain = rig.render().back() / rig.script.tone;
    CHECK(juce::Decibels::gainToDecibels(gain) == Catch::Approx(expectedDb).margin(0.05));
}

TEST_CASE("A note released early leaves the gain curve playing", "[gain-envelope][triggers]") {
    Rig rig(envelopeAt(0.0f));
    rig.script.ownNotes.pending.addEvent(noteOn(), 0);
    rig.script.ownNotes.pending.addEvent(juce::MidiMessage::noteOff(1, 60), 200);
    for (int block = 0; block < 4; ++block)
        rig.render();
    CHECK(std::abs(rig.render().back()) < 0.01f);
}

TEST_CASE("An old Sidechain renders the same once it is a Gain Envelope",
          "[gain-envelope][triggers]") {
    auto old = envelopeAt(0.0f);
    auto& curve = old.mods[0];
    curve.sampleAccurate = false;
    curve.playsThrough = false;
    curve.curvePoints = {{0.0f, 0.1f, 1.0f}, {0.4f, 0.8f, -0.5f}, {1.0f, 1.0f}};
    curve.links[0].amount = -0.7f;
    auto& attack = old.parameters[GainEnvelopePlugin::kFallParamIndex];
    attack.name = "Attack";
    attack.currentValue = 3.5f;
    auto& release = old.parameters[GainEnvelopePlugin::kRiseParamIndex];
    release.name = "Release";
    release.currentValue = 40.0f;

    DeviceInfo loaded;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(old),
                                                     loaded));
    daw::audio::applyDeviceDeclaration(loaded);
    // Its Attack and Release are Fall and Rise, where they were set.
    CHECK(loaded.parameters[GainEnvelopePlugin::kFallParamIndex].name == "Fall");
    CHECK(loaded.parameters[GainEnvelopePlugin::kFallParamIndex].currentValue == 3.5f);
    CHECK(loaded.parameters[GainEnvelopePlugin::kRiseParamIndex].name == "Rise");
    CHECK(loaded.parameters[GainEnvelopePlugin::kRiseParamIndex].currentValue == 40.0f);

    Rig before(old);
    Rig after(loaded);
    float widest = 0.0f;
    float lowest = 1.0f;
    for (int block = 0; block < 24; ++block) {
        if (block % 6 == 0)
            for (auto* rig : {&before, &after})
                rig->script.ownNotes.pending.addEvent(noteOn(), 137);
        if (block % 6 == 4)
            for (auto* rig : {&before, &after})
                rig->script.ownNotes.pending.addEvent(juce::MidiMessage::noteOff(1, 60), 50);
        const auto was = before.render();
        const auto now = after.render();
        for (std::size_t i = 0; i < was.size(); ++i) {
            widest = std::max(widest, std::abs(was[i] - now[i]));
            lowest = std::min(lowest, was[i]);
        }
    }
    CHECK(lowest < 0.15f);
    CHECK(widest < 1e-6f);
}
