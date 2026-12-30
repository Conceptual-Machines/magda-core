// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "../TwoTempoMap.hpp"
#include "magda/daw/api/transport_api_live.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/ui/layout/LayoutConfig.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"

namespace {

class TestAudioEngineListener : public magda::AudioEngineListener {
  public:
    explicit TestAudioEngineListener(bool sampleAccuratePunch = false)
        : sampleAccuratePunch(sampleAccuratePunch) {}

    void onTransportPlay(double position) override {
        ++transportPlayCount;
        lastPlayPosition = position;
    }
    void onTransportStop(double) override {}
    void onTransportPause() override {}
    void onTransportRecord(double position) override {
        ++transportRecordCount;
        lastRecordPosition = position;
    }
    void onTransportStopRecording() override {
        ++transportStopRecordingCount;
    }
    void onEditPositionChanged(double beat) override {
        lastEditPosition = beat;
    }
    void onPunchRegionChanged(double startBeat, double endBeat, bool, bool) override {
        lastPunchStart = startBeat;
        lastPunchEnd = endBeat;
    }
    void onTempoChanged(double) override {}
    void onTimeSignatureChanged(int, int) override {}

    void onLoopRegionChanged(double startBeat, double endBeat, bool enabled) override {
        ++loopRegionChangedCount;
        lastLoopStart = startBeat;
        lastLoopEnd = endBeat;
        lastLoopEnabled = enabled;
    }

    void onLoopEnabledChanged(bool enabled) override {
        ++loopEnabledChangedCount;
        lastLoopEnabled = enabled;
    }

    bool hasSampleAccuratePunch() const override {
        return sampleAccuratePunch;
    }

    bool sampleAccuratePunch = false;
    int transportPlayCount = 0;
    int transportRecordCount = 0;
    int transportStopRecordingCount = 0;
    double lastPlayPosition = -1.0;
    double lastRecordPosition = -1.0;
    int loopRegionChangedCount = 0;
    int loopEnabledChangedCount = 0;
    double lastLoopStart = -1.0;
    double lastLoopEnd = -1.0;
    double lastEditPosition = -1.0;
    double lastPunchStart = -1.0;
    double lastPunchEnd = -1.0;
    bool lastLoopEnabled = false;
};

}  // namespace

// Every position the timeline hands the engine past the tempo change arrives as the same beat.
TEST_CASE("The engine gets loop and punch in beats across a tempo change",
          "[timeline][loop][punch][beats]") {
    magda::test::TwoTempoMap tempoMap;
    magda::TimelineController controller;
    controller.setTempoMap(&tempoMap);
    TestAudioEngineListener listener;
    controller.addAudioEngineListener(&listener);

    controller.dispatch(magda::SetLoopRegionBeatsEvent{12.0, 16.0});
    CHECK(listener.lastLoopStart == Catch::Approx(12.0));
    CHECK(listener.lastLoopEnd == Catch::Approx(16.0));

    controller.dispatch(magda::SetPunchRegionBeatsEvent{9.0, 13.0});
    CHECK(listener.lastPunchStart == Catch::Approx(9.0));
    CHECK(listener.lastPunchEnd == Catch::Approx(13.0));

    controller.dispatch(magda::SetEditPositionBeatsEvent{10.0});
    CHECK(listener.lastEditPosition == Catch::Approx(10.0));
    controller.dispatch(magda::StartPlaybackEvent{});
    CHECK(listener.lastPlayPosition == Catch::Approx(10.0));

    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{11.0});
    controller.dispatch(magda::StartRecordEvent{});
    CHECK(listener.lastRecordPosition == Catch::Approx(11.0));
}

TEST_CASE("Native punch schedules Record before the punch marker", "[timeline][punch][native]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener{true};
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetEditPositionBeatsEvent{4.0});
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});

    controller.dispatch(magda::StartRecordEvent{});

    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE(listener.lastRecordPosition == Catch::Approx(4.0));
    REQUIRE(listener.transportPlayCount == 0);
    REQUIRE(controller.getState().playhead.isPlaying);
    REQUIRE(controller.getState().playhead.isRecording);

    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{8.0});
    REQUIRE(listener.transportRecordCount == 1);
}

