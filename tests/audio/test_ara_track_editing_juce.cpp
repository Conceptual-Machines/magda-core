// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>
#include <utility>
#include <vector>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/audio/AraTracks.hpp"
#include "magda/daw/audio/plugins/engine/EngineExternalDevice.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/SourcePool.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/engine/PluginService.hpp"
#include "magda/daw/engine/host/AraTrackEditing.hpp"
#include "magda/daw/engine/host/EngineOfflineRender.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "transport/TempoMap.hpp"

/**
 * @file test_ara_track_editing_juce.cpp
 * @brief An ARA plugin on a track playing that track's clips live (#1579).
 *
 * The fixture renders its regions' source in place of its input, so a block processed at a
 * clip's timeline position must come out as the clip's file, whatever went in.
 */

namespace {

using magda::daw::audio::engine_adapter::EngineExternalDevice;
using magda::daw::engine_host::AraTrackEditing;

constexpr double kRate = 48000.0;
constexpr int kFileSamples = 96000;
constexpr int kBlock = 512;
constexpr magda::TrackId kTrack = 1;

float sampleAt(int channel, int index) {
    const float ramp = static_cast<float>(index) / static_cast<float>(kFileSamples);
    return channel == 0 ? ramp : -ramp;
}

juce::File writeFile(const juce::File& file, const juce::AudioBuffer<float>& buffer) {
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = wav.createWriterFor(
        stream,
        juce::AudioFormatWriterOptions{}.withSampleRate(kRate).withNumChannels(2).withBitsPerSample(
            32));
    writer->writeFromAudioSampleBuffer(buffer, 0, kFileSamples);
    return file;
}

juce::File writeRampFile(const juce::File& file) {
    juce::AudioBuffer<float> buffer(2, kFileSamples);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < kFileSamples; ++i)
            buffer.setSample(c, i, sampleAt(c, i));
    return writeFile(file, buffer);
}

juce::File writeLevelFile(const juce::File& file, float level) {
    juce::AudioBuffer<float> buffer(2, kFileSamples);
    for (int c = 0; c < 2; ++c)
        juce::FloatVectorOperations::fill(buffer.getWritePointer(c), level, kFileSamples);
    return writeFile(file, buffer);
}

/** @brief A host whose live session holds one ARA device, which its renders borrow. */
class LendingHost final : public magda::daw::engine_host::OfflineRenderHost {
  public:
    LendingHost(magda::DeviceId id, std::shared_ptr<EngineExternalDevice> device)
        : id_(id), device_(std::move(device)) {}

    void beginOfflineRender() override {}
    void endOfflineRender(bool) override {}
    std::shared_ptr<magda::engine::EngineDevice> liveDevice(
        magda::engine::DeviceKey key) const override {
        return key.deviceId == id_ ? device_ : nullptr;
    }
    std::optional<magda::engine::RenderContext> liveContext() const override {
        return live;
    }
    magda::engine::TempoMap renderTempo() const override {
        return {};
    }
    magda::daw::audio::engine_adapter::ExternalPluginServices pluginServices() const override {
        return {};
    }

    /// Not the renders' block size, so each has to prepare the plugin anyway.
    std::optional<magda::engine::RenderContext> live{
        {.sampleRate = kRate, .maxBlockSize = 2 * kBlock, .numChannels = 2}};

  private:
    magda::DeviceId id_;
    std::shared_ptr<EngineExternalDevice> device_;
};

class AraTrackEditingTest final : public juce::UnitTest {
  public:
    AraTrackEditingTest() : juce::UnitTest("ARA Track Editing", "magda") {}

