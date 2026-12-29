// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <set>
#include <unordered_set>

#include "../MidiClipTestAccess.hpp"
#include "../TestAudioEngine.hpp"
#include "AudioClipTestHelpers.hpp"
#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipDisplayInfo.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOcclusion.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/ClipPropertyCommands.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TempoMap.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/engine/AudioEngine.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/ui/components/waveform/WarpedWaveformRenderer.hpp"

/**
 * Tests for ClipCommand undo/redo operations
 *
 * Covers: DuplicateClipCommand, JoinClipsCommand, DeleteClipCommand,
 *         MoveClipCommand, MoveClipToTrackCommand, ResizeClipCommand,
 *         CreateClipCommand, PasteClipCommand
 *
 * At 120 BPM: 1 second = 2 beats.
 */

using namespace magda;

// ============================================================================
// Helper: reset state before each test
// ============================================================================
static void resetState() {
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
}

static TrackId createTrack(const char* name = "Track", TrackType type = TrackType::Media) {
    return TrackManager::getInstance().createTrack(name, type);
}

static ClipId createMidi(TrackId trackId, double startBeats, double lengthBeats,
                         const std::vector<double>& noteBeatPositions = {}) {
    auto& cm = ClipManager::getInstance();
    ClipId id = cm.createMidiClipBeats(trackId, startBeats, lengthBeats, ClipView::Arrangement);
    if (!noteBeatPositions.empty()) {
        auto* clip = cm.getClip(id);
        for (double beat : noteBeatPositions) {
            MidiNote note;
            note.noteNumber = 60;
            note.startBeat = beat;
            note.lengthBeats = 1.0;
            note.velocity = 100;
            clip->midiNotes.push_back(note);
        }
    }
    return id;
}

static ClipId createAudio(TrackId trackId, double startBeats, double lengthBeats) {
    return ClipManager::getInstance().createAudioClipBeats(trackId, startBeats, lengthBeats,
                                                           "test.wav", ClipView::Arrangement);
}

static BeatPosition secondsToBeatPosition(double seconds, double bpm = 120.0) {
    return BeatPosition{seconds * bpm / 60.0};
}

static BeatDuration secondsToBeatDuration(double seconds, double bpm = 120.0) {
    return BeatDuration{seconds * bpm / 60.0};
}

class TestTempoMap final : public TempoMap {
  public:
    double beatToTime(double beat) const override {
        return 3.0 + beat * 1.5;
    }

    double timeToBeat(double seconds) const override {
        return (seconds - 3.0) / 1.5;
    }

    double bpmAt(double beat) const override {
        juce::ignoreUnused(beat);
        return 40.0;
    }
};

static ClipInfo makeBounceClip(double startBeats, double lengthBeats) {
    ClipInfo clip;
    clip.view = ClipView::Arrangement;
    clip.setMidiContent();
    clip.setPlacementBeats(startBeats, lengthBeats);
    return clip;
}

struct RecordingClipListener : ClipManagerListener {
    int clipsChangedCount = 0;
    std::vector<ClipId> propertyChangedClipIds;

    void clipsChanged() override {
        ++clipsChangedCount;
    }

    void clipPropertyChanged(ClipId clipId) override {
        propertyChangedClipIds.push_back(clipId);
    }

    bool sawPropertyChangeFor(ClipId clipId) const {
        return std::find(propertyChangedClipIds.begin(), propertyChangedClipIds.end(), clipId) !=
               propertyChangedClipIds.end();
    }
};

// ============================================================================
// DuplicateClipCommand
// ============================================================================

TEST_CASE("DuplicateClipCommand - basic duplicate", "[clip][command][duplicate]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createMidi(track, 0.0, 4.0, {0.0, 1.0, 2.0});

    SECTION("Duplicate places copy after source") {
        DuplicateClipCommand cmd(original);
        REQUIRE(cmd.canExecute());
        cmd.execute();

        ClipId dupId = cmd.getDuplicatedClipId();
        REQUIRE(dupId != INVALID_CLIP_ID);

        auto& cm = ClipManager::getInstance();
        auto* orig = cm.getClip(original);
        auto* dup = cm.getClip(dupId);

        REQUIRE(orig != nullptr);
        REQUIRE(dup != nullptr);

        // Duplicate starts after original
        REQUIRE(dup->placement.startBeat == Catch::Approx(orig->placement.endBeat()));
        REQUIRE(dup->placement.lengthBeats == Catch::Approx(orig->placement.lengthBeats));
        REQUIRE(dup->trackId == orig->trackId);
        REQUIRE(dup->getType() == orig->getType());

        // MIDI notes copied
        REQUIRE(dup->midiNotes.size() == orig->midiNotes.size());
        for (size_t i = 0; i < orig->midiNotes.size(); ++i) {
            REQUIRE(dup->midiNotes[i].startBeat == Catch::Approx(orig->midiNotes[i].startBeat));
        }
    }

    SECTION("Duplicate at specific position and track") {
        TrackId track2 = createTrack("Track 2");
        DuplicateClipCommand cmd(original, secondsToBeatPosition(5.0), track2);
        cmd.execute();

        auto* dup = ClipManager::getInstance().getClip(cmd.getDuplicatedClipId());
        REQUIRE(dup != nullptr);
        REQUIRE(dup->placement.startBeat == Catch::Approx(10.0));
        REQUIRE(dup->trackId == track2);
    }

    SECTION("Cannot duplicate invalid clip") {
        DuplicateClipCommand cmd(9999);
        REQUIRE_FALSE(cmd.canExecute());
    }
}

TEST_CASE("DuplicateClipCommand - undo/redo", "[clip][command][duplicate][undo]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createMidi(track, 0.0, 4.0, {0.0, 2.0});

    DuplicateClipCommand cmd(original);
    cmd.execute();
    ClipId dupId = cmd.getDuplicatedClipId();
    REQUIRE(ClipManager::getInstance().getClip(dupId) != nullptr);

    // Undo removes duplicate
    cmd.undo();
    REQUIRE(ClipManager::getInstance().getClip(dupId) == nullptr);

    // Original untouched
    auto* orig = ClipManager::getInstance().getClip(original);
    REQUIRE(orig != nullptr);
    REQUIRE(orig->placement.lengthBeats == Catch::Approx(4.0));
    REQUIRE(orig->midiNotes.size() == 2);

    // Redo recreates it
    cmd.execute();
    // Note: redo may create a new clip ID
    // Just verify original still exists and a duplicate was created
    REQUIRE(ClipManager::getInstance().getClip(original) != nullptr);
}

TEST_CASE("DuplicateClipCommand - session undo removes duplicate only",
          "[clip][command][duplicate][session][undo]") {
    resetState();
    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack();
    ClipId original = cm.createMidiClipBeats(track, 0.0, 8.0, ClipView::Session);
    cm.setClipSceneIndex(original, 0);

    auto cmd = DuplicateClipCommand::forSessionSlot(original, INVALID_TRACK_ID, 2);
    cmd->execute();

    ClipId duplicateId = cmd->getDuplicatedClipId();
    REQUIRE(duplicateId != INVALID_CLIP_ID);
    REQUIRE(cm.getClipInSlot(track, 0) == original);
    REQUIRE(cm.getClipInSlot(track, 2) == duplicateId);

    cmd->undo();

    REQUIRE(cm.getClip(duplicateId) == nullptr);
    REQUIRE(cm.getClipInSlot(track, 0) == original);
    REQUIRE(cm.getClipInSlot(track, 2) == INVALID_CLIP_ID);

    cmd->execute();
    ClipId redoDuplicateId = cmd->getDuplicatedClipId();
    REQUIRE(redoDuplicateId != INVALID_CLIP_ID);
    REQUIRE(cm.getClipInSlot(track, 0) == original);
    REQUIRE(cm.getClipInSlot(track, 2) == redoDuplicateId);
}

TEST_CASE("DuplicateClipCommand - audio clip", "[clip][command][duplicate]") {
    resetState();
    TrackId track = createTrack("Audio Track", TrackType::Media);
    ClipId original = createAudio(track, 2.0, 6.0);

    DuplicateClipCommand cmd(original);
    cmd.execute();

    auto* dup = ClipManager::getInstance().getClip(cmd.getDuplicatedClipId());
    REQUIRE(dup != nullptr);
    REQUIRE(dup->isAudio());
    REQUIRE(dup->placement.startBeat == Catch::Approx(8.0));  // 2 + 6
    REQUIRE(dup->placement.lengthBeats == Catch::Approx(6.0));
}

// Regression: ClipManager::duplicateClip used to leave an audio duplicate's
// startBeats equal to the original's, stacking it on top of the original.
TEST_CASE("DuplicateClipCommand - audio duplicate is placed after the original in beats",
          "[clip][command][duplicate][bpm-snap-regression]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(90.0);
    REQUIRE(proj.getCurrentProjectInfo().tempo == Catch::Approx(90.0));

    TrackId track = createTrack("Audio Track", TrackType::Media);
    ClipId original = createAudio(track, 3.0, 6.0);

    auto* origBeforeDup = ClipManager::getInstance().getClip(original);
    REQUIRE(origBeforeDup != nullptr);
    // Sanity: createAudio under bpm=90 should give startBeats = 2 * 90/60 = 3.0.
    REQUIRE(origBeforeDup->startBeats == Catch::Approx(3.0));

    DuplicateClipCommand cmd(original);
    cmd.execute();

    auto* dup = ClipManager::getInstance().getClip(cmd.getDuplicatedClipId());
    REQUIRE(dup != nullptr);
    // Original at 2.0s @ 90 BPM = beat 3, length 4.0s = 6 beats.
    REQUIRE(dup->startBeats == Catch::Approx(9.0));
    // Pre-fix dup->startBeats was the original's (3.0).
    auto* origAfter = ClipManager::getInstance().getClip(original);
    REQUIRE(origAfter != nullptr);
    REQUIRE(dup->startBeats != Catch::Approx(origAfter->startBeats));

    proj.setTempo(originalTempo);
}

TEST_CASE("Arrangement multi-clip duplicate preserves selection spacing",
          "[clip][command][duplicate][multi]") {
    resetState();
    TrackId track = createTrack();
    ClipId left = createMidi(track, 0.0, 2.0);
    ClipId right = createMidi(track, 2.0, 2.0);

    auto commands = createArrangementBlockDuplicateCommands({left, right}, 120.0);
    REQUIRE(commands.size() == 2);

    std::vector<ClipId> duplicates;
    for (auto& command : commands) {
        auto* commandPtr = command.get();
        command->execute();
        duplicates.push_back(commandPtr->getDuplicatedClipId());
    }

    REQUIRE(duplicates.size() == 2);
    auto* dupLeft = ClipManager::getInstance().getClip(duplicates[0]);
    auto* dupRight = ClipManager::getInstance().getClip(duplicates[1]);
    REQUIRE(dupLeft != nullptr);
    REQUIRE(dupRight != nullptr);

    REQUIRE(dupLeft->placement.startBeat == Catch::Approx(4.0));
    REQUIRE(dupRight->placement.startBeat == Catch::Approx(6.0));
    REQUIRE(dupLeft->trackId == track);
    REQUIRE(dupRight->trackId == track);
}

// Regression: time-range duplicate (Cmd+D over an active time selection)
// must preserve the relative spacing of clips inside the range, regardless
// of project tempo: the gap between the A and B copies equals the gap
// between A and B in the source range.
TEST_CASE("copyBeatRangeToClipboard + paste - preserves internal clip spacing",
          "[clip][duplicate][time-selection][bpm-snap-regression]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(90.0);

    TrackId track = createTrack("Audio Track", TrackType::Media);
    // Selection [3, 9] beats (2s..6s at 90 BPM).
    // Two audio clips inside the range, 0.75 beats of internal gap.
    ClipId a = createAudio(track, 3.0, 2.25);  // ends at beat 5.25
    ClipId b = createAudio(track, 6.0, 2.25);  // starts 0.75 beats after A's end

    auto& cm = ClipManager::getInstance();
    cm.copyBeatRangeToClipboard(3.0, 9.0, {track}, /*tempoBPM=*/90.0);

    PasteClipCommand paste(secondsToBeatPosition(6.0, 90.0));
    paste.execute();

    auto pastedIds = paste.getPastedClipIds();
    REQUIRE(pastedIds.size() == 2);

    // Sort pasted by start to align with originals.
    std::sort(pastedIds.begin(), pastedIds.end(), [&](ClipId x, ClipId y) {
        return cm.getClip(x)->placement.startBeat < cm.getClip(y)->placement.startBeat;
    });
    auto* pa = cm.getClip(pastedIds[0]);
    auto* pb = cm.getClip(pastedIds[1]);
    REQUIRE(pa != nullptr);
    REQUIRE(pb != nullptr);

    // A copy at 6.0s = beat 9, B copy at 8.0s = beat 12. Gap preserved.
    REQUIRE(pa->placement.startBeat == Catch::Approx(9.0));
    REQUIRE(pb->placement.startBeat == Catch::Approx(12.0));
    REQUIRE((pb->placement.startBeat - pa->placement.startBeat) ==
            Catch::Approx(cm.getClip(b)->placement.startBeat - cm.getClip(a)->placement.startBeat));

    proj.setTempo(originalTempo);
    juce::ignoreUnused(a, b);
}

TEST_CASE("copyBeatRangeToClipboard + paste - trimmed audio keeps beat placement in sync",
          "[clip][duplicate][time-selection][ui-placement]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(90.0);

    TrackId track = createTrack("Audio Track", TrackType::Media);
    ClipId sourceId = createAudio(track, 1.5, 12.0);

    auto& cm = ClipManager::getInstance();
    auto* source = cm.getClip(sourceId);
    REQUIRE(source != nullptr);
    REQUIRE(source->startBeats == Catch::Approx(1.5));
    REQUIRE(source->lengthBeats == Catch::Approx(12.0));

    // Selection cuts a 6-beat slice out of the middle. The clipboard entry must
    // carry that 6-beat placement, not the original 12-beat width.
    cm.copyBeatRangeToClipboard(3.0, 9.0, {track}, /*tempoBPM=*/90.0);

    PasteClipCommand paste(secondsToBeatPosition(6.0, 90.0));
    paste.execute();

    auto pastedIds = paste.getPastedClipIds();
    REQUIRE(pastedIds.size() == 1);

    auto* pasted = cm.getClip(pastedIds.front());
    REQUIRE(pasted != nullptr);
    REQUIRE(pasted->startBeats == Catch::Approx(9.0));
    REQUIRE(pasted->lengthBeats == Catch::Approx(6.0));
    REQUIRE(pasted->placement.startBeat == Catch::Approx(9.0));
    REQUIRE(pasted->placement.lengthBeats == Catch::Approx(6.0));

    proj.setTempo(originalTempo);
}

TEST_CASE("copyBeatRangeToClipboard + paste - trims a beat-mode clip from its beat placement",
          "[clip][duplicate][time-selection][ui-placement]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    TrackId track = createTrack("Audio Track", TrackType::Media);
    ClipId sourceId = createAudio(track, 2.0, 4.0);

    auto& cm = ClipManager::getInstance();
    auto* source = cm.getClip(sourceId);
    REQUIRE(source != nullptr);
    primaryEventOf(source)->autoTempo = true;
    source->loopEnabled = true;
    primaryEventOf(source)->interpBpm = 172.0;
    primaryEventOf(source)->interpTotalBeats = 16.0;
    magda::SourcePool::getInstance().seedFactsForTesting(primaryEventOf(source)->sourceFilePath(),
                                                         16.0 * 60.0 / 172.0,
                                                         magda::test::kTestSourceSampleRate);
    magda::SourcePool::getInstance().resolveFacts(primaryEventOf(source)->sourceId);
    primaryEventOf(source)->setLoopStartBeats(0.0);
    primaryEventOf(source)->setLoopLengthBeats(16.0);
    primaryEventOf(source)->setAnchorBeats(0.0);
    source->setPlacementBeats(2.0, 4.0);  // 1s..3s at 120 BPM

    cm.copyBeatRangeToClipboard(3.0, 4.0, {track}, /*tempoBPM=*/120.0);

    PasteClipCommand paste(secondsToBeatPosition(3.0, 120.0));
    paste.execute();

    auto pastedIds = paste.getPastedClipIds();
    REQUIRE(pastedIds.size() == 1);

    auto* pasted = cm.getClip(pastedIds.front());
    REQUIRE(pasted != nullptr);
    REQUIRE(pasted->placement.startBeat == Catch::Approx(6.0));
    REQUIRE(pasted->placement.lengthBeats == Catch::Approx(1.0));
    REQUIRE(primaryEventOf(pasted)->anchorBeats() == Catch::Approx(1.0));

    proj.setTempo(originalTempo);
}