TEST_CASE("Legacy punch defers Record until the punch marker", "[timeline][punch][legacy]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener;
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetEditPositionBeatsEvent{4.0});
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});

    controller.dispatch(magda::StartRecordEvent{});

    REQUIRE(listener.transportPlayCount == 1);
    REQUIRE(listener.transportRecordCount == 0);
    REQUIRE(controller.isPunchArmed());

    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{8.0});
    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE(listener.lastRecordPosition == Catch::Approx(8.0));
}

TEST_CASE("Record cancels native punch scheduled before its marker",
          "[timeline][punch][native][cancel]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener{true};
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});

    controller.dispatch(magda::StartRecordEvent{});
    controller.dispatch(magda::StartRecordEvent{});

    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE(listener.transportStopRecordingCount == 1);
    REQUIRE_FALSE(controller.getState().playhead.isRecording);

    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{8.0});
    REQUIRE(listener.transportRecordCount == 1);
}

TEST_CASE("Native punch preserves the live playback cursor", "[timeline][punch][native]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener{true};
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetEditPositionBeatsEvent{2.0});
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::StartPlaybackEvent{});
    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{6.0});

    controller.dispatch(magda::StartRecordEvent{});

    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE(listener.lastRecordPosition == Catch::Approx(6.0));
    REQUIRE(listener.transportPlayCount == 1);
    REQUIRE(controller.getState().playhead.playbackPositionBeats == Catch::Approx(6.0));
}

TEST_CASE("Native punch out waits for authoritative engine state", "[timeline][punch][native]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener{true};
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::StartRecordEvent{});

    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{16.0});

    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE(listener.transportStopRecordingCount == 0);
    REQUIRE(controller.getState().playhead.isRecording);

    controller.dispatch(magda::SetPlaybackStateEvent{true, false});
    REQUIRE_FALSE(controller.getState().playhead.isRecording);
}

TEST_CASE("Legacy punch out remains position driven", "[timeline][punch][legacy]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener;
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::StartRecordEvent{});
    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{8.0});

    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{16.0});

    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE(listener.transportStopRecordingCount == 1);
    REQUIRE_FALSE(controller.getState().playhead.isRecording);
}

TEST_CASE("Rejected native punch clears its pending marker trigger",
          "[timeline][punch][native][regression]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener{true};
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::StartRecordEvent{});

    controller.dispatch(magda::SetPlaybackStateEvent{false, false});
    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{8.0});

    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE_FALSE(controller.isPunchArmed());
    REQUIRE_FALSE(controller.getState().playhead.isRecording);
}

TEST_CASE("Rejected native punch clears pending capture while playback continues",
          "[timeline][punch][native][regression]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener{true};
    controller.addAudioEngineListener(&listener);
    controller.dispatch(magda::SetPunchRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::StartRecordEvent{});

    controller.dispatch(magda::SetPlaybackStateEvent{true, false});
    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{8.0});

    REQUIRE(listener.transportRecordCount == 1);
    REQUIRE_FALSE(controller.isPunchArmed());
    REQUIRE(controller.getState().playhead.isPlaying);
    REQUIRE_FALSE(controller.getState().playhead.isRecording);
}

TEST_CASE("Enabling loop with no region seeds a 1-bar region at the playhead",
          "[timeline][loop][regression]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener;
    controller.addAudioEngineListener(&listener);

    controller.dispatch(magda::SetEditPositionBeatsEvent{25.0});
    controller.dispatch(magda::SetLoopEnabledEvent{true});

    const auto& loop = controller.getState().loop;
    REQUIRE(loop.enabled);
    REQUIRE(loop.isValid());
    // 1 bar of 4/4 = 4 beats
    REQUIRE(loop.startBeats == Catch::Approx(25.0));
    REQUIRE(loop.endBeats == Catch::Approx(29.0));

    REQUIRE(listener.loopRegionChangedCount == 1);
    REQUIRE(listener.lastLoopEnabled);

    controller.removeAudioEngineListener(&listener);
}

TEST_CASE("A loop range set without enabling survives the next toggle",
          "[timeline][loop][regression]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener;
    controller.addAudioEngineListener(&listener);

    controller.dispatch(magda::SetLoopRegionBeatsEvent{8.0, 16.0, false});
    REQUIRE_FALSE(controller.getState().loop.enabled);

    controller.dispatch(magda::SetLoopEnabledEvent{true});
    const auto& loop = controller.getState().loop;
    REQUIRE(loop.enabled);
    REQUIRE(loop.startBeats == Catch::Approx(8.0));
    REQUIRE(loop.endBeats == Catch::Approx(16.0));

    controller.removeAudioEngineListener(&listener);
}

