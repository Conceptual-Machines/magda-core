// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// An SFZ's key-switched articulations: imported, switched between and saved (#3892).

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestDeviceMidiBuffer.hpp"
#include "magda/daw/audio/plugins/DeviceStateDocument.hpp"
#include "magda/daw/audio/plugins/MagdaSamplerPlugin.hpp"
#include "magda/daw/audio/sampling/SamplerArticulations.hpp"
#include "magda/daw/audio/sampling/SamplerImport.hpp"
#include "magda/daw/audio/sampling/SamplerModelEdits.hpp"
#include "magda/daw/core/ClipArticulations.hpp"
#include "magda/daw/core/DeviceState.hpp"
#include "magda/daw/core/StateSelectMessage.hpp"
#include "magda/daw/core/TrackManager.hpp"

using namespace magda;
using Sampler = magda::daw::audio::MagdaSamplerPlugin;
using Articulations = std::vector<magda::daw::audio::SamplerArticulation>;
namespace si = magda::sampler_import;

namespace {

juce::File freshDir(const juce::String& name) {
    auto dir =
        juce::File(juce::SystemStats::getEnvironmentVariable(
                       "TMPDIR",
                       juce::File::getSpecialLocation(juce::File::tempDirectory).getFullPathName()))
            .getChildFile("magda_sampler_articulations")
            .getChildFile(name);
    dir.deleteRecursively();
    dir.createDirectory();
    return dir;
}

/// A second of a constant @p level, so what plays is readable off the output.
void writeLevel(const juce::File& file, float level) {
    juce::AudioBuffer<float> buffer(1, 44100);
    juce::FloatVectorOperations::fill(buffer.getWritePointer(0), level, buffer.getNumSamples());
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(new juce::FileOutputStream(file), 44100.0, 1, 16, {}, 0));
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()));
}

/// Sustain on key 24 (0.1), Staccato on 25 (0.2), and 0.4 on key 72 whatever is selected.
juce::File writeInstrument(const juce::String& name) {
    const auto dir = freshDir(name);
    writeLevel(dir.getChildFile("sus.wav"), 0.1f);
    writeLevel(dir.getChildFile("stac.wav"), 0.2f);
    writeLevel(dir.getChildFile("any.wav"), 0.4f);
    const auto sfz = dir.getChildFile("x.sfz");
    sfz.replaceWithText(
        "<global> sw_lokey=24 sw_hikey=25 sw_default=25 amp_veltrack=0\n"
        "<group> sw_last=24 sw_label=Sustain <region> sample=sus.wav lokey=48 hikey=60\n"
        "<group> sw_last=25 sw_label=Staccato <region> sample=stac.wav lokey=48 hikey=60\n"
        "<group> <region> sample=any.wav key=72\n");
    return sfz;
}

ChainNodePath addSampler() {
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    const auto trackId = tracks.createTrack("Sampler", TrackType::Media);
    DeviceInfo device;
    device.name = "Sampler";
    device.pluginId = Sampler::xmlTypeName;
    device.format = PluginFormat::Internal;
    device.isInstrument = true;
    const Sampler metadata;
    for (int index = 0; index < Sampler::kNumParams; ++index) {
        auto info = metadata.parameterInfo(index);
        info.paramIndex = index;
        info.currentValue = info.defaultValue;
        device.parameters.push_back(info);
    }
    return ChainNodePath::topLevelDevice(trackId, tracks.addDeviceToTrack(trackId, device));
}

const DeviceInfo& deviceAt(const ChainNodePath& path) {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(path);
    REQUIRE(device != nullptr);
    return *device;
}

/// A running sampler restored from the model, as the host builds one.
struct Running {
    Sampler sampler;

    explicit Running(const ChainNodePath& path) {
        restore(path);
        sampler.prepare({.sampleRate = 44100.0, .maximumBlockSize = 512});
        sampler.setDisplayValue(Sampler::kVelAmount, 0.0f);
    }
    void restore(const ChainNodePath& path) {
        const auto state = daw::audio::normaliseDeviceState(deviceAt(path).pluginState);
        REQUIRE(state.has_value());
        REQUIRE(sampler.restoreState(state->document.root).ok);
    }
    /// The level at the end of a block that @p midi starts, everything before it cut off.
    float level(const std::vector<juce::MidiMessage>& midi) {
        sampler.reset();
        return more(midi);
    }
    float more(const std::vector<juce::MidiMessage>& midi) {
        magda::test::DeviceMidiBuffer in;
        for (const auto& message : midi)
            in.events.push_back({message, 0});
        juce::AudioBuffer<float> audio(2, 512);
        audio.clear();
        sdk::ProcessContext context;
        context.audio = BufferView(audio.getArrayOfWritePointers(), 2, 512);
        context.midiIn = &in;
        sampler.process(context);
        return audio.getSample(0, 500);
    }
};