TEST_CASE("copyBeatRangeToClipboard + paste - exact beat slice keeps waveform identity",
          "[clip][duplicate][time-selection][ui-placement][waveform]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    TrackId track = createTrack("Audio Track", TrackType::Media);
    ClipId sourceId = createAudio(track, 1.0, 1.0);

    auto& cm = ClipManager::getInstance();
    auto* source = cm.getClip(sourceId);
    REQUIRE(source != nullptr);
    primaryEventOf(source)->autoTempo = true;
    source->loopEnabled = true;
    primaryEventOf(source)->interpBpm = 172.0;
    primaryEventOf(source)->interpTotalBeats = 16.0;
    magda::SourcePool::getInstance().seedFactsForTesting(primaryEventOf(source)->sourceFilePath(),
                                                         16.0 * 60.0 / 172.0,
                                                         magda::test::kTestSourceSampleRate);
    magda::SourcePool::getInstance().resolveFacts(primaryEventOf(source)->sourceId);
    primaryEventOf(source)->setLoopStartBeats(0.0);
    primaryEventOf(source)->setLoopLengthBeats(16.0);
    primaryEventOf(source)->setAnchorBeats(3.0);
    primaryEventOf(source)->setAnchorSeconds(primaryEventOf(source)->anchorBeats() * 60.0 /
                                             primaryEventOf(source)->interpBpm);
    primaryEventOf(source)->setLoopStartSeconds(0.0);
    primaryEventOf(source)->setLoopLengthSeconds(primaryEventOf(source)->sourceDurationSeconds());
    source->setPlacementBeats(1.0, 1.0);

    cm.copyBeatRangeToClipboard(source->placement.startBeat, source->placement.endBeat(), {track},
                                /*tempoBPM=*/120.0);

    PasteClipCommand paste(secondsToBeatPosition(2.0, 120.0));
    paste.execute();

    auto pastedIds = paste.getPastedClipIds();
    REQUIRE(pastedIds.size() == 1);

    auto* pasted = cm.getClip(pastedIds.front());
    REQUIRE(pasted != nullptr);

    // A copied slice should present the same waveform source identity as A.
    REQUIRE(primaryEventOf(pasted)->sourceFilePath() == primaryEventOf(source)->sourceFilePath());
    REQUIRE(primaryEventOf(pasted)->autoTempo == primaryEventOf(source)->autoTempo);
    REQUIRE(pasted->loopEnabled == source->loopEnabled);
    REQUIRE(primaryEventOf(pasted)->anchorBeats() ==
            Catch::Approx(primaryEventOf(source)->anchorBeats()));
    REQUIRE(primaryEventOf(pasted)->anchorSeconds() ==
            Catch::Approx(primaryEventOf(source)->anchorSeconds()));
    REQUIRE(primaryEventOf(pasted)->loopStartBeats() ==
            Catch::Approx(primaryEventOf(source)->loopStartBeats()));
    REQUIRE(primaryEventOf(pasted)->loopLengthBeats() ==
            Catch::Approx(primaryEventOf(source)->loopLengthBeats()));
    REQUIRE(primaryEventOf(pasted)->loopStartSeconds() ==
            Catch::Approx(primaryEventOf(source)->loopStartSeconds()));
    REQUIRE(primaryEventOf(pasted)->loopLengthSeconds() ==
            Catch::Approx(primaryEventOf(source)->loopLengthSeconds()));
    REQUIRE(primaryEventOf(pasted)->interpBpm == Catch::Approx(primaryEventOf(source)->interpBpm));
    REQUIRE(primaryEventOf(pasted)->interpTotalBeats ==
            Catch::Approx(primaryEventOf(source)->interpTotalBeats));
    REQUIRE(pasted->placement.lengthBeats == Catch::Approx(source->placement.lengthBeats));

    REQUIRE(pasted->placement.startBeat != Catch::Approx(source->placement.startBeat));
    REQUIRE(pasted->placement.startBeat == Catch::Approx(4.0));

    proj.setTempo(originalTempo);
}

// ============================================================================
// JoinClipsCommand
// ============================================================================

TEST_CASE("JoinClipsCommand - basic MIDI join", "[clip][command][join]") {
    resetState();
    TrackId track = createTrack();

    SECTION("Join two adjacent MIDI clips") {
        ClipId left = createMidi(track, 0.0, 4.0, {0.0, 2.0});
        ClipId right = createMidi(track, 4.0, 4.0, {0.0, 1.0});

        JoinClipsCommand cmd(left, right);
        REQUIRE(cmd.canExecute());
        cmd.execute();

        auto& cm = ClipManager::getInstance();
        auto* joined = cm.getClip(left);
        REQUIRE(joined != nullptr);
        REQUIRE(joined->placement.startBeat == Catch::Approx(0.0));
        REQUIRE(joined->placement.lengthBeats == Catch::Approx(8.0));

        // Right clip deleted
        REQUIRE(cm.getClip(right) == nullptr);

        // Notes merged: left had [0, 2], right had [0, 1] shifted by 4 beats -> [4, 5]
        REQUIRE(joined->midiNotes.size() == 4);
        REQUIRE(joined->midiNotes[0].startBeat == Catch::Approx(0.0));
        REQUIRE(joined->midiNotes[1].startBeat == Catch::Approx(2.0));
        REQUIRE(joined->midiNotes[2].startBeat == Catch::Approx(4.0));
        REQUIRE(joined->midiNotes[3].startBeat == Catch::Approx(5.0));
    }

    SECTION("Join looped MIDI clips flattens the joined result") {
        ClipId left = createMidi(track, 0.0, 4.0, {0.0});
        ClipId right = createMidi(track, 4.0, 4.0, {0.0});

        auto& cm = ClipManager::getInstance();
        auto* leftClip = cm.getClip(left);
        REQUIRE(leftClip != nullptr);
        leftClip->loopEnabled = true;
        magda::test::setMidiLoopLength(*leftClip, leftClip->placement.lengthBeats);

        JoinClipsCommand cmd(left, right);
        REQUIRE(cmd.canExecute());
        cmd.execute();

        auto* joined = cm.getClip(left);
        REQUIRE(joined != nullptr);
        REQUIRE(joined->lengthBeats == Catch::Approx(8.0));
        REQUIRE_FALSE(joined->loopEnabled);
        REQUIRE(joined->midiFold().loopLengthBeats == Catch::Approx(0.0));
        REQUIRE(joined->midiFold().anchorBeats == Catch::Approx(0.0));
        REQUIRE(joined->midiNotes.size() == 2);
        REQUIRE(joined->midiNotes[0].startBeat == Catch::Approx(0.0));
        REQUIRE(joined->midiNotes[1].startBeat == Catch::Approx(4.0));
    }

    SECTION("Join notifies that the left MIDI clip changed") {
        ClipId left = createMidi(track, 0.0, 4.0, {0.0});
        ClipId right = createMidi(track, 4.0, 4.0, {0.0});

        RecordingClipListener listener;
        ClipManager::getInstance().addListener(&listener);

        JoinClipsCommand cmd(left, right);
        REQUIRE(cmd.canExecute());
        cmd.execute();

        ClipManager::getInstance().removeListener(&listener);

        REQUIRE(listener.clipsChangedCount > 0);
        REQUIRE(listener.sawPropertyChangeFor(left));
    }

    SECTION("Join three clips sequentially") {
        ClipId c1 = createMidi(track, 0.0, 4.0, {0.0});
        ClipId c2 = createMidi(track, 4.0, 4.0, {0.0});
        ClipId c3 = createMidi(track, 8.0, 4.0, {0.0});

        // Join c1+c2
        JoinClipsCommand cmd1(c1, c2);
        REQUIRE(cmd1.canExecute());
        cmd1.execute();

        // Now c1 is 0-4s, c3 is 4-6s
        JoinClipsCommand cmd2(c1, c3);
        REQUIRE(cmd2.canExecute());
        cmd2.execute();

        auto* joined = ClipManager::getInstance().getClip(c1);
        REQUIRE(joined != nullptr);
        REQUIRE(joined->placement.lengthBeats == Catch::Approx(12.0));
        REQUIRE(joined->midiNotes.size() == 3);
        REQUIRE(joined->midiNotes[0].startBeat == Catch::Approx(0.0));
        REQUIRE(joined->midiNotes[1].startBeat == Catch::Approx(4.0));
        REQUIRE(joined->midiNotes[2].startBeat == Catch::Approx(8.0));
    }
}

// ============================================================================
// FlattenMidiClipCommand
// ============================================================================

TEST_CASE("FlattenMidiClipCommand - renders a looped MIDI clip across its full length",
          "[clip][command][flatten]") {
    resetState();
    const TrackId track = createTrack();
    auto& cm = ClipManager::getInstance();
    const ClipId clipId = cm.createMidiClipBeats(track, 0.0, 10.0, ClipView::Arrangement);
    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);

    for (const double startBeat : {0.0, 1.0}) {
        MidiNote note;
        note.noteNumber = 60;
        note.startBeat = startBeat;
        note.lengthBeats = 1.0;
        note.velocity = 100;
        clip->midiNotes.push_back(note);
    }

    // A two-beat pattern with one beat phase offset renders at beats 0..9,
    // including controller data and pitch bends.
    clip->loopEnabled = true;
    magda::test::setMidiLoopLength(*clip, 2.0);
    magda::test::setMidiStart(*clip, 1.0);
    MidiCCData cc;
    cc.controller = 1;
    cc.value = 64;
    cc.beatPosition = 0.5;
    clip->midiCCData.push_back(cc);
    MidiPitchBendData pitchBend;
    pitchBend.value = 4096;
    pitchBend.beatPosition = 0.5;
    clip->midiPitchBendData.push_back(pitchBend);

    const ClipInfo original = *clip;
    FlattenMidiClipCommand cmd(clipId);
    cmd.execute();

    REQUIRE_FALSE(clip->loopEnabled);
    REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(0.0));
    REQUIRE(clip->midiFold().anchorBeats == Catch::Approx(0.0));
    REQUIRE(clip->midiNotes.size() == 10);
    for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
        REQUIRE(clip->midiNotes[i].startBeat == Catch::Approx(static_cast<double>(i)));
        REQUIRE(clip->midiNotes[i].lengthBeats == Catch::Approx(1.0));
    }
    // The start is past the controllers at 0.5, so playback chases them at beat 0.
    REQUIRE(clip->midiCCData.size() == 6);
    REQUIRE(clip->midiPitchBendData.size() == 6);
    REQUIRE(clip->midiCCData[0].beatPosition == Catch::Approx(0.0));
    REQUIRE(clip->midiPitchBendData[0].beatPosition == Catch::Approx(0.0));
    for (size_t i = 0; i < 5; ++i) {
        const double expectedBeat = 1.5 + static_cast<double>(i) * 2.0;
        REQUIRE(clip->midiCCData[i + 1].beatPosition == Catch::Approx(expectedBeat));
        REQUIRE(clip->midiPitchBendData[i + 1].beatPosition == Catch::Approx(expectedBeat));
    }

    cmd.undo();
    REQUIRE(clip->loopEnabled == original.loopEnabled);
    REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(original.midiFold().loopLengthBeats));
    REQUIRE(clip->midiFold().anchorBeats == Catch::Approx(original.midiFold().anchorBeats));
    REQUIRE(clip->midiNotes.size() == original.midiNotes.size());
    REQUIRE(clip->midiCCData.size() == original.midiCCData.size());
    REQUIRE(clip->midiPitchBendData.size() == original.midiPitchBendData.size());
}

TEST_CASE("FlattenMidiClipCommand - respects loop and clip boundaries",
          "[clip][command][flatten]") {
    resetState();
    const TrackId track = createTrack();
    auto& cm = ClipManager::getInstance();

    SECTION("an exact number of cycles does not add an extra repetition") {
        const ClipId clipId = cm.createMidiClipBeats(track, 0.0, 8.0, ClipView::Arrangement);
        auto* clip = cm.getClip(clipId);
        REQUIRE(clip != nullptr);

        clip->loopEnabled = true;
        magda::test::setMidiLoopLength(*clip, 2.0);
        MidiNote note;
        note.startBeat = 0.0;
        clip->midiNotes.push_back(note);

        FlattenMidiClipCommand cmd(clipId);
        cmd.execute();

        REQUIRE(clip->midiNotes.size() == 4);
        for (size_t i = 0; i < clip->midiNotes.size(); ++i)
            REQUIRE(clip->midiNotes[i].startBeat == Catch::Approx(static_cast<double>(i) * 2.0));
    }

    SECTION("notes crossing a loop boundary are trimmed in every repetition") {
        const ClipId clipId = cm.createMidiClipBeats(track, 0.0, 6.0, ClipView::Arrangement);
        auto* clip = cm.getClip(clipId);
        REQUIRE(clip != nullptr);

        clip->loopEnabled = true;
        magda::test::setMidiLoopLength(*clip, 2.0);
        MidiNote note;
        note.startBeat = 1.5;
        clip->midiNotes.push_back(note);

        FlattenMidiClipCommand cmd(clipId);
        cmd.execute();

        REQUIRE(clip->midiNotes.size() == 3);
        for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
            REQUIRE(clip->midiNotes[i].startBeat ==
                    Catch::Approx(1.5 + static_cast<double>(i) * 2.0));
            REQUIRE(clip->midiNotes[i].lengthBeats == Catch::Approx(0.5));
        }
    }

    SECTION("phase offsets are wrapped into the loop range") {
        const ClipId clipId = cm.createMidiClipBeats(track, 0.0, 6.0, ClipView::Arrangement);
        auto* clip = cm.getClip(clipId);
        REQUIRE(clip != nullptr);

        clip->loopEnabled = true;
        magda::test::setMidiLoopLength(*clip, 2.0);
        magda::test::setMidiStart(*clip, 3.0);
        for (const double startBeat : {0.0, 1.0}) {
            MidiNote note;
            note.startBeat = startBeat;
            clip->midiNotes.push_back(note);
        }

        FlattenMidiClipCommand cmd(clipId);
        cmd.execute();

        REQUIRE(clip->midiNotes.size() == 6);
        for (size_t i = 0; i < clip->midiNotes.size(); ++i)
            REQUIRE(clip->midiNotes[i].startBeat == Catch::Approx(static_cast<double>(i)));
    }

    SECTION("a start before the loop plays once into it (P3)") {
        const ClipId clipId = cm.createMidiClipBeats(track, 0.0, 6.0, ClipView::Arrangement);
        auto* clip = cm.getClip(clipId);
        REQUIRE(clip != nullptr);

        clip->loopEnabled = true;
        magda::test::setMidiLoopLength(*clip, 2.0);
        magda::test::setMidiStart(*clip, -1.0);
        for (const double startBeat : {0.0, 1.0}) {
            MidiNote note;
            note.startBeat = startBeat;
            clip->midiNotes.push_back(note);
        }

        FlattenMidiClipCommand cmd(clipId);
        cmd.execute();

        // A beat of nothing before the loop, then the loop's two notes, then the loop again.
        REQUIRE(clip->midiNotes.size() == 5);
        for (size_t i = 0; i < clip->midiNotes.size(); ++i)
            REQUIRE(clip->midiNotes[i].startBeat == Catch::Approx(static_cast<double>(i + 1)));
    }
}

TEST_CASE("JoinClipsCommand - canExecute validation", "[clip][command][join]") {
    resetState();
    TrackId track1 = createTrack("T1");
    TrackId track2 = createTrack("T2");

    SECTION("Cannot join non-adjacent clips") {
        ClipId c1 = createMidi(track1, 0.0, 4.0);
        ClipId c2 = createMidi(track1, 6.0, 4.0);  // gap at beats 4-6
        JoinClipsCommand cmd(c1, c2);
        REQUIRE_FALSE(cmd.canExecute());
    }

    SECTION("Cannot join clips on different tracks") {
        ClipId c1 = createMidi(track1, 0.0, 4.0);
        ClipId c2 = createMidi(track2, 4.0, 4.0);
        JoinClipsCommand cmd(c1, c2);
        REQUIRE_FALSE(cmd.canExecute());
    }

    SECTION("Cannot join clips of different types") {
        TrackId audioTrack = createTrack("Audio", TrackType::Media);
        ClipId midi = createMidi(track1, 0.0, 4.0);
        ClipId audio = createAudio(audioTrack, 4.0, 4.0);
        JoinClipsCommand cmd(midi, audio);
        REQUIRE_FALSE(cmd.canExecute());
    }

    SECTION("Cannot join with invalid clip IDs") {
        ClipId c1 = createMidi(track1, 0.0, 4.0);
        JoinClipsCommand cmd(c1, 9999);
        REQUIRE_FALSE(cmd.canExecute());
    }
}

TEST_CASE("Audio clips join across a gap or an overlap; a refused join says why (#3652)",
          "[clip][command][join]") {
    resetState();
    const TrackId track = createTrack("Audio");
    const TrackId other = createTrack("Other");

    SECTION("Audio clips with a gap between them join") {
        CHECK_FALSE(joinRefusal({createAudio(track, 0.0, 4.0), createAudio(track, 6.0, 4.0)}));
    }

    SECTION("Overlapping audio clips join") {
        CHECK_FALSE(joinRefusal({createAudio(track, 0.0, 4.0), createAudio(track, 3.0, 4.0)}));
    }

    SECTION("MIDI clips with a gap between them are refused with a reason") {
        CHECK(joinRefusal({createMidi(track, 0.0, 4.0), createMidi(track, 6.0, 4.0)}));
        CHECK_FALSE(joinRefusal({createMidi(track, 0.0, 4.0), createMidi(track, 4.0, 4.0)}));
    }

    SECTION("Clips on two tracks or of two kinds are refused with a reason") {
        CHECK(joinRefusal({createAudio(track, 0.0, 4.0), createAudio(other, 4.0, 4.0)}));
        CHECK(joinRefusal({createMidi(track, 0.0, 4.0), createAudio(track, 4.0, 4.0)}));
        CHECK(joinRefusal({createAudio(track, 0.0, 4.0)}));
    }

    SECTION("Session clips are refused with a reason") {
        auto& clips = ClipManager::getInstance();
        const auto a = clips.createAudioClipBeats(track, 0.0, 4.0, "test.wav", ClipView::Session);
        const auto b = clips.createAudioClipBeats(track, 0.0, 4.0, "test.wav", ClipView::Session);
        CHECK(joinRefusal({a, b}));
    }
}

