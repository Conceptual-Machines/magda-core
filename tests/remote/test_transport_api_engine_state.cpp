// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <limits>

#include "magda/daw/api/transport_api_live.hpp"

namespace {

struct FakeEngine {
    bool playing = false;
    bool recording = false;
    bool looping = false;
    double positionBeats = 0.0;
    magda::TimeSignatureMap signatures{};

    magda::TransportApiLive::EngineState state() {
        return {.playing = [this] { return playing; },
                .recording = [this] { return recording; },
                .looping = [this] { return looping; },
                .positionBeats = [this] { return positionBeats; },
                .timeSignatures = [this] { return signatures; }};
    }
};

}  // namespace

TEST_CASE("Transport reads come from an engine with no Edit", "[remote][transport][2784]") {
    FakeEngine engine;
    magda::TransportApiLive transport;
    transport.setEngineState(engine.state());

    engine.playing = true;
    engine.recording = true;
    engine.looping = true;
    engine.positionBeats = 6.5;
    CHECK(transport.isPlaying());
    CHECK(transport.isRecording());
    CHECK(transport.isLoopEnabled());
    CHECK(transport.getPositionBeats() == 6.5);

    engine.signatures = magda::TimeSignatureMap(7, 8);
    CHECK(transport.beatsAtBarOffset(6.5, 2) == 13.5);
    CHECK(transport.beatsAtBarOffset(6.5, -1) == 3.0);
}

TEST_CASE("Transport seek and record go through their dispatchers", "[remote][transport][2784]") {
    magda::TransportApiLive transport;
    double seekedTo = -1.0;
    std::vector<bool> recordRequests;
    transport.setSeekDispatcher([&](double beats) { seekedTo = beats; });
    transport.setRecordDispatcher([&](bool recording) { recordRequests.push_back(recording); });

    transport.setPositionBeats(12.0);
    transport.setRecording(true);
    transport.setRecording(false);
    CHECK(seekedTo == 12.0);
    CHECK(recordRequests == std::vector<bool>{true, false});
}

TEST_CASE("An engine with no Edit reports transport changes to listeners",
          "[remote][transport][2784]") {
    magda::TransportApiLive transport;
    int notified = 0;
    const auto token = transport.addStateListener([&] { ++notified; });
    transport.notifyStateChanged();
    CHECK(notified == 1);
    transport.removeStateListener(token);
    transport.notifyStateChanged();
    CHECK(notified == 1);
}

TEST_CASE("Bar seeks on an engine with no Edit follow its meter and clamp at the start",
          "[remote][transport][2556]") {
    FakeEngine engine;
    engine.positionBeats = 7.5;
    engine.signatures = magda::TimeSignatureMap(3, 4);
    magda::TransportApiLive transport;
    transport.setEngineState(engine.state());
    double seekedTo = -1.0;
    transport.setSeekDispatcher([&](double beats) { seekedTo = beats; });

    transport.seekBars(2);
    CHECK(seekedTo == 13.5);
    transport.seekBars(-5);
    CHECK(seekedTo == 0.0);
}

TEST_CASE("An unwired transport is safe without an engine", "[remote][transport][2918]") {
    magda::TransportApiLive transport;
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.isRecording());
    CHECK_FALSE(transport.isLoopEnabled());
    CHECK(transport.getPositionBeats() == 0.0);
    CHECK(transport.beatsAtBarOffset(7.5, 2) == 7.5);
    transport.play();
    transport.stop();
    transport.setRecording(true);
    transport.setLoopEnabled(true);
    transport.setPositionBeats(12.0);
    transport.seekBars(2);
    CHECK(transport.getPositionBeats() == 0.0);
}

TEST_CASE("Transport dispatchers preserve state and application overrides",
          "[remote][transport][2918]") {
    FakeEngine engine;
    magda::TransportApiLive transport;
    transport.setEngineState(engine.state());
    transport.setPlayDispatcher([&] { engine.playing = true; });
    transport.setStopDispatcher([&] {
        engine.playing = false;
        engine.recording = false;
    });
    transport.setLoopDispatcher([&](bool enabled) { engine.looping = enabled; });
    transport.setRecordDispatcher([&](bool enabled) { engine.recording = enabled; });
    transport.setSeekDispatcher([&](double beats) { engine.positionBeats = beats; });

    transport.play();
    CHECK(transport.isPlaying());
    transport.setRecording(true);
    CHECK(transport.isRecording());
    transport.setLoopEnabled(true);
    CHECK(transport.isLoopEnabled());
    transport.setLoopEnabled(false);
    CHECK_FALSE(transport.isLoopEnabled());
    transport.setPositionBeats(10.0);
    CHECK(transport.getPositionBeats() == 10.0);
    transport.stop();
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(transport.isRecording());

    // MainWindow replaces the engine dispatcher with TimelineController's path.
    bool controllerCalled = false;
    transport.setPlayDispatcher([&] { controllerCalled = true; });
    transport.play();
    CHECK(controllerCalled);
    CHECK_FALSE(engine.playing);
}