TEST_CASE("Timeline range state treats beats as authoritative", "[timeline][beats][regression]") {
    magda::LoopRegion loop;
    loop.setFromBeats(8.0, 16.0, 120.0);
    loop.startTime = 99.0;
    loop.endTime = 99.0;

    REQUIRE(loop.isValid());
    REQUIRE(loop.getDurationBeats() == Catch::Approx(8.0));

    magda::PunchRegion punch;
    punch.setFromBeats(4.0, 12.0, 120.0);
    punch.startTime = 50.0;
    punch.endTime = 1.0;

    REQUIRE(punch.isValid());
    REQUIRE(punch.getDurationBeats() == Catch::Approx(8.0));

    magda::TimeSelection selection;
    selection.setFromBeats(2.0, 6.0, 120.0);
    selection.startTime = 10.0;
    selection.endTime = 0.0;

    REQUIRE(selection.isActive());
    REQUIRE(selection.getDurationBeats() == Catch::Approx(4.0));
}

TEST_CASE("TimelineController playhead and ranges are beat-authoritative",
          "[timeline][beats][controller]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetTempoEvent{120.0});
    controller.dispatch(magda::SetTimelineLengthBeatsEvent{128.0});
    controller.dispatch(magda::SetEditPositionBeatsEvent{8.0});
    controller.dispatch(magda::StartPlaybackEvent{});
    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{10.0});
    controller.dispatch(magda::SetLoopRegionBeatsEvent{12.0, 20.0});
    controller.dispatch(magda::SetTimeSelectionBeatsEvent{24.0, 32.0, {}});

    const auto& state = controller.getState();
    REQUIRE(state.timelineLengthBeats == Catch::Approx(128.0));
    REQUIRE(state.timelineLength == Catch::Approx(64.0));
    REQUIRE(state.playhead.editPositionBeats == Catch::Approx(8.0));
    REQUIRE(state.playhead.editPosition == Catch::Approx(4.0));
    REQUIRE(state.playhead.playbackPositionBeats == Catch::Approx(10.0));
    REQUIRE(state.playhead.playbackPosition == Catch::Approx(5.0));
    REQUIRE(state.loop.startBeats == Catch::Approx(12.0));
    REQUIRE(state.loop.endBeats == Catch::Approx(20.0));
    REQUIRE(state.selection.startBeats == Catch::Approx(24.0));
    REQUIRE(state.selection.endBeats == Catch::Approx(32.0));

    controller.dispatch(magda::SetTempoEvent{60.0});

    REQUIRE(state.timelineLengthBeats == Catch::Approx(128.0));
    REQUIRE(state.timelineLength == Catch::Approx(128.0));
    REQUIRE(state.playhead.editPositionBeats == Catch::Approx(8.0));
    REQUIRE(state.playhead.editPosition == Catch::Approx(8.0));
    REQUIRE(state.playhead.playbackPositionBeats == Catch::Approx(10.0));
    REQUIRE(state.playhead.playbackPosition == Catch::Approx(10.0));
    REQUIRE(state.loop.startBeats == Catch::Approx(12.0));
    REQUIRE(state.loop.startTime == Catch::Approx(12.0));
    REQUIRE(state.selection.endBeats == Catch::Approx(32.0));
    REQUIRE(state.selection.endTime == Catch::Approx(32.0));
}

TEST_CASE("TimelineController fractional beat ranges survive tempo changes",
          "[timeline][beats][tempo][regression]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetTempoEvent{127.5});
    controller.dispatch(magda::SetTimelineLengthBeatsEvent{512.0});
    controller.dispatch(magda::SetEditPositionBeatsEvent{33.375});
    controller.dispatch(magda::StartPlaybackEvent{});
    controller.dispatch(magda::SetPlaybackPositionBeatsEvent{41.625});
    controller.dispatch(magda::SetLoopRegionBeatsEvent{7.25, 63.75});
    controller.dispatch(magda::SetTimeSelectionBeatsEvent{91.125, 143.875, {2, 4}});

    const auto& state = controller.getState();
    REQUIRE(state.playhead.editPositionBeats == Catch::Approx(33.375));
    REQUIRE(state.playhead.playbackPositionBeats == Catch::Approx(41.625));
    REQUIRE(state.loop.startBeats == Catch::Approx(7.25));
    REQUIRE(state.loop.endBeats == Catch::Approx(63.75));
    REQUIRE(state.selection.startBeats == Catch::Approx(91.125));
    REQUIRE(state.selection.endBeats == Catch::Approx(143.875));

    controller.dispatch(magda::SetTempoEvent{73.0});

    REQUIRE(state.playhead.editPositionBeats == Catch::Approx(33.375));
    REQUIRE(state.playhead.playbackPositionBeats == Catch::Approx(41.625));
    REQUIRE(state.loop.startBeats == Catch::Approx(7.25));
    REQUIRE(state.loop.endBeats == Catch::Approx(63.75));
    REQUIRE(state.selection.startBeats == Catch::Approx(91.125));
    REQUIRE(state.selection.endBeats == Catch::Approx(143.875));
    REQUIRE(state.loop.startTime == Catch::Approx(7.25 * 60.0 / 73.0));
    REQUIRE(state.selection.endTime == Catch::Approx(143.875 * 60.0 / 73.0));
}

