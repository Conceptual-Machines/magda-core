// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../MidiClipTestAccess.hpp"
#include "AudioClipTestHelpers.hpp"
#include "magda/daw/core/AutomationManager.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/project/ProjectInfo.hpp"
#include "magda/daw/project/serialization/DawProjectArchive.hpp"
#include "magda/daw/project/serialization/DawProjectValidator.hpp"
#include "magda/daw/project/serialization/DawProjectXmlAdapter.hpp"
#include "magda/daw/project/serialization/NativeProjectDocumentAdapter.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

using namespace magda;

namespace {

void clearProjectManagers() {
    AutomationManager::getInstance().clearAll();
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
}

juce::File createTempDawProjectFile() {
    return juce::File::getCurrentWorkingDirectory().getNonexistentChildFile(
        "magda-dawproject-archive", ".dawproject");
}

juce::String readZipTextEntry(juce::ZipFile& zip, const juce::String& entryName) {
    const auto index = zip.getIndexOfFileName(entryName, false);
    REQUIRE(index >= 0);
    std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(index));
    REQUIRE(stream != nullptr);
    return stream->readEntireStreamAsString();
}

}  // namespace

TEST_CASE("NativeProjectDocumentAdapter captures current manager state",
          "[project][serialization][document]") {
    clearProjectManagers();

    ProjectInfo info;
    info.name = "Adapter Capture";
    info.tempo = 132.0;

    auto trackId = TrackManager::getInstance().createTrack("Keys", TrackType::Media);
    auto clipId = ClipManager::getInstance().createMidiClipBeats(trackId, 4.0, 2.0);
    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    clip->name = "Phrase";
    clip->midiNotes.push_back(MidiNote{64, 96, 0.0, 0.5});

    auto document = NativeProjectDocumentAdapter::captureCurrentProject(info);

    REQUIRE(document.info.name == "Adapter Capture");
    REQUIRE(document.info.tempo == 132.0);
    REQUIRE(document.tracks.size() == 2);
    REQUIRE(document.tracks[0].name == "Keys");
    REQUIRE(document.tracks[1].id == MASTER_TRACK_ID);
    REQUIRE(document.tracks[1].type == TrackType::Master);
    REQUIRE(document.clips.size() == 1);
    REQUIRE(document.clips[0].name == "Phrase");
    REQUIRE(document.clips[0].midiNotes.size() == 1);

    clearProjectManagers();
}

TEST_CASE("DawProjectXmlAdapter roundtrips transport tracks and arrangement clips",
          "[project][serialization][dawproject]") {
    ProjectDocument document;
    document.info.name = "DAWproject Test";
    document.info.version = "0.test";
    document.info.tempo = 149.0;
    document.info.timeSignatureNumerator = 7;
    document.info.timeSignatureDenominator = 8;

    TrackInfo track;
    track.id = 10;
    track.name = "Bass";
    track.colour = juce::Colour(0xffa2eabf);
    track.volume = 0.75f;
    track.pan = -0.25f;
    document.tracks.push_back(track);

    ClipInfo midiClip;
    midiClip.id = 20;
    midiClip.trackId = track.id;
    midiClip.name = "Hook";
    midiClip.setMidiContent();
    midiClip.setPlacementBeats(1.0, 4.0);
    midiClip.midiNotes.push_back(MidiNote{65, 100, 0.0, 0.25});
    midiClip.midiNotes.push_back(MidiNote{53, 80, 1.5, 2.5});
    // A 2-beat pattern looping across the 4-beat clip (beats-domain loop).
    midiClip.loopEnabled = true;
    magda::test::setMidiLoopStart(midiClip, 0.0);
    magda::test::setMidiLoopLength(midiClip, 2.0);
    document.clips.push_back(midiClip);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("<Project"));
    REQUIRE(xml.contains("version=\"1.0\""));
    // A track carrying a MIDI clip is a "notes" track even with no instrument,
    // so importing DAWs (Bitwig) don't mistake it for an audio track.
    REQUIRE(xml.contains("contentType=\"notes\""));
    REQUIRE(xml.contains("<Notes"));
    REQUIRE(xml.contains("key=\"65\""));

    juce::String validationError;
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));
    REQUIRE(validationError.isEmpty());

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    REQUIRE(error.isEmpty());

    REQUIRE(imported.info.tempo == 149.0);
    REQUIRE(imported.info.timeSignatureNumerator == 7);
    REQUIRE(imported.info.timeSignatureDenominator == 8);
    REQUIRE(imported.tracks.size() == 1);
    REQUIRE(imported.tracks[0].name == "Bass");
    REQUIRE(imported.tracks[0].colour == juce::Colour(0xffa2eabf));
    REQUIRE(imported.clips.size() == 1);
    REQUIRE(imported.clips[0].name == "Hook");
    REQUIRE(imported.clips[0].placement.startBeat == 1.0);
    REQUIRE(imported.clips[0].placement.lengthBeats == 4.0);
    REQUIRE(imported.clips[0].midiNotes.size() == 2);
    REQUIRE(imported.clips[0].midiNotes[0].noteNumber == 65);

    // MIDI loop region round-trips in beats.
    REQUIRE(xml.contains("loopEnd=\"2.0\""));
    REQUIRE(imported.clips[0].loopEnabled);
    REQUIRE(imported.clips[0].midiFold().loopStartBeats == 0.0);
    REQUIRE(imported.clips[0].midiFold().loopLengthBeats == 2.0);
}

TEST_CASE("DawProjectXmlAdapter roundtrips track volume and pan automation",
          "[project][serialization][dawproject][automation]") {
    ProjectDocument document;
    document.info.name = "Automation Test";
    document.info.version = "0.automation";
    document.info.tempo = 120.0;

    TrackInfo track;
    track.id = 1;
    track.name = "Automated";
    track.volume = 1.0f;
    track.pan = 0.0f;
    document.tracks.push_back(track);

    AutomationLaneInfo volumeLane;
    volumeLane.id = 1;
    volumeLane.target = ControlTarget::trackVolume(track.id);
    volumeLane.type = AutomationLaneType::Absolute;
    volumeLane.paramName = "Volume";
    volumeLane.absolutePoints.push_back(AutomationPoint{1, 0.0, 0.75, AutomationCurveType::Linear});
    volumeLane.absolutePoints.push_back(AutomationPoint{2, 4.0, 0.5, AutomationCurveType::Step});
    document.automationLanes.push_back(volumeLane);

    AutomationLaneInfo panLane;
    panLane.id = 2;
    panLane.target = ControlTarget::trackPan(track.id);
    panLane.type = AutomationLaneType::Absolute;
    panLane.paramName = "Pan";
    panLane.absolutePoints.push_back(AutomationPoint{3, 0.0, 0.5, AutomationCurveType::Linear});
    panLane.absolutePoints.push_back(AutomationPoint{4, 2.0, 1.0, AutomationCurveType::Linear});
    document.automationLanes.push_back(panLane);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("<Points"));
    REQUIRE(xml.contains("parameter=\"volume1\""));
    REQUIRE(xml.contains("parameter=\"pan1\""));
    REQUIRE(xml.contains("interpolation=\"hold\""));

    juce::String validationError;
    INFO(validationError);
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    REQUIRE(error.isEmpty());
    REQUIRE(imported.automationLanes.size() == 2);

    const AutomationLaneInfo* importedVolume = nullptr;
    const AutomationLaneInfo* importedPan = nullptr;
    for (const auto& lane : imported.automationLanes) {
        if (lane.target.kind == ControlTarget::Kind::TrackVolume)
            importedVolume = &lane;
        else if (lane.target.kind == ControlTarget::Kind::TrackPan)
            importedPan = &lane;
    }

    REQUIRE(importedVolume != nullptr);
    REQUIRE(importedVolume->absolutePoints.size() == 2);
    REQUIRE(importedVolume->absolutePoints[0].beatPosition == Catch::Approx(0.0));
    REQUIRE(importedVolume->absolutePoints[0].value == Catch::Approx(0.75));
    REQUIRE(importedVolume->absolutePoints[1].beatPosition == Catch::Approx(4.0));
    REQUIRE(importedVolume->absolutePoints[1].value == Catch::Approx(0.5));
    REQUIRE(importedVolume->absolutePoints[1].curveType == AutomationCurveType::Step);

    REQUIRE(importedPan != nullptr);
    REQUIRE(importedPan->absolutePoints.size() == 2);
    REQUIRE(importedPan->absolutePoints[0].beatPosition == Catch::Approx(0.0));
    REQUIRE(importedPan->absolutePoints[0].value == Catch::Approx(0.5));
    REQUIRE(importedPan->absolutePoints[1].beatPosition == Catch::Approx(2.0));
    REQUIRE(importedPan->absolutePoints[1].value == Catch::Approx(1.0));
}

