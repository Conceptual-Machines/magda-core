// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// clips.waveformImage and clips.spectrogramImage (#3750): one audio clip under a bar ruler.

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/timeline/ClipImage.hpp"
#include "magda/daw/ui/state/TimelineState.hpp"
#include "magda/daw/ui/themes/ActiveTheme.hpp"

namespace magda {

class ClipImageTests final : public juce::UnitTest {
  public:
    ClipImageTests() : juce::UnitTest("Clip image", "magda") {}

    void runTest() override {
        test::resetJuceProjectState();
        auto& tracks = TrackManager::getInstance();
        tracks.createTrack("Bass", TrackType::Media);
        const auto bass = tracks.getVisibleTracks(ViewMode::Arrange).back();
        // A file that is not there: the painter shows its placeholder and the image says so.
        const auto missing = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("magda-clip-image-test-missing.wav");
        missing.deleteFile();
        const auto clip = ClipManager::getInstance().createAudioClipBeats(
            bass, 4.0, 8.0, missing.getFullPathName());

        TimelineState state;
        state.tempo.bpm = 120.0;

        beginTest("The image has the size asked for, and says the file cannot be read");
        ClipImageRequest request{.clipId = clip, .startBeat = 4.0, .endBeat = 12.0};
        request.width = 800;
        request.height = 200;
        const auto drawn = drawClipImage(request, state);
        expectEquals(drawn.image.getWidth(), 800);
        expectEquals(drawn.image.getHeight(), 200);
        expect(drawn.unreadable);
        expect(!drawn.pending);

        beginTest("Bar lines fall where the bars start, through the clip");
        const auto ruler = ActiveTheme::getColour(ActiveTheme::BACKGROUND_ALT);
        // Bars start at beats 4 and 8, at x 0 and 400; the ruler between them is plain.
        expect(drawn.image.getPixelAt(400, 10) != ruler);
        expect(drawn.image.getPixelAt(200, 10) == ruler);
        expect(drawn.image.getPixelAt(400, 150) != drawn.image.getPixelAt(398, 150));

        beginTest("A clip that is gone draws nothing");
        request.clipId = clip + 1000;
        expect(!drawClipImage(request, state).image.isValid());

        test::resetJuceProjectState();
    }
};

static ClipImageTests clipImageTests;

}  // namespace magda