juce::MidiMessage on(int note) {
    return juce::MidiMessage::noteOn(1, note, 1.0f);
}
juce::MidiMessage off(int note) {
    return juce::MidiMessage::noteOff(1, note);
}
juce::MidiMessage select(int state) {
    const auto bytes = StateSelectMessage{1, state}.bytes();
    return {bytes.data(), static_cast<int>(bytes.size())};
}
Catch::Approx near(float level) {
    return Catch::Approx(level).margin(0.002);
}

/// What the host does before a save.
void capture(Running& running, const ChainNodePath& path) {
    const auto performed = running.sampler.takePerformedState();
    TrackManager::getInstance().updateDeviceAuthoredState(
        path, [&](device_state::Doc& doc) { daw::audio::applyReportedState(doc, performed); });
}

}  // namespace

TEST_CASE("An SFZ's articulations are all imported, by name", "[sampler][import][3892]") {
    const auto instrument = si::importSfz(writeInstrument("import"));
    REQUIRE(instrument.error.isEmpty());
    CHECK(instrument.zones.size() == 3);
    CHECK(instrument.articulations == Articulations{{"Sustain", 24}, {"Staccato", 25}});
    CHECK(instrument.articulationKey == 25);
    CHECK(instrument.dropped.isEmpty());
}

TEST_CASE("Key switches are read as note names, ranges and offsets", "[sampler][import][3892]") {
    const auto dir = freshDir("switch-forms");
    writeLevel(dir.getChildFile("a.wav"), 0.1f);
    const auto sfz = dir.getChildFile("x.sfz");
    sfz.replaceWithText("<control> sw_octave_offset=1 note_offset=2\n"
                        "<region> sample=a.wav sw_last=c1 sw_label=Long\n"
                        "<region> sample=a.wav sw_lolast=c#1 sw_hilast=d#1\n"
                        "<region> sample=a.wav sw_last=e1 sw_label=Long\n"
                        "<region> sample=a.wav sw_lolast=c1 sw_hilast=e1 sw_label=All\n");
    const auto instrument = si::importSfz(sfz);
    REQUIRE(instrument.zones.size() == 4);
    // Three keys that switch to the same zones are one articulation.
    CHECK(instrument.articulations == Articulations{{"Long", 36}, {"All", 37}, {"Long (E1)", 40}});
    CHECK(instrument.articulationKey == 36);

    sfz.replaceWithText("<region> sample=a.wav sw_last=24\n");
    CHECK(si::importSfz(sfz).articulations == Articulations{{"C0", 24}});
}

TEST_CASE("The device-wide values are the default articulation's", "[sampler][import][3892]") {
    const auto dir = freshDir("switch-parameters");
    writeLevel(dir.getChildFile("a.wav"), 0.1f);
    const auto sfz = dir.getChildFile("x.sfz");
    sfz.replaceWithText("<global> sw_default=25\n"
                        "<region> sample=a.wav sw_last=24 ampeg_release=3 cutoff=500\n"
                        "<region> sample=a.wav sw_last=25 ampeg_release=1\n");
    const auto instrument = si::importSfz(sfz);
    CHECK(instrument.parameters.at(Sampler::kRelease) == Catch::Approx(1.0f));
    CHECK_FALSE(instrument.parameters.contains(Sampler::kFilterCutoff));
    CHECK(instrument.dropped.joinIntoString("; ").contains("ampeg_release"));
}

TEST_CASE("Keys and state selects switch a sampler's articulation", "[sampler][3892]") {
    const auto path = addSampler();
    REQUIRE(sampler_edits::importInstrument(path, writeInstrument("switch")).error.isEmpty());
    Running running(path);

    CHECK(running.level({on(60)}) == near(0.2f));
    // The switch itself is silent, holds after its release and applies in its own block.
    CHECK(running.level({on(24)}) == 0.0f);
    CHECK(running.level({off(24), on(60)}) == near(0.1f));
    CHECK(running.level({on(25), on(60)}) == near(0.2f));
    CHECK(running.level({select(24), on(60)}) == near(0.1f));
    CHECK(running.level({on(72)}) == near(0.4f));
    // Neither a key nor a state no zone has switches anything.
    CHECK(running.level({on(26), select(99), on(60)}) == near(0.1f));
}