TEST_CASE("DawProjectXmlAdapter roundtrips group track hierarchy",
          "[project][serialization][dawproject][groups]") {
    ProjectDocument document;
    document.info.name = "Group Test";
    document.info.version = "0.groups";
    document.info.tempo = 120.0;

    TrackInfo group;
    group.id = 1;
    group.name = "Drum Bus";
    group.type = TrackType::Group;
    group.childIds = {2, 3};

    TrackInfo kick;
    kick.id = 2;
    kick.name = "Kick";
    kick.parentId = group.id;

    TrackInfo snare;
    snare.id = 3;
    snare.name = "Snare";
    snare.parentId = group.id;

    document.tracks.push_back(group);
    document.tracks.push_back(kick);
    document.tracks.push_back(snare);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("contentType=\"tracks\""));

    auto root = juce::parseXML(xml);
    REQUIRE(root != nullptr);
    auto* structure = root->getChildByName("Structure");
    REQUIRE(structure != nullptr);

    int rootTrackCount = 0;
    const juce::XmlElement* groupElement = nullptr;
    for (auto* trackElement : structure->getChildWithTagNameIterator("Track")) {
        ++rootTrackCount;
        if (trackElement->getStringAttribute("name") == "Drum Bus")
            groupElement = trackElement;
    }
    REQUIRE(rootTrackCount == 1);
    REQUIRE(groupElement != nullptr);

    int childTrackCount = 0;
    for (auto* childElement : groupElement->getChildWithTagNameIterator("Track")) {
        ++childTrackCount;
        REQUIRE(childElement->getStringAttribute("name").isNotEmpty());
    }
    REQUIRE(childTrackCount == 2);

    juce::String validationError;
    INFO(validationError);
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    REQUIRE(error.isEmpty());
    REQUIRE(imported.tracks.size() == 3);

    const TrackInfo* importedGroup = nullptr;
    const TrackInfo* importedKick = nullptr;
    const TrackInfo* importedSnare = nullptr;
    for (const auto& track : imported.tracks) {
        if (track.name == "Drum Bus")
            importedGroup = &track;
        else if (track.name == "Kick")
            importedKick = &track;
        else if (track.name == "Snare")
            importedSnare = &track;
    }

    REQUIRE(importedGroup != nullptr);
    REQUIRE(importedGroup->type == TrackType::Group);
    REQUIRE(importedGroup->childIds.size() == 2);
    REQUIRE(importedKick != nullptr);
    REQUIRE(importedSnare != nullptr);
    REQUIRE(importedKick->parentId == importedGroup->id);
    REQUIRE(importedSnare->parentId == importedGroup->id);
    REQUIRE(importedGroup->childIds[0] == importedKick->id);
    REQUIRE(importedGroup->childIds[1] == importedSnare->id);
}

TEST_CASE("DawProjectXmlAdapter roundtrips session clip scenes",
          "[project][serialization][dawproject][scenes]") {
    ProjectDocument document;
    document.info.name = "Session Test";
    document.info.version = "0.session";
    document.info.tempo = 120.0;
    document.info.scenes = {
        {101, "Intro", 0xFF112233}, {102, "Build", 0xFF445566}, {103, "Drop", 0xFF778899}};
    document.info.nextSceneId = 104;

    TrackInfo track;
    track.id = 1;
    track.name = "Launcher";
    document.tracks.push_back(track);

    ClipInfo sessionClip;
    sessionClip.id = 10;
    sessionClip.trackId = track.id;
    sessionClip.name = "Slot Pattern";
    sessionClip.view = ClipView::Session;
    sessionClip.sceneIndex = 2;
    sessionClip.setMidiContent();
    sessionClip.setPlacementBeats(12.0, 4.0);
    sessionClip.loopEnabled = true;
    magda::test::setMidiLoopStart(sessionClip, 0.0);
    magda::test::setMidiLoopLength(sessionClip, 4.0);
    sessionClip.midiNotes.push_back(MidiNote{60, 100, 0.0, 1.0});
    document.clips.push_back(sessionClip);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("<Scenes>"));
    REQUIRE(xml.contains("<Scene"));
    REQUIRE(xml.contains("<ClipSlot"));
    REQUIRE(xml.contains("track=\"track1\""));

    auto root = juce::parseXML(xml);
    REQUIRE(root != nullptr);
    auto* scenes = root->getChildByName("Scenes");
    REQUIRE(scenes != nullptr);
    REQUIRE(scenes->getNumChildElements() == 3);
    auto* scene = scenes->getChildElement(2);
    REQUIRE(scene != nullptr);
    REQUIRE(scene->getStringAttribute("id") == "magdaScene103");
    REQUIRE(scene->getStringAttribute("name") == "Drop");
    REQUIRE(scene->getStringAttribute("color") == "#778899");
    auto* sceneLanes = scene->getChildByName("Lanes");
    REQUIRE(sceneLanes != nullptr);
    auto* slot = sceneLanes->getChildByName("ClipSlot");
    REQUIRE(slot != nullptr);
    REQUIRE(slot->getStringAttribute("track") == "track1");
    auto* clip = slot->getChildByName("Clip");
    REQUIRE(clip != nullptr);
    REQUIRE(clip->getStringAttribute("name") == "Slot Pattern");
    REQUIRE(clip->getDoubleAttribute("time") == Catch::Approx(0.0));

    juce::String validationError;
    INFO(validationError);
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    REQUIRE(error.isEmpty());
    REQUIRE(imported.clips.size() == 1);
    REQUIRE(imported.clips[0].name == "Slot Pattern");
    REQUIRE(imported.clips[0].view == ClipView::Session);
    REQUIRE(imported.clips[0].sceneIndex == 2);
    REQUIRE(imported.clips[0].trackId == imported.tracks[0].id);
    REQUIRE(imported.clips[0].placement.startBeat == Catch::Approx(0.0));
    REQUIRE(imported.clips[0].placement.lengthBeats == Catch::Approx(4.0));
    REQUIRE(imported.clips[0].loopEnabled);
    REQUIRE(imported.clips[0].midiFold().loopLengthBeats == Catch::Approx(4.0));
    REQUIRE(imported.clips[0].midiNotes.size() == 1);
    REQUIRE(imported.clips[0].midiNotes[0].noteNumber == 60);
    REQUIRE(imported.info.scenes == document.info.scenes);
    REQUIRE(imported.info.nextSceneId == 104);
}

TEST_CASE("DawProjectValidator validates vendored project and metadata schemas",
          "[project][serialization][dawproject][validation]") {
    juce::String error;
    REQUIRE(DawProjectValidator::validateMetadataXml("<MetaData><Title>Song</Title></MetaData>",
                                                     error));
    REQUIRE(error.isEmpty());

    REQUIRE_FALSE(DawProjectValidator::validateProjectXml("<Project/>", error));
    REQUIRE(error.isNotEmpty());
}