TEST_CASE("JoinClipsCommand - undo/redo", "[clip][command][join][undo]") {
    resetState();
    TrackId track = createTrack();
    ClipId left = createMidi(track, 0.0, 4.0, {0.0, 2.0});
    ClipId right = createMidi(track, 4.0, 4.0, {0.0, 1.0});

    // Capture original state
    auto& cm = ClipManager::getInstance();
    double leftOrigLen = cm.getClip(left)->placement.lengthBeats;
    size_t leftOrigNotes = cm.getClip(left)->midiNotes.size();
    size_t rightOrigNotes = cm.getClip(right)->midiNotes.size();

    JoinClipsCommand cmd(left, right);
    cmd.execute();

    // Verify joined
    REQUIRE(cm.getClip(left)->placement.lengthBeats == Catch::Approx(8.0));
    REQUIRE(cm.getClip(right) == nullptr);

    // Undo restores both clips
    cmd.undo();

    auto* leftClip = cm.getClip(left);
    auto* rightClip = cm.getClip(right);
    REQUIRE(leftClip != nullptr);
    REQUIRE(rightClip != nullptr);
    REQUIRE(leftClip->placement.lengthBeats == Catch::Approx(leftOrigLen));
    REQUIRE(leftClip->midiNotes.size() == leftOrigNotes);
    REQUIRE(rightClip->placement.startBeat == Catch::Approx(4.0));
    REQUIRE(rightClip->placement.lengthBeats == Catch::Approx(4.0));
    REQUIRE(rightClip->midiNotes.size() == rightOrigNotes);
}

TEST_CASE("JoinClipsCommand - split then join roundtrip", "[clip][command][join][split]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createMidi(track, 0.0, 8.0, {0.0, 2.0, 4.0, 6.0});

    auto& cm = ClipManager::getInstance();
    size_t originalNoteCount = cm.getClip(original)->midiNotes.size();

    // Split at 2 seconds (4 beats at 120 BPM)
    SplitClipCommand splitCmd(original, secondsToBeatPosition(2.0));
    splitCmd.execute();
    ClipId rightId = splitCmd.getRightClipId();

    // Join them back
    JoinClipsCommand joinCmd(original, rightId);
    REQUIRE(joinCmd.canExecute());
    joinCmd.execute();

    auto* joined = cm.getClip(original);
    REQUIRE(joined != nullptr);
    REQUIRE(joined->placement.lengthBeats == Catch::Approx(8.0));
    REQUIRE(joined->midiNotes.size() == originalNoteCount);
}

TEST_CASE("SplitClipCommand - time-based audio ignores detected BPM for source offset",
          "[clip][command][split][audio]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createAudio(track, 0.0, 8.0);

    auto& cm = ClipManager::getInstance();
    auto* source = cm.getClip(original);
    REQUIRE(source != nullptr);
    primaryEventOf(source)->autoTempo = false;
    primaryEventOf(source)->warpEnabled = false;
    primaryEventOf(source)->interpBpm = 180.0;
    primaryEventOf(source)->speedRatio = 1.25;
    primaryEventOf(source)->setAnchorSeconds(0.4);

    SplitClipCommand cmd(original, secondsToBeatPosition(2.0), 120.0);
    REQUIRE(cmd.canExecute());
    cmd.execute();

    const auto* right = cm.getClip(cmd.getRightClipId());
    REQUIRE(right != nullptr);
    // Detected source BPM is metadata when tempo-follow and warp are disabled.
    // The right side must continue at timeline delta * speed ratio.
    REQUIRE(magda::audioEventRef(*right).anchorSeconds() == Catch::Approx(0.4 + 2.0 * 1.25));
}

TEST_CASE("SplitClipCommand - undo notifies restored left clip property",
          "[clip][command][split][undo]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createAudio(track, 0.0, 8.0);

    RecordingClipListener listener;
    auto& cm = ClipManager::getInstance();
    cm.addListener(&listener);

    SplitClipCommand cmd(original, secondsToBeatPosition(2.0), 120.0);
    REQUIRE(cmd.canExecute());
    cmd.execute();

    listener.clipsChangedCount = 0;
    listener.propertyChangedClipIds.clear();
    cmd.undo();

    cm.removeListener(&listener);

    REQUIRE(cm.getClip(original) != nullptr);
    REQUIRE(cm.getClip(original)->placement.lengthBeats == Catch::Approx(8.0));
    REQUIRE(listener.clipsChangedCount > 0);
    REQUIRE(listener.sawPropertyChangeFor(original));
}

TEST_CASE("SplitClipCommand - every piece keeps the clip's name (#3339)",
          "[clip][command][split]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createAudio(track, 0.0, 8.0);

    auto& cm = ClipManager::getInstance();
    cm.getClip(original)->name = "Bass";

    SplitClipCommand first(original, secondsToBeatPosition(2.0), 120.0);
    REQUIRE(first.canExecute());
    first.execute();
    SplitClipCommand second(first.getRightClipId(), secondsToBeatPosition(3.0), 120.0);
    REQUIRE(second.canExecute());
    second.execute();

    REQUIRE(cm.getClip(original)->name == "Bass");
    REQUIRE(cm.getClip(first.getRightClipId())->name == "Bass");
    REQUIRE(cm.getClip(second.getRightClipId())->name == "Bass");
}

// ============================================================================
// DeleteClipCommand
// ============================================================================

TEST_CASE("DeleteClipCommand - basic delete", "[clip][command][delete]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 0.0, 4.0, {0.0, 1.0});

    DeleteClipCommand cmd(clipId);
    cmd.execute();

    REQUIRE(ClipManager::getInstance().getClip(clipId) == nullptr);
}

TEST_CASE("DeleteClipCommand - undo/redo", "[clip][command][delete][undo]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 2.0, 6.0, {0.0, 2.0, 4.0});

    auto& cm = ClipManager::getInstance();

    DeleteClipCommand cmd(clipId);
    cmd.execute();
    REQUIRE(cm.getClip(clipId) == nullptr);

    // Undo restores clip
    cmd.undo();
    auto* restored = cm.getClip(clipId);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->placement.startBeat == Catch::Approx(2.0));
    REQUIRE(restored->placement.lengthBeats == Catch::Approx(6.0));
    REQUIRE(restored->trackId == track);
    REQUIRE(restored->midiNotes.size() == 3);
    REQUIRE(restored->midiNotes[0].startBeat == Catch::Approx(0.0));
    REQUIRE(restored->midiNotes[1].startBeat == Catch::Approx(2.0));
    REQUIRE(restored->midiNotes[2].startBeat == Catch::Approx(4.0));

    // Redo deletes again
    cmd.execute();
    REQUIRE(cm.getClip(clipId) == nullptr);
}

// ============================================================================
// MoveClipCommand
// ============================================================================

TEST_CASE("MoveClipCommand - basic move", "[clip][command][move]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 0.0, 4.0, {0.0, 1.0});

    MoveClipCommand cmd(clipId, secondsToBeatPosition(5.0));
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->placement.startBeat == Catch::Approx(10.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(4.0));
    // Notes unchanged (they're relative to clip)
    REQUIRE(clip->midiNotes[0].startBeat == Catch::Approx(0.0));
}

TEST_CASE("MoveClipCommand - undo/redo", "[clip][command][move][undo]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 2.0, 4.0);

    MoveClipCommand cmd(clipId, secondsToBeatPosition(5.0));
    cmd.execute();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->placement.startBeat == Catch::Approx(10.0));

    cmd.undo();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->placement.startBeat == Catch::Approx(2.0));

    cmd.execute();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->placement.startBeat == Catch::Approx(10.0));
}

// Regression: ClipManager::moveClip used to default tempo to 120 BPM, and
// MoveClipCommand::execute called it without an override. Anyone running a
// project at any other tempo therefore got a wrong startBeats baked in,
// which the next BPM change then translated into a wrong position - clips
// snapping to bizarre positions. The fix has moveClip read the live project
// tempo from ProjectManager when no explicit tempo is passed.
TEST_CASE("Undoing a move tells listeners once, however many clips the arrangement has",
          "[clip][command][move][undo][3745]") {
    resetState();
    TrackId track = createTrack();
    ClipId moved = INVALID_CLIP_ID;
    for (int index = 0; index < 20; ++index)
        moved = createMidi(track, index * 4.0, 2.0);

    MoveClipCommand cmd(moved, BeatPosition{100.0});
    cmd.execute();

    RecordingClipListener listener;
    auto& cm = ClipManager::getInstance();
    cm.addListener(&listener);
    cmd.undo();
    cm.removeListener(&listener);

    REQUIRE(cm.getArrangementClips().size() == 20);
    REQUIRE(cm.getClip(moved)->placement.startBeat == Catch::Approx(76.0));
    REQUIRE(listener.clipsChangedCount == 1);
}

TEST_CASE("MoveClipCommand - startBeats derived from live project tempo, not 120",
          "[clip][command][move][bpm-snap-regression]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(90.0);

    TrackId track = createTrack();
    ClipId clipId = createAudio(track, 0.0, 3.0);

    MoveClipCommand cmd(clipId, secondsToBeatPosition(6.0, 90.0));
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    // 6 seconds * 90 BPM / 60 = 9 beats. Pre-fix this was 12 (using the
    // hard-coded 120 default).
    REQUIRE(clip->startBeats == Catch::Approx(9.0));

    proj.setTempo(originalTempo);
}

TEST_CASE("MoveClipCommand - merge consecutive moves", "[clip][command][move][merge]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 0.0, 4.0);

    MoveClipCommand cmd1(clipId, secondsToBeatPosition(1.0));
    MoveClipCommand cmd2(clipId, secondsToBeatPosition(3.0));
    MoveClipCommand cmdOther(clipId + 1, secondsToBeatPosition(5.0));

    REQUIRE(cmd1.canMergeWith(&cmd2));
    REQUIRE_FALSE(cmd1.canMergeWith(&cmdOther));

    cmd1.mergeWith(&cmd2);
    cmd1.execute();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->placement.startBeat == Catch::Approx(6.0));
}

// ============================================================================
// MoveClipToTrackCommand
// ============================================================================

TEST_CASE("MoveClipToTrackCommand - basic", "[clip][command][move][track]") {
    resetState();
    TrackId track1 = createTrack("T1");
    TrackId track2 = createTrack("T2");
    ClipId clipId = createMidi(track1, 0.0, 4.0);

    MoveClipToTrackCommand cmd(clipId, track2);
    REQUIRE(cmd.canExecute());
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->trackId == track2);
}

TEST_CASE("MoveClipToTrackCommand - undo/redo", "[clip][command][move][track][undo]") {
    resetState();
    TrackId track1 = createTrack("T1");
    TrackId track2 = createTrack("T2");
    ClipId clipId = createMidi(track1, 0.0, 4.0);

    MoveClipToTrackCommand cmd(clipId, track2);
    cmd.execute();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->trackId == track2);

    cmd.undo();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->trackId == track1);

    cmd.execute();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->trackId == track2);
}

TEST_CASE("MoveClipToTrackCommand - cannot move to invalid track", "[clip][command][move][track]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 0.0, 4.0);

    MoveClipToTrackCommand cmd(clipId, INVALID_TRACK_ID);
    REQUIRE_FALSE(cmd.canExecute());
}

// ============================================================================
// ResizeClipCommand
// ============================================================================

TEST_CASE("ResizeClipCommand - resize from right", "[clip][command][resize]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 0.0, 8.0);

    ResizeClipCommand cmd(clipId, secondsToBeatDuration(2.0), false);
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(4.0));
    REQUIRE(clip->placement.startBeat == Catch::Approx(0.0));  // Start unchanged
}

TEST_CASE("ResizeClipCommand - resize from left", "[clip][command][resize]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 4.0, 8.0);

    ResizeClipCommand cmd(clipId, secondsToBeatDuration(2.0), true);
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(4.0));
    // Start shifts right when resizing from left
    REQUIRE(clip->placement.startBeat == Catch::Approx(8.0));
}

TEST_CASE("ResizeClipCommand - undo/redo", "[clip][command][resize][undo]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 0.0, 8.0);

    ResizeClipCommand cmd(clipId, secondsToBeatDuration(2.0), false);
    cmd.execute();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->placement.lengthBeats ==
            Catch::Approx(4.0));

    cmd.undo();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->placement.lengthBeats ==
            Catch::Approx(8.0));

    cmd.execute();
    REQUIRE(ClipManager::getInstance().getClip(clipId)->placement.lengthBeats ==
            Catch::Approx(4.0));
}

TEST_CASE("ResizeClipCommand - merge consecutive resizes", "[clip][command][resize][merge]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createMidi(track, 0.0, 8.0);

    ResizeClipCommand cmd1(clipId, secondsToBeatDuration(3.0), false);
    ResizeClipCommand cmd2(clipId, secondsToBeatDuration(2.0), false);
    ResizeClipCommand cmdFromLeft(clipId, secondsToBeatDuration(2.0), true);

    // Same clip, same direction: can merge
    REQUIRE(cmd1.canMergeWith(&cmd2));
    // Same clip, different direction: cannot merge
    REQUIRE_FALSE(cmd1.canMergeWith(&cmdFromLeft));
}

TEST_CASE("MIDI loop start command stores beats without seconds reinterpretation",
          "[clip][command][midi][loop][beats]") {
    resetState();
    constexpr double bpm = 90.0;
    TrackId track = createTrack("MIDI");
    ClipId clipId = createMidi(track, 0.0, 8.0);

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    magda::test::setMidiLoopStart(*clip, 3.0);

    SetMidiClipLoopStartBeatsCommand cmd(clipId, 6.0, bpm);
    cmd.execute();

    clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(6.0));

    cmd.undo();

    clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->midiFold().loopStartBeats == Catch::Approx(3.0));
}

TEST_CASE("MIDI loop length command stores beats without seconds reinterpretation",
          "[clip][command][midi][loop][beats]") {
    resetState();
    constexpr double bpm = 90.0;
    TrackId track = createTrack("MIDI");
    ClipId clipId = createMidi(track, 0.0, 8.0);

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    magda::test::setMidiLoopLength(*clip, 3.0);

    SetMidiClipLoopLengthBeatsCommand cmd(clipId, 6.0, bpm);
    cmd.execute();

    clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(6.0));

    cmd.undo();

    clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip->midiFold().loopLengthBeats == Catch::Approx(3.0));
}

// An audio clip whose loop region follows an 8-beat interpretation at 120 BPM.
// The source is longer than the region so no sanitize clamp re-tags it.
static ClipId createInterpretationSizedAudio(int64_t& snapshotSamples) {
    TrackId track = createTrack("Audio", TrackType::Media);
    ClipId clipId = createAudio(track, 0.0, 8.0);

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    clip->loopEnabled = true;
    magda::test::setSourceDuration(*clip, 8.0);

    auto* ev = primaryEventOf(clip);
    REQUIRE(ev != nullptr);
    REQUIRE(ev->adoptBpm(120.0, Provenance::User));
    REQUIRE(ev->adoptTotalBeats(8.0, Provenance::User));
    ev->setLoopExtent(RegionExtent::Interpretation);
    REQUIRE(ev->loopExtent == RegionExtent::Interpretation);

    snapshotSamples = ev->loopLengthSamples;
    REQUIRE(snapshotSamples == static_cast<int64_t>(4.0 * magda::test::kTestSourceSampleRate));
    return clipId;
}

TEST_CASE("SetClipLoopLengthCommand - undo keeps the region following the interpretation",
          "[clip][command][loop][extent][undo]") {
    resetState();
    int64_t snapshotSamples = 0;
    ClipId clipId = createInterpretationSizedAudio(snapshotSamples);
    auto& cm = ClipManager::getInstance();

    SetClipLoopLengthCommand cmd(clipId, 2.0);
    cmd.execute();

    auto* ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->loopExtent == RegionExtent::Explicit);
    REQUIRE(ev->loopLengthSeconds() == Catch::Approx(2.0));

    cmd.undo();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->loopExtent == RegionExtent::Interpretation);
    REQUIRE(ev->loopLengthSamples == snapshotSamples);
}

TEST_CASE("SetClipLoopRangeCommand - undo keeps the region following the interpretation",
          "[clip][command][loop][extent][undo]") {
    resetState();
    int64_t snapshotSamples = 0;
    ClipId clipId = createInterpretationSizedAudio(snapshotSamples);
    auto& cm = ClipManager::getInstance();

    SetClipLoopRangeCommand cmd(clipId, 1.0, 2.0);
    cmd.execute();

    auto* ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->loopExtent == RegionExtent::Explicit);
    REQUIRE(ev->loopStartSeconds() == Catch::Approx(1.0));
    REQUIRE(ev->loopLengthSeconds() == Catch::Approx(2.0));

    cmd.undo();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->loopExtent == RegionExtent::Interpretation);
    REQUIRE(ev->loopStartSeconds() == Catch::Approx(0.0));
    REQUIRE(ev->loopLengthSamples == snapshotSamples);
}

