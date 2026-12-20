// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// timeline.image (#3699): the arrangement drawn from the model with the clip painters.

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/timeline/TimelineImage.hpp"
#include "magda/daw/ui/state/TimelineState.hpp"
#include "magda/daw/ui/themes/ActiveTheme.hpp"

namespace magda {

class TimelineImageTests final : public juce::UnitTest {
  public:
    TimelineImageTests() : juce::UnitTest("Timeline image", "magda") {}

    void runTest() override {
        test::resetJuceProjectState();
        auto& tracks = TrackManager::getInstance();
        auto& clips = ClipManager::getInstance();
        tracks.createTrack("Keys", TrackType::Media);
        const auto keys = tracks.getVisibleTracks(ViewMode::Arrange).back();
        const auto clip = clips.createMidiClipBeats(keys, 8.0, 8.0);
        for (int i = 0; i < 8; ++i)
            clips.addMidiNote(clip, MidiNote{60 + i, 100, static_cast<double>(i), 0.5});

        TimelineState state;
        state.tempo.bpm = 120.0;
        state.loop.startBeats = 0.0;
        state.loop.endBeats = 16.0;
        state.loop.enabled = true;
        const auto rows = static_cast<int>(tracks.getVisibleTracks(ViewMode::Arrange).size());

        beginTest("The whole song by default, one row per arrangement track");
        TimelineImageRequest request;
        request.width = 800;
        request.trackHeight = 56;
        const auto whole = drawTimelineImage(request, state);
        expectEquals(whole.image.getWidth(), 800);
        expectEquals(whole.trackRows, rows);
        expectEquals(whole.image.getHeight(), 36 + rows * 56);
        expectEquals(whole.clipCount, 1);
        expectEquals(whole.endBeat, 36.0);  // eight bars at least, plus a bar
        expect(whole.clipsWithoutWaveform.empty());

        beginTest("The clip is drawn in its lane, where its beats fall");
        const int lastRowY = 36 + (rows - 1) * 56;
        const int clipX = 190 + juce::roundToInt(12.0 / 36.0 * (800 - 190));
        const auto background = ActiveTheme::getColour(ActiveTheme::TIMELINE_BACKGROUND);
        expect(whole.image.getPixelAt(clipX, lastRowY + 28) != background);

        beginTest("A range before the clip draws none");
        request.startBeat = 0.0;
        request.endBeat = 4.0;
        expectEquals(drawTimelineImage(request, state).clipCount, 0);

        beginTest("A start past the song's end still draws forwards");
        request.startBeat = 100.0;
        request.endBeat.reset();
        const auto past = drawTimelineImage(request, state);
        expectEquals(past.startBeat, 100.0);
        expectEquals(past.endBeat, 104.0);

        beginTest("Overlapping clips are drawn in the arrangement's stack order");
        const auto older = clips.createMidiClipBeats(keys, 20.0, 4.0);
        const auto newer = clips.createMidiClipBeats(keys, 26.0, 4.0);
        // The older clip on top, so an order by id would draw the wrong one last.
        clips.getClip(newer)->placement.startBeat = 20.0;
        clips.getClip(newer)->colour = juce::Colours::red;
        clips.getClip(newer)->stackOrder = 0;
        clips.getClip(older)->colour = juce::Colours::blue;
        clips.getClip(older)->stackOrder = 1;
        request.startBeat = 16.0;
        request.endBeat = 28.0;
        const auto stacked = drawTimelineImage(request, state);
        const int overlapX = 190 + juce::roundToInt(6.0 / 12.0 * (800 - 190));
        expect(stacked.image.getPixelAt(overlapX, lastRowY + 40) ==
               deriveClipTint(juce::Colours::blue));
    }
};

static TimelineImageTests timelineImageTests;

}  // namespace magda