TEST_CASE("Transport listeners may unsubscribe during notification", "[remote][transport][2918]") {
    magda::TransportApiLive transport;
    int firstCalls = 0;
    int secondCalls = 0;
    int firstToken = 0;
    firstToken = transport.addStateListener([&] {
        ++firstCalls;
        transport.removeStateListener(firstToken);
    });
    transport.addStateListener([&] { ++secondCalls; });
    transport.notifyStateChanged();
    transport.notifyStateChanged();
    CHECK(firstCalls == 1);
    CHECK(secondCalls == 2);
}

TEST_CASE("Native transport bar seeks retain the offset within the bar",
          "[remote][transport][2918]") {
    FakeEngine engine;
    engine.positionBeats = 10.5;
    magda::TransportApiLive transport;
    transport.setEngineState(engine.state());
    transport.setSeekDispatcher([&](double beats) { engine.positionBeats = beats; });

    transport.seekBars(-1);
    CHECK(engine.positionBeats == 6.5);
    transport.seekBars(2);
    CHECK(engine.positionBeats == 14.5);
    transport.seekBars(0);
    CHECK(engine.positionBeats == 14.5);
}

TEST_CASE("Bar seeks follow the time signature changes they cross", "[remote][transport][3858]") {
    // Bars start at 0, 4, 6 and 10.
    FakeEngine engine;
    engine.signatures = magda::TimeSignatureMap(4, 4, {{2, 2, 4}, {3, 4, 4}});
    magda::TransportApiLive transport;
    transport.setEngineState(engine.state());
    CHECK(transport.beatsAtBarOffset(1.0, 1) == 5.0);
    CHECK(transport.beatsAtBarOffset(1.0, 2) == 7.0);
    CHECK(transport.beatsAtBarOffset(11.0, -2) == 5.0);
    CHECK(transport.beatsAtBarOffset(3.5, 1) == 5.0);  // past a 2/4 bar: its last beat
}

TEST_CASE("Native transport bar seeks bound extreme requests", "[remote][transport][2918]") {
    FakeEngine engine;
    engine.positionBeats = 8.0;
    magda::TransportApiLive transport;
    transport.setEngineState(engine.state());
    transport.setSeekDispatcher([&](double beats) { engine.positionBeats = beats; });

    transport.seekBars(std::numeric_limits<long long>::max());
    CHECK(engine.positionBeats == 8.0 + magda::TransportApi::kMaxBarOffset * 4.0);
    engine.positionBeats = 8.0;
    transport.seekBars(std::numeric_limits<long long>::min());
    CHECK(engine.positionBeats == 0.0);
}

TEST_CASE("Native transport notifications use the replacement state callbacks",
          "[remote][transport][2918]") {
    FakeEngine first;
    first.playing = true;
    FakeEngine second;
    second.recording = true;
    second.positionBeats = 12.5;
    magda::TransportApiLive transport;
    transport.setEngineState(first.state());
    int notifications = 0;
    bool playing = false;
    bool recording = false;
    const auto token = transport.addStateListener([&] {
        ++notifications;
        playing = transport.isPlaying();
        recording = transport.isRecording();
    });
    CHECK(transport.addStateListener({}) == 0);
    transport.notifyStateChanged();
    CHECK(playing);
    CHECK_FALSE(recording);

    transport.setEngineState(second.state());
    transport.notifyStateChanged();
    CHECK_FALSE(playing);
    CHECK(recording);
    CHECK(transport.getPositionBeats() == 12.5);
    CHECK(notifications == 2);

    transport.removeStateListener(token);
    transport.notifyStateChanged();
    CHECK(notifications == 2);
}

TEST_CASE("The engine's reason for refusing Record reaches the transport",
          "[remote][transport][3632]") {
    magda::TransportApiLive transport;
    CHECK(transport.recordingBlocker().empty());

    auto state = FakeEngine{}.state();
    state.recordingBlocker = [] { return std::string("No track is armed for recording."); };
    transport.setEngineState(std::move(state));
    CHECK(transport.recordingBlocker() == "No track is armed for recording.");
}

TEST_CASE("The metronome reads the engine and writes through its dispatcher",
          "[remote][transport]") {
    magda::TransportApiLive transport;
    transport.setMetronomeEnabled(true);
    CHECK_FALSE(transport.isMetronomeEnabled());

    bool metronome = false;
    transport.setEngineState({.metronome = [&] { return metronome; }});
    transport.setMetronomeDispatcher([&](bool enabled) { metronome = enabled; });
    transport.setMetronomeEnabled(true);
    CHECK(transport.isMetronomeEnabled());
}
