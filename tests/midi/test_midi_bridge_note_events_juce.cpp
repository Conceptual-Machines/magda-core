// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include "magda/daw/audio/MidiBridge.hpp"
#include "magda/daw/core/MidiTypes.hpp"

// Covers the note-event fan-out shared by the real-MIDI path
// (handleIncomingMidiMessage) and the synthesized QWERTY path
// (broadcastSynthesizedNote). The latter is public, so it exercises the shared
// MidiBridge::notifyNoteEventIfMonitored helper directly: note listeners must fire
// only for tracks that are both routed to the source device and monitored.
class MidiBridgeNoteEventsTest final : public juce::UnitTest {
  public:
    MidiBridgeNoteEventsTest() : juce::UnitTest("MidiBridge Note Events Tests", "magda") {}

    void runTest() override {
        testSynthesizedNoteFiresForMonitoredTrack();
        testSynthesizedNoteSilentWhenNotMonitored();
        testSynthesizedNoteSilentForUnroutedDevice();
        testAllRoutingMatchesSynthesizedNote();
        testRemovingOneListenerKeepsTheOthers();

        // The callbacks above close over stack frames that are gone.
        magda::MidiBridge::getInstance().resetTestState();
    }

  private:
    static constexpr magda::TrackId kTrackId = 778801;
    static constexpr const char* kDeviceId = "qwerty-note-events-test-device";

    struct Capture {
        int noteOnCount = 0;
        int noteOffCount = 0;
        magda::TrackId lastTrack = magda::INVALID_TRACK_ID;
        magda::MidiNoteEvent lastEvent{};
    };

    /// The one service, with the previous case's routes and callbacks cleared off it.
    static magda::MidiBridge& freshBridge() {
        auto& bridge = magda::MidiBridge::getInstance();
        bridge.resetTestState();
        return bridge;
    }

    // Adds a note listener that records what it receives.
    static void captureInto(magda::MidiBridge& bridge, Capture& capture) {
        bridge.addNoteListener(
            &capture, [&capture](magda::TrackId trackId, const magda::MidiNoteEvent& event) {
                capture.lastTrack = trackId;
                capture.lastEvent = event;
                if (event.isNoteOn)
                    ++capture.noteOnCount;
                else
                    ++capture.noteOffCount;
            });
    }

    void testSynthesizedNoteFiresForMonitoredTrack() {
        beginTest("Synthesized note reaches the note listeners for a monitored, routed track");

        auto& bridge = freshBridge();
        bridge.setTrackMidiInput(kTrackId, kDeviceId);
        bridge.startMonitoring(kTrackId);

        Capture capture;
        captureInto(bridge, capture);

        bridge.broadcastSynthesizedNote(kDeviceId, 60, 100, /*isNoteOn=*/true);
        expectEquals(capture.noteOnCount, 1, "Note-on should fire exactly once");
        expectEquals(static_cast<int>(capture.lastTrack), static_cast<int>(kTrackId),
                     "Callback should carry the routed track id");
        expectEquals(capture.lastEvent.noteNumber, 60, "Note number should be forwarded");
        expectEquals(capture.lastEvent.velocity, 100, "Velocity should be forwarded");
        expect(capture.lastEvent.isNoteOn, "Event should be flagged as note-on");

        bridge.broadcastSynthesizedNote(kDeviceId, 60, 0, /*isNoteOn=*/false);
        expectEquals(capture.noteOffCount, 1, "Note-off should fire exactly once");
        expect(!capture.lastEvent.isNoteOn, "Final event should be flagged as note-off");
    }

    void testSynthesizedNoteSilentWhenNotMonitored() {
        beginTest("Synthesized note does not fire when the track is not monitored");

        auto& bridge = freshBridge();
        bridge.setTrackMidiInput(kTrackId, kDeviceId);
        // Deliberately no startMonitoring(): routed but not monitored.

        Capture capture;
        captureInto(bridge, capture);

        bridge.broadcastSynthesizedNote(kDeviceId, 64, 100, /*isNoteOn=*/true);
        expectEquals(capture.noteOnCount, 0, "Unmonitored track must not receive note callbacks");

        // And once monitoring stops mid-session, callbacks stop too.
        bridge.startMonitoring(kTrackId);
        bridge.broadcastSynthesizedNote(kDeviceId, 64, 100, /*isNoteOn=*/true);
        expectEquals(capture.noteOnCount, 1, "Monitoring should re-enable callbacks");
        bridge.stopMonitoring(kTrackId);
        bridge.broadcastSynthesizedNote(kDeviceId, 64, 0, /*isNoteOn=*/false);
        expectEquals(capture.noteOffCount, 0, "Stopping monitoring should silence callbacks");
    }

    void testSynthesizedNoteSilentForUnroutedDevice() {
        beginTest("Synthesized note does not fire when the device is not routed to the track");

        auto& bridge = freshBridge();
        bridge.setTrackMidiInput(kTrackId, kDeviceId);
        bridge.startMonitoring(kTrackId);

        Capture capture;
        captureInto(bridge, capture);

        bridge.broadcastSynthesizedNote("some-other-device", 67, 100, /*isNoteOn=*/true);
        expectEquals(capture.noteOnCount, 0,
                     "A non-matching source device must not fire callbacks");
    }

    void testAllRoutingMatchesSynthesizedNote() {
        beginTest("\"all\" input routing matches any synthesized source device");

        auto& bridge = freshBridge();
        bridge.setTrackMidiInput(kTrackId, "all");
        bridge.startMonitoring(kTrackId);

        Capture capture;
        captureInto(bridge, capture);

        bridge.broadcastSynthesizedNote(kDeviceId, 72, 90, /*isNoteOn=*/true);
        expectEquals(capture.noteOnCount, 1, "\"all\" routing should match any source device");
        expectEquals(capture.lastEvent.noteNumber, 72,
                     "Note number should be forwarded under \"all\"");
    }

    void testRemovingOneListenerKeepsTheOthers() {
        beginTest("Removing the first of two note listeners keeps the second (#3733)");

        auto& bridge = freshBridge();
        bridge.setTrackMidiInput(kTrackId, kDeviceId);
        bridge.startMonitoring(kTrackId);

        Capture first;
        Capture second;
        captureInto(bridge, first);
        captureInto(bridge, second);
        bridge.removeNoteListener(&first);

        bridge.broadcastSynthesizedNote(kDeviceId, 64, 100, /*isNoteOn=*/true);
        expectEquals(first.noteOnCount, 0, "A removed listener hears nothing");
        expectEquals(second.noteOnCount, 1, "The other listener still hears the note");
        bridge.removeNoteListener(&second);
    }
};

static MidiBridgeNoteEventsTest midiBridgeNoteEventsTest;
