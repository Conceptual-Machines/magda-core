// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "FileDropImport.hpp"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <memory>

#include "core/ChordProgressionConverter.hpp"
#include "core/ClipCommands.hpp"
#include "core/ClipManager.hpp"
#include "core/MidiChordMarkers.hpp"
#include "core/MidiFileReader.hpp"
#include "core/TempoUtils.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/TrackTypes.hpp"
#include "core/UndoManager.hpp"
#include "project/ProjectManager.hpp"
#include "ui/utils/AudioFileTypes.hpp"

namespace magda {

namespace {

double projectTempo() {
    const double tempo = ProjectManager::getInstance().getCurrentProjectInfo().tempo;
    return isValidBpm(tempo) ? tempo : DEFAULT_BPM;
}

double audioFileSeconds(juce::AudioFormatManager& formats, const juce::File& file) {
    if (const auto reader = std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(file));
        reader != nullptr && reader->sampleRate > 0.0)
        return static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    return 4.0;
}

/** @brief A MIDI track's clip length in beats, rounded up to whole bars. */
double midiClipBeats(const daw::ImportedMidiFile& imported, const daw::ImportedMidiTrack& list) {
    double lengthBeats = imported.lengthBeats;
    if (lengthBeats <= 0.0)
        lengthBeats = list.endBeat;
    if (lengthBeats <= 0.0)
        lengthBeats = 4.0;
    return std::ceil(lengthBeats / imported.beatsInBar) * imported.beatsInBar;
}

juce::String midiClipName(const juce::File& midiFile, const daw::ImportedMidiTrack& list,
                          int listIdx, int listCount) {
    auto name = list.name.isNotEmpty() ? list.name : midiFile.getFileNameWithoutExtension();
    if (listCount > 1)
        name += " " + juce::String(listIdx + 1);
    return name;
}

TrackId createMediaTrack(const juce::String& name, TrackId insertAfter = INVALID_TRACK_ID) {
    auto create = std::make_unique<CreateTrackCommand>(TrackType::Media, name, insertAfter);
    auto* createPtr = create.get();
    UndoManager::getInstance().executeCommand(std::move(create));
    return createPtr->getCreatedTrackId();
}

void refuseDrop(const juce::String& why) {
    juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Drop Failed", why);
}

/**
 * @brief Leaves out the kinds @p track refuses and says so. False when nothing is left.
 *
 * Asked of the track-type table (TrackTypes.hpp): a Media track takes both kinds, and a mixed
 * drop still imports what the track takes (#2172).
 */
bool keepAcceptedKinds(const TrackInfo& track, juce::StringArray& audioFiles,
                       juce::StringArray& midiFiles) {
    if (!audioFiles.isEmpty() && !track.acceptsUserClip(ClipType::Audio)) {
        if (midiFiles.isEmpty()) {
            refuseDrop("Audio clips cannot be placed on this track.");
            return false;
        }
        refuseDrop("Audio clips cannot be placed on this track, so only the MIDI was imported.");
        audioFiles.clear();
    }

    if (!midiFiles.isEmpty() && !track.acceptsUserClip(ClipType::MIDI)) {
        if (audioFiles.isEmpty()) {
            refuseDrop("MIDI clips cannot be placed on this track.");
            return false;
        }
        refuseDrop("MIDI clips cannot be placed on this track, so only the audio was imported.");
        midiFiles.clear();
    }
    return !audioFiles.isEmpty() || !midiFiles.isEmpty();
}

void importAudioFiles(const juce::StringArray& audioFiles, TrackId targetTrackId, double dropBeat,
                      double tempo) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    CompoundOperationScope scope("Import Audio Files");

    const auto secondsToBeats = [tempo](double seconds) { return seconds * tempo / 60.0; };
    TrackId lastNewTrack = INVALID_TRACK_ID;
    double nextBeat = dropBeat;