TEST_CASE("DawProjectArchive writes validates and reads dawproject archives",
          "[project][serialization][dawproject][archive]") {
    ProjectDocument document;
    document.info.name = "Archive Test";
    document.info.version = "0.archive";
    document.info.tempo = 111.0;

    TrackInfo track;
    track.id = 1;
    track.name = "Lead";
    document.tracks.push_back(track);

    ClipInfo clip;
    clip.id = 1;
    clip.trackId = track.id;
    clip.name = "Line";
    clip.setMidiContent();
    clip.setPlacementBeats(2.0, 3.0);
    clip.midiNotes.push_back(MidiNote{72, 90, 0.0, 1.0});
    document.clips.push_back(clip);

    auto file = createTempDawProjectFile();
    juce::String error;
    const auto wroteArchive = DawProjectArchive::writeToFile(file, document, error);
    INFO(error);
    REQUIRE(wroteArchive);
    REQUIRE(error.isEmpty());
    REQUIRE(file.existsAsFile());

    juce::ZipFile zip(file);
    auto projectXml = readZipTextEntry(zip, "project.xml");
    auto metadataXml = readZipTextEntry(zip, "metadata.xml");
    REQUIRE(DawProjectValidator::validateProjectXml(projectXml, error));
    REQUIRE(DawProjectValidator::validateMetadataXml(metadataXml, error));
    REQUIRE(metadataXml.contains("<Title>Archive Test</Title>"));

    ProjectDocument imported;
    REQUIRE(DawProjectArchive::readFromFile(file, imported, error));
    REQUIRE(error.isEmpty());
    REQUIRE(imported.info.tempo == 111.0);
    REQUIRE(imported.tracks.size() == 1);
    REQUIRE(imported.tracks[0].name == "Lead");
    REQUIRE(imported.clips.size() == 1);
    REQUIRE(imported.clips[0].name == "Line");
    REQUIRE(imported.clips[0].midiNotes.size() == 1);
    REQUIRE(imported.clips[0].midiNotes[0].noteNumber == 72);

    file.deleteFile();
}

TEST_CASE("DawProjectArchive roundtrips the whole MetaData block",
          "[project][serialization][dawproject][archive][metadata]") {
    ProjectDocument document;
    document.info.name = "Credited Project";
    for (const auto& field : kProjectMetadataFields)
        document.info.metadata.*field.member = juce::String("value-") + field.key;

    auto file = createTempDawProjectFile();
    juce::String error;
    REQUIRE(DawProjectArchive::writeToFile(file, document, error));

    juce::ZipFile zip(file);
    const auto metadataXml = readZipTextEntry(zip, "metadata.xml");

    // metaData is an xs:sequence, so validating a fully populated block is also
    // what asserts the elements come out in the order MetaData.xsd declares.
    INFO(metadataXml);
    REQUIRE(DawProjectValidator::validateMetadataXml(metadataXml, error));

    ProjectDocument imported;
    REQUIRE(DawProjectArchive::readFromFile(file, imported, error));
    for (const auto& field : kProjectMetadataFields) {
        INFO(field.key);
        REQUIRE(imported.info.metadata.*field.member == juce::String("value-") + field.key);
    }

    // <Title> is the only name a DAWproject archive carries, so it names the
    // imported project as well: "Credited Project" has nowhere to go.
    REQUIRE(imported.info.name == "value-title");

    file.deleteFile();
}

TEST_CASE("An uncredited project exports a Title and nothing else",
          "[project][serialization][dawproject][archive][metadata]") {
    ProjectDocument document;
    document.info.name = "Uncredited";

    auto file = createTempDawProjectFile();
    juce::String error;
    REQUIRE(DawProjectArchive::writeToFile(file, document, error));

    juce::ZipFile zip(file);
    const auto metadataXml = readZipTextEntry(zip, "metadata.xml");
    REQUIRE(DawProjectValidator::validateMetadataXml(metadataXml, error));

    auto parsed = juce::parseXML(metadataXml);
    REQUIRE(parsed != nullptr);
    REQUIRE(parsed->getNumChildElements() == 1);
    REQUIRE(parsed->getFirstChildElement()->hasTagName("Title"));
    REQUIRE(parsed->getFirstChildElement()->getAllSubText() == "Uncredited");

    ProjectDocument imported;
    REQUIRE(DawProjectArchive::readFromFile(file, imported, error));
    REQUIRE(imported.info.name == "Uncredited");

    // The project name filled <Title> on the way out, so it comes back as the
    // title. Nothing else was invented on either leg.
    REQUIRE(imported.info.metadata.title == "Uncredited");
    auto exceptTitle = imported.info.metadata;
    exceptTitle.title = {};
    REQUIRE(exceptTitle.isEmpty());

    file.deleteFile();
}

TEST_CASE("A song title outranks the project name in metadata.xml",
          "[project][serialization][dawproject][archive][metadata]") {
    ProjectDocument document;
    document.info.name = "blue_v7";
    document.info.metadata.title = "Blue";

    auto file = createTempDawProjectFile();
    juce::String error;
    REQUIRE(DawProjectArchive::writeToFile(file, document, error));

    juce::ZipFile zip(file);
    REQUIRE(readZipTextEntry(zip, "metadata.xml").contains("<Title>Blue</Title>"));

    ProjectDocument imported;
    REQUIRE(DawProjectArchive::readFromFile(file, imported, error));
    REQUIRE(imported.info.metadata.title == "Blue");
    REQUIRE(imported.info.name == "Blue");

    file.deleteFile();
}

TEST_CASE("ProjectSerializer exports and stages dawproject archives",
          "[project][serialization][dawproject][serializer]") {
    clearProjectManagers();

    ProjectInfo info;
    info.name = "Serializer DAWproject";
    info.version = "0.serializer";
    info.tempo = 126.0;

    auto trackId = TrackManager::getInstance().createTrack("Arp", TrackType::Media);
    auto clipId = ClipManager::getInstance().createMidiClipBeats(trackId, 0.0, 2.0);
    auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    clip->name = "Pattern";
    clip->colour = juce::Colour(0xff44c7ff);
    clip->midiNotes.push_back(MidiNote{60, 100, 0.0, 0.5});

    if (auto* track = TrackManager::getInstance().getTrack(trackId))
        track->colour = juce::Colour(0xffff5a36);

    auto file = createTempDawProjectFile();
    REQUIRE(ProjectSerializer::exportToDawProject(file, info));
    REQUIRE(file.existsAsFile());

    juce::ZipFile zip(file);
    auto projectXml = readZipTextEntry(zip, "project.xml");
    REQUIRE(projectXml.contains("color=\"#ff5a36\""));
    REQUIRE(projectXml.contains("color=\"#44c7ff\""));

    auto& config = Config::getInstance();
    const auto oldTimelineBars = config.getDefaultTimelineLengthBars();
    const auto oldZoomBars = config.getDefaultZoomViewBars();
    const auto oldPalette = config.getTrackColourPalette();
    const juce::ScopeGuard restoreConfig{[&config, oldTimelineBars, oldZoomBars, oldPalette] {
        config.setDefaultTimelineLengthBars(oldTimelineBars);
        config.setDefaultZoomViewBars(oldZoomBars);
        config.setTrackColourPalette(oldPalette);
    }};
    config.setDefaultTimelineLengthBars(607);
    config.setDefaultZoomViewBars(11);
    config.setTrackColourPalette({{0xFF246813, "Imported custom"}});

    StagedProjectData staged;
    REQUIRE(ProjectSerializer::loadDawProjectAndStage(file, staged));
    REQUIRE(staged.info.name == "Serializer DAWproject");
    REQUIRE(staged.info.tempo == 126.0);
    REQUIRE(staged.info.timelineLengthBars == 607);
    REQUIRE(staged.info.defaults.zoomViewBars == 11);
    REQUIRE(staged.info.defaults.colourPalette.back().colour == 0xFF246813);
    REQUIRE(staged.info.defaults.colourPalette.back().name == "Imported custom");
    REQUIRE(staged.tracks.size() == 1);
    REQUIRE(staged.tracks[0].name == "Arp");
    REQUIRE(staged.tracks[0].colour == juce::Colour(0xffff5a36));
    REQUIRE(staged.clips.size() == 1);
    REQUIRE(staged.clips[0].name == "Pattern");
    REQUIRE(staged.clips[0].colour == juce::Colour(0xff44c7ff));
    REQUIRE(staged.clips[0].midiNotes.size() == 1);
    REQUIRE(staged.clips[0].midiNotes[0].noteNumber == 60);

    file.deleteFile();
    clearProjectManagers();
}