TEST_CASE("Musical loop commands preserve intent and undo exact source positions",
          "[clip][command][loop][undo][issue-2675]") {
    resetState();
    TrackId track = createTrack("Audio", TrackType::Media);
    ClipId clipId = createAudio(track, 0.0, 8.0);
    auto& clips = ClipManager::getInstance();
    auto* event = primaryEventOf(clips.getClip(clipId));
    REQUIRE(event != nullptr);
    magda::test::setSourceDuration(*clips.getClip(clipId), 4.0, 44100.0);
    REQUIRE(event->adoptBpm(120.0, Provenance::User));
    event->setLoopStartSeconds(0.5);
    event->setAnchorSeconds(1.0);
    event->setLoopLengthBeats(6.0);
    const auto originalStart = event->loopStartSamples;
    const auto originalLength = event->loopLengthState();
    const auto originalAnchor = event->sourceAnchorSamples;

    SECTION("A beat-length edit restores source intent on undo") {
        event->setLoopLengthSeconds(1.25);
        const auto sourceLength = event->loopLengthState();
        SetAudioClipLoopLengthBeatsCommand cmd(clipId, 8.0);
        cmd.execute();

        event = primaryEventOf(clips.getClip(clipId));
        REQUIRE(event->loopLengthIntent == LoopLengthIntent::Musical);
        REQUIRE(event->loopLengthBeats() == Catch::Approx(8.0));

        cmd.undo();
        REQUIRE(primaryEventOf(clips.getClip(clipId))->loopLengthState() == sourceLength);
    }

    SECTION("Musical undo rematerializes its cache after source rate resolution") {
        SetAudioClipLoopLengthBeatsCommand cmd(clipId, 8.0);
        cmd.execute();
        magda::test::setSourceDuration(*clips.getClip(clipId), 4.0, 96000.0);

        cmd.undo();

        event = primaryEventOf(clips.getClip(clipId));
        REQUIRE(event->loopLengthIntent == LoopLengthIntent::Musical);
        REQUIRE(event->loopLengthBeats() == Catch::Approx(6.0));
        REQUIRE(event->loopLengthSamples == 288000);
    }

    SECTION("A musical range edit is atomic and undo restores the snapshot") {
        SetMusicalClipLoopRangeCommand cmd(clipId, 1.5, 10.0);
        cmd.execute();

        event = primaryEventOf(clips.getClip(clipId));
        REQUIRE(event->loopStartSeconds() == Catch::Approx(1.5));
        REQUIRE(event->sourceAnchorSamples == event->loopStartSamples);
        REQUIRE(event->loopLengthIntent == LoopLengthIntent::Musical);
        REQUIRE(event->loopLengthBeats() == Catch::Approx(10.0));

        cmd.undo();
        event = primaryEventOf(clips.getClip(clipId));
        REQUIRE(event->loopStartSamples == originalStart);
        REQUIRE(event->loopLengthState() == originalLength);
        REQUIRE(event->sourceAnchorSamples == originalAnchor);
    }

    SECTION("Moving the whole region leaves its musical length untouched") {
        MoveClipLoopRegionCommand cmd(clipId, 2.0);
        cmd.execute();

        event = primaryEventOf(clips.getClip(clipId));
        REQUIRE(event->loopStartSeconds() == Catch::Approx(2.0));
        REQUIRE(event->loopLengthState() == originalLength);

        cmd.undo();
        event = primaryEventOf(clips.getClip(clipId));
        REQUIRE(event->loopStartSamples == originalStart);
        REQUIRE(event->loopLengthState() == originalLength);
        REQUIRE(event->sourceAnchorSamples == originalAnchor);
    }

    SECTION("Whole-region undo rescales source positions and source length") {
        event->setLoopLengthSeconds(1.25);
        MoveClipLoopRegionCommand cmd(clipId, 2.0);
        cmd.execute();
        magda::test::setSourceDuration(*clips.getClip(clipId), 4.0, 96000.0);

        cmd.undo();

        event = primaryEventOf(clips.getClip(clipId));
        REQUIRE(event->loopStartSeconds() == Catch::Approx(0.5));
        REQUIRE(event->anchorSeconds() == Catch::Approx(1.0));
        REQUIRE(event->loopLengthSeconds() == Catch::Approx(1.25));
        REQUIRE(event->loopLengthIntent == LoopLengthIntent::Source);
    }
}

// ============================================================================
// Interpretation commands (#2674 phase 3): tempo/beat-count ownership and
// beat-mode intent.
// ============================================================================

TEST_CASE("SetSourceTempoCommand - execute then undo restores bpm, beat count and provenance",
          "[clip][command][tempo][undo]") {
    resetState();
    TrackId track = createTrack("Audio", TrackType::Media);
    ClipId clipId = createAudio(track, 0.0, 8.0);
    auto& cm = ClipManager::getInstance();
    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    magda::test::setSourceDuration(*clip, 4.0);

    auto* ev = primaryEventOf(clip);
    REQUIRE(ev != nullptr);
    REQUIRE(ev->adoptBpm(120.0, Provenance::FileMetadata));
    REQUIRE(ev->adoptTotalBeats(8.0, Provenance::FileMetadata));
    ev->setPlaybackIntent(PlaybackIntent::Beat);  // a raw clip has no tempo to state

    const double oldBpm = ev->interpBpm;
    const double oldBeats = ev->interpTotalBeats;
    const Provenance oldBpmFrom = ev->bpmFrom;
    const Provenance oldBeatsFrom = ev->beatsFrom;

    SetSourceTempoCommand cmd(clipId, 100.0);
    cmd.execute();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->interpBpm == Catch::Approx(100.0));
    REQUIRE(ev->bpmFrom == Provenance::User);
    // The file's length is fixed (4s); beat count restates at the new tempo.
    REQUIRE(ev->interpTotalBeats == Catch::Approx(4.0 * 100.0 / 60.0));

    cmd.undo();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->interpBpm == Catch::Approx(oldBpm));
    REQUIRE(ev->interpTotalBeats == Catch::Approx(oldBeats));
    REQUIRE(ev->bpmFrom == oldBpmFrom);
    REQUIRE(ev->beatsFrom == oldBeatsFrom);
}

TEST_CASE("SetSourceBeatCountCommand - two edits merge and a single undo restores the original",
          "[clip][command][tempo][merge][undo]") {
    resetState();
    TrackId track = createTrack("Audio", TrackType::Media);
    ClipId clipId = createAudio(track, 0.0, 8.0);
    auto& cm = ClipManager::getInstance();
    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    magda::test::setSourceDuration(*clip, 4.0);

    auto* ev = primaryEventOf(clip);
    REQUIRE(ev != nullptr);
    REQUIRE(ev->adoptBpm(120.0, Provenance::FileMetadata));
    REQUIRE(ev->adoptTotalBeats(8.0, Provenance::FileMetadata));
    ev->setPlaybackIntent(PlaybackIntent::Beat);  // a raw clip has no tempo to state

    const double oldBeats = ev->interpTotalBeats;
    const double oldBpm = ev->interpBpm;

    SetSourceBeatCountCommand cmd1(clipId, 6.0);
    SetSourceBeatCountCommand cmd2(clipId, 10.0);
    SetSourceBeatCountCommand cmdOther(clipId + 1, 5.0);

    REQUIRE(cmd1.canMergeWith(&cmd2));
    REQUIRE_FALSE(cmd1.canMergeWith(&cmdOther));

    cmd1.mergeWith(&cmd2);
    cmd1.execute();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->interpTotalBeats == Catch::Approx(10.0));

    cmd1.undo();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->interpTotalBeats == Catch::Approx(oldBeats));
    REQUIRE(ev->interpBpm == Catch::Approx(oldBpm));
}

TEST_CASE(
    "SetPlaybackIntentCommand - Beat turns autoTempo on and leaves loop off, undo restores speed",
    "[clip][command][beatmode][undo]") {
    resetState();
    TrackId track = createTrack("Audio", TrackType::Media);
    ClipId clipId = createAudio(track, 0.0, 8.0);
    auto& cm = ClipManager::getInstance();
    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    magda::test::setSourceDuration(*clip, 4.0);

    auto* ev = primaryEventOf(clip);
    REQUIRE(ev != nullptr);
    REQUIRE(ev->adoptBpm(120.0, Provenance::User));
    REQUIRE(ev->adoptTotalBeats(8.0, Provenance::User));

    REQUIRE_FALSE(clip->loopEnabled);
    REQUIRE_FALSE(ev->autoTempo);
    const double oldSpeedRatio = ev->speedRatio;

    SetPlaybackIntentCommand cmd(clipId, PlaybackIntent::Beat, 120.0);
    cmd.execute();

    clip = cm.getClip(clipId);
    ev = primaryEventOf(clip);
    REQUIRE(clip != nullptr);
    REQUIRE_FALSE(clip->loopEnabled);
    REQUIRE(ev->autoTempo);
    REQUIRE(ev->playbackIntent == PlaybackIntent::Beat);

    cmd.undo();

    clip = cm.getClip(clipId);
    ev = primaryEventOf(clip);
    REQUIRE(clip != nullptr);
    REQUIRE_FALSE(clip->loopEnabled);
    REQUIRE_FALSE(ev->autoTempo);
    REQUIRE(ev->playbackIntent == PlaybackIntent::Free);
    REQUIRE(ev->speedRatio == Catch::Approx(oldSpeedRatio));
}

TEST_CASE("SetClipSpeedRatioCommand - undo restores an explicit region matching the clip's extent",
          "[clip][command][speed][loop][undo]") {
    resetState();
    TrackId track = createTrack("Audio", TrackType::Media);
    ClipId clipId = createAudio(track, 0.0, 8.0);
    auto& cm = ClipManager::getInstance();
    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    clip->loopEnabled = true;
    magda::test::setSourceDuration(*clip, 8.0);

    auto* ev = primaryEventOf(clip);
    REQUIRE(ev != nullptr);
    ev->setLoopLengthSeconds(4.0);  // Explicit, matching the clip's own extent.
    REQUIRE(ev->loopExtent == RegionExtent::Explicit);
    const int64_t oldSamples = ev->loopLengthSamples;

    SetClipSpeedRatioCommand cmd(clipId, 2.0);
    cmd.execute();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->loopLengthSeconds() == Catch::Approx(8.0));

    cmd.undo();

    ev = primaryEventOf(cm.getClip(clipId));
    REQUIRE(ev->loopExtent == RegionExtent::Explicit);
    REQUIRE(ev->loopLengthSamples == oldSamples);
    REQUIRE(ev->speedRatio == Catch::Approx(1.0));
}

TEST_CASE("SetClipSpeedRatioCommand leaves a musical loop authoritative",
          "[clip][command][speed][loop][undo][issue-2675]") {
    resetState();
    TrackId track = createTrack("Audio", TrackType::Media);
    ClipId clipId = createAudio(track, 0.0, 8.0);
    auto& clips = ClipManager::getInstance();
    auto* event = primaryEventOf(clips.getClip(clipId));
    REQUIRE(event != nullptr);
    REQUIRE(event->adoptBpm(120.0, Provenance::User));
    event->setLoopLengthBeats(8.0);
    const auto musicalLength = event->loopLengthState();

    SetClipSpeedRatioCommand cmd(clipId, 2.0);
    cmd.execute();

    event = primaryEventOf(clips.getClip(clipId));
    REQUIRE(event->loopLengthState() == musicalLength);
    REQUIRE(event->speedRatio == Catch::Approx(2.0));

    cmd.undo();
    event = primaryEventOf(clips.getClip(clipId));
    REQUIRE(event->loopLengthState() == musicalLength);
    REQUIRE(event->speedRatio == Catch::Approx(1.0));
}

TEST_CASE("DeleteTimeSelectionCommand - trim keeps beat placement in sync",
          "[clip][command][time-selection][delete]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createAudio(track, 0.0, 8.0);

    DeleteTimeSelectionCommand cmd(4.0, 12.0, {track}, 120.0);
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(4.0));
    REQUIRE(clip->startBeats == Catch::Approx(0.0));
    REQUIRE(clip->lengthBeats == Catch::Approx(4.0));

    cmd.undo();

    clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(8.0));
}

TEST_CASE("DeleteTimeSelectionCommand - looped trim keeps beat placement in sync",
          "[clip][command][time-selection][delete][loop]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createAudio(track, 4.0, 8.0);

    auto* before = ClipManager::getInstance().getClip(clipId);
    REQUIRE(before != nullptr);
    before->loopEnabled = true;
    magda::primaryEventOf(before)->setLoopLengthSeconds(4.0);

    DeleteTimeSelectionCommand cmd(0.0, 6.0, {track}, 120.0);
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Catch::Approx(6.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(6.0));
    REQUIRE(clip->startBeats == Catch::Approx(6.0));
    REQUIRE(clip->lengthBeats == Catch::Approx(6.0));
}

// ============================================================================
// InsertTimeCommand (ripple insert, beats-native)
// ============================================================================

TEST_CASE("InsertTimeCommand - shifts later clip right",
          "[clip][command][time-selection][insert]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createAudio(track, 4.0, 2.0);  // beats [4, 6]

    // Insert 2 beats at beat 2: the clip starts after the insert point, so it
    // shifts right by 2 beats to [6, 8].
    InsertTimeCommand cmd(2.0, 2.0, {track}, 120.0);
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Catch::Approx(6.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(2.0));

    cmd.undo();
    clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Catch::Approx(4.0));
}

TEST_CASE("InsertTimeCommand - splits clip spanning the insert beat",
          "[clip][command][time-selection][insert]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createAudio(track, 0.0, 4.0);  // beats [0, 4]

    // Insert 2 beats at beat 2: the clip spans the insert point, so it splits
    // into a head [0, 2] (keeps clipId) and a tail pushed right to [4, 6].
    InsertTimeCommand cmd(2.0, 2.0, {track}, 120.0);
    cmd.execute();

    auto* head = ClipManager::getInstance().getClip(clipId);
    REQUIRE(head != nullptr);
    REQUIRE(head->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(head->placement.lengthBeats == Catch::Approx(2.0));

    auto clips = ClipManager::getInstance().getArrangementClips();
    REQUIRE(clips.size() == 2);
    const ClipInfo* tail = nullptr;
    for (const auto& c : clips)
        if (c.id != clipId)
            tail = &c;
    REQUIRE(tail != nullptr);
    REQUIRE(tail->placement.startBeat == Catch::Approx(4.0));
    REQUIRE(tail->placement.lengthBeats == Catch::Approx(2.0));

    cmd.undo();
    clips = ClipManager::getInstance().getArrangementClips();
    REQUIRE(clips.size() == 1);
    auto* restored = ClipManager::getInstance().getClip(clipId);
    REQUIRE(restored != nullptr);
    REQUIRE(restored->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(restored->placement.lengthBeats == Catch::Approx(4.0));
}

TEST_CASE("InsertTimeCommand - looped clip spanning insert beat grows",
          "[clip][command][time-selection][insert][loop]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createAudio(track, 0.0, 4.0);  // beats [0, 4]

    auto* before = ClipManager::getInstance().getClip(clipId);
    REQUIRE(before != nullptr);
    before->loopEnabled = true;
    magda::primaryEventOf(before)->setLoopLengthSeconds(2.0);

    // Looped clip spanning the insert beat grows by the inserted duration
    // instead of splitting.
    InsertTimeCommand cmd(2.0, 2.0, {track}, 120.0);
    cmd.execute();

    auto clips = ClipManager::getInstance().getArrangementClips();
    REQUIRE(clips.size() == 1);
    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(6.0));
}

TEST_CASE("InsertTimeCommand - clip entirely before insert beat is untouched",
          "[clip][command][time-selection][insert]") {
    resetState();
    TrackId track = createTrack();
    ClipId clipId = createAudio(track, 0.0, 2.0);  // beats [0, 2]

    InsertTimeCommand cmd(4.0, 2.0, {track}, 120.0);
    cmd.execute();

    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(2.0));
}

// ============================================================================
// SplitClipsAtBeatCommand
// ============================================================================

