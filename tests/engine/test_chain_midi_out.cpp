// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "EngineSessionScaffold.hpp"
#include "core/RackInfo.hpp"
#include "core/TrackInfo.hpp"
#include "exec/EngineSession.hpp"
#include "exec/RuntimeStateStore.hpp"
#include "plan/PlanCompiler.hpp"
#include "tap/MidiActivityTap.hpp"

/// The MIDI dot on each device and rack follows what leaves it (#3798).

using namespace magda;

namespace {
constexpr int kBlock = 256;
constexpr DeviceId kEffect = 1;
constexpr DeviceId kSwallows = 2;
constexpr DeviceId kLast = 3;
constexpr RackId kRack = 9;

/// Passes audio on and sends no MIDI of its own.
class QuietDevice final : public magda::engine::EngineDevice {
  public:
    void process(magda::engine::DeviceBlock&) override {}
};

class Factory final : public magda::engine::RuntimeStateFactory {
  public:
    explicit Factory(magda::test::ScriptedMidi* midi) : midi_(midi) {}

    std::unique_ptr<magda::engine::EngineDevice> createDevice(magda::engine::DeviceKey) override {
        return std::make_unique<QuietDevice>();
    }
    std::unique_ptr<magda::engine::EngineMidiSource> createClipMidiSource(TrackId) override {
        return std::make_unique<magda::test::ScriptedMidiSource>(midi_);
    }
    bool watchesMidiOut() const override {
        return true;
    }

  private:
    magda::test::ScriptedMidi* midi_ = nullptr;
};

DeviceInfo effect(DeviceId id) {
    DeviceInfo device;
    device.id = id;
    device.name = "Effect " + juce::String(id);
    device.deviceType = DeviceType::Effect;
    return device;
}

/// Reads the chain's MIDI. A track with no device that does compiles no MIDI at all.
DeviceInfo listener(DeviceId id) {
    auto device = effect(id);
    device.canReceiveMidi = true;
    return device;
}

/// A MIDI device whose own output replaces the chain's, and which never sends any.
DeviceInfo swallower(bool thru, bool bypassed) {
    auto device = effect(kSwallows);
    device.deviceType = DeviceType::MIDI;
    device.canReceiveMidi = true;
    device.producesMidi = true;
    device.midiInThru = thru;
    device.bypassed = bypassed;
    return device;
}

using Lit = std::set<std::pair<RackId, DeviceId>>;

/// Which dots light when @p message plays through @p elements from a clip.
Lit litBy(std::vector<ChainElement> elements, const juce::MidiMessage& message) {
    auto track = magda::test::makeTrack(1);
    for (auto& element : elements)
        track.chain.fxChainElements.push_back(std::move(element));

    magda::test::ScriptedMidi midi;
    Factory factory(&midi);
    magda::engine::EngineSession session(factory);
    const auto result = magda::test::publishProject(session, {track}, magda::test::makeMaster(),
                                                    {48000.0, kBlock, 2});
    REQUIRE(result.published);

    midi.pending.addEvent(message, 0);
    juce::AudioBuffer<float> output(2, kBlock);
    Lit lit;
    for (int block = 0; block < 2; ++block)
        session.process(kBlock, output);
    session.forEachMidiOut(
        [&lit](const magda::engine::OpKey& key, magda::engine::MidiActivityTap& tap) {
            if (key.trackId == 1 && tap.take())
                lit.insert({key.rackId, key.deviceId});
            CHECK_FALSE(tap.take());
        });
    return lit;
}

std::vector<ChainElement> chainWith(DeviceInfo middle) {
    std::vector<ChainElement> elements;
    elements.push_back(makeDeviceElement(effect(kEffect)));
    elements.push_back(makeDeviceElement(std::move(middle)));
    elements.push_back(makeDeviceElement(listener(kLast)));
    return elements;
}

const auto kNote = juce::MidiMessage::noteOn(1, 60, 1.0f);
}  // namespace

TEST_CASE("MIDI dots go dark from the device that stops the notes", "[engine][midi][3798]") {
    CHECK(litBy(chainWith(swallower(false, false)), kNote) == Lit{{INVALID_RACK_ID, kEffect}});
}

TEST_CASE("MIDI dots light past a device that passes notes through or is off",
          "[engine][midi][3798]") {
    const Lit all{
        {INVALID_RACK_ID, kEffect}, {INVALID_RACK_ID, kSwallows}, {INVALID_RACK_ID, kLast}};
    CHECK(litBy(chainWith(swallower(true, false)), kNote) == all);
    CHECK(litBy(chainWith(swallower(false, true)), kNote) == all);
}

TEST_CASE("A controller lights the MIDI dots and a lone note-off does not",
          "[engine][midi][3798]") {
    CHECK(
        litBy(chainWith(effect(kSwallows)), juce::MidiMessage::controllerEvent(1, 74, 10)).size() ==
        3);
    CHECK(litBy(chainWith(effect(kSwallows)), juce::MidiMessage::noteOff(1, 60)).empty());
}

TEST_CASE("A rack has a MIDI dot of its own beside its devices'", "[engine][midi][3798]") {
    RackInfo rack;
    rack.id = kRack;
    ChainInfo chain;
    chain.id = 1;
    chain.elements.push_back(makeDeviceElement(listener(kEffect)));
    rack.chains.push_back(std::move(chain));
    std::vector<ChainElement> elements;
    elements.push_back(makeRackElement(std::move(rack)));
    CHECK(litBy(std::move(elements), kNote) == Lit{{kRack, kEffect}, {kRack, INVALID_DEVICE_ID}});
}

TEST_CASE("Adding a device that is off still changes the plan's fingerprint",
          "[engine][plan][3798]") {
    auto track = magda::test::makeTrack(1);
    track.chain.fxChainElements.push_back(makeDeviceElement(listener(kLast)));
    const auto master = magda::test::makeMaster();
    const auto before = magda::engine::compileRenderPlan({track}, master, {});
    track.chain.fxChainElements.push_back(makeDeviceElement(swallower(false, true)));
    const auto after = magda::engine::compileRenderPlan({track}, master, {});
    CHECK(before.ops.size() == after.ops.size());
    CHECK(magda::engine::planFingerprint(before) != magda::engine::planFingerprint(after));
}

TEST_CASE("Devices in a muted rack chain keep their MIDI dots dark", "[engine][midi][3798]") {
    ChainInfo inner;
    inner.id = 1;
    inner.elements.push_back(makeDeviceElement(listener(kLast)));
    RackInfo nested;
    nested.id = kRack + 1;
    nested.chains.push_back(std::move(inner));

    ChainInfo chain;
    chain.id = 1;
    chain.muted = true;
    chain.elements.push_back(makeDeviceElement(listener(kEffect)));
    chain.elements.push_back(makeRackElement(std::move(nested)));
    RackInfo rack;
    rack.id = kRack;
    rack.chains.push_back(std::move(chain));

    // The notes carry on past the rack itself.
    std::vector<ChainElement> elements;
    elements.push_back(makeRackElement(std::move(rack)));
    CHECK(litBy(std::move(elements), kNote) == Lit{{kRack, INVALID_DEVICE_ID}});
}