TEST_CASE("DawProjectArchive embeds and extracts referenced audio files",
          "[project][serialization][dawproject][archive][audio]") {
    // A real on-disk WAV the audio clip points at, so the exporter reads genuine
    // channel/sample-rate facts from the header.
    constexpr int kSampleRate = 48000;
    constexpr int kChannels = 1;
    constexpr int kFrames = kSampleRate / 2;  // 0.5 s
    auto source = juce::File::getCurrentWorkingDirectory().getNonexistentChildFile(
        "magda-dawproject-sample", ".wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::FileOutputStream> out(source.createOutputStream());
        REQUIRE(out != nullptr);
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
            out.get(), kSampleRate, static_cast<unsigned int>(kChannels), 16, {}, 0));
        REQUIRE(writer != nullptr);
        out.release();  // writer owns the stream now
        juce::AudioBuffer<float> buffer(kChannels, kFrames);
        buffer.clear();
        REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, kFrames));
    }

    ProjectDocument document;
    document.info.name = "Audio Embed";
    document.info.version = "0.audio";
    document.info.tempo = 120.0;

    TrackInfo track;
    track.id = 1;
    track.name = "Drums";
    document.tracks.push_back(track);

    ClipInfo clip;
    clip.id = 1;
    clip.trackId = track.id;
    clip.name = "Loop";
    clip.setAudioContent();
    clip.setPlacementBeats(0.0, 4.0);
    magda::test::giveAudioEvent(clip, source.getFullPathName());
    // Looped region + read offset (exact binary fractions so they round-trip
    // bit-for-bit through the double->string->double path).
    magda::test::audioEvent(clip).setAnchorSeconds(0.25);
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopStartSeconds(0.5);
    magda::test::audioEvent(clip).setLoopLengthSeconds(0.25);
    document.clips.push_back(clip);

    auto archive = createTempDawProjectFile();
    juce::String error;
    REQUIRE(DawProjectArchive::writeToFile(archive, document, error));
    INFO(error);
    REQUIRE(error.isEmpty());

    // The XML references the embedded copy relatively, and the sample is stored
    // inside the archive under that same path.
    juce::ZipFile zip(archive);
    auto projectXml = readZipTextEntry(zip, "project.xml");
    REQUIRE(projectXml.contains("external=\"false\""));
    REQUIRE(projectXml.contains("path=\"audio/" + source.getFileName() + "\""));
    REQUIRE(zip.getIndexOfFileName("audio/" + source.getFileName(), false) >= 0);

    // The <Audio> element carries the real header facts, not placeholders.
    REQUIRE(projectXml.contains("sampleRate=\"48000\""));
    REQUIRE(projectXml.contains("channels=\"1\""));

    // The clip carries its read offset and loop region (content time = seconds).
    REQUIRE(projectXml.contains("playStart=\"0.25\""));
    REQUIRE(projectXml.contains("loopStart=\"0.5\""));
    REQUIRE(projectXml.contains("loopEnd=\"0.75\""));

    // Import re-points the clip at an extracted, byte-identical copy of the WAV.
    ProjectDocument imported;
    auto extractionDir = juce::File::getCurrentWorkingDirectory().getNonexistentChildFile(
        "magda-dawproject-import", "");
    REQUIRE(DawProjectArchive::readFromFile(archive, imported, error, extractionDir));
    REQUIRE(imported.clips.size() == 1);
    REQUIRE(imported.clips[0].isAudio());
    const juce::File extracted(magda::audioEventRef(imported.clips[0]).sourceFilePath());
    REQUIRE(extracted.existsAsFile());
    REQUIRE(extracted.getSize() == source.getSize());

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(extracted));
    REQUIRE(reader != nullptr);
    REQUIRE(reader->sampleRate == kSampleRate);
    REQUIRE(static_cast<int>(reader->numChannels) == kChannels);

    // Loop region and read offset survive the round-trip.
    const auto& importedEvent = magda::audioEventRef(imported.clips[0]);
    REQUIRE(importedEvent.anchorSeconds() == Catch::Approx(0.25));
    REQUIRE(imported.clips[0].loopEnabled);
    REQUIRE(importedEvent.loopStartSeconds() == Catch::Approx(0.5));
    REQUIRE(importedEvent.loopLengthSeconds() == Catch::Approx(0.25));
    REQUIRE(importedEvent.loopLengthIntent == LoopLengthIntent::Source);
    REQUIRE(importedEvent.musicalLoopLengthBeats == Catch::Approx(0.0));

    source.deleteFile();
    archive.deleteFile();
    extracted.getParentDirectory().getParentDirectory().deleteRecursively();
}

TEST_CASE("DawProjectXmlAdapter warps beat-locked (autoTempo) audio clips",
          "[project][serialization][dawproject][audio][warp]") {
    ProjectDocument document;
    document.info.name = "Warp Test";
    document.info.version = "0.warp";
    document.info.tempo = 120.0;

    TrackInfo track;
    track.id = 1;
    track.name = "Beats";
    document.tracks.push_back(track);

    ClipInfo clip;
    clip.id = 1;
    clip.trackId = track.id;
    clip.name = "Warped";
    clip.setAudioContent();
    clip.setPlacementBeats(0.0, 16.0);                           // a 4-beat loop across 16 beats
    magda::test::giveAudioEvent(clip, "/nonexistent/beat.wav");  // not embedded; XML-level test
    magda::test::setSourceDuration(clip, 2.0);
    magda::test::audioEvent(clip).interpTotalBeats = 4.0;  // source is 4 beats long ...
    magda::test::audioEvent(clip).interpBpm = 120.0;       // ... at 120 bpm.
    // The BPM is what makes the source loop expressible in beat content time.
    magda::test::audioEvent(clip).autoTempo = true;
    clip.loopEnabled = true;
    magda::test::audioEvent(clip).setLoopStartBeats(0.0);

    SECTION("A musical loop stays musical") {
        magda::test::audioEvent(clip).setLoopLengthBeats(4.0);
        REQUIRE(magda::test::audioEvent(clip).loopLengthIntent == LoopLengthIntent::Musical);
    }

    SECTION("A source loop becomes musical because DAWproject stores this clip in beats") {
        magda::test::audioEvent(clip).setLoopLengthSeconds(2.0);
        REQUIRE(magda::test::audioEvent(clip).loopLengthIntent == LoopLengthIntent::Source);
    }
    document.clips.push_back(clip);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    // Beat-locked audio: clip is beats-domain and the Audio is wrapped in <Warps>
    // mapping 4 beats -> 2 seconds.
    REQUIRE(xml.contains("contentTimeUnit=\"beats\""));
    REQUIRE(xml.contains("<Warps"));
    REQUIRE(xml.contains("contentTime=\"2.0\""));
    REQUIRE(xml.contains("loopEnd=\"4.0\""));

    juce::String validationError;
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));
    INFO(validationError);
    REQUIRE(validationError.isEmpty());

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    REQUIRE(imported.clips.size() == 1);
    const auto& ic = imported.clips[0];
    REQUIRE(ic.isAudio());
    REQUIRE(magda::audioEventRef(ic).autoTempo);
    REQUIRE(ic.loopEnabled);
    REQUIRE(magda::audioEventRef(ic).loopStartBeats() == 0.0);
    REQUIRE(magda::audioEventRef(ic).loopLengthBeats() == 4.0);
    REQUIRE(magda::audioEventRef(ic).loopLengthIntent == LoopLengthIntent::Musical);
    REQUIRE(magda::audioEventRef(ic).musicalLoopLengthBeats == Catch::Approx(4.0));
    REQUIRE(magda::audioEventRef(ic).interpTotalBeats == 4.0);
    REQUIRE(magda::audioEventRef(ic).sourceDurationSeconds() == 2.0);
}