TEST_CASE("SplitClipsAtBeatCommand - splits crossing clips on all tracks",
          "[clip][command][split]") {
    resetState();
    TrackId t1 = createTrack("T1");
    TrackId t2 = createTrack("T2");
    ClipId a = createAudio(t1, 0.0, 4.0);  // beats [0, 4] - crosses beat 2
    createAudio(t2, 0.0, 4.0);             // beats [0, 4] - crosses beat 2
    createAudio(t2, 6.0, 2.0);             // beats [6, 8] - entirely after beat 2

    SplitClipsAtBeatCommand cmd(2.0, {}, 120.0);  // empty trackIds = all tracks
    cmd.execute();

    // The two clips crossing beat 2 split; the [6,8] clip is untouched.
    auto clips = ClipManager::getInstance().getArrangementClips();
    REQUIRE(clips.size() == 5);
    REQUIRE(cmd.getCreatedClipIds().size() == 2);

    auto* leftA = ClipManager::getInstance().getClip(a);
    REQUIRE(leftA != nullptr);
    REQUIRE(leftA->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(leftA->placement.lengthBeats == Catch::Approx(2.0));  // [0, 2]

    cmd.undo();
    clips = ClipManager::getInstance().getArrangementClips();
    REQUIRE(clips.size() == 3);
    REQUIRE(ClipManager::getInstance().getClip(a)->placement.lengthBeats == Catch::Approx(4.0));
}

TEST_CASE("SplitClipsAtBeatCommand - clips on the boundary are not split",
          "[clip][command][split]") {
    resetState();
    TrackId t1 = createTrack("T1");
    createAudio(t1, 0.0, 4.0);  // beats [0, 4]

    // Beat 4 is the clip's end (not strictly inside) - no split.
    SplitClipsAtBeatCommand cmd(4.0, {}, 120.0);
    cmd.execute();

    REQUIRE(ClipManager::getInstance().getArrangementClips().size() == 1);
    REQUIRE(cmd.getCreatedClipIds().empty());
}

// ============================================================================
// RippleDeleteRangeCommand
// ============================================================================

TEST_CASE("RippleDeleteRangeCommand - shifts later clips left to close the gap",
          "[clip][command][ripple-delete]") {
    resetState();
    TrackId t1 = createTrack("T1");
    ClipId a = createAudio(t1, 0.0, 4.0);  // beats [0, 4]
    ClipId b = createAudio(t1, 6.0, 2.0);  // beats [6, 8]

    // Delete beats [4, 6] (the empty gap): a is untouched, b shifts left by 2.
    RippleDeleteRangeCommand cmd(4.0, 6.0, {}, 120.0);
    cmd.execute();

    auto* clipA = ClipManager::getInstance().getClip(a);
    auto* clipB = ClipManager::getInstance().getClip(b);
    REQUIRE(clipA != nullptr);
    REQUIRE(clipB != nullptr);
    REQUIRE(clipA->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(clipB->placement.startBeat == Catch::Approx(4.0));  // [6,8] -> [4,6]
    REQUIRE(clipB->placement.lengthBeats == Catch::Approx(2.0));

    cmd.undo();
    REQUIRE(ClipManager::getInstance().getClip(b)->placement.startBeat == Catch::Approx(6.0));
}

TEST_CASE("RippleDeleteRangeCommand - splits a spanning clip and closes the gap",
          "[clip][command][ripple-delete]") {
    resetState();
    TrackId t1 = createTrack("T1");
    ClipId a = createAudio(t1, 0.0, 8.0);  // beats [0, 8]

    // Delete beats [2, 4] from the middle: head [0,2] stays, the tail [4,8]
    // collapses left to [2,6].
    RippleDeleteRangeCommand cmd(2.0, 4.0, {}, 120.0);
    cmd.execute();

    auto clips = ClipManager::getInstance().getArrangementClips();
    REQUIRE(clips.size() == 2);
    auto* head = ClipManager::getInstance().getClip(a);
    REQUIRE(head != nullptr);
    REQUIRE(head->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(head->placement.lengthBeats == Catch::Approx(2.0));

    const ClipInfo* tail = nullptr;
    for (const auto& c : clips)
        if (c.id != a)
            tail = &c;
    REQUIRE(tail != nullptr);
    REQUIRE(tail->placement.startBeat == Catch::Approx(2.0));
    REQUIRE(tail->placement.lengthBeats == Catch::Approx(4.0));

    cmd.undo();
    clips = ClipManager::getInstance().getArrangementClips();
    REQUIRE(clips.size() == 1);
    REQUIRE(ClipManager::getInstance().getClip(a)->placement.lengthBeats == Catch::Approx(8.0));
}

// ============================================================================
// CreateClipCommand
// ============================================================================

TEST_CASE("CreateClipCommand - create MIDI clip", "[clip][command][create]") {
    resetState();
    TrackId track = createTrack();

    CreateClipCommand cmd(ClipType::MIDI, track, BeatPosition{2.0}, BeatDuration{6.0});
    REQUIRE(cmd.canExecute());
    cmd.execute();

    ClipId created = cmd.getCreatedClipId();
    REQUIRE(created != INVALID_CLIP_ID);

    auto* clip = ClipManager::getInstance().getClip(created);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->isMidi());
    REQUIRE(clip->placement.startBeat == Catch::Approx(2.0));
    REQUIRE(clip->placement.lengthBeats == Catch::Approx(6.0));
    REQUIRE(clip->trackId == track);
}

TEST_CASE("CreateClipCommand - undo/redo", "[clip][command][create][undo]") {
    resetState();
    TrackId track = createTrack();

    CreateClipCommand cmd(ClipType::MIDI, track, secondsToBeatPosition(0.0),
                          secondsToBeatDuration(2.0));
    cmd.execute();
    ClipId created = cmd.getCreatedClipId();
    REQUIRE(ClipManager::getInstance().getClip(created) != nullptr);

    cmd.undo();
    REQUIRE(ClipManager::getInstance().getClip(created) == nullptr);

    cmd.execute();
    // Clip should exist again after redo
    // Note: may have a different ID after redo
}

TEST_CASE("CreateClipCommand - a Session clip lands in its slot and undoes out of it",
          "[clip][command][create][session]") {
    resetState();
    TrackId track = createTrack();
    auto& clips = ClipManager::getInstance();

    CreateClipCommand cmd(ClipType::MIDI, track, BeatPosition{0.0}, BeatDuration{4.0}, {},
                          ClipView::Session, ClipOverlapPolicy::PreserveExisting, 2);
    cmd.execute();
    REQUIRE(clips.getClipInSlot(track, 2) == cmd.getCreatedClipId());

    cmd.undo();
    CHECK(clips.getClipInSlot(track, 2) == INVALID_CLIP_ID);
    CHECK(clips.getClipsOnTrack(track).empty());

    cmd.execute();
    CHECK(clips.getClipInSlot(track, 2) == cmd.getCreatedClipId());

    SECTION("An occupied slot or a missing scene is refused") {
        CreateClipCommand occupied(ClipType::MIDI, track, BeatPosition{0.0}, BeatDuration{4.0}, {},
                                   ClipView::Session, ClipOverlapPolicy::PreserveExisting, 2);
        CHECK_FALSE(occupied.canExecute());
        CreateClipCommand noScene(ClipType::MIDI, track, BeatPosition{0.0}, BeatDuration{4.0}, {},
                                  ClipView::Session);
        CHECK_FALSE(noScene.canExecute());
    }
}

TEST_CASE("CreateClipCommand - validation", "[clip][command][create]") {
    resetState();

    SECTION("Cannot create with invalid track") {
        CreateClipCommand cmd(ClipType::MIDI, INVALID_TRACK_ID, secondsToBeatPosition(0.0),
                              secondsToBeatDuration(2.0));
        REQUIRE_FALSE(cmd.canExecute());
    }

    SECTION("Cannot create with zero length") {
        TrackId track = createTrack();
        CreateClipCommand cmd(ClipType::MIDI, track, secondsToBeatPosition(0.0),
                              secondsToBeatDuration(0.0));
        REQUIRE_FALSE(cmd.canExecute());
    }
}

// ============================================================================
// PasteClipCommand
// ============================================================================

TEST_CASE("PasteClipCommand - paste from clipboard", "[clip][command][paste]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createMidi(track, 0.0, 4.0, {0.0, 2.0});

    auto& cm = ClipManager::getInstance();

    // Copy to clipboard
    cm.copyToClipboard({original});
    REQUIRE(cm.hasClipsInClipboard());

    // Paste at time 5.0
    PasteClipCommand cmd(secondsToBeatPosition(5.0));
    REQUIRE(cmd.canExecute());
    cmd.execute();

    const auto& pastedIds = cmd.getPastedClipIds();
    REQUIRE(pastedIds.size() == 1);

    auto* pasted = cm.getClip(pastedIds[0]);
    REQUIRE(pasted != nullptr);
    REQUIRE(pasted->placement.startBeat == Catch::Approx(10.0));
    REQUIRE(pasted->placement.lengthBeats == Catch::Approx(4.0));
    REQUIRE(pasted->trackId == track);
}

TEST_CASE("PasteClipCommand - undo/redo", "[clip][command][paste][undo]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createMidi(track, 0.0, 4.0);

    auto& cm = ClipManager::getInstance();
    cm.copyToClipboard({original});

    PasteClipCommand cmd(secondsToBeatPosition(3.0));
    cmd.execute();
    const auto& pastedIds = cmd.getPastedClipIds();
    REQUIRE(!pastedIds.empty());
    ClipId pastedId = pastedIds[0];
    REQUIRE(cm.getClip(pastedId) != nullptr);

    // Undo removes pasted clip
    cmd.undo();
    REQUIRE(cm.getClip(pastedId) == nullptr);
    // Original untouched
    REQUIRE(cm.getClip(original) != nullptr);
}

TEST_CASE("PasteClipCommand - cannot paste empty clipboard", "[clip][command][paste]") {
    resetState();
    createTrack();

    // Clipboard is empty after reset
    ClipManager::getInstance().clearClipboard();
    PasteClipCommand cmd(secondsToBeatPosition(0.0));
    REQUIRE_FALSE(cmd.canExecute());
}

TEST_CASE("PasteClipCommand - paste multiple clips", "[clip][command][paste]") {
    resetState();
    TrackId track = createTrack();
    ClipId c1 = createMidi(track, 0.0, 4.0);
    ClipId c2 = createMidi(track, 4.0, 2.0);

    auto& cm = ClipManager::getInstance();
    cm.copyToClipboard({c1, c2});

    PasteClipCommand cmd(secondsToBeatPosition(10.0));
    cmd.execute();

    const auto& pastedIds = cmd.getPastedClipIds();
    REQUIRE(pastedIds.size() == 2);

    // Both pasted clips should exist
    for (ClipId id : pastedIds) {
        REQUIRE(cm.getClip(id) != nullptr);
    }
}

TEST_CASE("Paste preserves the enabled flag", "[clip][command][paste]") {
    resetState();
    TrackId track = createTrack();
    ClipId original = createMidi(track, 0.0, 4.0, {0.0});

    auto& cm = ClipManager::getInstance();
    cm.getClip(original)->enabled = false;
    cm.copyToClipboard({original});

    const auto pasted = cm.pasteFromClipboardBeats(16.0, track, ClipView::Arrangement);
    REQUIRE(pasted.size() == 1);
    REQUIRE_FALSE(cm.getClip(pasted.front())->enabled);
}

TEST_CASE("The clipboard holds the last thing copied, clips or notes", "[clip][command][paste]") {
    resetState();
    const TrackId track = createTrack();
    const ClipId clip = createMidi(track, 0.0, 4.0, {0.0});
    auto& cm = ClipManager::getInstance();

    cm.copyNotesToClipboard(clip, {0});
    cm.copyToClipboard({clip});
    CHECK(cm.hasClipsInClipboard());
    CHECK_FALSE(cm.hasNotesInClipboard());

    cm.copyNotesToClipboard(clip, {0});
    CHECK(cm.hasNotesInClipboard());
    CHECK_FALSE(cm.hasClipsInClipboard());
}

TEST_CASE("A Session MIDI clip pastes into the arrangement as its start and one loop",
          "[clip][command][paste]") {
    resetState();
    const TrackId track = createTrack();
    auto& cm = ClipManager::getInstance();
    const ClipId slot = cm.createMidiClipBeats(track, 0.0, 4.0, ClipView::Session);
    auto* clip = cm.getClip(slot);
    REQUIRE(clip != nullptr);
    for (int beat = 0; beat < 8; ++beat) {
        MidiNote note;
        note.noteNumber = 60;
        note.startBeat = beat;
        note.lengthBeats = 0.5;
        note.velocity = 100;
        clip->midiNotes.push_back(note);
    }
    clip->loopEnabled = true;
    MidiClipEdit::restore(*clip, 0.0, 4.0, 4.0);
    clip->setPlacementBeats(0.0, 4.0);

    cm.copyToClipboard({slot});
    const auto pasted = cm.pasteFromClipboardBeats(16.0, track, ClipView::Arrangement);
    REQUIRE(pasted.size() == 1);
    const auto* copy = cm.getClip(pasted.front());
    REQUIRE(copy != nullptr);
    CHECK(copy->placement.startBeat == Catch::Approx(16.0));
    CHECK(copy->placement.lengthBeats == Catch::Approx(8.0));
    for (const auto& note : copy->midiNotes)
        CHECK(ClipOperations::midiNotePlays(*copy, note));
}

// ============================================================================
// resolveOverlaps - a placed clip trims what it lands on (#3664)
// ============================================================================

// A clip placed over others trims them, so one clip has material at each beat (#3664).
TEST_CASE("resolveOverlaps - a clip landing on another trims it", "[clip][overlap][3664]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);

    SECTION("covered end to end, it is deleted") {
        ClipId covered = createAudio(track, 4.0, 4.0);  // [4,8] beats
        ClipId mover = createAudio(track, 16.0, 16.0);  // [16,32] beats
        cm.moveClipBeats(mover, 0.0, 120.0);            // -> [0,16], swallows it

        CHECK(cm.getClip(covered) == nullptr);
        CHECK(cm.getClipsOnTrack(track) == std::vector<ClipId>{mover});
    }

    SECTION("covered at its tail, it ends where the clip begins") {
        ClipId covered = createMidi(track, 0.0, 8.0);  // [0,8] beats
        ClipId mover = createMidi(track, 16.0, 8.0);   // [16,24] beats
        cm.moveClipBeats(mover, 4.0, 120.0);           // -> [4,12]

        CHECK(cm.getClip(covered)->placement.startBeat == Catch::Approx(0.0));
        CHECK(cm.getClip(covered)->placement.lengthBeats == Catch::Approx(4.0));
    }

    SECTION("covered at its head, it starts where the clip ends") {
        ClipId covered = createAudio(track, 8.0, 8.0);  // [8,16] beats
        ClipId mover = createAudio(track, 20.0, 4.0);   // [20,24] beats
        cm.moveClipBeats(mover, 6.0, 120.0);            // -> [6,10]

        CHECK(cm.getClip(covered)->placement.startBeat == Catch::Approx(10.0));
        CHECK(cm.getClip(covered)->placement.lengthBeats == Catch::Approx(6.0));
    }

    SECTION("clips that kept an overlap before are trimmed by a normal drop") {
        ClipId covered = createAudio(track, 0.0, 8.0);
        ClipId mover = createAudio(track, 16.0, 8.0);
        cm.setOverlapPlaysBoth(covered, true);
        cm.setOverlapPlaysBoth(mover, true);
        cm.moveClipBeats(mover, 4.0, 120.0);

        CHECK(cm.getClip(covered)->placement.lengthBeats == Catch::Approx(4.0));
    }

    SECTION("a move keeps the crossfade the clip already had; a resize trims it") {
        ClipId left = createAudio(track, 0.0, 8.0);
        ClipId right = createAudio(track, 16.0, 8.0);
        {
            const ClipManager::KeepingOverlaps keeping;
            cm.moveClipBeats(right, 6.0, 120.0);
        }
        REQUIRE(cm.getCrossfadeAtStart(right).has_value());

        cm.moveClipBeats(right, 5.0, 120.0);
        CHECK(cm.getClip(left)->placement.lengthBeats == Catch::Approx(8.0));
        CHECK(cm.getCrossfadeAtStart(right).has_value());

        cm.resizeClipBeats(right, 10.0, true, 120.0);  // left edge to 3
        CHECK(cm.getClip(left)->placement.lengthBeats == Catch::Approx(3.0));
    }

    SECTION("clips in the same gesture do not trim each other") {
        ClipId first = createAudio(track, 0.0, 4.0);   // [0,4]
        ClipId second = createAudio(track, 4.0, 4.0);  // [4,8]
        {
            const ClipManager::PlacingTogether together({first, second});
            cm.moveClipBeats(first, 2.0, 120.0);  // over where second still sits
            cm.moveClipBeats(second, 6.0, 120.0);
        }

        CHECK(cm.getClip(first)->placement.lengthBeats == Catch::Approx(4.0));
        CHECK(cm.getClip(second)->placement.lengthBeats == Catch::Approx(4.0));
    }

    SECTION("a held placement only restacks") {
        ClipId covered = createAudio(track, 0.0, 8.0);
        ClipId mover = createAudio(track, 16.0, 8.0);
        {
            const ClipManager::OverlapsHeld held;
            cm.moveClipBeats(mover, 4.0, 120.0);
        }

        CHECK(cm.getClip(covered)->placement.lengthBeats == Catch::Approx(8.0));
        CHECK(cm.getClip(mover)->stackOrder > cm.getClip(covered)->stackOrder);
    }

    proj.setTempo(originalTempo);
}

TEST_CASE("resolveOverlaps - a clip dropped inside another splits it around the drop",
          "[clip][overlap][3664]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    auto& cm = ClipManager::getInstance();
    TrackId trackC = createTrack("Long", TrackType::Media);
    TrackId trackS = createTrack("Source", TrackType::Media);

    ClipId longClip = createAudio(trackC, 0.0, 16.0);  // [0,16] beats
    ClipId source = createAudio(trackS, 0.0, 4.0);     // [0,4] beats
    const auto anchor = cm.getClip(longClip)->primaryEvent()->sourceAnchorSamples;

    ClipId dropped = cm.duplicateClipAtBeats(source, 6.0, trackC, 120.0);  // [6,10]
    REQUIRE(dropped != INVALID_CLIP_ID);

    const auto onTrack = cm.getClipsOnTrack(trackC);
    REQUIRE(onTrack.size() == 3);
    const auto* head = cm.getClip(longClip);
    CHECK(head->placement.startBeat == Catch::Approx(0.0));
    CHECK(head->placement.lengthBeats == Catch::Approx(6.0));

    const ClipInfo* tail = nullptr;
    for (const auto id : onTrack)
        if (id != longClip && id != dropped)
            tail = cm.getClip(id);
    REQUIRE(tail != nullptr);
    CHECK(tail->placement.startBeat == Catch::Approx(10.0));
    CHECK(tail->placement.lengthBeats == Catch::Approx(6.0));
    // It reads on from where it was cut, not from the file's start.
    CHECK(tail->primaryEvent()->sourceAnchorSamples > anchor);

    proj.setTempo(originalTempo);
}

TEST_CASE("resolveOverlaps - undo gives back what a move trimmed", "[clip][overlap][3664]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);
    TrackId other = createTrack("Other", TrackType::Media);

    // [0,16] with a note before, under and after where the drop lands.
    ClipId part = createMidi(track, 0.0, 16.0, {2.0, 8.0, 14.0});
    ClipId mover = createMidi(other, 0.0, 4.0);

    SECTION("moved to another track and beat in one step") {
        MoveClipCommand move(mover, BeatPosition{6.0}, 120.0, track);
        move.execute();
        REQUIRE(cm.getClipsOnTrack(track).size() == 3);
        CHECK(cm.getClipsOnTrack(other).empty());
        // The source track is not trimmed on the way.
        CHECK(cm.getClip(mover)->trackId == track);

        move.undo();
        CHECK(cm.getClipsOnTrack(track) == std::vector<ClipId>{part});
        CHECK(cm.getClip(part)->placement.lengthBeats == Catch::Approx(16.0));
        CHECK(cm.getClip(part)->midiNotes.size() == 3);
    }

    SECTION("resized over it") {
        ClipId beside = createMidi(track, 16.0, 4.0);                       // [16,20]
        ResizeClipCommand resize(beside, BeatDuration{12.0}, true, 120.0);  // -> [8,20]
        resize.execute();
        CHECK(cm.getClip(part)->placement.lengthBeats == Catch::Approx(8.0));

        resize.undo();
        CHECK(cm.getClip(part)->placement.lengthBeats == Catch::Approx(16.0));
        CHECK(cm.getClip(beside)->placement.startBeat == Catch::Approx(16.0));
    }

    SECTION("duplicated onto it") {
        DuplicateClipCommand duplicate(mover, BeatPosition{0.0}, track, 120.0);
        duplicate.execute();
        CHECK(cm.getClip(part)->placement.startBeat == Catch::Approx(4.0));

        duplicate.undo();
        CHECK(cm.getClipsOnTrack(track) == std::vector<ClipId>{part});
        CHECK(cm.getClip(part)->placement.startBeat == Catch::Approx(0.0));
    }

    proj.setTempo(originalTempo);
}

TEST_CASE("resolveOverlaps - a gesture's copies are all made before any trims",
          "[clip][overlap][3664]") {
    resetState();
    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);

    // Copying [A][B] one clip-length right: A's copy lands on B, which still has to be copied.
    ClipId a = createAudio(track, 0.0, 4.0);
    ClipId b = createAudio(track, 4.0, 4.0);

    DuplicateClipCommand copyA(a, BeatPosition{4.0}, track, 120.0);
    DuplicateClipCommand copyB(b, BeatPosition{8.0}, track, 120.0);
    copyA.setTrimsUnder(false);
    copyB.setTrimsUnder(false);
    copyA.execute();
    copyB.execute();
    REQUIRE(copyB.getDuplicatedClipId() != INVALID_CLIP_ID);

    TrimUnderClipsCommand trim({&copyA, &copyB});
    trim.execute();
    CHECK(cm.getClip(b) == nullptr);
    CHECK(cm.getClipsOnTrack(track).size() == 3);

    trim.undo();
    CHECK(cm.getClip(b) != nullptr);
    CHECK(cm.getClipsOnTrack(track).size() == 4);

    // Redone, each copy comes back under its id, so steps that named it still find it.
    const ClipId firstCopy = copyA.getDuplicatedClipId();
    copyB.undo();
    copyA.undo();
    copyA.execute();
    copyB.execute();
    CHECK(copyA.getDuplicatedClipId() == firstCopy);
    trim.execute();
    CHECK(cm.getClip(b) == nullptr);
    CHECK(cm.getClipsOnTrack(track).size() == 3);
}

TEST_CASE("resolveOverlaps - a move that trimmed is its own undo step", "[clip][overlap][3664]") {
    resetState();
    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);

    ClipId covered = createAudio(track, 4.0, 4.0);
    ClipId mover = createAudio(track, 16.0, 4.0);

    MoveClipCommand onto(mover, BeatPosition{4.0}, 120.0);
    onto.execute();
    REQUIRE(cm.getClip(covered) == nullptr);

    // Merged, redo would replay only the move away and never delete the covered clip.
    MoveClipCommand away(mover, BeatPosition{20.0}, 120.0);
    away.execute();
    CHECK_FALSE(onto.canMergeWith(&away));
}

