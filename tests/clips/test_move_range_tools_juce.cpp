// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <optional>
#include <set>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/clips/ClipComponent.hpp"
#include "magda/daw/ui/components/common/EditTool.hpp"
#include "magda/daw/ui/components/tracks/TrackContentPanel.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/state/TimelineEvents.hpp"

/**
 * The Move and Range tools (#3869), through the real press/drag/release of a clip and its lane.
 */

using namespace magda;

namespace {

constexpr double kPixelsPerBeat = 40.0;

juce::MouseEvent mouseEvent(juce::Component& component, juce::Point<int> at,
                            juce::Point<int> pressedAt) {
    return {juce::Desktop::getInstance().getMainMouseSource(),
            at.toFloat(),
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
            1.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            &component,
            &component,
            juce::Time::getCurrentTime(),
            pressedAt.toFloat(),
            juce::Time::getCurrentTime(),
            1,
            false};
}

/// A 4-beat clip at beat 4 of a one-track panel.
struct Fixture {
    TimelineController controller;
    TrackContentPanel panel;
    TrackId track = INVALID_TRACK_ID;
    ClipId clipId = INVALID_CLIP_ID;
    ClipComponent* clip = nullptr;
    std::optional<double> movedTo;

    explicit Fixture(EditTool tool) {
        track = TrackManager::getInstance().createTrack("Lane", TrackType::Media);
        panel.setSize(2000, 400);
        panel.setTempo(120.0);
        panel.setController(&controller);
        controller.dispatch(SetZoomEvent{kPixelsPerBeat});
        panel.onTimeSelectionBeatsChanged = [this](double start, double end, std::set<int> tracks) {
            if (start < 0 || end < 0)
                controller.dispatch(ClearTimeSelectionEvent{});
            else
                controller.dispatch(SetTimeSelectionBeatsEvent{start, end, std::move(tracks)});
        };
        clipId =
            ClipManager::getInstance().createMidiClipBeats(track, 4.0, 4.0, ClipView::Arrangement);
        for (auto* child : panel.getChildren())
            if (auto* found = dynamic_cast<ClipComponent*>(child))
                clip = found;
        if (clip != nullptr)
            clip->onClipMoved = [this](ClipId, double beat, TrackId, bool) { movedTo = beat; };
        EditToolState::arrangement().setTool(tool);
    }

    ~Fixture() {
        EditToolState::arrangement().setTool(EditTool::Pointer);
    }

    /// A point of the lane, @p height being 0 at its top and 1 at its bottom.
    juce::Point<int> at(double beat, double height) const {
        return {panel.beatsToPixel(beat),
                panel.getTrackYPosition(0) +
                    juce::roundToInt(panel.getTrackTotalHeight(0) * height)};
    }

    /// The panel's mouse handlers are public only as a Component's.
    juce::Component& lane() {
        return panel;
    }

    void dragOnClip(juce::Point<int> from, juce::Point<int> to) {
        const auto event = [&](juce::Point<int> p) {
            const auto origin = clip->getPosition();
            return mouseEvent(*clip, p - origin, from - origin);
        };
        clip->mouseDown(event(from));
        clip->mouseDrag(event(from + (to - from) / 2));
        clip->mouseDrag(event(to));
        clip->mouseUp(event(to));
    }

    const TimeSelection& selection() const {
        return controller.getState().selection;
    }

    const ClipPlacement& placement() const {
        return ClipManager::getInstance().getClip(clipId)->placement;
    }
};

class MoveRangeToolsTest final : public juce::UnitTest {
  public:
    MoveRangeToolsTest() : juce::UnitTest("Move and Range tools", "magda") {}