TEST_CASE("Anchored beat zoom keeps bar one pinned to the gutter",
          "[timeline][zoom][beats][regression]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetTimelineLengthBeatsEvent{256.0});
    controller.dispatch(magda::ViewportResizedEvent{900, 600});
    controller.dispatch(magda::SetScrollPositionEvent{0, 0});
    controller.dispatch(
        magda::SetZoomAnchoredBeatsEvent{20.0, 0.0, magda::LayoutConfig::TIMELINE_LEFT_PADDING});

    const auto& state = controller.getState();
    REQUIRE(state.zoom.scrollX == 0);
    REQUIRE(state.zoom.horizontalZoom == Catch::Approx(20.0));
}

TEST_CASE("Project restore does not borrow an invalid timeline length from the outgoing project",
          "[timeline][project][regression]") {
    auto& outgoing = magda::ProjectManager::getInstance().getMutableProjectInfo();
    const int previousLength = outgoing.timelineLengthBars;
    const juce::ScopeGuard restoreOutgoing{
        [&outgoing, previousLength] { outgoing.timelineLengthBars = previousLength; }};
    outgoing.timelineLengthBars = 777;

    magda::TimelineController controller;
    magda::ProjectInfo invalid;
    invalid.timelineLengthBars = 0;
    controller.restoreProjectState(invalid);

    const auto expectedBars = magda::kDefaultTimelineLengthBars;
    REQUIRE(controller.getState().timelineLengthBeats == Catch::Approx(expectedBars * 4.0));
}

TEST_CASE("Anchored beat zoom preserves the selected beat's screen position",
          "[timeline][zoom][beats]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetTimelineLengthBeatsEvent{512.0});
    controller.dispatch(magda::ViewportResizedEvent{1000, 600});

    constexpr double anchorBeats = 24.0;
    constexpr double pixelsPerBeat = 18.0;
    constexpr int anchorScreenX = 320;
    controller.dispatch(
        magda::SetZoomAnchoredBeatsEvent{pixelsPerBeat, anchorBeats, anchorScreenX});

    const auto& state = controller.getState();
    const int anchorContentX = static_cast<int>(anchorBeats * state.zoom.horizontalZoom) +
                               magda::LayoutConfig::TIMELINE_LEFT_PADDING;

    REQUIRE(state.zoom.horizontalZoom == Catch::Approx(pixelsPerBeat));
    REQUIRE(anchorContentX - state.zoom.scrollX == anchorScreenX);
}

namespace {

int beatScreenX(const magda::TimelineState& state, double beats) {
    return state.horizontalMapping().beatToPixel(beats, state.zoom.viewportWidth);
}

// 512 beats at 20 px/beat in a 1000 px viewport scrolled to beat ~100.
void setUpZoomStep(magda::TimelineController& controller) {
    controller.dispatch(magda::SetTimelineLengthBeatsEvent{512.0});
    controller.dispatch(magda::ViewportResizedEvent{1000, 600});
    controller.dispatch(magda::SetZoomEvent{20.0});
    controller.dispatch(magda::SetScrollPositionEvent{2000, 0});
}

}  // namespace

TEST_CASE("Zoom step keeps a visible playhead where it is on screen", "[timeline][zoom][beats]") {
    magda::TimelineController controller;
    setUpZoomStep(controller);
    controller.dispatch(magda::SetEditPositionBeatsEvent{110.0});

    const auto& state = controller.getState();
    const int before = beatScreenX(state, 110.0);
    controller.dispatch(magda::ZoomStepEvent{1.5});

    REQUIRE(state.zoom.horizontalZoom == Catch::Approx(30.0));
    REQUIRE(std::abs(beatScreenX(state, 110.0) - before) <= 1);
}

