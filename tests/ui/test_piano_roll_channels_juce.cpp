// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/RackChannels.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/components/pianoroll/NoteComponent.hpp"
#include "magda/daw/ui/components/pianoroll/PianoRollChannels.hpp"
#include "magda/daw/ui/components/pianoroll/PianoRollGridComponent.hpp"

/**
 * @file test_piano_roll_channels_juce.cpp
 * @brief Which notes of a multichannel rack the piano roll edits, and where new ones go (#3938).
 */

using namespace magda;

namespace {

class PianoRollChannelsTest final : public juce::UnitTest {
  public:
    PianoRollChannelsTest() : juce::UnitTest("Piano roll channels", "magda") {}

    void runTest() override {
        magda::test::resetJuceProjectState();
        auto& tracks = TrackManager::getInstance();
        const TrackId track = tracks.createTrack("Keys");
        const auto rackPath = ChainNodePath::rack(track, tracks.addRackToTrack(track, "Hands"));
        tracks.addChainToRack(rackPath, "Middle");
        tracks.addChainToRack(rackPath, "Right");

        PianoRollChannels channels;
        int changes = 0;
        int activeChanges = 0;
        channels.onChanged = [&] { ++changes; };
        channels.onActiveChanged = [&] { ++activeChanges; };
        channels.setTrack(track);

        beginTest("Without a multichannel rack every note is edited");
        expect(!channels.any());
        expect(channels.isEditable(on(2)));
        expectEquals(channels.forNewNotes(), 0);

        beginTest("The live channel is the one edited");
        expect(tracks.setRackMultichannel(rackPath, true));
        expectEquals(static_cast<int>(channels.channels().size()), 3);
        expectEquals(channels.active(), 1);
        expect(channels.isEditable(on(1)));
        expect(channels.isEditable(on(0)));
        expect(channels.shown(on(2)) == PianoRollChannels::Shown::Faded);

        tracks.setRackLiveChannel(rackPath, 2);
        expectEquals(channels.forNewNotes(), 2);
        expect(channels.isEditable(on(2)) && !channels.isEditable(on(1)));

        beginTest("Several channels are edited together");
        channels.toggle(3);
        expect(channels.isSelected(2) && channels.isSelected(3));
        expectEquals(tracks.getRackByPath(rackPath)->liveChannel, 3);
        const int before = changes;
        channels.activate(2);
        expectEquals(changes, before);
        expect(activeChanges > 0);
        expect(channels.isSelected(3));
        channels.toggle(2);
        channels.toggle(3);
        expect(channels.isSelected(3));
        channels.selectTo(1);
        expect(channels.isSelected(1) && channels.isSelected(2) && channels.isSelected(3));

        beginTest("A note whose chain is gone has no channel");
        channels.select(1);
        tracks.removeChainByPath(rackPath.withChain(tracks.getRackByPath(rackPath)->chains[1].id));
        expectEquals(channels.rowOf(on(2)), PianoRollChannels::kNoChannel);
        expectEquals(channels.playedBy(on(2)), 1);
        expect(!channels.isEditable(on(2)));
        channels.toggle(PianoRollChannels::kNoChannel);
        expect(channels.isEditable(on(2)));
        channels.select(1);

        beginTest("The grid gives note components to the edited channels only");
        auto& clips = ClipManager::getInstance();
        const ClipId clip = clips.createMidiClipBeats(track, 0.0, 8.0);
        clips.addMidiNote(clip, on(1));
        clips.addMidiNote(clip, on(3));
        PianoRollGridComponent grid;
        grid.setChannels(&channels);
        grid.setBounds(0, 0, 800, 1200);
        grid.setPixelsPerBeat(40.0);
        grid.setClipLengthBeats(8.0);
        grid.setClip(clip);
        expectEquals(shownNotes(grid), 1);
        channels.toggle(3);
        grid.refreshNotes();
        expectEquals(shownNotes(grid), 2);

        magda::test::resetJuceProjectState();
    }

  private:
    static MidiNote on(int channel) {
        MidiNote note;
        note.noteNumber = 60 + channel;
        note.lengthBeats = 1.0;
        note.rackChannel = channel;
        return note;
    }

    static int shownNotes(const PianoRollGridComponent& grid) {
        int shown = 0;
        for (auto* child : grid.getChildren())
            if (dynamic_cast<NoteComponent*>(child) != nullptr && child->isVisible())
                ++shown;
        return shown;
    }
};

const PianoRollChannelsTest pianoRollChannelsTest;

}  // namespace
