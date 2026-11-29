// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_basics/juce_audio_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/tracks/FileDropImport.hpp"

/**
 * @brief importClipFiles(), the import behind both the timeline and the track headers (#3477).
 *
 * The headers drop at the playhead, so the import has to place clips at the beat it is given,
 * on the track it is given or on a new one.
 */

using namespace magda;

namespace {

juce::File writeOneNoteMidiFile() {
    juce::MidiMessageSequence sequence;
    sequence.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0.0);
    sequence.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0);
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(960);
    midi.addTrack(sequence);

    const auto file = juce::File::createTempFile(".mid");
    if (auto stream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream()))
        midi.writeTo(*stream);
    return file;
}

}  // namespace

class ClipFileImportTest final : public juce::UnitTest {
  public:
    ClipFileImportTest() : juce::UnitTest("Clip File Import", "magda") {}

    void runTest() override {
        beginTest("A MIDI file dropped on a track lands on it at the given beat");
        magda::test::runWithCleanJuceState([this] {
            auto& tm = TrackManager::getInstance();
            const TrackId target = tm.createTrack("Target", TrackType::Media);
            const auto file = writeOneNoteMidiFile();

            importClipFiles({file.getFullPathName()}, target, 8.0);

            expectEquals(static_cast<int>(tm.getTracks().size()), 1);
            const auto clips = ClipManager::getInstance().getClipsOnTrack(target);
            expectEquals(static_cast<int>(clips.size()), 1);
            if (clips.size() == 1) {
                const auto* clip = ClipManager::getInstance().getClip(clips.front());
                expectWithinAbsoluteError(clip->startBeats, 8.0, 1e-9);
                expectEquals(static_cast<int>(clip->midiNotes.size()), 1);
            }
            file.deleteFile();
        });

        beginTest("With no target track, the MIDI file gets a new track at the given beat");
        magda::test::runWithCleanJuceState([this] {
            auto& tm = TrackManager::getInstance();
            const auto file = writeOneNoteMidiFile();

            importClipFiles({file.getFullPathName()}, INVALID_TRACK_ID, 4.0);

            const auto& tracks = tm.getTracks();
            expectEquals(static_cast<int>(tracks.size()), 1);
            if (tracks.size() == 1) {
                const auto clips = ClipManager::getInstance().getClipsOnTrack(tracks[0].id);
                expectEquals(static_cast<int>(clips.size()), 1);
                if (clips.size() == 1)
                    expectWithinAbsoluteError(
                        ClipManager::getInstance().getClip(clips.front())->startBeats, 4.0, 1e-9);
            }
            file.deleteFile();
        });
    }
};

static ClipFileImportTest clipFileImportTest;