    void runTest() override {
        beginTest("The fixture is found as an ARA plugin");
        magda::test::resetJuceProjectState();
        const auto folder = juce::File::createTempFile("magda_ara_track_editing");
        folder.createDirectory();
        const auto file = writeRampFile(folder.getChildFile("vocal.wav"));

        juce::addDefaultFormatsToManager(formats_);
        juce::OwnedArray<juce::PluginDescription> found;
        juce::VST3PluginFormat().findAllTypesForFile(found, MAGDA_ARA_IDENTITY_PLUGIN);
        expectEquals(found.size(), 1);
        if (found.isEmpty())
            return;
        plugin_ = *found[0];
        known_.addType(plugin_);

        // Beat 4 at 120 bpm: the clip starts two seconds in.
        clip_ = magda::ClipManager::getInstance().createAudioClipBeats(kTrack, 4.0, 4.0,
                                                                       file.getFullPathName());

        {
            AraTrackEditing editing(formats_, known_, tempo);
            editing.notify = [this](const juce::String& message) { messages_.add(message); };
            auto device = load();
            if (device == nullptr)
                return;
            editing.attach(kTrack, *device);
            device->prepare({.sampleRate = kRate, .maxBlockSize = kBlock, .numChannels = 2});

            testPlaysTheClipAtItsPosition(*device);
            testFollowsAMovedClip(*device);
            testPlaysAReversedClipRaw(*device);
            testPlaysALoopingClipOnce(*device);
            testLeavesTheTrackItMovedFrom(editing, *device);
            testArchives(editing);

            // Devices first, as the host lets them go, then the documents.
            device.reset();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            editing.forgetProject();
        }

        testRestoresFromTheArchive(folder);
        testFindsTheAraPluginOnATrack();
        testHoldsTracksNotYetBound(file);
        testRendersOnlyTheClipsAsked(folder);

        magda::test::resetJuceProjectState();
        folder.deleteRecursively();
    }

  private:
    static const magda::engine::TempoMap& tempo() {
        static const magda::engine::TempoMap map;
        return map;
    }

    std::unique_ptr<EngineExternalDevice> load() {
        juce::String error;
        auto instance = formats_.createPluginInstance(plugin_, kRate, kBlock, error);
        expect(instance != nullptr, error);
        if (instance == nullptr)
            return nullptr;
        magda::DeviceInfo info;
        info.name = plugin_.name;
        info.format = magda::PluginFormat::VST3;
        return std::make_unique<EngineExternalDevice>(std::move(instance), info, false);
    }

    /** @brief Process one block at @p seconds with the input full of 0.5, and return it. */
    juce::AudioBuffer<float> blockAt(EngineExternalDevice& device, double seconds) {
        juce::AudioBuffer<float> audio(2, kBlock);
        for (int c = 0; c < 2; ++c)
            juce::FloatVectorOperations::fill(audio.getWritePointer(c), 0.5f, kBlock);

        magda::engine::DeviceBlock block;
        block.audio = juce::dsp::AudioBlock<float>(audio);
        block.block.numSamples = kBlock;
        block.block.playing = true;
        block.block.seconds = {seconds, seconds + kBlock / kRate};
        block.block.beats = {seconds * 2.0, (seconds + kBlock / kRate) * 2.0};
        device.process(block);
        return audio;
    }

