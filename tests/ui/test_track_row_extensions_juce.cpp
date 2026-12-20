// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/tracks/TrackContentPanel.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/state/TrackRowExtensions.hpp"

/**
 * Extension accessories and lane overlays in the arrangement's content column (#3577).
 *
 * The header column is not in this target; it reads accessory heights from the same registry
 * call, so the rows stay level as long as the content column takes them.
 */

using namespace magda;

namespace {

constexpr int kAccessoryHeight = 30;

class RecordingOverlay final : public TrackLaneOverlay {
  public:
    explicit RecordingOverlay(TrackId id, std::vector<TrackId>& removedTracks)
        : track(id), removed(removedTracks) {}
    void trackRemoved() override {
        removed.push_back(track);
    }
    TrackId track;
    std::vector<TrackId>& removed;
};

class TrackRowExtensionsTest final : public juce::UnitTest {
  public:
    TrackRowExtensionsTest() : juce::UnitTest("Track Row Extensions Tests", "magda") {}

    void runTest() override {
        test::runWithCleanJuceState([this] { testNothingRegisteredKeepsTheRows(); });
        test::runWithCleanJuceState([this] { testAccessoryHeightGrowsEachRow(); });
        test::runWithCleanJuceState([this] { testOverlayCoversEachLane(); });
        test::runWithCleanJuceState([this] { testOverlayFollowsTheTrack(); });
        test::runWithCleanJuceState([this] { testOverlayFollowsTheRuler(); });
    }

  private:
    std::vector<TrackId> removed_;

    static void broadcast() {
        TrackRowExtensions::getInstance().dispatchPendingMessages();
    }

    static void registerAccessory() {
        TrackRowExtensions::getInstance().addAccessory(
            "test.accessory", {[](TrackId) { return kAccessoryHeight; },
                               [](TrackId) { return std::make_unique<TrackHeaderAccessory>(); }});
        broadcast();
    }

    void registerOverlay() {
        TrackRowExtensions::getInstance().addOverlay(
            "test.overlay", {false, [this](TrackId track) {
                                 return std::make_unique<RecordingOverlay>(track, removed_);
                             }});
        broadcast();
    }

    static void unregister() {
        TrackRowExtensions::getInstance().remove("test.accessory");
        TrackRowExtensions::getInstance().remove("test.overlay");
        broadcast();
    }

    static std::vector<RecordingOverlay*> overlaysOf(TrackContentPanel& panel) {
        std::vector<RecordingOverlay*> overlays;
        for (auto* child : panel.getChildren())
            if (auto* overlay = dynamic_cast<RecordingOverlay*>(child))
                overlays.push_back(overlay);
        return overlays;
    }

    static RecordingOverlay* overlayOn(TrackContentPanel& panel, TrackId track) {
        for (auto* overlay : overlaysOf(panel))
            if (overlay->track == track)
                return overlay;
        return nullptr;
    }

    static juce::Rectangle<int> laneOf(TrackContentPanel& panel, TrackId track) {
        const auto& rows = panel.getVisibleTrackIds();
        const int row = static_cast<int>(std::ranges::find(rows, track) - rows.begin());
        const int height = static_cast<int>(panel.getTrackHeight(row) * panel.getVerticalZoom());
        return {0, panel.getTrackYPosition(row), panel.getWidth(), height};
    }

    void testNothingRegisteredKeepsTheRows() {
        beginTest("With nothing registered the rows are as before");

        auto& tracks = TrackManager::getInstance();
        tracks.createTrack("First", TrackType::Media);
        tracks.createTrack("Second", TrackType::Media);

        TrackContentPanel panel;
        panel.setSize(2000, 400);
        expectEquals(panel.getTrackYPosition(1), panel.getTrackHeight(0));
        expectEquals(panel.getTotalTracksHeight(),
                     panel.getTrackHeight(0) + panel.getTrackHeight(1));
        expect(overlaysOf(panel).empty());
    }