TEST_CASE("DawProjectXmlAdapter imports nested clips, seconds timelines and track-level Clips",
          "[project][serialization][dawproject][audio][import]") {
    // Shapes the spec allows that other DAWs write (#3319): content in a clip nested under
    // Clips or Lanes, a timeline in seconds, Clips carrying its own track, and an archive
    // path with ./ and backslashes.
    const juce::String xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<Project version="1.0">
  <Transport><Tempo id="tempo" unit="bpm" value="120.0"/></Transport>
  <Structure>
    <Track contentType="audio" loaded="true" id="tAudio" name="Audio">
      <Channel audioChannels="2" role="regular" id="cAudio"/>
    </Track>
    <Track contentType="notes" loaded="true" id="tKeys" name="Keys">
      <Channel audioChannels="2" role="regular" id="cKeys"/>
    </Track>
  </Structure>
  <Arrangement id="arrangement">
    <Lanes timeUnit="seconds" id="laneRoot">
      <Lanes track="tAudio" id="laneAudio">
        <Clips id="clipsAudio">
          <Clip time="2.0" duration="4.0" playStart="1.0" name="Nested">
            <Clips>
              <Clip time="0.0" duration="10.0" contentTimeUnit="seconds" playStart="0.5">
                <Warps contentTimeUnit="seconds" timeUnit="seconds">
                  <Audio sampleRate="48000" channels="2" duration="10.0">
                    <File path="./audio\take.wav" external="false"/>
                  </Audio>
                  <Warp time="0.0" contentTime="0.0"/>
                  <Warp time="10.0" contentTime="10.0"/>
                </Warps>
              </Clip>
            </Clips>
          </Clip>
        </Clips>
      </Lanes>
      <Clips track="tKeys" timeUnit="beats" id="clipsKeys">
        <Clip time="8.0" duration="4.0" name="Notes in Lanes">
          <Lanes>
            <Notes><Note time="1.0" duration="0.5" key="64" vel="1.0"/></Notes>
          </Lanes>
        </Clip>
      </Clips>
    </Lanes>
  </Arrangement>
</Project>)";

    ProjectDocument doc;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, doc, error));
    REQUIRE(doc.clips.size() == 2);

    const ClipInfo* nested = nullptr;
    const ClipInfo* notes = nullptr;
    for (const auto& clip : doc.clips) {
        if (clip.name == "Nested")
            nested = &clip;
        else if (clip.name == "Notes in Lanes")
            notes = &clip;
    }
    REQUIRE(nested != nullptr);
    REQUIRE(notes != nullptr);

    // 2 s and 4 s at 120 bpm.
    REQUIRE(nested->isAudio());
    CHECK(nested->placement.startBeat == Catch::Approx(4.0));
    CHECK(nested->placement.lengthBeats == Catch::Approx(8.0));
    const auto& event = magda::audioEventRef(*nested);
    CHECK(event.sourceFilePath() == "audio/take.wav");
    // Inner playStart 0.5 s plus the outer playStart 1 s past the inner clip's start.
    CHECK(event.anchorBeats() == Catch::Approx(3.0));
    CHECK(event.interpBpm == Catch::Approx(120.0));

    REQUIRE(notes->isMidi());
    CHECK(notes->placement.startBeat == Catch::Approx(8.0));
    REQUIRE(notes->midiNotes.size() == 1);
    CHECK(notes->midiNotes[0].startBeat == Catch::Approx(1.0));
    CHECK(notes->midiNotes[0].noteNumber == 64);
}

TEST_CASE("DawProjectArchive embeds and restores VST3 device state",
          "[project][serialization][dawproject][device]") {
    ProjectDocument document;
    document.info.name = "Device Test";
    document.info.version = "0.device";
    document.info.tempo = 120.0;

    TrackInfo track;
    track.id = 1;
    track.name = "Synth";

    DeviceInfo device;
    device.id = 1;
    device.name = "Pro-Q 3";
    device.manufacturer = "FabFilter";
    device.format = PluginFormat::VST3;
    device.isInstrument = false;
    device.uniqueId = "VST3-ProQ3-abc123";
    // The captured VST3 class id is the portable deviceID other hosts match on.
    device.vst3ClassId = "ABCDEF019182FAEB786C6E4178414432";
    // A VST3 device exports its .vstpreset as <State>. Build a minimal-but-real
    // preset blob and stash it base64 the way capture does.
    juce::MemoryBlock presetBytes;
    {
        juce::MemoryOutputStream out(presetBytes, false);
        out.write("VST3", 4);
        out.writeInt(1);
        out.write("ABCDEF019182FAEB786C6E4178414432", 32);
        out.writeInt64(0);
        out.write("CHUNKDATA", 9);
    }
    device.vst3Preset = juce::Base64::toBase64(presetBytes.getData(), presetBytes.getSize());
    track.chain.fxChainElements.push_back(device);
    document.tracks.push_back(track);

    auto archive = createTempDawProjectFile();
    juce::String error;
    REQUIRE(DawProjectArchive::writeToFile(archive, document, error));
    INFO(error);
    REQUIRE(error.isEmpty());

    juce::ZipFile zip(archive);
    auto projectXml = readZipTextEntry(zip, "project.xml");
    REQUIRE(projectXml.contains("<Vst3Plugin"));
    REQUIRE(projectXml.contains("deviceName=\"Pro-Q 3\""));
    REQUIRE(projectXml.contains("deviceRole=\"audioFX\""));
    // deviceID is the VST3 class id, not MAGDA's uniqueId.
    REQUIRE(projectXml.contains("deviceID=\"ABCDEF019182FAEB786C6E4178414432\""));
    // State is a .vstpreset (loadable by other hosts), not the opaque .bin blob.
    REQUIRE(projectXml.contains("path=\"plugins/device-1.vstpreset\""));
    REQUIRE(zip.getIndexOfFileName("plugins/device-1.vstpreset", false) >= 0);

    ProjectDocument imported;
    REQUIRE(DawProjectArchive::readFromFile(archive, imported, error));
    REQUIRE(imported.tracks.size() == 1);
    const auto& chain = imported.tracks[0].chain.fxChainElements;
    REQUIRE(chain.size() == 1);
    REQUIRE(isDevice(chain[0]));
    const auto& d = getDevice(chain[0]);
    REQUIRE(d.format == PluginFormat::VST3);
    REQUIRE(d.name == "Pro-Q 3");
    REQUIRE(d.manufacturer == "FabFilter");
    REQUIRE_FALSE(d.isInstrument);
    REQUIRE_FALSE(d.bypassed);
    // The class id (deviceID) round-trips as the portable identity.
    REQUIRE(d.vst3ClassId == "ABCDEF019182FAEB786C6E4178414432");

    // The .vstpreset round-trips (base64) and the path placeholder is cleared.
    REQUIRE(d.vst3Preset == device.vst3Preset);
    REQUIRE(d.pluginState.isEmpty());

    archive.deleteFile();
}

TEST_CASE("DawProjectXmlAdapter maps the native compressor to a <Compressor> builtin",
          "[project][serialization][dawproject][builtin]") {
    ProjectDocument document;
    document.info.name = "Compressor Test";
    document.info.version = "0.comp";
    document.info.tempo = 120.0;

    TrackInfo track;
    track.id = 1;
    track.name = "Bus";

    DeviceInfo device;
    device.id = 1;
    device.name = "Compressor";
    device.pluginId = "magda_compressor";  // MAGDA's Faust compressor
    device.deviceType = DeviceType::Effect;

    auto addParam = [&](const char* name, float value, float lo, float hi, const char* unit) {
        ParameterInfo p;
        p.name = name;
        p.currentValue = value;
        p.minValue = lo;
        p.maxValue = hi;
        p.unit = unit;
        device.parameters.push_back(p);
    };
    addParam("Threshold", -18.0f, -60.0f, 0.0f, "dB");
    addParam("Ratio", 4.0f, 1.0f, 20.0f, "");
    addParam("Attack", 50.0f, 0.1f, 1000.0f, "ms");
    addParam("Release", 100.0f, 1.0f, 2000.0f, "ms");
    addParam("Output", 3.0f, -24.0f, 24.0f, "dB");
    addParam("Autogain", 1.0f, 0.0f, 1.0f, "");
    track.chain.fxChainElements.push_back(device);
    document.tracks.push_back(track);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("<Compressor"));
    REQUIRE(xml.contains("<Threshold"));
    REQUIRE(xml.contains("<Ratio"));
    REQUIRE(xml.contains("<Attack"));
    REQUIRE(xml.contains("<Release"));
    REQUIRE(xml.contains("<OutputGain"));
    REQUIRE(xml.contains("<AutoMakeup"));
    REQUIRE(xml.contains("unit=\"decibel\""));
    REQUIRE(xml.contains("unit=\"seconds\""));  // attack/release ms -> seconds
    // No opaque plugin state file for a param-mapped builtin.
    REQUIRE_FALSE(xml.contains(".vstpreset"));
    REQUIRE_FALSE(xml.contains(".bin"));

    juce::String validationError;
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));
    INFO(validationError);
    REQUIRE(validationError.isEmpty());

    // Import it back: the <Compressor> builtin reconstructs MAGDA's native
    // compressor (pluginId, params at their host-slot indices, seconds -> ms).
    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    REQUIRE(imported.tracks.size() == 1);
    REQUIRE(imported.tracks[0].chain.fxChainElements.size() == 1);
    const auto& back = getDevice(imported.tracks[0].chain.fxChainElements[0]);
    REQUIRE(back.pluginId == "magda_compressor");
    REQUIRE(back.format == PluginFormat::Internal);
    REQUIRE_FALSE(back.isInstrument);

    auto value = [&](int slot) -> float {
        for (const auto& p : back.parameters)
            if (p.paramIndex == slot)
                return p.currentValue;
        FAIL("missing param slot " << slot);
        return 0.0f;
    };
    REQUIRE(value(1) == Catch::Approx(-18.0f));  // Threshold (dB)
    REQUIRE(value(2) == Catch::Approx(4.0f));    // Ratio (linear)
    REQUIRE(value(3) == Catch::Approx(50.0f));   // Attack (ms)
    REQUIRE(value(4) == Catch::Approx(100.0f));  // Release (ms)
    REQUIRE(value(8) == Catch::Approx(3.0f));    // Output (dB)
    REQUIRE(value(14) == Catch::Approx(1.0f));   // Autogain
}