TEST_CASE("Zoom step falls back to the edit cursor when the playhead is off screen",
          "[timeline][zoom][beats]") {
    magda::TimelineController controller;
    setUpZoomStep(controller);
    controller.dispatch(magda::SetEditPositionBeatsEvent{0.0});
    controller.dispatch(magda::SetEditCursorEvent{130.0});

    const auto& state = controller.getState();
    const int before = beatScreenX(state, 130.0);
    controller.dispatch(magda::ZoomStepEvent{1.0 / 1.5});

    REQUIRE(state.zoom.horizontalZoom == Catch::Approx(20.0 / 1.5));
    REQUIRE(std::abs(beatScreenX(state, 130.0) - before) <= 1);
}

TEST_CASE("Zoom step anchors on the view centre with nothing else on screen",
          "[timeline][zoom][beats]") {
    magda::TimelineController controller;
    setUpZoomStep(controller);
    controller.dispatch(magda::SetEditPositionBeatsEvent{0.0});

    const auto& state = controller.getState();
    const double centreBeats =
        (state.zoom.scrollX + 500 - magda::LayoutConfig::TIMELINE_LEFT_PADDING) / 20.0;
    controller.dispatch(magda::ZoomStepEvent{1.5});

    REQUIRE(std::abs(beatScreenX(state, centreBeats) - 500) <= 1);
}

TEST_CASE("Zoom-to-fit beat range is independent of tempo", "[timeline][zoom][beats][tempo]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetTempoEvent{120.0});
    controller.dispatch(magda::SetTimelineLengthBeatsEvent{256.0});
    controller.dispatch(magda::ViewportResizedEvent{1280, 720});
    controller.dispatch(magda::ZoomToFitBeatsEvent{32.0, 96.0, 0.10});

    const auto& state = controller.getState();
    const double zoomBeforeTempoChange = state.zoom.horizontalZoom;
    const double scrollBeforeTempoChange = state.zoom.scrollX;

    controller.dispatch(magda::SetTempoEvent{83.0});

    REQUIRE(state.zoom.horizontalZoom == Catch::Approx(zoomBeforeTempoChange));
    REQUIRE(state.zoom.scrollX == scrollBeforeTempoChange);
    REQUIRE(state.timelineLengthBeats == Catch::Approx(256.0));
}

TEST_CASE("TimelineController arrangement sections are beat-authoritative",
          "[timeline][beats][sections]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetTempoEvent{120.0});
    controller.dispatch(magda::SetTimelineLengthBeatsEvent{64.0});
    controller.dispatch(magda::AddSectionBeatsEvent{"Verse", 8.0, 16.0, juce::Colours::green});

    const auto& state = controller.getState();
    REQUIRE(state.sections.size() == 1);
    REQUIRE(state.sections[0].startBeats == Catch::Approx(8.0));
    REQUIRE(state.sections[0].endBeats == Catch::Approx(16.0));
    REQUIRE(state.sections[0].startTime == Catch::Approx(4.0));

    controller.dispatch(magda::MoveSectionBeatsEvent{0, 12.0});
    REQUIRE(state.sections[0].startBeats == Catch::Approx(12.0));
    REQUIRE(state.sections[0].endBeats == Catch::Approx(20.0));

    controller.dispatch(magda::ResizeSectionBeatsEvent{0, 10.0, 18.0});
    REQUIRE(state.sections[0].startBeats == Catch::Approx(10.0));
    REQUIRE(state.sections[0].endBeats == Catch::Approx(18.0));
    REQUIRE(state.sections[0].startTime == Catch::Approx(5.0));

    controller.dispatch(magda::SetTempoEvent{60.0});
    REQUIRE(state.sections[0].startBeats == Catch::Approx(10.0));
    REQUIRE(state.sections[0].endBeats == Catch::Approx(18.0));
    REQUIRE(state.sections[0].startTime == Catch::Approx(10.0));
    REQUIRE(state.sections[0].endTime == Catch::Approx(18.0));
}

