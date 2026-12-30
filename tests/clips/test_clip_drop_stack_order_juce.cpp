// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file test_clip_drop_stack_order_juce.cpp
 * @brief A clip dragged onto another is in front of it, while dragged and once dropped (#3308).
 *
 * Replays the reported gesture on the real panel: trim a clip to a time selection, then
 * drag it onto a later clip, once as a move and once as an Alt-drag copy, whose preview is
 * checked mid-drag too.
 */

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOcclusion.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/clips/ClipComponent.hpp"
#include "magda/daw/ui/components/tracks/TrackContentPanel.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/state/TimelineEvents.hpp"

using namespace magda;

namespace {

constexpr double testTempoBPM = 120.0;
constexpr double testZoomPixelsPerBeat = 40.0;

/** @brief A synthetic mouse event on @p target, positions given in @p panel coordinates. */
juce::MouseEvent mouseEvent(juce::Component& panel, juce::Component& target,
                            juce::Point<int> panelPosition, juce::Point<int> panelDownPosition,
                            juce::ModifierKeys mods, bool dragged) {
    const auto local = target.getLocalPoint(&panel, panelPosition);
    const auto localDown = target.getLocalPoint(&panel, panelDownPosition);
    return {juce::Desktop::getInstance().getMainMouseSource(),
            local.toFloat(),
            mods,
            1.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            &target,
            &target,
            juce::Time::getCurrentTime(),
            localDown.toFloat(),
            juce::Time::getCurrentTime(),
            1,
            dragged};
}

/** @brief Press on @p target and drag it, from @p from to @p to in panel coordinates. */
void pressAndDrag(juce::Component& panel, juce::Component& target, juce::Point<int> from,
                  juce::Point<int> to, juce::ModifierKeys mods = {}) {
    const auto pressed = mods.withFlags(juce::ModifierKeys::leftButtonModifier);
    target.mouseDown(mouseEvent(panel, target, from, from, pressed, false));
    target.mouseDrag(mouseEvent(panel, target, to, from, pressed, true));
}

/** @brief Release a drag started with pressAndDrag. */
void release(juce::Component& panel, juce::Component& target, juce::Point<int> from,
             juce::Point<int> to, juce::ModifierKeys mods = {}) {
    target.mouseUp(mouseEvent(panel, target, to, from, mods, true));
}

/** @brief Press, drag and release on @p target, from @p from to @p to in panel coordinates. */
void dragGesture(juce::Component& panel, juce::Component& target, juce::Point<int> from,
                 juce::Point<int> to, juce::ModifierKeys mods = {}) {
    pressAndDrag(panel, target, from, to, mods);
    release(panel, target, from, to, mods);
}

/** @brief How many pixels inside @p area differ between two renders of the same size. */
int pixelsDifferingIn(const juce::Image& a, const juce::Image& b, juce::Rectangle<int> area) {
    int differing = 0;
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
            if (a.getPixelAt(x, y) != b.getPixelAt(x, y))
                ++differing;
    return differing;
}

bool near(double actual, double expected) {
    return std::abs(actual - expected) < 1.0e-6;
}

/**
 * @brief One lane with an 8-beat clip at 0 and a 4-beat MIDI clip at 12.
 *
 * The later clip is created second, so it starts out stacked and drawn above the earlier one.
 * The selection callback is wired the way MainView wires it.
 */
struct StackFixture {
    TimelineController controller;
    TrackContentPanel panel;
    TrackId track = INVALID_TRACK_ID;
    ClipId earlier = INVALID_CLIP_ID;
    ClipId later = INVALID_CLIP_ID;

    explicit StackFixture(bool audioEarlier = false) {
        track = TrackManager::getInstance().createTrack("Lane", TrackType::Media);

        panel.setSize(2000, 400);
        panel.setTempo(testTempoBPM);
        // The panel takes its zoom from the controller, so it is set there.
        panel.setController(&controller);
        controller.dispatch(SetZoomEvent{testZoomPixelsPerBeat});
        panel.onTimeSelectionBeatsChanged = [this](double startBeats, double endBeats,
                                                   std::set<int> trackIndices) {
            if (startBeats < 0.0 || endBeats < 0.0)
                controller.dispatch(ClearTimeSelectionEvent{});
            else
                controller.dispatch(
                    SetTimeSelectionBeatsEvent{startBeats, endBeats, std::move(trackIndices)});
        };

        // The source file never exists: nothing here reads audio, only the event's anchor.
        auto& clipManager = ClipManager::getInstance();
        earlier = audioEarlier
                      ? clipManager.createAudioClipBeats(track, 0.0, 8.0,
                                                         "/tmp/magda_slice_copy_test.wav")
                      : clipManager.createMidiClipBeats(track, 0.0, 8.0, ClipView::Arrangement);
        later = clipManager.createMidiClipBeats(track, 12.0, 4.0, ClipView::Arrangement);
    }

    /** @brief The one clip on the lane that is not in @p before. */
    ClipId newClipSince(const std::vector<ClipId>& before) const {
        ClipId added = INVALID_CLIP_ID;
        for (auto clipId : ClipManager::getInstance().getClipsOnTrack(track))
            if (std::ranges::find(before, clipId) == before.end())
                added = clipId;
        return added;
    }

    int x(double beats) const {
        return panel.beatsToPixel(beats);
    }

    /** @brief A point in the lane's upper half, where clip operations live. */
    int upperY() const {
        return panel.getTrackYPosition(0) + panel.getTrackTotalHeight(0) / 4;
    }

    /** @brief A point in the lane's lower half, where time-selection gestures live. */
    int lowerY() const {
        return panel.getTrackYPosition(0) + panel.getTrackTotalHeight(0) * 3 / 4;
    }

    /** @brief Trim the earlier clip to 0..4, with a time selection over what is left. */
    void trimEarlierClip() {
        ResizeClipCommand(earlier, BeatDuration{4.0}, false, testTempoBPM).execute();
        controller.dispatch(SetTimeSelectionBeatsEvent{0.0, 4.0, {0}});
    }

    /** @brief The clip component painted last, so on top, at @p beats. */
    ClipComponent* clipComponentDrawnAt(double beats) const {
        const juce::Point<int> point{x(beats), upperY()};
        const auto& children = panel.getChildren();
        for (const auto* it = children.end(); it != children.begin();) {
            auto* clipComp = dynamic_cast<ClipComponent*>(*--it);
            if (clipComp != nullptr && clipComp->isVisible() &&
                clipComp->getBounds().contains(point))
                return clipComp;
        }
        return nullptr;
    }

    ClipId clipDrawnAt(double beats) const {
        const auto* clipComp = clipComponentDrawnAt(beats);
        return clipComp != nullptr ? clipComp->getClipId() : INVALID_CLIP_ID;
    }

    /** @brief The panel as painted: lanes, clips and overlays. */
    juce::Image render() {
        juce::Image image(juce::Image::ARGB, panel.getWidth(), panel.getHeight(), true);
        juce::Graphics g(image);
        panel.paintEntireComponent(g, false);
        return image;
    }

    std::unordered_map<ClipId, AudibleSpan> audibleSpans() const {
        std::vector<ClipInfo> laneClips;
        for (auto clipId : ClipManager::getInstance().getClipsOnTrack(track))
            if (const auto* clip = ClipManager::getInstance().getClip(clipId))
                laneClips.push_back(*clip);
        return computeAudibleSpans(laneClips);
    }
};

class ClipDropStackOrderJuceTest final : public juce::UnitTest {
  public:
    ClipDropStackOrderJuceTest() : juce::UnitTest("Clip Drop Stack Order Tests", "magda") {}

    void runTest() override {
        testSelectionEdgesLeaveClipsWhole();
        testMovingASelectionCutsBothSides();
        testTrimmedClipMovedOntoAnotherLandsInFront();
        testTrimmedClipCopiedOntoAnotherLandsInFront();
        testOptionDragInSelectionCopiesOnlyTheSlice();
        testOptionPressInSelectionGoesToTheSelection();
        testCmdHeldFromThePressKeepsTheOverlap();
        testCmdClickStillTogglesTheSelection();
    }

    void testCmdHeldFromThePressKeepsTheOverlap() {
        beginTest("Cmd held from the press drags the clip and keeps what it lands on");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f;
            auto* later = f.clipComponentDrawnAt(14.0);
            expect(later != nullptr && later->getClipId() == f.later, "the later clip is at 14");
            if (later == nullptr)
                return;

            // 12..16 dragged 8 beats left, to 4..8, over the earlier clip's tail.
            const auto cmd = juce::ModifierKeys(juce::ModifierKeys::commandModifier);
            dragGesture(f.panel, *later, {f.x(14.0), f.upperY()}, {f.x(6.0), f.upperY()}, cmd);

            auto& clipManager = ClipManager::getInstance();
            const auto* moved = clipManager.getClip(f.later);
            const auto* earlier = clipManager.getClip(f.earlier);
            expect(moved != nullptr && earlier != nullptr, "a clip went missing");
            if (moved == nullptr || earlier == nullptr)
                return;
            expect(near(moved->placement.startBeat, 4.0),
                   "the clip should move to beat 4, got " +
                       juce::String(moved->placement.startBeat));
            expect(near(earlier->placement.lengthBeats, 8.0), "the clip under it stays whole");
            expect(moved->overlapPlaysBoth && earlier->overlapPlaysBoth, "both clips play");
            expect(clipSitsBelow(*moved, *earlier), "the clip on the right stacks below");
        });
    }

    void testCmdClickStillTogglesTheSelection() {
        beginTest("Cmd-click without a drag adds the clip to the selection");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f;
            auto& selection = SelectionManager::getInstance();
            selection.selectClip(f.earlier);
            auto* later = f.clipComponentDrawnAt(14.0);
            if (later == nullptr)
                return;

            const juce::Point<int> at{f.x(14.0), f.upperY()};
            const auto cmd = juce::ModifierKeys(juce::ModifierKeys::commandModifier);
            later->mouseDown(mouseEvent(f.panel, *later, at, at,
                                        cmd.withFlags(juce::ModifierKeys::leftButtonModifier),
                                        false));
            expect(!selection.isClipSelected(f.later), "the press alone selects nothing yet");
            later->mouseUp(mouseEvent(f.panel, *later, at, at, cmd, false));

            expect(selection.isClipSelected(f.earlier) && selection.isClipSelected(f.later),
                   "the release adds the clip to the selection");
            selection.clearSelection();
        });
    }

    // hitTest reads the live modifiers, so they are set for the check and restored after.
    void testOptionPressInSelectionGoesToTheSelection() {
        beginTest("Option inside a time selection reaches the selection from either half");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f(true);
            f.controller.dispatch(SetTimeSelectionBeatsEvent{2.0, 4.0, {0}});
            auto* clip = f.clipComponentDrawnAt(3.0);
            expect(clip != nullptr && clip->getClipId() == f.earlier, "the clip is under beat 3");
            if (clip == nullptr)
                return;

            const auto clipTakes = [&](int panelY, juce::ModifierKeys mods) {
                const auto saved = juce::ModifierKeys::currentModifiers;
                juce::ModifierKeys::currentModifiers = mods;
                const auto local =
                    clip->getLocalPoint(&f.panel, juce::Point<int>{f.x(3.0), panelY});
                const bool taken = clip->hitTest(local.x, local.y);
                juce::ModifierKeys::currentModifiers = saved;
                return taken;
            };
            const juce::ModifierKeys option(juce::ModifierKeys::altModifier);

            expect(!clipTakes(f.upperY(), option),
                   "Option in the upper half goes to the selection");
            expect(!clipTakes(f.lowerY(), option),
                   "Option in the lower half goes to the selection");
            expect(clipTakes(f.upperY(), {}),
                   "a plain press in the upper half still drags the clip");
            expect(!clipTakes(f.lowerY(), {}),
                   "a plain press in the lower half moves the selection");
        });
    }

  private:
    /** @brief The drop covers the later clip end to end, so it takes its place (#3664). */
    void expectDroppedClipInFront(StackFixture& f, ClipId dropped) {
        const auto* droppedClip = ClipManager::getInstance().getClip(dropped);
        expect(droppedClip != nullptr, "the dropped clip went missing");
        if (droppedClip == nullptr)
            return;

        expect(std::abs(droppedClip->placement.startBeat - 12.0) < 1.0e-6,
               "dropped clip should start on the later clip, at beat 12, got " +
                   juce::String(droppedClip->placement.startBeat));
        expect(ClipManager::getInstance().getClip(f.later) == nullptr,
               "the clip it covers end to end should be removed");

        const auto spans = f.audibleSpans();
        expect(spans.at(dropped).audible, "the dropped clip should be heard");
        expect(f.clipDrawnAt(14.0) == dropped, "the dropped clip should be drawn there");
    }

    void testSelectionEdgesLeaveClipsWhole() {
        beginTest("Clicking or dragging a time-selection edge changes the selection, not the clip");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f;
            struct Gesture {
                int from, to;  // pixels
                double start, end;
            };
            // Two pixels of jitter is still a click.
            for (const auto& [from, to, start, end] :
                 {Gesture{f.x(2.0), f.x(2.0), 2.0, 6.0}, Gesture{f.x(6.0), f.x(6.0) + 2, 2.0, 6.0},
                  Gesture{f.x(2.0), f.x(3.0), 3.0, 6.0}, Gesture{f.x(6.0), f.x(4.0), 2.0, 4.0},
                  Gesture{f.x(6.0), f.x(7.0), 2.0, 7.0}}) {
                f.controller.dispatch(SetTimeSelectionBeatsEvent{2.0, 6.0, {0}});
                dragGesture(f.panel, f.panel, {from, f.lowerY()}, {to, f.lowerY()});

                const auto& selection = f.controller.getState().selection;
                expectWithinAbsoluteError(selection.startBeats, start, 1.0e-6);
                expectWithinAbsoluteError(selection.endBeats, end, 1.0e-6);
                const auto* clip = ClipManager::getInstance().getClip(f.earlier);
                expectWithinAbsoluteError(clip->placement.startBeat, 0.0, 1.0e-6);
                expectWithinAbsoluteError(clip->placement.lengthBeats, 8.0, 1.0e-6);
            }
        });
    }

    void testMovingASelectionCutsBothSides() {
        beginTest("Moving a time selection cuts the clip at both of its edges");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f;
            f.controller.dispatch(SetTimeSelectionBeatsEvent{2.0, 6.0, {0}});
            dragGesture(f.panel, f.panel, {f.x(4.0), f.lowerY()}, {f.x(20.0), f.lowerY()});

            std::vector<std::pair<double, double>> spans;
            for (auto clipId : ClipManager::getInstance().getClipsOnTrack(f.track)) {
                const auto& placement = ClipManager::getInstance().getClip(clipId)->placement;
                spans.emplace_back(placement.startBeat, placement.lengthBeats);
            }
            std::ranges::sort(spans);
            const std::vector<std::pair<double, double>> expected{
                {0.0, 2.0}, {6.0, 2.0}, {12.0, 4.0}, {18.0, 4.0}};
            expectEquals(static_cast<int>(spans.size()), static_cast<int>(expected.size()));
            for (size_t i = 0; i < std::min(spans.size(), expected.size()); ++i) {
                expectWithinAbsoluteError(spans[i].first, expected[i].first, 1.0e-6);
                expectWithinAbsoluteError(spans[i].second, expected[i].second, 1.0e-6);
            }
        });
    }

    void testTrimmedClipMovedOntoAnotherLandsInFront() {
        beginTest("A trimmed clip dragged onto another is drawn and heard in front");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f;
            expect(f.clipDrawnAt(14.0) == f.later, "the later clip starts out on top");

            f.trimEarlierClip();
            const auto* trimmed = ClipManager::getInstance().getClip(f.earlier);
            expect(trimmed != nullptr && std::abs(trimmed->placement.lengthBeats - 4.0) < 1.0e-6,
                   "the earlier clip should start out trimmed to 4 beats");

            // The selection is now 0..4 over the trimmed clip; drag its interior to beat 12.
            dragGesture(f.panel, f.panel, {f.x(2.0), f.lowerY()}, {f.x(14.0), f.lowerY()});

            expectDroppedClipInFront(f, f.earlier);
        });
    }

    void testTrimmedClipCopiedOntoAnotherLandsInFront() {
        beginTest("A trimmed clip Alt-dragged onto another shows and lands the copy in front");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f;
            f.trimEarlierClip();
            // A colour of its own, so its preview cannot blend into the clip it covers.
            ClipManager::getInstance().setClipColour(f.earlier, juce::Colours::red);

            auto* source = f.clipComponentDrawnAt(2.0);
            const auto* target = f.clipComponentDrawnAt(14.0);
            expect(source != nullptr && source->getClipId() == f.earlier,
                   "the trimmed clip should be under the pointer");
            if (source == nullptr || target == nullptr)
                return;
            const auto targetArea = target->getBounds();

            const auto before = ClipManager::getInstance().getClipsOnTrack(f.track);
            const juce::Point<int> from{f.x(2.0), f.upperY()};
            const juce::Point<int> to{f.x(14.0), f.upperY()};
            const auto alt = juce::ModifierKeys(juce::ModifierKeys::altModifier);

            const auto notDragging = f.render();
            pressAndDrag(f.panel, *source, from, to, alt);
            const auto dragging = f.render();
            const int area = targetArea.getWidth() * targetArea.getHeight();
            expect(pixelsDifferingIn(notDragging, dragging, targetArea) > area / 2,
                   "while dragging, the copy should be drawn over the clip it is dragged onto");
            release(f.panel, *source, from, to, alt);

            const ClipId copy = f.newClipSince(before);
            expect(copy != INVALID_CLIP_ID, "Alt-drag should create a copy");
            if (copy == INVALID_CLIP_ID)
                return;

            expectDroppedClipInFront(f, copy);
        });
    }

    void testOptionDragInSelectionCopiesOnlyTheSlice() {
        beginTest("Option+drag inside a time selection copies only the selected slice");

        magda::test::runWithCleanJuceState([this] {
            StackFixture f(true);
            auto& clipManager = ClipManager::getInstance();
            const double sourceAnchor =
                audioEventRef(*clipManager.getClip(f.earlier)).anchorSeconds();
            f.controller.dispatch(SetTimeSelectionBeatsEvent{2.0, 4.0, {0}});

            // Grabbed inside the selection, dropped 10 beats later: the slice lands on 12..14.
            const auto before = clipManager.getClipsOnTrack(f.track);
            dragGesture(f.panel, f.panel, {f.x(3.0), f.lowerY()}, {f.x(13.0), f.lowerY()},
                        juce::ModifierKeys(juce::ModifierKeys::altModifier));

            const auto* source = clipManager.getClip(f.earlier);
            expect(source != nullptr && near(source->placement.startBeat, 0.0) &&
                       near(source->placement.lengthBeats, 8.0) &&
                       near(audioEventRef(*source).anchorSeconds(), sourceAnchor),
                   "the source clip should stay whole and unchanged");

            const ClipId copy = f.newClipSince(before);
            const auto* copied = clipManager.getClip(copy);
            const auto* later = clipManager.getClip(f.later);
            expect(copied != nullptr && later != nullptr, "Option+drag should create one copy");
            if (copied == nullptr || later == nullptr)
                return;

            expect(near(copied->placement.startBeat, 12.0) &&
                       near(copied->placement.lengthBeats, 2.0),
                   "the copy should be the 2-beat slice at beat 12, got " +
                       juce::String(copied->placement.startBeat) + " + " +
                       juce::String(copied->placement.lengthBeats));
            // 2 beats into the clip at 120 BPM: the copy reads from a second into the source.
            expect(std::abs(audioEventRef(*copied).anchorSeconds() - (sourceAnchor + 1.0)) < 1.0e-3,
                   "the copy should play the slice, not the clip's start, anchor " +
                       juce::String(audioEventRef(*copied).anchorSeconds()));

            // Only the slice trims what it lands on, so the later clip keeps 14..16 (#3664).
            expect(near(later->placement.startBeat, 14.0) &&
                       near(later->placement.lengthBeats, 2.0),
                   "the later clip should be trimmed to start after the copy, at beat 14, got " +
                       juce::String(later->placement.startBeat));
            expect(f.clipDrawnAt(13.0) == copy, "the copy should be drawn on top");
        });
    }
};

ClipDropStackOrderJuceTest clipDropStackOrderJuceTest;

}  // namespace