    for (const auto& filePath : audioFiles) {
        const juce::File audioFile(filePath);
        if (!audioFile.existsAsFile())
            continue;

        TrackId clipTrackId = targetTrackId;
        if (clipTrackId == INVALID_TRACK_ID) {
            clipTrackId = createMediaTrack(audioFile.getFileNameWithoutExtension(), lastNewTrack);
            if (clipTrackId == INVALID_TRACK_ID)
                continue;
            lastNewTrack = clipTrackId;
        }

        // On an existing track the clip lands at the drop point and trims what is beneath.
        const double seconds = audioFileSeconds(formats, audioFile);
        const auto policy = targetTrackId == INVALID_TRACK_ID ? ClipOverlapPolicy::PreserveExisting
                                                              : ClipOverlapPolicy::ResolveOverlaps;
        UndoManager::getInstance().executeCommand(std::make_unique<CreateClipCommand>(
            ClipType::Audio, clipTrackId, BeatPosition{nextBeat},
            BeatDuration{secondsToBeats(seconds)}, filePath.toStdString(), ClipView::Arrangement,
            policy));

        if (targetTrackId != INVALID_TRACK_ID)
            nextBeat += secondsToBeats(seconds + 0.5);
    }

    if (lastNewTrack != INVALID_TRACK_ID)
        TrackManager::getInstance().setSelectedTrack(lastNewTrack);
}

/** @brief Fills @p clip from @p list, with chords from the file's CHORD: markers. */
void fillMidiClip(ClipInfo& clip, const juce::File& midiFile, const daw::ImportedMidiTrack& list,
                  const juce::String& name, double dropBeat, double lengthBeats) {
    clip.midi().sourceFilePath = midiFile.getFullPathName();
    clip.midiNotes = list.notes;
    clip.midiCCData = list.controllers;
    clip.midiPitchBendData = list.pitchBends;
    clip.midiProgramChangeData = list.programChanges;
    clip.setPlacementBeats(dropBeat, lengthBeats);
    clip.name = name;

    // chordGroup ties each chord's voicing notes to it, as for a progression made in-app.
    for (const auto& marker : daw::readChordMarkers(midiFile)) {
        ClipInfo::ChordAnnotation ann;
        ann.beatPosition = marker.beatPosition;
        ann.lengthBeats = marker.lengthBeats;
        ann.chordName = marker.chordName;

        const int groupId = clip.nextChordGroupId++;
        bool linkedAny = false;
        for (auto& note : clip.midiNotes) {
            if (note.startBeat >= ann.beatPosition &&
                note.startBeat < ann.beatPosition + ann.lengthBeats) {
                note.chordGroup = groupId;
                linkedAny = true;
            }
        }
        ann.chordGroup = linkedAny ? groupId : 0;
        clip.chordAnnotations.push_back(ann);
    }
}