TEST_CASE("Enabling loop with an existing valid region keeps it in place",
          "[timeline][loop][regression]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener;

    // Pre-existing loop region, disabled.
    controller.dispatch(magda::SetLoopRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::SetLoopEnabledEvent{false});

    controller.addAudioEngineListener(&listener);

    // Move the playhead far away from the loop region.
    controller.dispatch(magda::SetEditPositionBeatsEvent{24.0});

    // Re-enable the loop. The region must NOT relocate to the playhead.
    controller.dispatch(magda::SetLoopEnabledEvent{true});

    const auto& loop = controller.getState().loop;
    REQUIRE(loop.enabled);
    REQUIRE(loop.startBeats == Catch::Approx(8.0));
    REQUIRE(loop.endBeats == Catch::Approx(16.0));

    // Toggling enabled-only should fire onLoopEnabledChanged, not onLoopRegionChanged.
    REQUIRE(listener.loopRegionChangedCount == 0);
    REQUIRE(listener.loopEnabledChangedCount == 1);
    REQUIRE(listener.lastLoopEnabled);

    controller.removeAudioEngineListener(&listener);
}

TEST_CASE("Disabling loop preserves the region for later re-enable",
          "[timeline][loop][regression]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetLoopRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::SetLoopEnabledEvent{false});

    const auto& loop = controller.getState().loop;
    REQUIRE_FALSE(loop.enabled);
    REQUIRE(loop.isValid());
    REQUIRE(loop.startBeats == Catch::Approx(8.0));
    REQUIRE(loop.endBeats == Catch::Approx(16.0));

    controller.dispatch(magda::SetLoopEnabledEvent{true});
    REQUIRE(loop.enabled);
    REQUIRE(loop.startBeats == Catch::Approx(8.0));
    REQUIRE(loop.endBeats == Catch::Approx(16.0));
}

TEST_CASE("Enabling loop is a no-op when already enabled with same region", "[timeline][loop]") {
    magda::TimelineController controller;
    TestAudioEngineListener listener;

    controller.dispatch(magda::SetLoopRegionBeatsEvent{8.0, 16.0});
    controller.addAudioEngineListener(&listener);

    controller.dispatch(magda::SetLoopEnabledEvent{true});

    REQUIRE(listener.loopRegionChangedCount == 0);
    REQUIRE(listener.loopEnabledChangedCount == 0);

    controller.removeAudioEngineListener(&listener);
}

TEST_CASE("Enabling loop is skipped when timeline is too short to host even a tiny region",
          "[timeline][loop][regression]") {
    magda::TimelineController controller;

    controller.dispatch(magda::SetTimelineLengthBeatsEvent{0.01});
    controller.dispatch(magda::SetLoopEnabledEvent{true});

    REQUIRE_FALSE(controller.getState().loop.enabled);
    REQUIRE_FALSE(controller.getState().loop.isValid());
}

TEST_CASE("TransportApiLive dispatches loop changes through controller path",
          "[timeline][loop][api][regression]") {
    magda::TransportApiLive transport;

    int dispatchCount = 0;
    bool lastEnabled = false;
    transport.setLoopDispatcher([&](bool enabled) {
        ++dispatchCount;
        lastEnabled = enabled;
    });

    transport.setLoopEnabled(true);

    REQUIRE(dispatchCount == 1);
    REQUIRE(lastEnabled);
}

TEST_CASE("SetLoopEnabledEvent ignores active time selection",
          "[timeline][loop][api][regression]") {
    // A scripted/programmatic loop toggle must not promote a UI time selection into
    // a loop region. Selection-promotion is a UI button affordance, not a controller
    // semantic. Routing TransportApi -> SetLoopEnabledEvent (instead of through
    // MainView::setLoopEnabled) is what enforces this; this test locks the controller
    // half of the contract.
    magda::TimelineController controller;

    controller.dispatch(magda::SetLoopRegionBeatsEvent{8.0, 16.0});
    controller.dispatch(magda::SetLoopEnabledEvent{false});

    // User has a time selection active in the UI somewhere unrelated to the loop.
    controller.dispatch(magda::SetTimeSelectionBeatsEvent{40.0, 48.0, {}});

    controller.dispatch(magda::SetLoopEnabledEvent{true});

    const auto& loop = controller.getState().loop;
    REQUIRE(loop.enabled);
    // Region must be the original [8, 16], NOT promoted to the selection [40, 48].
    REQUIRE(loop.startBeats == Catch::Approx(8.0));
    REQUIRE(loop.endBeats == Catch::Approx(16.0));
}