    void testAccessoryHeightGrowsEachRow() {
        beginTest("An accessory grows each row by its height, and leaves when it is hidden");

        auto& tracks = TrackManager::getInstance();
        tracks.createTrack("First", TrackType::Media);
        tracks.createTrack("Second", TrackType::Media);

        TrackContentPanel panel;
        panel.setSize(2000, 400);
        const int baseTotal = panel.getTotalTracksHeight();

        registerAccessory();
        expectEquals(panel.getTrackYPosition(1), panel.getTrackHeight(0) + kAccessoryHeight);
        expectEquals(panel.getTotalTracksHeight(), baseTotal + 2 * kAccessoryHeight);
        expectEquals(panel.getTrackIndexAtY(panel.getTrackHeight(0) + 1), -1,
                     "the strip under the lane is not the lane");

        TrackRowExtensions::getInstance().setShown("test.accessory", false);
        broadcast();
        expectEquals(panel.getTotalTracksHeight(), baseTotal);

        unregister();
    }

    void testOverlayCoversEachLane() {
        beginTest("An overlay covers each lane, above its clips, and lets clicks through");

        auto& tracks = TrackManager::getInstance();
        const auto first = tracks.createTrack("First", TrackType::Media);
        const auto second = tracks.createTrack("Second", TrackType::Media);

        TrackContentPanel panel;
        panel.setSize(2000, 400);
        registerAccessory();
        registerOverlay();

        expectEquals(static_cast<int>(overlaysOf(panel).size()), 2);
        for (const auto track : {first, second}) {
            auto* overlay = overlayOn(panel, track);
            expect(overlay != nullptr);
            expect(overlay->getBounds() == laneOf(panel, track), "over the lane only");
            expect(overlay->isAlwaysOnTop(), "clips made later stay under it");
            const auto centre = overlay->getBounds().getCentre();
            expect(panel.getComponentAt(centre) != overlay, "clicks reach what is under it");
        }

        unregister();
        expect(overlaysOf(panel).empty());
    }

    void testOverlayFollowsTheTrack() {
        beginTest("An overlay follows its track through reorder, folding, height and removal");

        auto& tracks = TrackManager::getInstance();
        const auto group = tracks.createGroupTrack("Group");
        const auto child = tracks.createTrack("Child", TrackType::Media);
        tracks.addTrackToGroup(child, group);
        const auto other = tracks.createTrack("Other", TrackType::Media);

        TrackContentPanel panel;
        panel.setSize(2000, 400);
        registerOverlay();

        auto* onOther = overlayOn(panel, other);
        expect(onOther != nullptr);
        tracks.moveTrack(other, 0);
        expect(overlayOn(panel, other) == onOther, "the same component after a reorder");
        expect(onOther->getBounds() == laneOf(panel, other));

        panel.setTrackHeight(0, 140);  // As a height preset or a header drag does
        expect(onOther->getBounds() == laneOf(panel, other), "follows a height change");
        expectEquals(onOther->getHeight(), 140);

        tracks.setTrackCollapsed(group, true);
        expect(overlayOn(panel, child) == nullptr, "a folded row has none");
        tracks.setTrackCollapsed(group, false);
        expect(overlayOn(panel, child) != nullptr, "and gets one back");
        expect(overlayOn(panel, child)->getBounds() == laneOf(panel, child));

        removed_.clear();
        tracks.deleteTrack(other);
        expect(overlayOn(panel, other) == nullptr);
        expect(removed_ == std::vector<TrackId>{other}, "told the track was removed");

        unregister();
    }

    void testOverlayFollowsTheRuler() {
        beginTest("An overlay maps beats to x as the lane does, through zoom and scroll");

        TrackManager::getInstance().createTrack("First", TrackType::Media);

        TimelineController controller;
        TrackContentPanel panel;
        panel.setController(&controller);
        panel.setSize(2000, 400);
        registerOverlay();

        auto* overlay = overlaysOf(panel).front();
        const auto agrees = [&] {
            const auto beats = {0.0, 3.5, 17.0};
            return std::ranges::all_of(beats, [&](double beat) {
                return overlay->getTimeMapping().beatToBoundsX(beat) == panel.beatsToPixel(beat);
            });
        };
        expect(agrees(), "at the start");

        controller.dispatch(SetZoomEvent{55.0});
        expect(agrees(), "after a zoom");

        controller.dispatch(SetScrollPositionEvent{640, 0});
        expect(overlay->getTimeMapping().scrollX > 0.0, "the scroll reached it");
        expect(agrees(), "after a scroll");

        unregister();
        panel.setController(nullptr);
    }
};

TrackRowExtensionsTest trackRowExtensionsTest;

}  // namespace
