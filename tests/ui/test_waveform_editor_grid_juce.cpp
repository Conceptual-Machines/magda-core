// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "../TwoTempoMap.hpp"
#include "JuceTestStateGuard.hpp"
#include "magda/daw/audio/AudioThumbnailManager.hpp"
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
        test::runWithCleanJuceState([this] { testClipFlagsMoveTheClipsEdges(); });
        test::runWithCleanJuceState([this] { testFreeClipFlagsFollowTheTempoMap(); });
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

    /// Ten seconds of silence in a temporary WAV.
    static juce::File writeTenSeconds() {
        const auto file = juce::File::createTempFile(".wav");
        juce::AudioBuffer<float> silence(1, 441000);
        silence.clear();
        juce::WavAudioFormat format;
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate(44100.0)
                                 .withNumChannels(1)
                                 .withBitsPerSample(16);
        if (auto writer = format.createWriterFor(stream, options))
            writer->writeFromAudioSampleBuffer(silence, 0, silence.getNumSamples());
        return file;
    }

    static TimeRuler* rulerOf(juce::Component& editor) {
        for (auto* child : editor.getChildren())
            if (auto* ruler = dynamic_cast<TimeRuler*>(child))
                return ruler;
        return nullptr;
    }

    void testClipFlagsMoveTheClipsEdges() {
        beginTest("The audio editor's ruler flags the clip's edges, and a flag dragged moves one");

        TimelineController controller;
        magda::test::TwoTempoMap tempoMap;
        controller.setTempoMap(&tempoMap);
        ClipManager::getInstance().setTempoMap(&tempoMap);
        const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
        auto& clips = ClipManager::getInstance();
        const auto file = writeTenSeconds();
        // Across the tempo change at beat 8, in beat mode so the editor's axis is beats.
        const auto clipId = clips.createAudioClipBeats(track, 6.0, 4.0, file.getFullPathName());
        if (auto* event = clips.getClip(clipId)->primaryEvent()) {
            event->autoTempo = true;
            event->interpBpm = 120.0;
        }

        daw::ui::WaveformEditorContent editor;
        editor.setClip(clipId);
        auto* ruler = rulerOf(editor);
        expect(ruler != nullptr && ruler->areClipMarkersEnabled(), "The ruler flags the clip");
        if (ruler != nullptr && ruler->onClipEdgeDragged) {
            ruler->onClipEdgeDragged(false, 6.0, true);
            const auto* clip = clips.getClip(clipId);
            expect(clip != nullptr && std::abs(clip->placement.lengthBeats - 6.0) < 1.0e-9 &&
                       std::abs(clip->placement.startBeat - 6.0) < 1.0e-9,
                   "The end flag dragged two beats on lengthens the clip by two beats");

            ruler->onClipEdgeDragged(true, 1.0, true);
            clip = clips.getClip(clipId);
            expect(clip != nullptr && std::abs(clip->placement.lengthBeats - 5.0) < 1.0e-9 &&
                       std::abs(clip->placement.endBeat() - 12.0) < 1.0e-9,
                   "and the start flag dragged a beat on trims its start, its end staying put");
        }
        controller.setTempoMap(nullptr);
        ClipManager::getInstance().setTempoMap(nullptr);
        AudioThumbnailManager::getInstance().invalidateFile(file.getFullPathName());
        file.deleteFile();
    }

    void testFreeClipFlagsFollowTheTempoMap() {
        beginTest("A free clip's flags move its edges to where that audio plays across a tempo "
                  "change");

        TimelineController controller;
        magda::test::TwoTempoMap tempoMap;
        controller.setTempoMap(&tempoMap);
        ClipManager::getInstance().setTempoMap(&tempoMap);
        const auto track = TrackManager::getInstance().createTrack("Audio", TrackType::Media);
        auto& clips = ClipManager::getInstance();
        const auto file = writeTenSeconds();
        // Beat 6 is 3 s in; beats 6 to 10 last 3 s, the axis seconds of the file.
        const auto clipId = clips.createAudioClipBeats(track, 6.0, 4.0, file.getFullPathName());

        daw::ui::WaveformEditorContent editor;
        editor.setClip(clipId);
        auto* ruler = rulerOf(editor);
        expect(ruler != nullptr && ruler->onClipEdgeDragged != nullptr, "The ruler flags the clip");
        if (ruler != nullptr && ruler->onClipEdgeDragged) {
            // Second 4 of the file plays at 7 s, beat 11.
            ruler->onClipEdgeDragged(false, 4.0, true);
            const auto* clip = clips.getClip(clipId);
            expect(clip != nullptr && std::abs(clip->placement.endBeat() - 11.0) < 1.0e-9,
                   "The end flag at second 4 ends the clip at beat 11");

            // Second 2 plays at 5 s, beat 9, past the tempo change.
            ruler->onClipEdgeDragged(true, 2.0, true);
            clip = clips.getClip(clipId);
            expect(clip != nullptr && std::abs(clip->placement.startBeat - 9.0) < 1.0e-9 &&
                       std::abs(clip->placement.endBeat() - 11.0) < 1.0e-9,
                   "and the start flag at second 2 starts it at beat 9, its end staying put");
            const auto* event = clip != nullptr ? clip->primaryEvent() : nullptr;
            expect(event != nullptr && std::abs(event->anchorSeconds() - 2.0) < 1.0e-3,
                   "reading the file from second 2, so the audio stays where it played");
        }
        controller.setTempoMap(nullptr);
        ClipManager::getInstance().setTempoMap(nullptr);
        AudioThumbnailManager::getInstance().invalidateFile(file.getFullPathName());
        file.deleteFile();
    }
};

WaveformEditorGridTest waveformEditorGridTest;

}  // namespace