    /** @brief How many samples of @p audio miss the file from @p fileStart on. */
    static int mismatches(const juce::AudioBuffer<float>& audio, int fileStart) {
        int missed = 0;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < kBlock; ++i) {
                const auto expected = fileStart + i >= 0 && fileStart + i < kFileSamples
                                          ? sampleAt(c, fileStart + i)
                                          : 0.0f;
                if (std::abs(audio.getSample(c, i) - expected) > 1.0e-6f)
                    ++missed;
            }
        return missed;
    }

    void testPlaysTheClipAtItsPosition(EngineExternalDevice& device) {
        beginTest("The track plays its clip through the plugin, in place of its input");
        expectEquals(mismatches(blockAt(device, 2.0), 0), 0, "at the clip's start");
        expectEquals(mismatches(blockAt(device, 2.5), static_cast<int>(0.5 * kRate)), 0,
                     "half a second in");
        expectEquals(mismatches(blockAt(device, 1.0), -kFileSamples), 0, "before it: silence");
    }

    void testFollowsAMovedClip(EngineExternalDevice& device) {
        beginTest("Moving the clip moves what the plugin plays, without pausing it");
        auto& clips = magda::ClipManager::getInstance();
        const auto before = prepares(device);
        clips.getClip(clip_)->setPlacementBeats(8.0, 4.0);
        clips.forceNotifyClipPropertyChanged(clip_);

        expectEquals(mismatches(blockAt(device, 4.0), 0), 0, "at the new start");
        expectEquals(mismatches(blockAt(device, 2.0), -kFileSamples), 0, "at the old: silence");
        expectEquals(prepares(device), before, "no dry moment while it moved (#3137)");
    }

    /** @brief How many times the fixture has been prepared, from its counter parameter. */
    static int prepares(EngineExternalDevice& device) {
        for (auto* parameter : device.plugin().getParameters())
            if (parameter->getName(32) == "Prepares")
                return juce::roundToInt(parameter->getValue() * 1000.0f);
        return -1;
    }

    void testPlaysAReversedClipRaw(EngineExternalDevice& device) {
        beginTest("A reversed clip plays raw through the plugin: reverse stands down there");
        auto& clips = magda::ClipManager::getInstance();
        clips.getClip(clip_)->primaryEvent()->reversed = true;
        clips.forceNotifyClipPropertyChanged(clip_);

        expectEquals(mismatches(blockAt(device, 4.0), 0), 0, "forwards, from the file's start");

        clips.getClip(clip_)->primaryEvent()->reversed = false;
        clips.forceNotifyClipPropertyChanged(clip_);
    }

    void testPlaysALoopingClipOnce(EngineExternalDevice& device) {
        beginTest("A looping clip plays once, raw, through the plugin: loop stands down there");
        auto& clips = magda::ClipManager::getInstance();
        auto* clip = clips.getClip(clip_);
        clip->loopEnabled = true;
        clip->primaryEvent()->loopStartSamples = 0;
        clip->primaryEvent()->loopLengthSamples = static_cast<std::int64_t>(0.5 * kRate);
        clips.forceNotifyClipPropertyChanged(clip_);

        // Three quarters of a second in is past the loop's end, and still the file, not a wrap.
        expectEquals(mismatches(blockAt(device, 4.75), static_cast<int>(0.75 * kRate)), 0);

        clip = clips.getClip(clip_);
        clip->loopEnabled = false;
        clips.forceNotifyClipPropertyChanged(clip_);
    }

    void testLeavesTheTrackItMovedFrom(AraTrackEditing& editing, EngineExternalDevice& device) {
        beginTest("A clip moved to another track of the same plugin plays only there");
        constexpr magda::TrackId kOther = kTrack + 1;
        auto other = load();
        if (other == nullptr)
            return;
        editing.attach(kOther, *other);
        other->prepare({.sampleRate = kRate, .maxBlockSize = kBlock, .numChannels = 2});

        auto& clips = magda::ClipManager::getInstance();
        clips.moveClipToTrack(clip_, kOther);
        expectEquals(mismatches(blockAt(*other, 4.0), 0), 0, "on the new track");
        expectEquals(mismatches(blockAt(device, 4.0), -kFileSamples), 0, "on the old: silence");

        const auto before = prepares(device);
        clips.forceNotifyClipPropertyChanged(clip_);
        expectEquals(prepares(device), before, "the old track's plugin is left alone after");

        clips.moveClipToTrack(clip_, kTrack);
        expectEquals(mismatches(blockAt(device, 4.0), 0), 0, "back on the first track");
        expectEquals(mismatches(blockAt(*other, 4.0), -kFileSamples), 0, "and gone from the other");

        beginTest("A clip a render withholds can move to another track and back");
        const magda::engine::RenderContext context{
            .sampleRate = kRate, .maxBlockSize = kBlock, .numChannels = 2};
        device.playOnly({clip_ + 1000});
        device.prepare(context);
        expectEquals(mismatches(blockAt(device, 4.0), -kFileSamples), 0, "withheld");
        clips.moveClipToTrack(clip_, kOther);
        device.playOnly({});
        device.prepare(context);
        expectEquals(mismatches(blockAt(*other, 4.0), 0), 0, "on the new track");
        expectEquals(mismatches(blockAt(device, 4.0), -kFileSamples), 0, "on the old: silence");
        clips.moveClipToTrack(clip_, kTrack);
        expectEquals(mismatches(blockAt(device, 4.0), 0), 0, "back on the first track");
    }

    void testArchives(AraTrackEditing& editing) {
        beginTest("Saving archives the plugin's document beside the project");
        const auto media = magda::ProjectManager::getInstance().getMediaDirectory();
        editing.saveArchives(media);

        juce::MemoryBlock data;
        AraTrackEditing::archiveFile(media, plugin_.createIdentifierString()).loadFileAsData(data);
        const std::string bytes(static_cast<const char*>(data.getData()), data.getSize());
        expect(bytes.starts_with("MAGDA-ARA 1"));
        expect(bytes.find("clip:" + std::to_string(clip_) + "/event:") != std::string::npos);
    }

    void testRestoresFromTheArchive(const juce::File& folder) {
        beginTest(
            "A plugin attached in a reopened project restores the archive, file moved or not");
        messages_.clear();
        // Moved since the save: the archive still names its source (#3137).
        auto& clips = magda::ClipManager::getInstance();
        const auto source = clips.getClip(clip_)->primaryEvent()->sourceId;
        const auto moved = folder.getChildFile("moved").getChildFile("vocal.wav");
        moved.getParentDirectory().createDirectory();
        juce::File(magda::sourcePathOf(source)).copyFileTo(moved);
        magda::SourcePool::getInstance().relink(source, moved.getFullPathName());
        clips.forceNotifyClipPropertyChanged(clip_);
        {
            AraTrackEditing editing(formats_, known_, tempo);
            editing.notify = [this](const juce::String& message) { messages_.add(message); };
            auto device = load();
            if (device == nullptr)
                return;
            editing.attach(kTrack, *device);
            device->prepare({.sampleRate = kRate, .maxBlockSize = kBlock, .numChannels = 2});
            expect(messages_.isEmpty(), messages_.joinIntoString("\n"));
            expectEquals(mismatches(blockAt(*device, 4.0), 0), 0, "and still plays the clip");

            device.reset();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            editing.forgetProject();
        }
        AraTrackEditing::archiveFile(magda::ProjectManager::getInstance().getMediaDirectory(),
                                     plugin_.createIdentifierString())
            .deleteFile();
    }

    void testFindsTheAraPluginOnATrack() {
        beginTest(
            "A track with an ARA plugin is found, so its clips' stretch and pitch stand down");
        auto& service = magda::PluginService::getInstance();
        if (service.knownList() == nullptr)
            service.useOwnList();
        service.knownList()->addType(plugin_);
        service.knownList()->sendSynchronousChangeMessage();

        auto& tracks = magda::TrackManager::getInstance();
        const auto track = tracks.createTrack("Vocal");
        const auto clip = magda::ClipManager::getInstance().createAudioClipBeats(
            track, 0.0, 4.0, "/tmp/magda_ara_track_editing.wav");
        expect(!magda::araPluginForClip(clip).has_value(), "no plugin yet");

        magda::DeviceInfo device;
        device.name = plugin_.name;
        device.format = magda::PluginFormat::VST3;
        device.uniqueId = plugin_.createIdentifierString();
        const auto id = tracks.addDeviceToTrack(track, device);
        expect(magda::araPluginForClip(clip) == plugin_.name);

        tracks.removeDeviceFromTrack(track, id);
        expect(!magda::araPluginOnTrack(track).has_value(), "and gone with it");
        service.knownList()->removeType(plugin_);
    }

    void testHoldsTracksNotYetBound(const juce::File& file) {
        beginTest("A track whose instance has not bound yet has its clips in the document (#3708)");
        auto& service = magda::PluginService::getInstance();
        if (service.knownList() == nullptr)
            service.useOwnList();
        // The same plugin in another format has a document of its own.
        auto otherFormat = plugin_;
        otherFormat.pluginFormatName = "AudioUnit";
        otherFormat.fileOrIdentifier = "AudioUnit:MAGDA ARA Identity";
        service.knownList()->addType(plugin_);
        service.knownList()->addType(otherFormat);
        service.knownList()->sendSynchronousChangeMessage();

        auto& tracks = magda::TrackManager::getInstance();
        auto& clips = magda::ClipManager::getInstance();
        const auto waiting = tracks.createTrack("Muted vocal");
        const auto elsewhere = tracks.createTrack("AU vocal");
        magda::DeviceInfo vst3;
        vst3.name = plugin_.name;
        vst3.format = magda::PluginFormat::VST3;
        vst3.uniqueId = plugin_.createIdentifierString();
        auto au = vst3;
        au.format = magda::PluginFormat::AU;
        au.uniqueId = otherFormat.createIdentifierString();
        // Another ARA plugin ahead of this one does not hide it.
        tracks.addDeviceToTrack(waiting, au);
        tracks.addDeviceToTrack(waiting, vst3);
        tracks.addDeviceToTrack(elsewhere, au);
        const auto waitingClip =
            clips.createAudioClipBeats(waiting, 0.0, 4.0, file.getFullPathName());
        const auto elsewhereClip =
            clips.createAudioClipBeats(elsewhere, 0.0, 4.0, file.getFullPathName());

        const auto media = magda::ProjectManager::getInstance().getMediaDirectory();
        const auto archive = AraTrackEditing::archiveFile(media, plugin_.createIdentifierString());
        {
            AraTrackEditing editing(formats_, known_, tempo);
            auto instance = load();
            if (instance == nullptr)
                return;
            editing.attach(kTrack, *instance);
            editing.saveArchives(media);

            juce::MemoryBlock data;
            archive.loadFileAsData(data);
            const std::string bytes(static_cast<const char*>(data.getData()), data.getSize());
            expect(bytes.find("clip:" + std::to_string(waitingClip) + "/event:") !=
                       std::string::npos,
                   "the unbound track's clip is restored with the rest");
            expect(bytes.find("clip:" + std::to_string(elsewhereClip) + "/event:") ==
                       std::string::npos,
                   "the other format's track is not");

            instance.reset();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            editing.forgetProject();
        }
        archive.deleteFile();
        clips.deleteClip(waitingClip);
        clips.deleteClip(elsewhereClip);
        tracks.deleteTrack(waiting);
        tracks.deleteTrack(elsewhere);
        service.knownList()->removeType(plugin_);
        service.knownList()->removeType(otherFormat);
        service.knownList()->sendSynchronousChangeMessage();
    }

    /** @brief What a clip two seconds long, starting at @p slot times that, plays. */
    using Levels = std::vector<float>;

    /** @brief Expect the live plugin to play @p levels, a clip after the other. */
    void expectPlays(EngineExternalDevice& device, const Levels& levels, const juce::String& when) {
        for (std::size_t slot = 0; slot < levels.size(); ++slot) {
            const auto audio = blockAt(device, 2.0 * static_cast<double>(slot) + 1.0);
            expectWithinAbsoluteError(audio.getSample(0, kBlock / 2), levels[slot], 1.0e-6f,
                                      when + ", clip " + juce::String(slot + 1));
        }
    }

    /** @brief Expect @p file to hold @p levels, a clip after the other and nothing else. */
    void expectHolds(const juce::File& file, const Levels& levels) {
        std::unique_ptr<juce::AudioFormatReader> reader(
            juce::WavAudioFormat().createReaderFor(file.createInputStream().release(), true));
        expect(reader != nullptr, file.getFileName());
        if (reader == nullptr)
            return;
        const auto length = static_cast<int>(levels.size()) * kFileSamples;
        expectEquals(static_cast<int>(reader->lengthInSamples), length);
        juce::AudioBuffer<float> audio(2, length);
        reader->read(&audio, 0, length, 0, true, true);
        for (std::size_t slot = 0; slot < levels.size(); ++slot) {
            const auto range = juce::FloatVectorOperations::findMinAndMax(
                audio.getReadPointer(0, static_cast<int>(slot) * kFileSamples), kFileSamples);
            const auto what = file.getFileName() + ", clip " + juce::String(slot + 1);
            expectWithinAbsoluteError(range.getStart(), levels[slot], 1.0e-4f, what);
            expectWithinAbsoluteError(range.getEnd(), levels[slot], 1.0e-4f, what);
        }
    }

    void testRendersOnlyTheClipsAsked(const juce::File& folder) {
        auto& service = magda::PluginService::getInstance();
        if (service.knownList() == nullptr)
            service.useOwnList();
        service.knownList()->addType(plugin_);
        service.knownList()->sendSynchronousChangeMessage();

        auto& tracks = magda::TrackManager::getInstance();
        auto& clips = magda::ClipManager::getInstance();
        const auto track = tracks.createTrack("Takes");
        magda::DeviceInfo info;
        info.name = plugin_.name;
        info.format = magda::PluginFormat::VST3;
        info.uniqueId = plugin_.createIdentifierString();
        const auto id = tracks.addDeviceToTrack(track, info);

        const Levels all{0.1f, 0.2f, 0.4f};
        std::vector<magda::ClipId> ids;
        for (std::size_t slot = 0; slot < all.size(); ++slot)
            ids.push_back(clips.createAudioClipBeats(
                track, 4.0 * static_cast<double>(slot), 4.0,
                writeLevelFile(folder.getChildFile("take" + juce::String(slot) + ".wav"), all[slot])
                    .getFullPathName()));

        {
            AraTrackEditing editing(formats_, known_, tempo);
            std::shared_ptr<EngineExternalDevice> device = load();
            if (device == nullptr)
                return;
            editing.attach(track, *device);
            device->prepare({.sampleRate = kRate, .maxBlockSize = 2 * kBlock, .numChannels = 2});
            {
                LendingHost host(id, device);
                const auto open = [&host] {
                    return magda::daw::engine_host::createEngineOfflineRenderSession(host, false);
                };
                const auto request = [&](const juce::File& file, std::vector<magda::ClipId> only) {
                    magda::OfflineRenderRequest made;
                    made.destination = file;
                    made.bitDepth = 32;
                    made.sampleRate = kRate;
                    made.blockSize = kBlock;
                    made.range = {{0.0}, {12.0}};
                    made.useMasterPlugins = false;
                    made.trackIds = {track};
                    made.clipIds = std::move(only);
                    return made;
                };

                beginTest("A render of one clip holds only that clip, and all play after (#3777)");
                expectPlays(*device, all, "before");
                const auto start = prepares(*device);
                const auto whole = folder.getChildFile("whole.wav");
                expect(open()->createTask(request(whole, {}))->run().success);
                expectHolds(whole, all);
                const auto usual = prepares(*device) - start;
                expectGreaterThan(usual, 0);
                for (std::size_t slot = 0; slot < all.size(); ++slot) {
                    const auto file = folder.getChildFile("only" + juce::String(slot) + ".wav");
                    const auto before = prepares(*device);
                    const auto result = open()->createTask(request(file, {ids[slot]}))->run();
                    expect(result.success, result.error);
                    Levels only(all.size(), 0.0f);
                    only[slot] = all[slot];
                    expectHolds(file, only);
                    expectPlays(*device, all, "after render " + juce::String(slot + 1));
                    expectEquals(prepares(*device) - before, usual, "no more than any render");
                }

                beginTest("One session renders some clips, then the whole track");
                {
                    const auto session = open();
                    const auto two = folder.getChildFile("two.wav");
                    expect(session->createTask(request(two, {ids[0], ids[2]}))->run().success);
                    expectHolds(two, {all[0], 0.0f, all[2]});
                    expect(session->createTask(request(whole, {}))->run().success);
                    expectHolds(whole, all);
                }

                beginTest("All clips play again after a render is cancelled or fails");
                {
                    const auto session = open();
                    const auto task =
                        session->createTask(request(folder.getChildFile("no.wav"), {ids[1]}));
                    expect(!task->run([] { return true; }, {}).success);
                    expectPlays(*device, {0.0f, all[1], 0.0f}, "cancelled, session open");
                }
                expectPlays(*device, all, "after the cancel");
                expect(!open()->createTask(request(folder, {ids[1]}))->run().success);
                expectPlays(*device, all, "after the failure");

                beginTest("A clip edited during a render of another is not handed over early");
                const auto file = folder.getChildFile("edited.wav");
                const auto added = clips.createAudioClipBeats(
                    track, 20.0, 4.0, folder.getChildFile("take0.wav").getFullPathName());
                {
                    const auto session = open();
                    const auto task = session->createTask(request(file, {ids[1]}));
                    // Moved, deleted and made, each of which syncs the document.
                    clips.getClip(ids[2])->setPlacementBeats(12.0, 4.0);
                    clips.forceNotifyClipPropertyChanged(ids[2]);
                    clips.deleteClip(added);
                    ids.push_back(clips.createAudioClipBeats(
                        track, 8.0, 4.0, folder.getChildFile("take0.wav").getFullPathName()));
                    expectPlays(*device, {0.0f, all[1], 0.0f, 0.0f}, "during");
                    expect(task->run().success);
                    expectHolds(file, {0.0f, all[1], 0.0f});

                    const auto media = magda::ProjectManager::getInstance().getMediaDirectory();
                    editing.saveArchives(media);
                    const auto archive =
                        AraTrackEditing::archiveFile(media, plugin_.createIdentifierString());
                    juce::MemoryBlock data;
                    archive.loadFileAsData(data);
                    const std::string bytes(static_cast<const char*>(data.getData()),
                                            data.getSize());
                    for (const auto clip : ids)
                        expect(bytes.find("clip:" + std::to_string(clip) + "/event:") !=
                                   std::string::npos,
                               "the document keeps every clip");
                    archive.deleteFile();
                }
                const Levels edited{all[0], all[1], all[0], all[2]};
                expectPlays(*device, edited, "after");

                beginTest("A render at the live rate and block size is narrowed too");
                host.live->maxBlockSize = kBlock;
                device->prepare(*host.live);
                const auto first = prepares(*device);
                expect(open()->createTask(request(whole, {}))->run().success);
                const auto second = prepares(*device);
                expect(open()->createTask(request(file, {ids[1]}))->run().success);
                expectEquals(prepares(*device) - second, second - first + 2, "one more each way");
                expectHolds(file, {0.0f, all[1], 0.0f});
                expectPlays(*device, edited, "after");

                beginTest("A plugin whose live session went during the render is left as it is");
                {
                    const auto session = open();
                    expect(session->createTask(request(file, {ids[1]}))->run().success);
                    host.live.reset();
                }
                expectPlays(*device, {0.0f, all[1], 0.0f, 0.0f}, "after");
            }

            device.reset();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            editing.forgetProject();
        }
        for (const auto clip : ids)
            clips.deleteClip(clip);
        tracks.deleteTrack(track);
        service.knownList()->removeType(plugin_);
        service.knownList()->sendSynchronousChangeMessage();
    }

    juce::AudioPluginFormatManager formats_;
    juce::KnownPluginList known_;
    juce::PluginDescription plugin_;
    magda::ClipId clip_ = magda::INVALID_CLIP_ID;
    juce::StringArray messages_;
};

AraTrackEditingTest araTrackEditingTest;

}  // namespace