TEST_CASE("resolveOverlaps - a leftover shorter than a clip can be is removed",
          "[clip][overlap][3664]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);
    ClipId covered = createAudio(track, 3.0, 1.0);  // [3,4]
    ClipId mover = createAudio(track, 8.0, 3.9);
    cm.moveClipBeats(mover, 0.0, 120.0);  // [0,3.9] leaves a tenth of a beat

    CHECK(cm.getClip(covered) == nullptr);
    proj.setTempo(originalTempo);
}

TEST_CASE("resolveOverlaps - a split's short tail never reaches past the clip",
          "[clip][overlap][3664]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);
    ClipId longClip = createAudio(track, 0.0, 8.0);
    ClipId neighbour = createAudio(track, 8.0, 4.0);
    ClipId mover = createAudio(track, 20.0, 5.9);
    cm.moveClipBeats(mover, 2.0, 120.0);  // [2,7.9] leaves a tenth of a beat inside [0,8]

    CHECK(cm.getClip(longClip)->placement.lengthBeats == Catch::Approx(2.0));
    CHECK(cm.getClip(neighbour)->placement.startBeat == Catch::Approx(8.0));
    CHECK(cm.getClip(neighbour)->placement.lengthBeats == Catch::Approx(4.0));
    CHECK(cm.getClipsOnTrack(track).size() == 3);
    proj.setTempo(originalTempo);
}

TEST_CASE("resolveOverlaps - a paste trims what it lands on", "[clip][overlap][3664]") {
    resetState();
    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);
    ClipId under = createMidi(track, 0.0, 8.0);
    ClipId source = createMidi(track, 16.0, 2.0);
    ClipId second = createMidi(track, 19.0, 2.0);

    cm.copyToClipboard({source, second});
    const auto pasted = cm.pasteFromClipboardBeats(2.0, track);
    REQUIRE(pasted.size() == 2);

    // [2,4] and [5,7] land inside [0,8], leaving [0,2], [4,5] and [7,8].
    CHECK(cm.getClip(under)->placement.lengthBeats == Catch::Approx(2.0));
    CHECK(cm.getClipsOnTrack(track).size() == 7);
    for (const auto id : pasted)
        CHECK(cm.getClip(id)->placement.lengthBeats == Catch::Approx(2.0));
}

TEST_CASE("resolveOverlaps - clips resized together never trim each other",
          "[clip][overlap][3664]") {
    resetState();
    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);
    ClipId a = createMidi(track, 0.0, 4.0);
    ClipId b = createMidi(track, 4.0, 4.0);
    ClipId after = createMidi(track, 8.0, 4.0);
    const std::unordered_set<ClipId> together{a, b};

    ResizeClipCommand growA(a, BeatDuration{6.0}, false, 120.0);
    ResizeClipCommand growB(b, BeatDuration{6.0}, false, 120.0);
    growA.setTogether(together);
    growB.setTogether(together);
    growA.execute();
    growB.execute();

    CHECK(cm.getClip(b)->placement.startBeat == Catch::Approx(4.0));
    CHECK(cm.getClip(b)->placement.lengthBeats == Catch::Approx(6.0));
    // A clip outside the gesture is still trimmed.
    CHECK(cm.getClip(after)->placement.startBeat == Catch::Approx(10.0));
}

TEST_CASE("resolveOverlaps - a clip trimmed away leaves the selection", "[clip][overlap][3664]") {
    resetState();
    auto& cm = ClipManager::getInstance();
    auto& selection = SelectionManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);
    ClipId covered = createMidi(track, 4.0, 2.0);
    ClipId kept = createMidi(track, 12.0, 2.0);
    ClipId mover = createMidi(track, 20.0, 4.0);
    selection.selectClips({covered, kept});

    cm.moveClipBeats(mover, 3.0, 120.0);

    CHECK_FALSE(selection.isClipSelected(covered));
    CHECK(selection.isClipSelected(kept));
    selection.clearSelection();
}

TEST_CASE("Cmd at the drop keeps the overlap, both clips playing", "[clip][overlap][3664]") {
    resetState();
    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);

    SECTION("MIDI: the clip on the right stacks below") {
        ClipId left = createMidi(track, 0.0, 8.0);
        ClipId right = createMidi(track, 16.0, 8.0);

        MoveClipCommand move(right, BeatPosition{4.0}, 120.0);
        move.setKeepsOverlap(true);
        move.execute();

        const auto* l = cm.getClip(left);
        const auto* r = cm.getClip(right);
        CHECK(l->placement.lengthBeats == Catch::Approx(8.0));
        CHECK((l->overlapPlaysBoth && r->overlapPlaysBoth));
        CHECK(clipSitsBelow(*r, *l));

        // Moved again with Cmd and still over it, it stays below.
        MoveClipCommand nudge(right, BeatPosition{5.0}, 120.0);
        nudge.setKeepsOverlap(true);
        nudge.execute();
        CHECK(clipSitsBelow(*cm.getClip(right), *cm.getClip(left)));

        // Moved without Cmd, it keeps the overlap it already had, still below.
        MoveClipCommand plain(right, BeatPosition{6.0}, 120.0);
        plain.execute();
        CHECK(cm.getClip(left)->placement.lengthBeats == Catch::Approx(8.0));
        CHECK(clipSitsBelow(*cm.getClip(right), *cm.getClip(left)));

        plain.undo();
        nudge.undo();
        move.undo();
        CHECK_FALSE(cm.getClip(left)->overlapPlaysBoth);
        CHECK_FALSE(cm.getClip(right)->overlapPlaysBoth);
    }

    SECTION("audio: the overlap crossfades") {
        ClipId left = createAudio(track, 0.0, 8.0);
        ClipId right = createAudio(track, 16.0, 8.0);
        cm.setAutoCrossfade(left, false);
        cm.setAutoCrossfade(right, false);

        ResizeClipCommand grow(left, BeatDuration{18.0}, false, 120.0);  // over [16,18]
        grow.setKeepsOverlap(true);
        grow.execute();

        CHECK(cm.getClip(right)->placement.startBeat == Catch::Approx(16.0));
        const auto fade = cm.getCrossfadeAtStart(right);
        REQUIRE(fade.has_value());
        CHECK(fade->leftClipId == left);
        CHECK(fade->endBeat == Catch::Approx(18.0));
    }

    SECTION("copies keep what they land on") {
        ClipId under = createMidi(track, 0.0, 8.0);
        ClipId source = createMidi(track, 16.0, 4.0);
        DuplicateClipCommand copy(source, BeatPosition{2.0}, track, 120.0);
        copy.setTrimsUnder(false);
        copy.execute();
        TrimUnderClipsCommand keep({&copy});
        keep.setKeepsOverlap(true);
        keep.execute();

        CHECK(cm.getClip(under)->placement.lengthBeats == Catch::Approx(8.0));
        CHECK(cm.getClipsOnTrack(track).size() == 3);
        CHECK(cm.getClip(copy.getDuplicatedClipId())->overlapPlaysBoth);
    }
}

// ============================================================================
// Bounce ranges (#1731)
// ============================================================================

TEST_CASE("Bounce selection range prioritizes time selection over clip selection",
          "[clip][command][bounce]") {
    const std::vector<ClipInfo> selectedClips = {makeBounceClip(4.0, 4.0),
                                                 makeBounceClip(12.0, 6.0)};

    const auto timeRange = resolveBounceSelectionRange({2.0, 10.0}, true, selectedClips);
    REQUIRE(timeRange.startBeats == Catch::Approx(2.0));
    REQUIRE(timeRange.endBeats == Catch::Approx(10.0));

    const auto clipRange = resolveBounceSelectionRange({}, false, selectedClips);
    REQUIRE(clipRange.startBeats == Catch::Approx(4.0));
    REQUIRE(clipRange.endBeats == Catch::Approx(18.0));

    REQUIRE_FALSE(resolveBounceSelectionRange({}, false, {}).isValid());
}

TEST_CASE("Bounce render range keeps beats authoritative through tempo conversion",
          "[clip][command][bounce]") {
    const TestTempoMap tempoMap;
    const auto sourceClip = makeBounceClip(4.0, 12.0);

    SECTION("in-place bounce constrains the selection to the source clip") {
        const auto range = resolveBounceRenderRange(sourceClip, {2.0, 10.0}, &tempoMap, true);

        REQUIRE(range.startBeats == Catch::Approx(4.0));
        REQUIRE(range.endBeats == Catch::Approx(10.0));
        REQUIRE(range.startSeconds == Catch::Approx(9.0));
        REQUIRE(range.endSeconds == Catch::Approx(18.0));
    }

    SECTION("bounce to a new track keeps the requested range intact") {
        const auto range = resolveBounceRenderRange(sourceClip, {2.0, 18.0}, &tempoMap, false);

        REQUIRE(range.startBeats == Catch::Approx(2.0));
        REQUIRE(range.endBeats == Catch::Approx(18.0));
        REQUIRE(range.startSeconds == Catch::Approx(6.0));
        REQUIRE(range.endSeconds == Catch::Approx(30.0));
    }

    SECTION("a non-overlapping in-place selection falls back to the source clip") {
        const auto range = resolveBounceRenderRange(sourceClip, {20.0, 24.0}, &tempoMap, true);

        REQUIRE(range.startBeats == Catch::Approx(4.0));
        REQUIRE(range.endBeats == Catch::Approx(16.0));
    }
}

TEST_CASE("A bounce renders exactly its range", "[clip][command][bounce][3693]") {
    // Two bars at 100 BPM: 8 beats, 4.8 seconds, and nothing rendered past them.
    const BounceRenderRange range{4.0, 12.0, 2.4, 7.2};
    const auto request =
        bounceRenderRequest(range, 3, 9, juce::File("/tmp/bounce.wav"), 24, 48000.0, false);

    CHECK(request.range.start.value == Catch::Approx(4.0));
    CHECK(request.range.end.value == Catch::Approx(12.0));
    REQUIRE(request.tailSeconds.has_value());
    CHECK(*request.tailSeconds == 0.0);
    CHECK(request.trackIds == std::vector<TrackId>{3});
    CHECK(request.clipIds == std::vector<ClipId>{9});
    CHECK_FALSE(request.useTrackEffects);
    CHECK_FALSE(request.useMasterPlugins);
}

static ClipInfo makeSliceClip(double startBeats, double lengthBeats) {
    ClipInfo clip;
    clip.view = ClipView::Arrangement;
    clip.setPlacementBeats(startBeats, lengthBeats);
    test::giveAudioEvent(clip, "slice_source.wav", 30.0);
    return clip;
}

/// Four beats at 120 BPM, two seconds of warp time reading source 0 to 4 s, with markers at
/// source 0, 2, 4 and 8.
static ClipInfo makeWarpedSliceClip() {
    auto clip = makeSliceClip(0.0, 4.0);
    auto& event = *clip.primaryEvent();
    event.interpBpm = 120.0;
    event.speedRatio = 1.0;
    event.autoTempo = false;
    event.warpEnabled = true;
    event.warpMarkers = {{0.0, 0.0}, {2.0, 1.0}, {4.0, 2.0}, {8.0, 8.0}};
    return clip;
}

TEST_CASE("Set 1 Here on a warped clip's left border puts bar 1 on the border",
          "[clip][display][warp][3651]") {
    auto clip = makeWarpedSliceClip();
    auto& event = *clip.primaryEvent();

    SECTION("the border is where the anchor's warp time is") {
        event.setAnchorSeconds(2.0);  // warp time 1 s
    }
    SECTION("the file start plays a second into warp time") {
        event.warpMarkers = {{0.0, 1.0}, {4.0, 5.0}};
        event.setAnchorSeconds(0.0);
    }

    const auto info = ClipDisplayInfo::from(clip, 120.0, 30.0);
    const double border = info.clipEdgeSpan(2.0).first;
    // As the audio editor stores a caught start border: the clip's own start instant.
    event.beatOneSamples = event.secondsToSourceSamples(info.startEdgeSource);
    REQUIRE(event.beatOneSeconds() == event.anchorSeconds());
    REQUIRE(ClipDisplayInfo::from(clip, 120.0, 30.0).beatOnePositionSeconds ==
            Catch::Approx(border));
}