TEST_CASE("DawProjectXmlAdapter routes a master-role channel to the master track",
          "[project][serialization][dawproject][builtin]") {
    const juce::String xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<Project version="1.0">
  <Structure>
    <Track contentType="audio" loaded="true" id="t1" name="Audio 1">
      <Channel audioChannels="2" role="regular" id="c1"/>
    </Track>
    <Track contentType="audio notes" loaded="true" id="t2" name="Master">
      <Channel audioChannels="2" role="master" id="c2"/>
    </Track>
  </Structure>
</Project>)";

    ProjectDocument doc;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, doc, error));
    REQUIRE(doc.tracks.size() == 2);

    int masterCount = 0;
    for (const auto& t : doc.tracks)
        if (t.type == TrackType::Master)
            ++masterCount;
    REQUIRE(masterCount == 1);

    // The master-role track is peeled into staged.masterTrack (merged onto
    // MAGDA's singleton master) and excluded from the regular track list.
    auto staged = NativeProjectDocumentAdapter::toStagedProjectData(doc);
    REQUIRE(staged.masterTrack != nullptr);
    REQUIRE(staged.masterTrack->name == "Master");
    REQUIRE(staged.tracks.size() == 1);
    REQUIRE(staged.tracks[0].name == "Audio 1");
}

TEST_CASE("DawProjectXmlAdapter imports Bitwig group and master channel destinations",
          "[project][serialization][dawproject][routing]") {
    // Bitwig labels group channels as role="master" because they are the master
    // channel for their nested tracks. The actual project master is the only
    // non-group master-role channel here.
    const juce::String xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<Project version="1.0">
  <Structure>
    <Track contentType="notes" loaded="true" id="tTop" name="Top-level Instrument">
      <Channel audioChannels="2" destination="cMaster" role="regular" id="cTop"/>
    </Track>
    <Track contentType="tracks" loaded="true" id="tGroup" name="Hat group">
      <Channel audioChannels="2" destination="cMaster" role="master" id="cGroup"/>
      <Track contentType="notes" loaded="true" id="tChild" name="Closed Hat">
        <Channel audioChannels="2" destination="cGroup" role="regular" id="cChild"/>
      </Track>
    </Track>
    <Track contentType="audio notes" loaded="true" id="tMaster" name="Master">
      <Channel audioChannels="2" role="master" id="cMaster"/>
    </Track>
  </Structure>
</Project>)";

    ProjectDocument doc;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, doc, error));
    REQUIRE(doc.tracks.size() == 4);

    const TrackInfo* top = nullptr;
    const TrackInfo* group = nullptr;
    const TrackInfo* child = nullptr;
    const TrackInfo* master = nullptr;
    for (const auto& track : doc.tracks) {
        if (track.name == "Top-level Instrument")
            top = &track;
        else if (track.name == "Hat group")
            group = &track;
        else if (track.name == "Closed Hat")
            child = &track;
        else if (track.name == "Master")
            master = &track;
    }

    REQUIRE(top != nullptr);
    REQUIRE(group != nullptr);
    REQUIRE(child != nullptr);
    REQUIRE(master != nullptr);
    REQUIRE(group->type == TrackType::Group);
    REQUIRE(master->type == TrackType::Master);
    REQUIRE(top->audioOutputDevice == "master");
    REQUIRE(group->audioOutputDevice == "master");
    REQUIRE(child->audioOutputDevice == "track:" + juce::String(group->id));

    auto staged = NativeProjectDocumentAdapter::toStagedProjectData(doc);
    REQUIRE(staged.masterTrack != nullptr);
    REQUIRE(staged.masterTrack->name == "Master");
    REQUIRE(staged.tracks.size() == 3);
}

TEST_CASE("DawProjectXmlAdapter gives a colourless imported clip its track's colour",
          "[project][serialization][dawproject][colour]") {
    // A clip in Bitwig has no colour of its own until somebody picks one, and
    // until then it shows its track's. DAWproject writes that as an absent
    // `color` attribute, and reading it straight off the element gives MAGDA's
    // transparent "unset", which the swatch then forces opaque: every clip in
    // an imported project drew as flat black (#1786).
    //
    // The second clip has a colour of its own, so the case also says that
    // inheriting does not overwrite one the file did set.
    const juce::String xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<Project version="1.0">
  <Structure>
    <Track contentType="notes" loaded="true" id="tDrums" name="Drums" color="#3c8f4e">
      <Channel audioChannels="2" destination="cMaster" role="regular" id="cDrums"/>
    </Track>
    <Track contentType="audio notes" loaded="true" id="tMaster" name="Master">
      <Channel audioChannels="2" role="master" id="cMaster"/>
    </Track>
  </Structure>
  <Arrangement id="arrangement">
    <Lanes timeUnit="beats" id="laneRoot">
      <Lanes track="tDrums" id="laneDrums">
        <Clips id="clipsDrums">
          <Clip time="0.0" duration="4.0" name="Inherited"/>
          <Clip time="4.0" duration="4.0" name="Explicit" color="#c04070"/>
        </Clips>
      </Lanes>
    </Lanes>
  </Arrangement>
</Project>)";

    ProjectDocument doc;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, doc, error));
    REQUIRE(doc.clips.size() == 2);

    const ClipInfo* inherited = nullptr;
    const ClipInfo* explicitly = nullptr;
    for (const auto& clip : doc.clips) {
        if (clip.name == "Inherited")
            inherited = &clip;
        else if (clip.name == "Explicit")
            explicitly = &clip;
    }
    REQUIRE(inherited != nullptr);
    REQUIRE(explicitly != nullptr);

    const TrackInfo* drums = nullptr;
    for (const auto& track : doc.tracks)
        if (track.name == "Drums")
            drums = &track;
    REQUIRE(drums != nullptr);
    REQUIRE(drums->colour == juce::Colour(0xff3c8f4e));

    CHECK(inherited->colour == drums->colour);
    CHECK(explicitly->colour == juce::Colour(0xffc04070));

    // Whatever it inherited, it is a colour: unset is what draws black, and the
    // report is about black clips rather than about any particular hue.
    CHECK_FALSE(inherited->colour.isTransparent());
}

TEST_CASE("DawProjectXmlAdapter gives a colourless clip on a colourless track a real colour",
          "[project][serialization][dawproject][colour]") {
    // The end of the fallback chain. A file that colours nothing still must not
    // produce black clips, because black is what MAGDA's "unset" looks like once
    // a swatch has forced it opaque, and a user cannot tell that apart from a
    // colour somebody chose.
    const juce::String xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<Project version="1.0">
  <Structure>
    <Track contentType="notes" loaded="true" id="tPlain" name="Plain">
      <Channel audioChannels="2" destination="cMaster" role="regular" id="cPlain"/>
    </Track>
    <Track contentType="audio notes" loaded="true" id="tMaster" name="Master">
      <Channel audioChannels="2" role="master" id="cMaster"/>
    </Track>
  </Structure>
  <Arrangement id="arrangement">
    <Lanes timeUnit="beats" id="laneRoot">
      <Lanes track="tPlain" id="lanePlain">
        <Clips id="clipsPlain">
          <Clip time="0.0" duration="4.0" name="Colourless"/>
        </Clips>
      </Lanes>
    </Lanes>
  </Arrangement>
</Project>)";

    ProjectDocument doc;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, doc, error));
    REQUIRE(doc.clips.size() == 1);

    CHECK_FALSE(doc.clips[0].colour.isTransparent());
    CHECK(doc.clips[0].colour == juce::Colour(ProjectInfo{}.defaults.colourForIndex(0)));

    ProjectDefaults importedDefaults;
    importedDefaults.colourPalette = {{0xFF123456, "Import colour"}};
    ProjectDocument withSeed;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, withSeed, error, &importedDefaults));
    REQUIRE(withSeed.clips.size() == 1);
    CHECK(withSeed.clips[0].colour == juce::Colour(0xFF123456));
}

