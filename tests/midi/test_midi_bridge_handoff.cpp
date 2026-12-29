// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

#include "magda/daw/audio/MidiBridge.hpp"

namespace magda {
struct MidiBridgeHandoffTest {
    // Pause a physical callback after it acquired the sink, without opening a MIDI port.
    static LiveMidiSink* enter(MidiBridge& bridge) {
        ++bridge.activeCallbacks_;
        return bridge.liveSink_.load();
    }
    static void leave(MidiBridge& bridge) {
        --bridge.activeCallbacks_;
    }
    static LiveMidiSink* installed(MidiBridge& bridge) {
        return bridge.liveSink_.load();
    }
};

TEST_CASE("Replacing a MIDI sink drains callbacks holding the old sink", "[midi][3856]") {
    struct Sink : LiveMidiSink {
        void pushMidi(const juce::String&, const juce::MidiMessage&) override {}
        void audition(TrackId, const juce::MidiMessage&) override {}
    } first, second;
    auto& bridge = MidiBridge::getInstance();
    bridge.setLiveSink(&first);
    CHECK(MidiBridgeHandoffTest::enter(bridge) == &first);
    juce::WaitableEvent returned;
    std::thread replace([&] {
        bridge.setLiveSink(&second);
        returned.signal();
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (MidiBridgeHandoffTest::installed(bridge) != &second &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    CHECK(MidiBridgeHandoffTest::installed(bridge) == &second);
    CHECK_FALSE(returned.wait(50));
    MidiBridgeHandoffTest::leave(bridge);
    replace.join();
    bridge.clearLiveSink(&first);
    CHECK(MidiBridgeHandoffTest::installed(bridge) == &second);
    bridge.clearLiveSink(&second);
}
}  // namespace magda