TEST_CASE("A warped loop sits on the axis where playback folds it", "[clip][display][warp][loop]") {
    // Markers (0,0) (2,1) (4,2) (8,8) at 120 BPM: an axis beat is half a warp second.
    auto clip = makeWarpedSliceClip();
    clip.loopEnabled = true;
    auto& event = *clip.primaryEvent();
    event.setLoopStartSeconds(2.0);   // warp 1 s, beat 2
    event.setLoopLengthSeconds(2.0);  // to source 4 s, warp 2 s, beat 4
    event.setAnchorSeconds(3.0);      // warp 1.5 s, beat 3
    const auto info = ClipDisplayInfo::from(clip, 120.0, 30.0);

    REQUIRE(info.loopStartPositionSeconds == Catch::Approx(2.0));
    REQUIRE(info.loopEndPositionSeconds == Catch::Approx(4.0));
    REQUIRE(info.loopPhasePositionSeconds == Catch::Approx(3.0));
    REQUIRE(info.clipEdgeSpan(4.0).first == Catch::Approx(3.0));

    SECTION("the loop drawn where it is moves nothing") {
        const auto edit = info.loopEdit(2.0, 4.0, false);
        REQUIRE(edit.kind == ClipDisplayInfo::LoopEdit::Kind::Move);
        REQUIRE(edit.startSeconds == Catch::Approx(2.0));
    }

    SECTION("a loop end dragged reads the source through the warp") {
        const auto edit = info.loopEdit(2.0, 6.0, false);  // to warp 3 s, source 4 2/3 s
        REQUIRE(edit.kind == ClipDisplayInfo::LoopEdit::Kind::Source);
        REQUIRE(edit.lengthSeconds == Catch::Approx(2.0 + 2.0 / 3.0));
        REQUIRE(info.loopEdit(2.0, 6.0, true).lengthBeats ==
                Catch::Approx(2.0 * (2.0 + 2.0 / 3.0)));
    }

    SECTION("a loop moved along the warp keeps its ends where they were drawn") {
        const auto edit = info.loopEdit(4.0, 6.0, false);  // warp 2 to 3 s
        REQUIRE(edit.kind == ClipDisplayInfo::LoopEdit::Kind::Source);
        REQUIRE(edit.startSeconds == Catch::Approx(4.0));
        REQUIRE(edit.lengthSeconds == Catch::Approx(2.0 / 3.0));
    }

    SECTION("a phase dragged to an axis position plays the audio under it") {
        REQUIRE(info.loopPhaseAt(3.0) == Catch::Approx(1.0));
        REQUIRE(info.loopPhaseAt(5.0) == Catch::Approx(1.0));  // a cycle later
    }

    SECTION("Set 1 Here on the loop's start border puts bar 1 there") {
        event.beatOneSamples = event.secondsToSourceSamples(info.startEdgeSource);
        REQUIRE(ClipDisplayInfo::from(clip, 120.0, 30.0).beatOnePositionSeconds ==
                Catch::Approx(3.0));
    }

    SECTION("the arrangement draws one cycle of the loop, bounded by the warp map") {
        const auto cycle = daw::ui::loopCycleMarkers(event.warpMarkers, 1.0, 2.0);
        REQUIRE(cycle.size() == 2);
        REQUIRE(cycle.front().sourceTime == Catch::Approx(2.0));
        REQUIRE(cycle.back().sourceTime == Catch::Approx(4.0));
        const auto wider = daw::ui::loopCycleMarkers(event.warpMarkers, 0.5, 3.0);
        REQUIRE(wider.size() == 4);
        REQUIRE(wider.front().sourceTime == Catch::Approx(1.0));
        REQUIRE(wider.back().sourceTime == Catch::Approx(4.0 + 4.0 / 6.0));
    }
}

TEST_CASE("A looped clip's start border is its phase within the loop", "[clip][display][3651]") {
    auto clip = makeSliceClip(0.0, 4.0);
    clip.loopEnabled = true;
    auto& event = *clip.primaryEvent();
    event.setLoopStartSeconds(1.0);
    event.setLoopLengthSeconds(2.0);
    event.setAnchorSeconds(4.5);  // wraps to 1.5 s into the loop
    const auto info = ClipDisplayInfo::from(clip, 120.0, 30.0);
    REQUIRE(info.startEdgeSource == Catch::Approx(2.5));
    REQUIRE(info.sourceToTimeline(info.startEdgeSource) ==
            Catch::Approx(info.clipEdgeSpan(4.0).first));
}

TEST_CASE("Slicing to a Drum Grid makes no empty slice", "[clip][command][slice][3654]") {
    // 100 BPM: a beat is 0.6 s, which no binary fraction holds exactly.
    constexpr double bpm = 100.0;
    const auto clip = makeSliceClip(2.0, 8.0);
    const double clipStart = clip.getTimelineStart(bpm);
    const double clipEnd = clip.getTimelineEnd(bpm);

    SECTION("at the grid, a slice per line and none of no length") {
        for (const double gridBeats : {0.25, 1.0 / 3.0}) {
            const auto slices = drumGridSlicesAtGrid(clip, gridBeats, bpm);
            CHECK(slices.size() == static_cast<size_t>(std::llround(8.0 / gridBeats)));
            REQUIRE_FALSE(slices.empty());
            CHECK(slices.front().clipBeat == Catch::Approx(0.0));
            for (const auto& slice : slices)
                CHECK(slice.sourceEnd - slice.sourceStart ==
                      Catch::Approx(gridBeats * 60.0 / bpm).epsilon(1.0e-6));
        }
    }

    SECTION("at warp markers, cut to what the clip plays") {
        // The clip plays source 0 to 4.8 s; the outer markers sit past both ends.
        const std::vector<WarpMarker> markers{{-1.0, -1.0}, {1.0, 1.0}, {2.5, 2.5}, {6.0, 6.0}};
        const auto slices = drumGridSlicesAtMarkers(clip, markers, bpm);
        REQUIRE(slices.size() == 3);
        CHECK(slices[0].sourceStart == Catch::Approx(0.0));
        CHECK(slices[0].clipBeat == Catch::Approx(0.0));
        CHECK(slices[1].sourceStart == Catch::Approx(1.0));
        CHECK(slices[2].sourceEnd == Catch::Approx(clipEnd - clipStart));
    }

    SECTION("a marker on the clip's end makes no slice after it") {
        const std::vector<WarpMarker> markers{{0.0, 0.0}, {2.0, 2.0}, {4.8, 4.8}, {9.0, 9.0}};
        const auto slices = drumGridSlicesAtMarkers(clip, markers, bpm);
        CHECK(slices.size() == 2);
    }

    SECTION("at warp markers of a warped clip, cut and placed where the warp plays them") {
        const auto warped = makeWarpedSliceClip();
        const auto slices =
            drumGridSlicesAtMarkers(warped, warped.primaryEvent()->warpMarkers, 120.0);
        REQUIRE(slices.size() == 2);
        CHECK(slices[0].clipBeat == Catch::Approx(0.0));
        CHECK(slices[1].sourceStart == Catch::Approx(2.0));
        CHECK(slices[1].sourceEnd == Catch::Approx(4.0));
        CHECK(slices[1].clipBeat == Catch::Approx(2.0));
    }

    SECTION("at the grid of a warped clip, each slice reads what the warp plays there") {
        const auto slices = drumGridSlicesAtGrid(makeWarpedSliceClip(), 1.0, 120.0);
        REQUIRE(slices.size() == 4);
        for (size_t i = 0; i < slices.size(); ++i) {
            CHECK(slices[i].sourceStart == Catch::Approx(static_cast<double>(i)));
            CHECK(slices[i].sourceEnd == Catch::Approx(static_cast<double>(i + 1)));
            CHECK(slices[i].clipBeat == Catch::Approx(static_cast<double>(i)));
        }
    }
}

TEST_CASE("BounceInPlaceReplacement preserves unselected source and undo restores it",
          "[clip][command][bounce][undo]") {
    resetState();
    auto& clipManager = ClipManager::getInstance();
    const auto trackId = createTrack();
    const auto sourceClipId = clipManager.createMidiClipBeats(trackId, 0.0, 16.0);
    const auto* sourceClip = clipManager.getClip(sourceClipId);
    REQUIRE(sourceClip != nullptr);

    BounceInPlaceReplacement replacement;
    replacement.setOriginalClip(*sourceClip);
    const BounceRenderRange range{4.0, 12.0, 2.0, 6.0};
    REQUIRE(replacement.replace(clipManager, sourceClipId, range, "bounced.wav", 120.0));

    const auto bouncedClipId = replacement.getNewClipId();
    const auto* bouncedClip = clipManager.getClip(bouncedClipId);
    REQUIRE(bouncedClip != nullptr);
    REQUIRE(bouncedClip->isAudio());
    REQUIRE(bouncedClip->placement.startBeat == Catch::Approx(4.0));
    REQUIRE(bouncedClip->placement.lengthBeats == Catch::Approx(8.0));

    const auto* leftSource = clipManager.getClip(sourceClipId);
    REQUIRE(leftSource != nullptr);
    REQUIRE(leftSource->isMidi());
    REQUIRE(leftSource->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(leftSource->placement.lengthBeats == Catch::Approx(4.0));

    bool foundRightSource = false;
    for (const auto clipId : clipManager.getClipsOnTrack(trackId)) {
        const auto* clip = clipManager.getClip(clipId);
        if (clip == nullptr || clipId == sourceClipId || clipId == bouncedClipId)
            continue;
        REQUIRE(clip->isMidi());
        REQUIRE(clip->placement.startBeat == Catch::Approx(12.0));
        REQUIRE(clip->placement.lengthBeats == Catch::Approx(4.0));
        foundRightSource = true;
    }
    REQUIRE(foundRightSource);

    replacement.undo(clipManager);

    const auto clipsAfterUndo = clipManager.getClipsOnTrack(trackId);
    REQUIRE(clipsAfterUndo.size() == 1);
    const auto* restoredClip = clipManager.getClip(sourceClipId);
    REQUIRE(restoredClip != nullptr);
    REQUIRE(restoredClip->isMidi());
    REQUIRE(restoredClip->placement.startBeat == Catch::Approx(0.0));
    REQUIRE(restoredClip->placement.lengthBeats == Catch::Approx(16.0));
}

// ============================================================================
// BounceTrackRangeCommand - what a track plays over a range, clips or none (#3633)
// ============================================================================

static TrackId createInstrumentTrack(const char* name = "Synth") {
    const auto trackId = createTrack(name);
    DeviceInfo synth;
    synth.name = "Synth";
    synth.pluginId = "synth";
    synth.isInstrument = true;
    REQUIRE(TrackManager::getInstance().addDeviceToTrack(trackId, synth) != INVALID_DEVICE_ID);
    return trackId;
}

static juce::File renderedBounceFile() {
    auto file = juce::File::createTempFile(".wav");
    file.replaceWithText("rendered");
    return file;
}

TEST_CASE("A track bounce refuses a track with nothing to bounce",
          "[clip][command][bounce][3633]") {
    resetState();
    const auto synth = createInstrumentTrack();
    const auto audio = createTrack("Audio");
    const BounceRange range{4.0, 12.0};
    using Target = TrackBounceTarget;

    // An instrument plays without clips, so its track bounces either way.
    CHECK(BounceTrackRangeCommand::refusal(synth, range, Target::InPlace).isEmpty());
    CHECK(BounceTrackRangeCommand::refusal(synth, range, Target::NewTrack).isEmpty());

    CHECK(BounceTrackRangeCommand::refusal(audio, range, Target::NewTrack).isNotEmpty());
    createAudio(audio, 10.0, 4.0);
    CHECK(BounceTrackRangeCommand::refusal(audio, range, Target::NewTrack).isEmpty());
    CHECK(BounceTrackRangeCommand::refusal(audio, range, Target::InPlace).isNotEmpty());

    CHECK(BounceTrackRangeCommand::refusal(synth, {8.0, 8.0}, Target::NewTrack).isNotEmpty());
    CHECK(BounceTrackRangeCommand::refusal(MASTER_TRACK_ID, range, Target::NewTrack).isNotEmpty());
    TrackManager::getInstance().getTrack(synth)->frozen = true;
    CHECK(BounceTrackRangeCommand::refusal(synth, range, Target::InPlace).isNotEmpty());
}

TEST_CASE("A whole-track bounce covers the selection, the loop or the track's clips",
          "[clip][command][bounce][2068]") {
    resetState();
    auto& tracks = TrackManager::getInstance();
    const auto audio = createTrack("Audio");
    createAudio(audio, 12.0, 6.0);
    createAudio(audio, 4.0, 2.0);
    const auto other = createTrack("Other");
    createAudio(other, 0.0, 40.0);

    const auto check = [](const TrackBounceRange& bounce, TrackBounceExtent extent, double start,
                          double end) {
        CHECK(bounce.extent == extent);
        CHECK(bounce.range.startBeats == Catch::Approx(start));
        CHECK(bounce.range.endBeats == Catch::Approx(end));
    };

    SECTION("the clips on the track, gaps included, and no other track's") {
        check(resolveTrackBounceRange(audio, {}, {}), TrackBounceExtent::Content, 4.0, 18.0);
    }

    SECTION("a time selection wins over the loop, and the loop over the clips") {
        check(resolveTrackBounceRange(audio, {5.0, 9.0}, {0.0, 8.0}),
              TrackBounceExtent::TimeSelection, 5.0, 9.0);
        check(resolveTrackBounceRange(audio, {}, {0.0, 8.0}), TrackBounceExtent::Loop, 0.0, 8.0);
    }

    SECTION("a group covers its children's clips") {
        const auto group = createTrack("Group", TrackType::Group);
        tracks.addTrackToGroup(audio, group);
        check(resolveTrackBounceRange(group, {}, {}), TrackBounceExtent::Content, 4.0, 18.0);
    }

    SECTION("a track keying a sidechain adds nothing to the range") {
        DeviceInfo compressor;
        compressor.name = "Compressor";
        compressor.pluginId = "compressor";
        compressor.sidechain.type = SidechainConfig::Type::Audio;
        compressor.sidechain.sourceTrackId = other;
        REQUIRE(tracks.addDeviceToTrack(audio, compressor) != INVALID_DEVICE_ID);
        check(resolveTrackBounceRange(audio, {}, {}), TrackBounceExtent::Content, 4.0, 18.0);
    }

    SECTION("a track with no clips has no range, so its bounce is refused") {
        const auto synth = createInstrumentTrack();
        const auto bounce = resolveTrackBounceRange(synth, {}, {});
        CHECK_FALSE(bounce.range.isValid());
        CHECK(BounceTrackRangeCommand::refusal(synth, bounce.range, TrackBounceTarget::NewTrack)
                  .isNotEmpty());
    }
}

TEST_CASE("Bouncing and joining by render leave a recording running",
          "[clip][command][bounce][join][3781]") {
    resetState();
    const auto audio = createTrack("Audio");
    // A gap between them, so the join needs a render.
    const auto left = createAudio(audio, 0.0, 4.0);
    const auto right = createAudio(audio, 8.0, 4.0);
    test::TestAudioEngine engine;
    engine.playing = true;
    engine.recording = true;

    CHECK(
        bounceTracksInApp({audio}, {0.0, 12.0}, TrackBounceTarget::NewTrack, &engine).isNotEmpty());
    const auto join = joinClipsInApp({left, right}, &engine, 120.0);
    CHECK(join.joined == INVALID_CLIP_ID);
    CHECK(join.refusal.isNotEmpty());

    CHECK(engine.stopCalls == 0);
    CHECK(ClipManager::getInstance().getClip(left) != nullptr);
    CHECK(ClipManager::getInstance().getClip(right) != nullptr);
}

TEST_CASE("A track bounce renders the whole track over its range",
          "[clip][command][bounce][3633]") {
    resetState();
    auto& tracks = TrackManager::getInstance();
    const auto group = createTrack("Group", TrackType::Group);
    const auto child = createInstrumentTrack("Child");
    tracks.addTrackToGroup(child, group);
    const juce::File destination("/tmp/track-bounce.wav");
    const BounceRange range{2.0, 10.0};

    SECTION("in place: the instrument alone, every clip on the track") {
        const auto request = trackBounceRenderRequest(child, range, TrackBounceTarget::InPlace,
                                                      destination, 24, 48000.0);
        CHECK(request.trackIds == std::vector<TrackId>{child});
        CHECK(request.clipIds.empty());
        CHECK_FALSE(request.useTrackEffects);
        CHECK(request.stemTrackId == INVALID_TRACK_ID);
        CHECK(request.range.start.value == Catch::Approx(2.0));
        CHECK(request.range.end.value == Catch::Approx(10.0));
        REQUIRE(request.tailSeconds.has_value());
        CHECK(*request.tailSeconds == 0.0);
    }

    SECTION("to a new track: the group's output, its child included") {
        CHECK(
            BounceTrackRangeCommand::refusal(group, range, TrackBounceTarget::NewTrack).isEmpty());
        const auto request = trackBounceRenderRequest(group, range, TrackBounceTarget::NewTrack,
                                                      destination, 24, 48000.0);
        CHECK(std::ranges::find(request.trackIds, group) != request.trackIds.end());
        CHECK(std::ranges::find(request.trackIds, child) != request.trackIds.end());
        CHECK(request.clipIds.empty());
        CHECK(request.useTrackEffects);
        CHECK_FALSE(request.useMasterPlugins);
        CHECK(request.stemTrackId == group);
    }
}

TEST_CASE("A track bounce to a new track renders the tracks keying its sidechains",
          "[clip][command][bounce][3633]") {
    resetState();
    auto& tracks = TrackManager::getInstance();
    const auto bass = createInstrumentTrack("Bass");
    const auto kick = createTrack("Kick");
    DeviceInfo compressor;
    compressor.name = "Compressor";
    compressor.pluginId = "compressor";
    compressor.sidechain.type = SidechainConfig::Type::Audio;
    compressor.sidechain.sourceTrackId = kick;
    REQUIRE(tracks.addDeviceToTrack(bass, compressor) != INVALID_DEVICE_ID);

    const BounceRange range{0.0, 4.0};
    const juce::File destination("/tmp/track-bounce.wav");
    const auto toNewTrack = trackBounceRenderRequest(bass, range, TrackBounceTarget::NewTrack,
                                                     destination, 24, 48000.0);
    CHECK(std::ranges::find(toNewTrack.trackIds, kick) != toNewTrack.trackIds.end());
    CHECK(toNewTrack.stemTrackId == bass);

    // In place renders no effect, so no key.
    const auto inPlace =
        trackBounceRenderRequest(bass, range, TrackBounceTarget::InPlace, destination, 24, 48000.0);
    CHECK(inPlace.trackIds == std::vector<TrackId>{bass});
}

TEST_CASE("A track bounce in place replaces the range and undo restores it",
          "[clip][command][bounce][undo][3633]") {
    resetState();
    auto& clipManager = ClipManager::getInstance();
    const auto synth = createInstrumentTrack();
    const auto midi = createMidi(synth, 0.0, 16.0);
    const auto file = renderedBounceFile();

    BounceTrackRangeCommand cmd(synth, {4.0, 12.0}, TrackBounceTarget::InPlace, file);
    cmd.execute();

    const auto bounced = cmd.getNewClipId();
    const auto* clip = clipManager.getClip(bounced);
    REQUIRE(clip != nullptr);
    CHECK(clip->isAudio());
    CHECK(clip->trackId == synth);
    CHECK(clip->placement.startBeat == Catch::Approx(4.0));
    CHECK(clip->placement.lengthBeats == Catch::Approx(8.0));

    std::vector<std::pair<double, double>> midiPieces;
    for (const auto id : clipManager.getClipsOnTrack(synth))
        if (const auto* piece = clipManager.getClip(id); piece != nullptr && piece->isMidi())
            midiPieces.emplace_back(piece->placement.startBeat, piece->placement.endBeat());
    std::ranges::sort(midiPieces);
    REQUIRE(midiPieces.size() == 2);
    CHECK(midiPieces[0].first == Catch::Approx(0.0));
    CHECK(midiPieces[0].second == Catch::Approx(4.0));
    CHECK(midiPieces[1].first == Catch::Approx(12.0));
    CHECK(midiPieces[1].second == Catch::Approx(16.0));

    cmd.undo();
    REQUIRE(clipManager.getClipsOnTrack(synth).size() == 1);
    REQUIRE(clipManager.getClip(midi) != nullptr);
    CHECK(clipManager.getClip(midi)->placement.lengthBeats == Catch::Approx(16.0));

    cmd.execute();
    CHECK(clipManager.getClip(bounced) != nullptr);
    file.deleteFile();
}

TEST_CASE("A track bounce to a new track adds one after the source and undo removes it",
          "[clip][command][bounce][undo][3633]") {
    resetState();
    auto& tracks = TrackManager::getInstance();
    auto& clipManager = ClipManager::getInstance();
    const auto synth = createInstrumentTrack();
    const auto after = createTrack("After");
    const auto file = renderedBounceFile();
    const auto trackCount = tracks.getTracks().size();

    BounceTrackRangeCommand cmd(synth, {2.0, 6.0}, TrackBounceTarget::NewTrack, file);
    cmd.execute();

    const auto* clip = clipManager.getClip(cmd.getNewClipId());
    REQUIRE(clip != nullptr);
    CHECK(clip->placement.startBeat == Catch::Approx(2.0));
    CHECK(clip->placement.lengthBeats == Catch::Approx(4.0));
    const auto newTrack = clip->trackId;
    CHECK(newTrack != synth);
    CHECK(tracks.getTracks().size() == trackCount + 1);
    CHECK(tracks.getTrackIndex(newTrack) == tracks.getTrackIndex(synth) + 1);
    CHECK(tracks.getTrackIndex(after) == tracks.getTrackIndex(newTrack) + 1);
    CHECK(clipManager.getClipsOnTrack(synth).empty());

    cmd.undo();
    CHECK(tracks.getTrack(newTrack) == nullptr);
    CHECK(tracks.getTracks().size() == trackCount);

    cmd.execute();
    CHECK(tracks.getTrack(newTrack) != nullptr);
    file.deleteFile();
}

// ============================================================================
// FlattenClipStackCommand - fold overlapping MIDI clips into one (#2003)
// ============================================================================

TEST_CASE("FlattenClipStackCommand - commits what the stack plays into one clip",
          "[clip][command][flatten][overlap]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);
    auto& defaults = proj.getMutableProjectInfo().defaults;
    const bool originalPlaysBoth = defaults.overlapPlaysBoth;
    const juce::ScopeGuard restoreProjectState{
        [&proj, &defaults, originalTempo, originalPlaysBoth] {
            defaults.overlapPlaysBoth = originalPlaysBoth;
            proj.setTempo(originalTempo);
        }};
    defaults.overlapPlaysBoth = false;

    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);

    // [0,16] with notes at 2, 8 and 14; the drop covers [6,10], so the note at
    // 8 is the one nobody hears.
    ClipId part = createMidi(track, 0.0, 16.0, {2.0, 8.0, 14.0});
    ClipId dropped = INVALID_CLIP_ID;
    {
        // A stack is an overlap kept on purpose, which a held placement makes.
        const ClipManager::OverlapsHeld held;
        dropped = cm.createMidiClipBeats(track, 6.0, 4.0, ClipView::Arrangement,
                                         ClipOverlapPolicy::ResolveOverlaps);
    }
    REQUIRE(dropped != INVALID_CLIP_ID);
    // One note inside the dropped clip, at timeline beat 7.
    cm.addMidiNote(dropped, {72, 100, 1.0, 1.0});

    SECTION("top wins: the covered note is not carried over") {
        FlattenClipStackCommand cmd(dropped);
        cmd.execute();

        // One clip left, spanning the whole stack.
        const auto onTrack = cm.getClipsOnTrack(track);
        REQUIRE(onTrack.size() == 1);
        const auto* merged = cm.getClip(dropped);
        REQUIRE(merged != nullptr);
        CHECK(merged->placement.startBeat == Catch::Approx(0.0));
        CHECK(merged->placement.lengthBeats == Catch::Approx(16.0));
        CHECK_FALSE(merged->loopEnabled);

        // Notes at 2 and 14 from the part, 7 from the drop. The part's note at
        // 8 was silent under the drop, so flattening drops it too.
        REQUIRE(merged->midiNotes.size() == 3);
        CHECK(merged->midiNotes[0].startBeat == Catch::Approx(2.0));
        CHECK(merged->midiNotes[1].startBeat == Catch::Approx(7.0));
        CHECK(merged->midiNotes[2].startBeat == Catch::Approx(14.0));

        SECTION("and undo puts the stack back") {
            cmd.undo();
            CHECK(cm.getClipsOnTrack(track).size() == 2);
            const auto* restored = cm.getClip(part);
            REQUIRE(restored != nullptr);
            CHECK(restored->midiNotes.size() == 3);
        }
    }

    SECTION("play both: every note is carried over") {
        // The switch is on the clip now, not on the app.
        cm.setOverlapPlaysBoth(dropped, true);

        FlattenClipStackCommand cmd(dropped);
        cmd.execute();

        const auto* merged = cm.getClip(dropped);
        REQUIRE(merged != nullptr);
        REQUIRE(merged->midiNotes.size() == 4);
        CHECK(merged->midiNotes[1].startBeat == Catch::Approx(7.0));
        CHECK(merged->midiNotes[2].startBeat == Catch::Approx(8.0));

        // Each member numbered its notes from 1, and the merged clip keeps them apart (#3541).
        std::set<EventId> ids;
        for (const auto& note : merged->midiNotes)
            ids.insert(note.id);
        CHECK(ids.size() == merged->midiNotes.size());
        CHECK(*ids.rbegin() < merged->midi().nextEventId);
    }
}