TEST_CASE("DawProjectXmlAdapter imports effect tracks as aux returns with send routing",
          "[project][serialization][dawproject][builtin]") {
    const juce::String xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<Project version="1.0">
  <Structure>
    <Track contentType="audio" loaded="true" id="t1" name="Audio 1">
      <Channel audioChannels="2" role="regular" id="c1">
        <Sends>
          <Send destination="cFx" type="post" id="s1">
            <Enable value="true" id="se1"/>
            <Volume max="1.0" min="0.0" unit="linear" value="0.5" id="sv1" name="Send"/>
          </Send>
          <Send destination="cFx" type="post" id="s2">
            <Enable value="false" id="se2"/>
            <Volume max="1.0" min="0.0" unit="linear" value="0.0" id="sv2" name="Send"/>
          </Send>
        </Sends>
      </Channel>
    </Track>
    <Track contentType="audio" loaded="true" id="t2" name="Reverb FX">
      <Channel audioChannels="2" role="effect" id="cFx"/>
    </Track>
  </Structure>
</Project>)";

    ProjectDocument doc;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, doc, error));
    REQUIRE(doc.tracks.size() == 2);

    const auto& source = doc.tracks[0];
    const auto& fx = doc.tracks[1];
    REQUIRE(fx.type == TrackType::Aux);
    REQUIRE(fx.auxBusIndex >= 0);

    // Enabled and disabled sends remain first-class connections so their state
    // and identity survive a project round trip.
    REQUIRE(source.sends.size() == 2);
    REQUIRE(source.sends[0].busIndex == fx.auxBusIndex);
    REQUIRE(source.sends[0].level == Catch::Approx(0.5f));
    REQUIRE(source.sends[0].enabled);
    REQUIRE(source.sends[0].id == "s1");
    REQUIRE_FALSE(source.sends[0].preFader);
    REQUIRE(source.sends[0].destTrackId == fx.id);
    REQUIRE(source.sends[1].busIndex == fx.auxBusIndex);
    REQUIRE(source.sends[1].level == Catch::Approx(0.0f));
    REQUIRE_FALSE(source.sends[1].enabled);
    REQUIRE(source.sends[1].id == "s2");
}

TEST_CASE("DawProjectXmlAdapter exports master role and send routing and roundtrips",
          "[project][serialization][dawproject][builtin]") {
    ProjectDocument document;
    document.info.name = "Routing Test";
    document.info.version = "0.route";
    document.info.tempo = 120.0;

    TrackInfo audio;
    audio.id = 1;
    audio.name = "Audio 1";
    audio.type = TrackType::Media;

    TrackInfo aux;
    aux.id = 2;
    aux.name = "Reverb FX";
    aux.type = TrackType::Aux;
    aux.auxBusIndex = 0;

    TrackInfo master;
    master.id = MASTER_TRACK_ID;
    master.name = "Master";
    master.type = TrackType::Master;

    SendInfo send;
    send.busIndex = aux.auxBusIndex;
    send.level = 0.5f;
    send.preFader = false;
    send.destTrackId = aux.id;
    send.enabled = false;
    send.id = "send:test-roundtrip";
    audio.sends.push_back(send);

    document.tracks.push_back(audio);
    document.tracks.push_back(aux);
    document.tracks.push_back(master);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("role=\"master\""));
    REQUIRE(xml.contains("role=\"effect\""));
    REQUIRE(xml.contains("<Sends"));
    REQUIRE(xml.contains("<Send "));
    REQUIRE(xml.contains("destination=\"" + juce::String("channel") + juce::String(aux.id) + "\""));

    juce::String validationError;
    const bool valid = DawProjectValidator::validateProjectXml(xml, validationError);
    INFO(validationError);
    REQUIRE(valid);

    // Roundtrip: master peels back onto the master slot, the effect track is an
    // aux, and the send is restored at its level.
    ProjectDocument back;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, back, error));
    auto staged = NativeProjectDocumentAdapter::toStagedProjectData(back);
    REQUIRE(staged.masterTrack != nullptr);
    REQUIRE(staged.masterTrack->name == "Master");
    REQUIRE(staged.tracks.size() == 2);

    const TrackInfo* auxBack = nullptr;
    const TrackInfo* audioBack = nullptr;
    for (const auto& t : staged.tracks) {
        if (t.type == TrackType::Aux)
            auxBack = &t;
        else
            audioBack = &t;
    }
    REQUIRE(auxBack != nullptr);
    REQUIRE(audioBack != nullptr);
    REQUIRE(audioBack->sends.size() == 1);
    REQUIRE(audioBack->sends[0].busIndex == auxBack->auxBusIndex);
    REQUIRE(audioBack->sends[0].level == Catch::Approx(0.5f));
    REQUIRE(audioBack->sends[0].destTrackId == auxBack->id);
    REQUIRE_FALSE(audioBack->sends[0].enabled);
    REQUIRE(audioBack->sends[0].id == "send:test-roundtrip");
}

namespace {
// Build a single-device ProjectDocument for a native builtin and return the XML.
ProjectDocument makeBuiltinDoc(const juce::String& pluginId, const juce::String& name,
                               const std::vector<ParameterInfo>& params) {
    ProjectDocument document;
    document.info.name = name + " Test";
    document.info.tempo = 120.0;
    TrackInfo track;
    track.id = 1;
    track.name = "Bus";
    DeviceInfo device;
    device.id = 1;
    device.name = name;
    device.pluginId = pluginId;
    device.deviceType = DeviceType::Effect;
    device.parameters = params;
    track.chain.fxChainElements.push_back(device);
    document.tracks.push_back(track);
    return document;
}

ParameterInfo namedParam(const char* name, int slot, float value, float lo, float hi,
                         const char* unit) {
    ParameterInfo p;
    p.name = name;
    p.paramIndex = slot;
    p.currentValue = value;
    p.minValue = lo;
    p.maxValue = hi;
    p.unit = unit;
    return p;
}

float importedSlot(const DeviceInfo& d, int slot) {
    for (const auto& p : d.parameters)
        if (p.paramIndex == slot)
            return p.currentValue;
    FAIL("missing imported slot " << slot);
    return 0.0f;
}
}  // namespace

TEST_CASE("DawProjectXmlAdapter maps the native gate to a <NoiseGate> builtin",
          "[project][serialization][dawproject][builtin]") {
    // Slots: Attack=0, Release=1, Mix=2, Output=3, Threshold=4, Ratio=5, Range=6.
    auto document = makeBuiltinDoc("magda_gate_expander", "Gate",
                                   {namedParam("Attack", 0, 5.0f, 0.1f, 100.0f, "ms"),
                                    namedParam("Release", 1, 120.0f, 5.0f, 1000.0f, "ms"),
                                    namedParam("Mix", 2, 1.0f, 0.0f, 1.0f, ""),
                                    namedParam("Output", 3, 0.0f, -24.0f, 24.0f, "dB"),
                                    namedParam("Threshold", 4, -40.0f, -80.0f, 0.0f, "dB"),
                                    namedParam("Ratio", 5, 4.0f, 1.0f, 50.0f, ""),
                                    namedParam("Range", 6, 60.0f, 0.0f, 80.0f, "dB")});

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("<NoiseGate"));
    REQUIRE(xml.contains("<Range"));
    REQUIRE(xml.contains("<Ratio"));
    REQUIRE(xml.contains("unit=\"seconds\""));   // attack/release
    REQUIRE_FALSE(xml.contains("<OutputGain"));  // gate has no output field
    REQUIRE_FALSE(xml.contains(".vstpreset"));

    juce::String validationError;
    INFO(validationError);
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    const auto& back = getDevice(imported.tracks[0].chain.fxChainElements[0]);
    REQUIRE(back.pluginId == "magda_gate_expander");
    REQUIRE(importedSlot(back, 0) == Catch::Approx(5.0f));    // Attack ms
    REQUIRE(importedSlot(back, 1) == Catch::Approx(120.0f));  // Release ms
    REQUIRE(importedSlot(back, 4) == Catch::Approx(-40.0f));  // Threshold dB
    REQUIRE(importedSlot(back, 5) == Catch::Approx(4.0f));    // Ratio
    REQUIRE(importedSlot(back, 6) == Catch::Approx(60.0f));   // Range dB
}