void importMidiFiles(const juce::StringArray& midiFiles, TrackId targetTrackId, double dropBeat,
                     double tempo) {
    CompoundOperationScope scope("Import MIDI Files");

    for (const auto& filePath : midiFiles) {
        const juce::File midiFile(filePath);
        if (!midiFile.existsAsFile())
            continue;

        const auto imported = daw::readMidiTracks(midiFile, tempo);
        if (!imported || imported->tracks.empty())
            continue;

        // A progression dropped on empty space goes onto the chord track, made on demand.
        const bool isProgression = !daw::readChordMarkers(midiFile).empty();
        const int listCount = static_cast<int>(imported->tracks.size());
        const bool createNewTracks = listCount > 1 || targetTrackId == INVALID_TRACK_ID;

        for (int listIdx = 0; listIdx < listCount; ++listIdx) {
            const auto& list = imported->tracks[static_cast<size_t>(listIdx)];
            const double lengthBeats = midiClipBeats(*imported, list);
            const auto name = midiClipName(midiFile, list, listIdx, listCount);

            TrackId clipTrackId = targetTrackId;
            if (isProgression && targetTrackId == INVALID_TRACK_ID)
                clipTrackId = ensureChordTrackWithSeparator();
            else if (createNewTracks)
                clipTrackId = createMediaTrack(name);
            if (clipTrackId == INVALID_TRACK_ID)
                continue;

            auto cmd = std::make_unique<CreateClipCommand>(
                ClipType::MIDI, clipTrackId, BeatPosition{dropBeat}, BeatDuration{lengthBeats},
                juce::String{}, ClipView::Arrangement, ClipOverlapPolicy::ResolveOverlaps);
            auto* cmdPtr = cmd.get();
            UndoManager::getInstance().executeCommand(std::move(cmd));

            const ClipId clipId = cmdPtr->getCreatedClipId();
            auto* clip =
                clipId == INVALID_CLIP_ID ? nullptr : ClipManager::getInstance().getClip(clipId);
            if (clip == nullptr)
                continue;
            fillMidiClip(*clip, midiFile, list, name, dropBeat, lengthBeats);

            // A .mid with no CHORD: markers still becomes chords on the chord track, by the
            // detection the piano roll's button runs. Other tracks keep their notes unread.
            if (clip->chordAnnotations.empty() && !clip->midiNotes.empty()) {
                if (const auto* clipTrack = TrackManager::getInstance().getTrack(clipTrackId);
                    clipTrack != nullptr &&
                    traitsOf(clipTrack->type).userClips == UserClipAcceptance::Progressions)
                    annotateChordsFromNotes(*clip);
            }

            ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId);
        }
    }
}

}  // namespace

bool hasClipFiles(const juce::StringArray& files) {
    return std::ranges::any_of(files,
                               [](const auto& f) { return isAudioFile(f) || isMidiFile(f); });
}

std::vector<FileDropGhost> clipFileDropGhosts(const juce::StringArray& files, double tempoBPM) {
    const double tempo = isValidBpm(tempoBPM) ? tempoBPM : DEFAULT_BPM;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    std::vector<FileDropGhost> ghosts;
    for (const auto& f : files) {
        const juce::File file(f);
        if (isAudioFile(f)) {
            ghosts.push_back({file.getFileNameWithoutExtension(),
                              audioFileSeconds(formats, file) * tempo / 60.0});
            continue;
        }
        if (!isMidiFile(f))
            continue;

        const auto imported = daw::readMidiTracks(file, tempo);
        if (!imported || imported->tracks.empty()) {
            ghosts.push_back({file.getFileNameWithoutExtension(), 4.0 * tempo / 60.0});
            continue;
        }
        const int listCount = static_cast<int>(imported->tracks.size());
        for (int listIdx = 0; listIdx < listCount; ++listIdx) {
            const auto& list = imported->tracks[static_cast<size_t>(listIdx)];
            ghosts.push_back(
                {midiClipName(file, list, listIdx, listCount), midiClipBeats(*imported, list)});
        }
    }
    return ghosts;
}

void importClipFiles(const juce::StringArray& files, TrackId targetTrackId, double dropBeat) {
    juce::StringArray audioFiles, midiFiles;
    for (const auto& filePath : files) {
        if (isMidiFile(filePath))
            midiFiles.add(filePath);
        else if (isAudioFile(filePath))
            audioFiles.add(filePath);
    }

    if (targetTrackId != INVALID_TRACK_ID) {
        const auto* track = TrackManager::getInstance().getTrack(targetTrackId);
        if (track == nullptr || !keepAcceptedKinds(*track, audioFiles, midiFiles))
            return;
    }

    const double tempo = projectTempo();
    if (!audioFiles.isEmpty())
        importAudioFiles(audioFiles, targetTrackId, dropBeat, tempo);
    if (!midiFiles.isEmpty())
        importMidiFiles(midiFiles, targetTrackId, dropBeat, tempo);
}

}  // namespace magda