    void runTest() override {
        beginTest("Move drags a clip by its lower half and selects no time");
        magda::test::runWithCleanJuceState([this] {
            Fixture f(EditTool::Move);
            f.dragOnClip(f.at(6.0, 0.75), f.at(8.0, 0.75));
            expect(f.movedTo.has_value());
            expectWithinAbsoluteError(f.movedTo.value_or(0.0), 6.0, 1e-6);
            expect(!f.selection().isActive());
        });

        for (const bool frozen : {false, true}) {
            beginTest(juce::String("Range selects time from a clip's edge, ") +
                      (frozen ? "frozen" : "and trims nothing"));
            magda::test::runWithCleanJuceState([this, frozen] {
                Fixture f(EditTool::Range);
                TrackManager::getInstance().getTrack(f.track)->frozen = frozen;
                f.dragOnClip(f.at(4.0, 0.25), f.at(7.0, 0.25));
                expectSelection(f, 4.0, 7.0);
                expect(!f.movedTo.has_value());
                expectWithinAbsoluteError(f.placement().startBeat, 4.0, 1e-9);
                expectWithinAbsoluteError(f.placement().lengthBeats, 4.0, 1e-9);
            });
        }

        beginTest("Range replaces a selection dragged from inside it");
        magda::test::runWithCleanJuceState([this] {
            Fixture f(EditTool::Range);
            f.controller.dispatch(SetTimeSelectionBeatsEvent{12.0, 20.0, {0}});
            const auto from = f.at(14.0, 0.25);
            const auto to = f.at(16.0, 0.25);
            f.lane().mouseDown(mouseEvent(f.panel, from, from));
            f.lane().mouseDrag(mouseEvent(f.panel, to, from));
            f.lane().mouseUp(mouseEvent(f.panel, to, from));
            expectSelection(f, 14.0, 16.0);
        });

        beginTest("Range double-click, a little shaky, fills the selection with a clip");
        magda::test::runWithCleanJuceState([this] {
            Fixture f(EditTool::Range);
            f.controller.dispatch(SetTimeSelectionBeatsEvent{12.0, 20.0, {0}});
            const auto from = f.at(14.0, 0.25);
            const auto shaken = from.translated(2, 0);
            f.lane().mouseDown(mouseEvent(f.panel, from, from));
            f.lane().mouseDrag(mouseEvent(f.panel, shaken, from));
            f.lane().mouseUp(mouseEvent(f.panel, shaken, from));
            f.lane().mouseDoubleClick(mouseEvent(f.panel, from, from));
            bool filled = false;
            for (const auto id : ClipManager::getInstance().getClipsOnTrack(f.track)) {
                const auto& placed = ClipManager::getInstance().getClip(id)->placement;
                filled |= placed.startBeat == 12.0 && placed.lengthBeats == 8.0;
            }
            expect(filled);
        });

        beginTest("A Range press still selects time once its held key is released");
        magda::test::runWithCleanJuceState([this] {
            Fixture f(EditTool::Range);
            const auto from = f.at(12.0, 0.25);
            const auto to = f.at(16.0, 0.25);
            f.lane().mouseDown(mouseEvent(f.panel, from, from));
            EditToolState::arrangement().setTool(EditTool::Pointer);
            f.lane().mouseDrag(mouseEvent(f.panel, to, from));
            f.lane().mouseUp(mouseEvent(f.panel, to, from));
            expectSelection(f, 12.0, 16.0);
        });

        beginTest("Alt in a narrow Range selection reaches the selection, not the clip");
        magda::test::runWithCleanJuceState([this] {
            Fixture f(EditTool::Range);
            f.controller.dispatch(SetTimeSelectionBeatsEvent{5.0, 5.25, {0}});
            const auto inside = f.at(5.125, 0.25) - f.clip->getPosition();
            const auto outside = f.at(6.0, 0.25) - f.clip->getPosition();
            expect(f.clip->hitTest(inside.x, inside.y));
            const juce::ScopedValueSetter<juce::ModifierKeys> alt(
                juce::ModifierKeys::currentModifiers,
                juce::ModifierKeys(juce::ModifierKeys::altModifier));
            expect(!f.clip->hitTest(inside.x, inside.y));
            expect(f.clip->hitTest(outside.x, outside.y));
        });
    }

  private:
    void expectSelection(const Fixture& f, double start, double end) {
        expect(f.selection().isActive());
        expectWithinAbsoluteError(f.selection().startBeats, start, 1e-6);
        expectWithinAbsoluteError(f.selection().endBeats, end, 1e-6);
    }
};

MoveRangeToolsTest moveRangeToolsTest;

}  // namespace