TEST_CASE("DawProjectXmlAdapter maps the native limiter to a <Limiter> builtin",
          "[project][serialization][dawproject][builtin]") {
    // Slots: Threshold=0, Attack=1, Release=2, Output=3.
    auto document = makeBuiltinDoc("magda_limiter", "Limiter",
                                   {namedParam("Threshold", 0, -1.0f, -24.0f, 0.0f, "dB"),
                                    namedParam("Attack", 1, 1.0f, 0.1f, 50.0f, "ms"),
                                    namedParam("Release", 2, 200.0f, 10.0f, 2000.0f, "ms"),
                                    namedParam("Output", 3, -3.0f, -24.0f, 0.0f, "dB")});

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("<Limiter"));
    REQUIRE(xml.contains("<OutputGain"));
    REQUIRE_FALSE(xml.contains("<Ratio"));       // limiter has no ratio
    REQUIRE_FALSE(xml.contains("<AutoMakeup"));  // nor automakeup

    juce::String validationError;
    INFO(validationError);
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    const auto& back = getDevice(imported.tracks[0].chain.fxChainElements[0]);
    REQUIRE(back.pluginId == "magda_limiter");
    REQUIRE(importedSlot(back, 0) == Catch::Approx(-1.0f));   // Threshold dB
    REQUIRE(importedSlot(back, 1) == Catch::Approx(1.0f));    // Attack ms
    REQUIRE(importedSlot(back, 2) == Catch::Approx(200.0f));  // Release ms
    REQUIRE(importedSlot(back, 3) == Catch::Approx(-3.0f));   // Output dB
}

TEST_CASE("DawProjectXmlAdapter maps the native EQ to an <Equalizer> builtin",
          "[project][serialization][dawproject][builtin]") {
    // magda_eq: 8 bands x 5 slots (Enabled,Type,Freq,Gain,Q); Output at slot 40.
    auto band = [](int b, bool enabled, float type, float freq, float gain, float q) {
        const int base = b * 5;
        return std::vector<ParameterInfo>{
            namedParam("Enabled", base + 0, enabled ? 1.0f : 0.0f, 0.0f, 1.0f, ""),
            namedParam("Type", base + 1, type, 0.0f, 5.0f, ""),
            namedParam("Freq", base + 2, freq, 20.0f, 20000.0f, "Hz"),
            namedParam("Gain", base + 3, gain, -24.0f, 24.0f, "dB"),
            namedParam("Q", base + 4, q, 0.1f, 10.0f, "")};
    };
    std::vector<ParameterInfo> params;
    auto append = [&](const std::vector<ParameterInfo>& v) {
        params.insert(params.end(), v.begin(), v.end());
    };
    append(band(0, true, 2.0f, 1000.0f, 3.0f, 0.7f));   // bell
    append(band(1, true, 3.0f, 8000.0f, -2.0f, 0.7f));  // highShelf
    append(band(2, false, 2.0f, 5000.0f, 0.0f, 1.0f));  // disabled -> not emitted
    params.push_back(namedParam("Output", 40, -1.0f, -24.0f, 12.0f, "dB"));

    auto document = makeBuiltinDoc("magda_eq", "EQ", params);

    auto xml = DawProjectXmlAdapter::toProjectXml(document);
    REQUIRE(xml.contains("<Equalizer"));
    REQUIRE(xml.contains("<Band"));
    REQUIRE(xml.contains("type=\"bell\""));
    REQUIRE(xml.contains("type=\"highShelf\""));
    REQUIRE(xml.contains("unit=\"semitones\""));  // DAWproject EQ freq is pitch, not Hz
    REQUIRE(xml.contains("<OutputGain"));

    juce::String validationError;
    INFO(validationError);
    REQUIRE(DawProjectValidator::validateProjectXml(xml, validationError));

    ProjectDocument imported;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, imported, error));
    const auto& back = getDevice(imported.tracks[0].chain.fxChainElements[0]);
    REQUIRE(back.pluginId == "magda_eq");
    // Only the two enabled bands survive, in order: band0 (bell) and band1 (highShelf).
    REQUIRE(importedSlot(back, 1) == Catch::Approx(2.0f));     // band0 type = bell
    REQUIRE(importedSlot(back, 2) == Catch::Approx(1000.0f));  // band0 freq
    REQUIRE(importedSlot(back, 6) == Catch::Approx(3.0f));     // band1 type = highShelf
    REQUIRE(importedSlot(back, 7) == Catch::Approx(8000.0f));  // band1 freq
    REQUIRE(importedSlot(back, 40) == Catch::Approx(-1.0f));   // output dB
    // The disabled third band was not emitted, so its type slot is absent.
    bool hasBand2 = false;
    for (const auto& p : back.parameters)
        if (p.paramIndex == 11)
            hasBand2 = true;
    REQUIRE_FALSE(hasBand2);
}

TEST_CASE("DawProjectXmlAdapter imports Bitwig EQ semitones and dynamics percent ratio",
          "[project][serialization][dawproject][builtin]") {
    // Bitwig writes EQ band Freq in semitones (MIDI pitch) and dynamics Ratio
    // as a 0-100% amount. Both must convert, not be read as Hz / linear.
    const juce::String xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<Project version="1.0">
  <Structure>
    <Track contentType="audio" loaded="true" id="t1" name="Bus">
      <Channel audioChannels="2" role="regular" id="c1">
        <Devices>
          <Compressor deviceID="x" deviceName="Compressor" deviceRole="audioFX" loaded="true" id="cmp" name="Compressor">
            <Ratio max="100.0" min="0.0" unit="percent" value="75.0" id="cr" name="Ratio"/>
          </Compressor>
          <Equalizer deviceID="y" deviceName="EQ+" deviceRole="audioFX" loaded="true" id="eq" name="EQ+">
            <Band type="bell" order="0">
              <Freq max="135.076232" min="15.486821" unit="semitones" value="43.869309" id="bf" name="Band 1 Frequency"/>
              <Gain max="30.0" min="-30.0" unit="decibel" value="6.0" id="bg" name="Band 1 Gain"/>
              <Q max="40.0" min="0.025" unit="linear" value="1.0" id="bq" name="Band 1 Q"/>
            </Band>
          </Equalizer>
          <NoiseGate deviceID="z" deviceName="Gate" deviceRole="audioFX" loaded="true" id="gate" name="Gate">
            <Ratio max="100.0" min="0.0" unit="percent" value="80.0" id="gr" name="Ratio"/>
          </NoiseGate>
        </Devices>
      </Channel>
    </Track>
  </Structure>
</Project>)";

    ProjectDocument doc;
    juce::String error;
    REQUIRE(DawProjectXmlAdapter::fromProjectXml(xml, doc, error));
    REQUIRE(doc.tracks.size() == 1);
    const auto& fx = doc.tracks[0].chain.fxChainElements;
    REQUIRE(fx.size() == 3);

    const auto& comp = getDevice(fx[0]);
    REQUIRE(comp.pluginId == "magda_compressor");
    // 75% amount -> ratio 1/(1 - 0.75) = 4:1, not a literal 75.
    REQUIRE(importedSlot(comp, 2) == Catch::Approx(4.0f));

    const auto& eq = getDevice(fx[1]);
    REQUIRE(eq.pluginId == "magda_eq");
    // 43.869 semitones -> ~103 Hz (440 * 2^((43.869-69)/12)), not 43.87 Hz.
    REQUIRE(importedSlot(eq, 2) == Catch::Approx(103.0f).margin(1.0));

    const auto& gate = getDevice(fx[2]);
    REQUIRE(gate.pluginId == "magda_gate_expander");
    // 80% amount -> ratio 1/(1 - 0.8) = 5:1, not a literal 80.
    REQUIRE(importedSlot(gate, 5) == Catch::Approx(5.0f));
}