TEST_CASE("FlattenClipStackCommand - only offers itself when there is a stack to fold",
          "[clip][command][flatten][overlap]") {
    resetState();
    auto& proj = ProjectManager::getInstance();
    const double originalTempo = proj.getCurrentProjectInfo().tempo;
    proj.setTempo(120.0);

    auto& cm = ClipManager::getInstance();
    TrackId track = createTrack("Track", TrackType::Media);

    SECTION("abutting clips are not a stack") {
        ClipId a = createMidi(track, 0.0, 8.0, {0.0});
        createMidi(track, 8.0, 8.0, {0.0});
        CHECK(FlattenClipStackCommand::collectStack(a).empty());
    }

    SECTION("an audio clip in the way refuses - that is what Bounce is for") {
        ClipId midi = createMidi(track, 0.0, 16.0, {0.0});
        ClipId audio = createAudio(track, 4.0, 8.0);
        const ClipManager::OverlapsHeld held;
        cm.moveClipBeats(audio, 8.0, 120.0);
        CHECK(FlattenClipStackCommand::collectStack(midi).empty());
    }

    SECTION("a chain of overlaps folds in one go") {
        const ClipManager::OverlapsHeld held;
        ClipId a = createMidi(track, 0.0, 16.0, {0.0});
        ClipId b = cm.createMidiClipBeats(track, 12.0, 16.0, ClipView::Arrangement,
                                          ClipOverlapPolicy::ResolveOverlaps);
        ClipId c = cm.createMidiClipBeats(track, 24.0, 16.0, ClipView::Arrangement,
                                          ClipOverlapPolicy::ResolveOverlaps);
        // a[0,16] over b[12,28] over c[24,40]: a and c never touch.
        const auto stack = FlattenClipStackCommand::collectStack(a);
        CHECK(stack.size() == 3);
        CHECK(std::find(stack.begin(), stack.end(), c) != stack.end());
        juce::ignoreUnused(b);
    }

    proj.setTempo(originalTempo);
}

TEST_CASE("No gesture puts a clip on a track that takes none", "[clip][command][session]") {
    // The arrangement refused these and Session View did not: a clip that landed
    // on a group or an aux never sounded, because the compiler does not read
    // their lanes (#3228). Automation clips live on lanes and never come here.
    resetState();
    auto& cm = ClipManager::getInstance();
    const TrackId media = createTrack();
    const ClipId source = cm.createMidiClipBeats(media, 0.0, 8.0, ClipView::Session);
    cm.setClipSceneIndex(source, 0);

    for (const auto type : {TrackType::Group, TrackType::Aux}) {
        INFO("track type " << getTrackTypeName(type));
        const TrackId closed = createTrack("Closed", type);

        MoveSessionClipCommand move(source, closed, 1);
        CHECK_FALSE(move.canExecute());

        CHECK_FALSE(DuplicateClipCommand::forSessionSlot(source, closed, 1)->canExecute());

        CreateClipCommand create(ClipType::MIDI, closed, BeatPosition{0.0}, BeatDuration{4.0}, "",
                                 ClipView::Session, ClipOverlapPolicy::PreserveExisting, 1);
        CHECK_FALSE(create.canExecute());

        cm.copyToClipboard({source});
        CHECK(cm.pasteFromClipboardBeats(0.0, closed, ClipView::Session, 1).empty());
        CHECK(cm.getClipsOnTrack(closed).empty());
    }

    // The same four still land on a track that does take them.
    const TrackId other = createTrack("Other");
    CHECK(MoveSessionClipCommand(source, other, 1).canExecute());
    CHECK(DuplicateClipCommand::forSessionSlot(source, other, 1)->canExecute());
    CHECK(CreateClipCommand(ClipType::MIDI, other, BeatPosition{0.0}, BeatDuration{4.0}, "",
                            ClipView::Session, ClipOverlapPolicy::PreserveExisting, 1)
              .canExecute());
    cm.copyToClipboard({source});
    CHECK(cm.pasteFromClipboardBeats(0.0, other, ClipView::Session, 1).size() == 1);
}

// ============================================================================
// A left-trimmed MIDI clip keeps what it plays
// ============================================================================

namespace {

/// A two-bar clip at bar 9 trimmed a bar into its notes, with a preset loop region.
ClipId createTrimmedMidiClip(TrackId track) {
    auto& cm = ClipManager::getInstance();
    const ClipId clipId = cm.createMidiClipBeats(track, 32.0, 8.0, ClipView::Arrangement);
    auto* clip = cm.getClip(clipId);
    for (int i = 0; i < 12; ++i) {
        MidiNote note;
        note.noteNumber = 60 + i;
        note.startBeat = static_cast<double>(i);
        note.lengthBeats = 0.5;
        clip->midiNotes.push_back(note);
    }
    magda::test::setMidiStart(*clip, 4.0);
    magda::test::setMidiLoopLength(*clip, 8.0);
    return clipId;
}

/// The content beat heard at each half beat of the clip, from @p firstBeat on the timeline.
std::vector<double> heardFrom(ClipId clipId, double firstBeat) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    std::vector<double> heard;
    for (double beat = 0.0; beat < clip->placement.lengthBeats; beat += 0.5)
        heard.push_back(
            ClipOperations::contentBeatAtTimelineBeat(*clip, firstBeat + beat, 120.0).value_or(-1));
    return heard;
}

void requireSameContent(const std::vector<double>& actual, const std::vector<double>& expected) {
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i)
        REQUIRE(actual[i] == Catch::Approx(expected[i]));
}

}  // namespace

TEST_CASE("A trimmed MIDI clip with no loop region plays the same notes with its loop on and off",
          "[clip][midi][loop]") {
    resetState();
    const TrackId track = createTrack();
    auto& cm = ClipManager::getInstance();
    const ClipId clipId = createTrimmedMidiClip(track);
    magda::test::setMidiLoopLength(*cm.getClip(clipId), 0.0);
    const auto before = heardFrom(clipId, 32.0);
    REQUIRE(before.front() == Catch::Approx(4.0));

    cm.setClipLoopEnabled(clipId, true, 120.0);
    requireSameContent(heardFrom(clipId, 32.0), before);

    cm.setClipLoopEnabled(clipId, false, 120.0);
    requireSameContent(heardFrom(clipId, 32.0), before);
}

TEST_CASE("A pasted MIDI clip keeps its trim", "[clip][midi][paste]") {
    resetState();
    const TrackId track = createTrack();
    auto& cm = ClipManager::getInstance();
    const ClipId clipId = createTrimmedMidiClip(track);

    cm.copyToClipboard({clipId});
    const auto pasted = cm.pasteFromClipboardBeats(48.0, track, ClipView::Arrangement);
    REQUIRE(pasted.size() == 1);
    requireSameContent(heardFrom(pasted.front(), 48.0), heardFrom(clipId, 32.0));
}

TEST_CASE("A range copied from a MIDI clip plays what the range played", "[clip][midi][paste]") {
    resetState();
    const TrackId track = createTrack();
    auto& cm = ClipManager::getInstance();
    const ClipId clipId = createTrimmedMidiClip(track);

    for (const bool looped : {false, true}) {
        cm.setClipLoopEnabled(clipId, looped, 120.0);
        cm.copyBeatRangeToClipboard(34.0, 38.0, {track}, 120.0);
        const auto pasted = cm.pasteFromClipboardBeats(48.0, track, ClipView::Arrangement);
        REQUIRE(pasted.size() == 1);

        const auto expected = heardFrom(clipId, 34.0);
        const auto actual = heardFrom(pasted.front(), 48.0);
        REQUIRE(actual.size() == 8);
        for (size_t i = 0; i < actual.size(); ++i)
            REQUIRE(actual[i] == Catch::Approx(expected[i]));
        cm.deleteClip(pasted.front());
    }
}

TEST_CASE("The audio editor works a beat-mode clip in its own beats at any project tempo",
          "[clip][display][bpm][tempo][waveform]") {
    resetState();
    const auto track = createTrack("Audio", TrackType::Media);
    const auto clipId = createAudio(track, 0.0, 16.0);
    auto& clips = ClipManager::getInstance();
    magda::test::setSourceDuration(*clips.getClip(clipId), 10.0, 48000.0);
    auto* event = primaryEventOf(clips.getClip(clipId));
    REQUIRE(event != nullptr);
    // At 96 BPM a source beat is 0.625 s, a whole number of samples.
    REQUIRE(event->adoptBpm(96.0, Provenance::User));
    event->setBeatMode(true);
    REQUIRE(event->autoTempo);
    clips.getClip(clipId)->loopEnabled = true;
    event->setLoopStartSeconds(0.0);
    event->setLoopLengthBeats(8.0);

    const auto infoAt = [&](double projectBpm) {
        return ClipDisplayInfo::from(*clips.getClip(clipId), projectBpm, 10.0);
    };

    for (const double projectBpm : {120.0, 133.0}) {
        const auto info = infoAt(projectBpm);
        REQUIRE(info.musical);
        REQUIRE(info.loopLengthSeconds == 8.0);
        REQUIRE(info.fileExtentTimeline() == 16.0);
    }

    SECTION("A loop drawn from beat 1 to beat 7 commits six beats") {
        const auto edit = infoAt(133.0).loopEdit(1.0, 7.0, true);
        REQUIRE(edit.kind == ClipDisplayInfo::LoopEdit::Kind::Musical);
        REQUIRE(edit.startSeconds == 0.625);
        REQUIRE(edit.lengthBeats == 6.0);

        SetMusicalClipLoopRangeCommand cmd(clipId, edit.startSeconds, edit.lengthBeats);
        cmd.execute();
        REQUIRE(primaryEventOf(clips.getClip(clipId))->loopLengthBeats() == 6.0);
        for (const double projectBpm : {120.0, 133.0}) {
            const auto shown = infoAt(projectBpm);
            REQUIRE(shown.loopStartPositionSeconds == 1.0);
            REQUIRE(shown.loopEndPositionSeconds == 7.0);
        }
    }

    SECTION("A loop dragged whole moves without a new length") {
        const auto edit = infoAt(133.0).loopEdit(2.0, 10.0, true);
        REQUIRE(edit.kind == ClipDisplayInfo::LoopEdit::Kind::Move);
        REQUIRE(edit.startSeconds == 1.25);
    }

    SECTION("Set 1 Here on beat 3 reads beat 3 back at any project tempo") {
        clips.setAudioBeatOne(clipId, infoAt(133.0).timelineToSource(3.0));
        for (const double projectBpm : {120.0, 133.0})
            REQUIRE(infoAt(projectBpm).beatOnePositionSeconds == 3.0);
    }

    SECTION("A free clip's axis stays in seconds") {
        primaryEventOf(clips.getClip(clipId))->setBeatMode(false);
        const auto info = infoAt(120.0);
        REQUIRE_FALSE(info.musical);
        REQUIRE(info.fileExtentTimeline() == 10.0);
        const auto edit = info.loopEdit(1.0, 3.0, false);
        REQUIRE(edit.kind == ClipDisplayInfo::LoopEdit::Kind::Source);
        REQUIRE(edit.lengthSeconds == 2.0);
    }
}
