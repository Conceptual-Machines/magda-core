// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/timeline/TimeRuler.hpp"
#include "magda/daw/ui/components/waveform/WaveformGridComponent.hpp"
#include "magda/daw/ui/panels/content/WaveformEditorContent.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"

namespace {

using namespace magda;

class WaveformEditorGridTest final : public juce::UnitTest {
  public:
    WaveformEditorGridTest() : juce::UnitTest("Audio Editor Grid", "magda") {}

    void runTest() override {
        test::runWithCleanJuceState([this] { testGridIsTheClips(); });
        test::runWithCleanJuceState([this] { testSnapIsTheClips(); });
        test::runWithCleanJuceState([this] { testBeatAxisSnapsToGridBeats(); });
    }

  private:
    void testGridIsTheClips() {
        beginTest("The audio editor's grid is its clip's, not the arrangement's (#3694)");

        TimelineController controller;
        const auto arrangement = controller.getState().display.gridQuantize;

        const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
        const auto clipId =
            ClipManager::getInstance().createAudioClipBeats(track, 0.0, 4.0, "missing.wav");

        daw::ui::WaveformEditorContent editor;
        editor.setClip(clipId);

        editor.setGridSettingsFromUI(false, 1, 8);
        const auto* clip = ClipManager::getInstance().getClip(clipId);
        expect(clip != nullptr && !clip->gridAutoGrid && clip->gridNumerator == 1 &&
                   clip->gridDenominator == 8,
               "The clip keeps the editor's division");
        expectWithinAbsoluteError(editor.getGridResolutionBeats(), 0.5, 1.0e-9,
                                  "and the editor draws an eighth-note grid");

        editor.setGridSettingsFromUI(true, 1, 8);
        clip = ClipManager::getInstance().getClip(clipId);
        expect(clip != nullptr && clip->gridAutoGrid, "AUTO is the clip's too");

        const auto after = controller.getState().display.gridQuantize;
        expect(after.autoGrid == arrangement.autoGrid && after.numerator == arrangement.numerator &&
                   after.denominator == arrangement.denominator,
               "The arrangement grid is untouched");
    }

    void testSnapIsTheClips() {
        beginTest("The audio editor's snap is its clip's (#3694)");

        TimelineController controller;
        const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
        auto& clips = ClipManager::getInstance();
        const auto first = clips.createAudioClipBeats(track, 0.0, 4.0, "missing.wav");
        const auto second = clips.createAudioClipBeats(track, 8.0, 4.0, "missing.wav");

        daw::ui::WaveformEditorContent editor;
        editor.setClip(first);
        editor.setSnapEnabledFromUI(false);
        const auto* clip = clips.getClip(first);
        expect(clip != nullptr && !clip->gridSnapEnabled, "The clip keeps the editor's snap");

        editor.setClip(second);
        expect(editor.isSnapEnabled(), "Another clip snaps as it is set to");
        editor.setClip(first);
        expect(!editor.isSnapEnabled(), "and the first comes back without snap");
    }

    void testBeatAxisSnapsToGridBeats() {
        beginTest("A beat axis snaps to grid beats from beat 1, whatever the tempo");

        TimeRuler ruler;
        ruler.setUnit(TimeRuler::Unit::Beats);
        ruler.setTempo(133.0);
        ruler.setBarOrigin(3.0);
        daw::ui::WaveformGridComponent grid;
        grid.setTimeRuler(&ruler);
        grid.setGridResolutionBeats(0.25);

        expect(grid.snapPositionToGrid(4.13) == 4.25, "a position lands on a sixteenth");
        expect(grid.snapPositionToGrid(2.9) == 3.0, "and beat 1 is a grid line");
        expect(grid.getGridSpacing() == 0.25, "one division is a sixteenth on the axis");
    }
};

WaveformEditorGridTest waveformEditorGridTest;

}  // namespace
