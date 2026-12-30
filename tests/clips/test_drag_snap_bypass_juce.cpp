// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <tuple>
#include <vector>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/clips/ClipComponent.hpp"
#include "magda/daw/ui/components/pianoroll/NoteComponent.hpp"
#include "magda/daw/ui/components/pianoroll/NoteGridHost.hpp"
#include "magda/daw/ui/components/tracks/TrackContentPanel.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/state/TimelineEvents.hpp"

/**
 * Alt pressed after a drag starts ignores the grid (#3870), through the real press/drag/release of
 * clips and notes. Alt held at the press still copies, to the grid.
 */

using namespace magda;

namespace {

const juce::ModifierKeys kPlain;
const juce::ModifierKeys kAlt{juce::ModifierKeys::altModifier};
constexpr double kPixelsPerBeat = 40.0;
constexpr int kDrag = 70;  // 1.75 beats: near enough to beat 2 to be pulled to it

double wholeBeat(double beat) {
    return std::round(beat);
}

juce::MouseEvent mouseEvent(juce::Component& component, juce::Point<int> at,
                            juce::Point<int> pressedAt, juce::ModifierKeys mods) {
    return {juce::Desktop::getInstance().getMainMouseSource(),
            at.toFloat(),
            mods,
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

/// 4-beat clips from beat 4 on a one-track panel at 40 px/beat, snapping to whole beats.
struct ClipFixture {
    TrackContentPanel panel;
    TrackId track = INVALID_TRACK_ID;
    ClipId clipId = INVALID_CLIP_ID;
    std::unique_ptr<ClipComponent> component;
    std::optional<double> movedTo, resizedTo;

    ClipFixture() {
        track = TrackManager::getInstance().createTrack("Clips");
        panel.setSize(2000, 400);
        panel.setTempo(120.0);
        panel.setZoom(kPixelsPerBeat);
        panel.snapBeatsToGrid = wholeBeat;

        clipId = addClip(4.0);
        component = std::make_unique<ClipComponent>(clipId, &panel);
        component->snapBeatsToGrid = wholeBeat;
        component->onClipMoved = [this](ClipId, double beat, TrackId, bool) { movedTo = beat; };
        component->onClipResized = [this](ClipId, double length, bool, bool) {
            resizedTo = length;
        };
        panel.addAndMakeVisible(*component);
        component->setBounds(panel.beatsToPixel(4.0), 0, 160, 60);
    }

    ~ClipFixture() {
        panel.removeChildComponent(component.get());
    }

    ClipId addClip(double beat) {
        return ClipManager::getInstance().createAudioClipBeats(track, beat, 4.0,
                                                               "/tmp/magda_snap_bypass.wav");
    }

    // The clip moves under the pointer, so positions are the panel's.
    void drag(juce::Point<int> from, juce::ModifierKeys atPress, juce::ModifierKeys after) {
        drag(from, atPress, atPress, after);
    }

    void drag(juce::Point<int> from, juce::ModifierKeys atPress, juce::ModifierKeys firstMove,
              juce::ModifierKeys after) {
        const auto start = component->getPosition() + from;
        const auto event = [&](juce::Point<int> panelPos, juce::ModifierKeys mods) {
            const auto origin = component->getPosition();
            return mouseEvent(*component, panelPos - origin, start - origin, mods);
        };
        component->mouseDown(event(start, atPress));
        component->mouseDrag(event(start.translated(20, 0), firstMove));
        component->mouseDrag(event(start.translated(kDrag, 0), after));
        component->mouseUp(event(start.translated(kDrag, 0), after));
    }
};

/// A 4-beat clip at beat 4, all of it inside a time selection.
struct SelectionFixture {
    TimelineController controller;
    TrackContentPanel panel;
    ClipId clipId = INVALID_CLIP_ID;

    SelectionFixture() {
        const auto track = TrackManager::getInstance().createTrack("Lane", TrackType::Media);
        panel.setSize(2000, 400);
        panel.setTempo(120.0);
        panel.setController(&controller);
        controller.dispatch(SetZoomEvent{kPixelsPerBeat});
        panel.snapBeatsToGrid = wholeBeat;
        clipId =
            ClipManager::getInstance().createMidiClipBeats(track, 4.0, 4.0, ClipView::Arrangement);
        controller.dispatch(SetTimeSelectionBeatsEvent{4.0, 8.0, {0}});
        panel.onTimeSelectionBeatsChanged = [this](double start, double end, std::set<int> tracks) {
            controller.dispatch(SetTimeSelectionBeatsEvent{start, end, std::move(tracks)});
        };
    }

    const ClipPlacement& drag(double fromBeat, int pixels, juce::ModifierKeys after) {
        const juce::Point<int> from{panel.beatsToPixel(fromBeat),
                                    panel.getTrackYPosition(0) +
                                        panel.getTrackTotalHeight(0) * 3 / 4};
        const auto to = from.translated(pixels, 0);
        juce::Component& target = panel;  // the panel's own handlers are private
        target.mouseDown(mouseEvent(panel, from, from, kPlain));
        target.mouseDrag(mouseEvent(panel, from.translated(pixels / 2, 0), from, kPlain));
        target.mouseDrag(mouseEvent(panel, to, from, after));
        target.mouseUp(mouseEvent(panel, to, from, after));
        return ClipManager::getInstance().getClip(clipId)->placement;
    }
};

struct NoteHost final : NoteGridHost {
    double getPixelsPerBeat() const override {
        return kPixelsPerBeat;
    }
    int getNoteHeight() const override {
        return 10;
    }
    juce::Point<int> getGridScreenPosition() const override {
        return {};
    }
    int noteNumberByRowDelta(int startNote, int rowsUp) const override {
        return startNote + rowsUp;
    }
    void updateNotePosition(NoteComponent*, double, int, double) override {}
    void setCopyDragPreview(double, int, double, juce::Colour, bool, size_t) override {}
    void updateSelectedNotePositions(NoteComponent*, double, int) override {}
    void updateSelectedNoteLengths(NoteComponent*, double) override {}
    void updateSelectedNoteLeftResize(NoteComponent*, double) override {}
};

/// A 4-beat note at beat 4.
struct NoteFixture {
    NoteHost host;
    NoteComponent note{0, &host, INVALID_CLIP_ID};
    std::optional<double> movedTo, copiedTo, resizedTo;

    NoteFixture() {
        MidiNote data;
        data.noteNumber = 60;
        data.startBeat = 4.0;
        data.lengthBeats = 4.0;
        note.updateFromNote(data, juce::Colours::white);
        note.setBounds(160, 0, 160, 10);
        note.snapBeatToGrid = wholeBeat;
        note.onNoteMoved = [this](size_t, double beat, int) { movedTo = beat; };
        note.onNoteCopied = [this](size_t, double beat, int) { copiedTo = beat; };
        note.onNoteResized = [this](size_t, double length, bool) { resizedTo = length; };
    }

    void drag(juce::Point<int> from, juce::ModifierKeys atPress, juce::ModifierKeys after) {
        note.mouseDown(mouseEvent(note, from, from, atPress));
        note.mouseDrag(mouseEvent(note, from.translated(20, 0), from, atPress));
        note.mouseDrag(mouseEvent(note, from.translated(kDrag, 0), from, after));
        note.mouseUp(mouseEvent(note, from.translated(kDrag, 0), from, after));
    }
};

class DragSnapBypassJuceTest final : public juce::UnitTest {
  public:
    DragSnapBypassJuceTest() : juce::UnitTest("Drag snap bypass", "magda") {}

    void runTest() override {
        const juce::Point<int> clipBody{60, 10}, clipLeft{3, 45}, clipRight{157, 45};

        beginTest("A clip lands on the grid, or where it is dropped with Alt");
        clip([&](ClipFixture& f) {
            f.drag(clipBody, kPlain, kPlain);
            expectBeat(f.movedTo, 6.0);
        });
        clip([&](ClipFixture& f) {
            f.drag(clipBody, kPlain, kAlt);
            expectBeat(f.movedTo, 5.75);
            expectEquals(clipCount(f), 1, "a move, not a copy");
        });

        beginTest("Alt held at the press copies the clip, to the grid");
        clip([&](ClipFixture& f) {
            f.drag(clipBody, kAlt, kAlt);
            expect(!f.movedTo.has_value());
            expectEquals(clipCount(f), 2);
            const auto copy = SelectionManager::getInstance().getSelectedClip();
            expect(copy != f.clipId);
            if (const auto* made = ClipManager::getInstance().getClip(copy))
                expectWithinAbsoluteError(made->placement.startBeat, 6.0, 1e-6);
        });

        beginTest("Releasing Alt mid-drag keeps the clip's copy cursor");
        clip([&](ClipFixture& f) {
            const auto at = [&](int dx, juce::ModifierKeys mods) {
                return mouseEvent(*f.component, clipBody.translated(dx, 0), clipBody, mods);
            };
            f.component->mouseDown(at(0, kAlt));
            f.component->mouseDrag(at(20, kAlt));
            f.component->mouseDrag(at(kDrag, kPlain));
            expect(f.component->getMouseCursor() ==
                   juce::MouseCursor(juce::MouseCursor::CopyingCursor));
            f.component->mouseUp(at(kDrag, kPlain));
            expectEquals(clipCount(f), 2);
        });

        beginTest("Trimming either edge of a clip ignores the grid with Alt");
        for (const auto& [mods, left, right] :
             {std::tuple{kPlain, 2.0, 6.0}, std::tuple{kAlt, 2.25, 5.75}}) {
            clip([&](ClipFixture& f) {
                f.drag(clipLeft, kPlain, mods);
                expectBeat(f.resizedTo, left);
            });
            clip([&](ClipFixture& f) {
                f.drag(clipRight, kPlain, mods);
                expectBeat(f.resizedTo, right);
            });
        }

        beginTest("Several clips dragged together ignore the grid with Alt");
        for (const auto& [mods, start] : {std::pair{kPlain, 6.0}, std::pair{kAlt, 5.75}}) {
            clip([&](ClipFixture& f) {
                const auto other = f.addClip(20.0);
                SelectionManager::getInstance().selectClips({f.clipId, other});
                f.drag(clipBody, kPlain, mods);
                auto& clips = ClipManager::getInstance();
                expectWithinAbsoluteError(clips.getClip(f.clipId)->placement.startBeat, start,
                                          1e-6);
                expectWithinAbsoluteError(clips.getClip(other)->placement.startBeat, start + 16.0,
                                          1e-6);
            });
        }

        beginTest("Alt held as several clips start to move copies them, to the grid");
        clip([&](ClipFixture& f) {
            const auto other = f.addClip(20.0);
            SelectionManager::getInstance().selectClips({f.clipId, other});
            // The panel reads the live modifiers when the drag starts.
            const juce::ScopedValueSetter<juce::ModifierKeys> held(
                juce::ModifierKeys::currentModifiers, kAlt);
            f.drag(clipBody, kPlain, kAlt, kAlt);

            std::vector<double> starts;
            auto& clips = ClipManager::getInstance();
            for (const auto id : clips.getClipsOnTrack(f.track))
                starts.push_back(clips.getClip(id)->placement.startBeat);
            std::ranges::sort(starts);
            // The first copy lands over the original at beat 4, which is trimmed, not moved.
            expectEquals(static_cast<int>(starts.size()), 4);
            for (const double expected : {4.0, 6.0, 20.0, 22.0})
                expect(std::ranges::any_of(starts,
                                           [&](double s) { return std::abs(s - expected) < 1e-6; }),
                       "no clip at beat " + juce::String(expected));
        });

        beginTest("One quick movement drags several clips as far as the pointer went");
        clip([&](ClipFixture& f) {
            SelectionManager::getInstance().selectClips({f.clipId, f.addClip(20.0)});
            const auto at = f.component->getPosition() + clipBody;
            const auto local = [&](int dx) { return clipBody.translated(dx, 0); };
            f.component->mouseDown(mouseEvent(*f.component, clipBody, clipBody, kPlain));
            f.component->mouseDrag(mouseEvent(*f.component, local(kDrag), clipBody, kPlain));
            const auto origin = f.component->getPosition();
            f.component->mouseUp(
                mouseEvent(*f.component, at.translated(kDrag, 0) - origin, at - origin, kPlain));
            expectWithinAbsoluteError(
                ClipManager::getInstance().getClip(f.clipId)->placement.startBeat, 6.0, 1e-6);
        });

        beginTest("Moving or resizing a time selection ignores the grid with Alt");
        for (const auto& [mods, start, end] :
             {std::tuple{kPlain, 6.0, 6.0}, std::tuple{kAlt, 5.75, 6.25}}) {
            magda::test::runWithCleanJuceState([&] {
                SelectionFixture f;
                expectWithinAbsoluteError(f.drag(6.0, kDrag, mods).startBeat, start, 1e-6);
            });
            magda::test::runWithCleanJuceState([&] {
                SelectionFixture f;
                expectWithinAbsoluteError(f.drag(8.0, -kDrag, mods).endBeat(), 8.0, 1e-6);
                expectWithinAbsoluteError(f.controller.getState().selection.endBeats, end, 1e-6);
            });
        }

        const juce::Point<int> noteBody{60, 5}, noteLeft{2, 5}, noteRight{158, 5};

        beginTest("A note lands on the grid, or where it is dropped with Alt");
        note([&](NoteFixture& f) {
            f.drag(noteBody, kPlain, kPlain);
            expectBeat(f.movedTo, 6.0);
        });
        note([&](NoteFixture& f) {
            f.drag(noteBody, kPlain, kAlt);
            expectBeat(f.movedTo, 5.75);
            expect(!f.copiedTo.has_value(), "a move, not a copy");
        });

        beginTest("Alt held at the press copies the note, to the grid");
        note([&](NoteFixture& f) {
            f.drag(noteBody, kAlt, kAlt);
            expectBeat(f.copiedTo, 6.0);
            expect(!f.movedTo.has_value());
        });

        beginTest("A copy drag that ignores the grid still shows the copy cursor");
        for (const bool copies : {false, true}) {
            note([&](NoteFixture& f) {
                const auto at = [&](int dx, juce::ModifierKeys mods) {
                    return mouseEvent(f.note, noteBody.translated(dx, 0), noteBody, mods);
                };
                f.note.mouseDown(at(0, copies ? kAlt : kPlain));
                f.note.mouseDrag(at(20, kPlain));
                f.note.mouseDrag(at(kDrag, kAlt));
                const juce::ScopedValueSetter<juce::ModifierKeys> held(
                    juce::ModifierKeys::currentModifiers, kAlt);
                f.note.modifierKeysChanged(kAlt);
                expect((f.note.getMouseCursor() ==
                        juce::MouseCursor(juce::MouseCursor::CopyingCursor)) == copies);
                f.note.mouseUp(at(kDrag, kAlt));
                expectBeat(copies ? f.copiedTo : f.movedTo, 5.75);
            });
        }

        beginTest("Resizing either end of a note ignores the grid with Alt");
        for (const auto& [mods, left, right] :
             {std::tuple{kPlain, 2.0, 6.0}, std::tuple{kAlt, 2.25, 5.75}}) {
            note([&](NoteFixture& f) {
                f.drag(noteLeft, kPlain, mods);
                expectBeat(f.resizedTo, left);
            });
            note([&](NoteFixture& f) {
                f.drag(noteRight, kPlain, mods);
                expectBeat(f.resizedTo, right);
            });
        }
    }

  private:
    template <typename Body> static void clip(Body&& body) {
        magda::test::runWithCleanJuceState([&] {
            ClipFixture f;
            body(f);
        });
    }

    template <typename Body> static void note(Body&& body) {
        magda::test::runWithCleanJuceState([&] {
            NoteFixture f;
            body(f);
        });
    }

    static int clipCount(const ClipFixture& f) {
        return static_cast<int>(ClipManager::getInstance().getClipsOnTrack(f.track).size());
    }

    void expectBeat(const std::optional<double>& actual, double expected) {
        expect(actual.has_value(), "the drag committed nothing");
        if (actual)
            expectWithinAbsoluteError(*actual, expected, 1e-6);
    }
};

DragSnapBypassJuceTest dragSnapBypassJuceTest;

}  // namespace