TEST_CASE("A sounding note keeps its articulation", "[sampler][3892]") {
    const auto path = addSampler();
    REQUIRE(sampler_edits::importInstrument(path, writeInstrument("ringing")).error.isEmpty());
    Running running(path);
    CHECK(running.level({on(60)}) == near(0.2f));
    CHECK(running.more({on(24)}) == near(0.2f));
    CHECK(running.more({on(59)}) == near(0.3f));
}

TEST_CASE("In Mono and Legato a key switch is not a note", "[sampler][3892]") {
    const auto path = addSampler();
    REQUIRE(sampler_edits::importInstrument(path, writeInstrument("mono")).error.isEmpty());
    Running running(path);
    for (const float mode : {1.0f, 2.0f}) {
        running.sampler.setDisplayValue(Sampler::kVoiceMode, mode);
        CHECK(running.level({on(25), off(25), on(60)}) == near(0.2f));
        CHECK(running.more({on(24)}) == near(0.2f));
        CHECK(running.more({off(24)}) == near(0.2f));
        CHECK(running.level({on(60)}) == near(0.1f));
    }
}

TEST_CASE("The articulation in use is saved and restored", "[sampler][3892]") {
    const auto path = addSampler();
    REQUIRE(sampler_edits::importInstrument(path, writeInstrument("save")).error.isEmpty());
    Running running(path);
    CHECK(running.sampler.takePerformedState().properties().empty());

    running.level({on(24)});
    capture(running, path);
    CHECK(running.sampler.takePerformedState().properties().empty());
    CHECK(sampler_articulations::articulationsOf(deviceAt(path)) ==
          Articulations{{"Sustain", 24}, {"Staccato", 25}});

    Running reopened(path);
    // Saved again before a block has run, it is still the one in the document.
    CHECK(reopened.sampler.takePerformedState().properties().empty());
    CHECK(reopened.level({on(60)}) == near(0.1f));

    // An edit restores the whole document; what was switched to since stays.
    running.level({on(25)});
    auto zone = sampler_edits::zones(path).front();
    zone.gainDb = -1.0f;
    REQUIRE(sampler_edits::updateZone(path, 0, zone));
    running.restore(path);
    CHECK(running.level({on(60)}) == near(0.2f));
}

TEST_CASE("Replacing or removing zones takes their articulations along", "[sampler][3892]") {
    const auto path = addSampler();
    const auto sfz = writeInstrument("replace");
    REQUIRE(sampler_edits::importInstrument(path, sfz).error.isEmpty());

    REQUIRE(sampler_edits::removeZone(path, 0));
    CHECK(sampler_articulations::articulationsOf(deviceAt(path)) ==
          Articulations{{"Staccato", 25}});
    // Down to one zone, the sampler's root carries the switch.
    REQUIRE(sampler_edits::removeZone(path, 1));
    REQUIRE(sampler_edits::zones(path).size() == 1);
    CHECK(sampler_edits::zones(path).front().switchLow == 25);
    CHECK(Running(path).level({on(60)}) == near(0.2f));

    REQUIRE(sampler_edits::loadSample(path, sfz.getSiblingFile("any.wav")));
    CHECK(sampler_articulations::articulationsOf(deviceAt(path)).empty());
    CHECK(Running(path).level({on(60)}) == near(0.4f));
}

TEST_CASE("The articulation lane offers a sampler's articulations",
          "[sampler][articulations][3892]") {
    sampler_articulations::publish();
    const auto path = addSampler();
    auto& tracks = TrackManager::getInstance();
    const auto track = [&]() -> const TrackInfo& { return *tracks.getTrack(path.trackId); };
    CHECK(articulations::stateSources(track()).empty());

    REQUIRE(sampler_edits::importInstrument(path, writeInstrument("lane")).error.isEmpty());
    const auto devices = articulations::stateSources(track());
    REQUIRE(devices.size() == 1);
    tracks.setTrackArticulations(path.trackId, {}, devices.front().device);

    const auto choices = articulations::choicesFor(track());
    REQUIRE(choices.size() == 2);
    CHECK(choices[0].name == "Sustain");

    ClipInfo clip;
    clip.id = 1;
    clip.trackId = path.trackId;
    clip.setMidiContent();
    clip.setPlacementBeats(0.0, 4.0);
    clip.extensionLanes[articulations::kLaneId] = {{0.0, juce::var("Sustain")}};
    const auto events = articulations::playbackEvents(clip, track());
    REQUIRE(events.size() == 1);
    CHECK(events[0].status == GeneratedMidiEvent::kStateSelect);
    CHECK(events[0].data1 == 24);
    tracks.clearAllTracks();
}
