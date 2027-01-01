// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// One variation per hit, with turns of its own per set of zones (#3916).

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <set>

#include "TestDeviceMidiBuffer.hpp"
#include "magda/daw/audio/plugins/DeviceStateDocument.hpp"
#include "magda/daw/audio/plugins/MagdaSamplerPlugin.hpp"
#include "magda/daw/audio/sampling/SamplerImport.hpp"
#include "magda/daw/audio/sampling/SamplerModelEdits.hpp"
#include "magda/daw/core/DeviceState.hpp"
#include "magda/daw/core/TrackManager.hpp"

using namespace magda;
using Sampler = magda::daw::audio::MagdaSamplerPlugin;
using Zone = magda::daw::audio::SamplerZoneSettings;
using IDs = magda::daw::audio::SamplerStateIDs;
using magda::daw::audio::stateKey;
namespace si = magda::sampler_import;

namespace {

juce::File freshDir(const juce::String& name) {
    auto dir =
        juce::File(juce::SystemStats::getEnvironmentVariable(
                       "TMPDIR",
                       juce::File::getSpecialLocation(juce::File::tempDirectory).getFullPathName()))
            .getChildFile("magda_sampler_variations")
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

/// A running sampler restored from the model. What it plays is read as the sum of its levels.
struct Running {
    Sampler sampler;
    bool playing = false;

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
    juce::AudioBuffer<float> block(const std::vector<juce::MidiMessage>& midi) {
        magda::test::DeviceMidiBuffer in;
        for (const auto& message : midi)
            in.events.push_back({message, 0});
        juce::AudioBuffer<float> audio(2, 512);
        audio.clear();
        sdk::ProcessContext context;
        context.audio = BufferView(audio.getArrayOfWritePointers(), 2, 512);
        context.midiIn = &in;
        context.isPlaying = playing;
        sampler.process(context);
        return audio;
    }
    /// The level a hit plays at, in hundredths, once it has faded in.
    int hit(int note, int velocity = 100) {
        block({on(note, velocity)});
        const auto level = juce::roundToInt(100.0f * block({}).getSample(0, 0));
        // Choked and released, so the next hit is heard alone.
        sampler.release();
        return level;
    }
    std::vector<int> hits(int count, int note = 60) {
        std::vector<int> heard;
        for (int i = 0; i < count; ++i)
            heard.push_back(hit(note));
        return heard;
    }
    static juce::MidiMessage on(int note, int velocity = 100) {
        return juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(velocity));
    }
};

/// Zones on key 60 at levels 0.01, 0.02, 0.04 and so on, one per entry of @p regions, which adds
/// its opcodes.
juce::File writeSfz(const juce::String& name, const juce::StringArray& regions) {
    const auto dir = freshDir(name);
    juce::String text = "<global> key=60 amp_veltrack=0\n";
    for (int i = 0; i < regions.size(); ++i) {
        const auto sample = juce::String(i) + ".wav";
        writeLevel(dir.getChildFile(sample), 0.01f * static_cast<float>(1 << i));
        text << "<region> sample=" << sample << " " << regions[i] << "\n";
    }
    const auto sfz = dir.getChildFile("x.sfz");
    sfz.replaceWithText(text);
    return sfz;
}

ChainNodePath import(const juce::String& name, const juce::StringArray& regions) {
    const auto path = addSampler();
    REQUIRE(sampler_edits::importInstrument(path, writeSfz(name, regions)).error.isEmpty());
    return path;
}

std::vector<int> variationsOf(const std::vector<Zone>& zones) {
    std::vector<int> variations;
    for (const auto& zone : zones)
        variations.push_back(zone.variation);
    return variations;
}

}  // namespace

TEST_CASE("Velocity ranges and drums step through their own variations", "[sampler][3916]") {
    const auto path = import(
        "ranges", {"hivel=63 seq_length=2 seq_position=1", "hivel=63 seq_length=2 seq_position=2",
                   "lovel=64 seq_length=2 seq_position=1", "lovel=64 seq_length=2 seq_position=2",
                   "key=36 seq_length=2 seq_position=1", "key=36 seq_length=2 seq_position=2"});
    Running running(path);
    std::vector<int> heard;
    for (int i = 0; i < 3; ++i)
        for (const int level : {running.hit(60, 30), running.hit(60, 100), running.hit(36)})
            heard.push_back(level);
    CHECK(heard == std::vector{1, 4, 16, 2, 8, 32, 1, 4, 16});
}

TEST_CASE("Zones that share a variation play together, those without one always",
          "[sampler][import][3916]") {
    // Close mics in order, then room mics out of order, then a layer on every hit.
    const auto path = import("mics", {"seq_length=2 seq_position=1", "seq_length=2 seq_position=2",
                                      "seq_length=2 seq_position=2", "seq_length=2", ""});
    CHECK(variationsOf(sampler_edits::zones(path)) == std::vector{1, 2, 2, 1, 0});
    Running running(path);
    CHECK(running.hits(3) == std::vector{1 + 8 + 16, 2 + 4 + 16, 1 + 8 + 16});
}

TEST_CASE("The order is forward, backward or random", "[sampler][3916]") {
    const auto path = import("order", {"seq_length=3 seq_position=1", "seq_length=3 seq_position=2",
                                       "seq_length=3 seq_position=3"});
    Running running(path);
    CHECK(running.hits(4) == std::vector{1, 2, 4, 1});
    running.sampler.setDisplayValue(Sampler::kVariationOrder, 1.0f);
    CHECK(running.hits(4) == std::vector{4, 2, 1, 4});
    running.sampler.setDisplayValue(Sampler::kVariationOrder, 2.0f);
    const auto heard = running.hits(40);
    CHECK(std::set<int>(heard.begin(), heard.end()) == std::set{1, 2, 4});
    CHECK(std::ranges::adjacent_find(heard) == heard.end());
}

TEST_CASE("The turns start again with the transport and go on after an edit", "[sampler][3916]") {
    const auto path =
        import("transport", {"seq_length=3 seq_position=1", "seq_length=3 seq_position=2",
                             "seq_length=3 seq_position=3"});
    Running running(path);
    running.playing = true;
    CHECK(running.hits(2) == std::vector{1, 2});

    auto zone = sampler_edits::zones(path).front();
    zone.tuneCents = 10.0f;
    REQUIRE(sampler_edits::updateZone(path, 0, zone));
    running.restore(path);
    CHECK(running.hit(60) == 4);

    CHECK(running.hit(60) == 1);
    running.playing = false;
    running.block({});
    running.playing = true;
    CHECK(running.hits(2) == std::vector{1, 2});
}

TEST_CASE("Random regions import as variations in random order", "[sampler][import][3916]") {
    const auto sfz = writeSfz("random", {"lorand=0.5", "hirand=0.5", "lorand=0.5", ""});
    const auto instrument = si::importSfz(sfz);
    CHECK(instrument.dropped.isEmpty());
    CHECK(variationsOf(instrument.zones) == std::vector{2, 1, 2, 0});
    CHECK(instrument.parameters.at(Sampler::kVariationOrder) == 2.0f);

    // One order for the whole sampler, so a file with both kinds plays in turn and says so.
    const auto mixed = si::importSfz(
        writeSfz("mixed", {"hirand=0.5", "lorand=0.5", "key=36 seq_length=2 seq_position=1",
                           "key=36 seq_length=2 seq_position=2"}));
    CHECK_FALSE(mixed.parameters.contains(Sampler::kVariationOrder));
    CHECK(mixed.dropped.joinIntoString(";").contains("random variations"));
}

TEST_CASE("Importing an instrument without random variations puts the order back",
          "[sampler][import][3916]") {
    const auto path = import("first-random", {"hirand=0.5", "lorand=0.5"});
    const auto order = [&path] {
        return deviceAt(path).findParameterByIndex(Sampler::kVariationOrder)->currentValue;
    };
    CHECK(order() == 2.0f);
    REQUIRE(sampler_edits::importInstrument(path, writeSfz("then-not", {"", ""})).error.isEmpty());
    CHECK(order() == 0.0f);
}

TEST_CASE("DecentSampler positions and random modes import as variations",
          "[sampler][import][3916]") {
    const auto dir = freshDir("decent");
    writeLevel(dir.getChildFile("a.wav"), 0.1f);
    const auto preset = dir.getChildFile("x.dspreset");
    const auto importAs = [&preset](const juce::String& mode, const juce::String& second) {
        preset.replaceWithText("<DecentSampler><groups seqMode=\"" + mode +
                               "\"><group><sample path=\"a.wav\" " + second +
                               "/><sample path=\"a.wav\" seqPosition=\"1\"/></group></groups>"
                               "</DecentSampler>");
        return si::importDecentSampler(preset);
    };
    const auto ordered = importAs("round_robin", "seqPosition=\"2\"");
    CHECK(variationsOf(ordered.zones) == std::vector{2, 1});
    CHECK_FALSE(ordered.parameters.contains(Sampler::kVariationOrder));

    const auto random = importAs("random", "seqPosition=\"2\"");
    CHECK(variationsOf(random.zones) == std::vector{2, 1});
    CHECK(random.parameters.at(Sampler::kVariationOrder) == 2.0f);
    CHECK(random.dropped.isEmpty());
}

TEST_CASE("Round robin saved without numbers keeps its order", "[sampler][3916]") {
    const auto path = import("saved", {"hivel=63", "hivel=63", "lovel=64", "", "lovel=64"});
    TrackManager::getInstance().updateDeviceAuthoredState(path, [](device_state::Doc& doc) {
        int zone = 0;
        for (auto& node : doc.root.children)
            if (node.type == IDs::zone.toString()) {
                node.props.remove(IDs::variation);
                // All but the fourth, which plays on every hit.
                node.props.set(IDs::roundRobin, zone++ != 3);
            }
    });
    CHECK(variationsOf(sampler_edits::zones(path)) == std::vector{1, 2, 1, 0, 2});
    Running running(path);
    CHECK(running.hits(3) == std::vector{8 + 4, 8 + 16, 8 + 4});
    CHECK(running.hit(60, 30) == 8 + 1);

    // An edit saves the numbers in its place.
    REQUIRE(sampler_edits::updateZone(path, 0, sampler_edits::zones(path).front()));
    const auto doc = device_state::decode(deviceAt(path).pluginState);
    REQUIRE(doc.has_value());
    for (const auto& node : doc->root.children)
        CHECK_FALSE(node.props.contains(IDs::roundRobin));
    CHECK(variationsOf(sampler_edits::zones(path)) == std::vector{1, 2, 1, 0, 2});
}

TEST_CASE("Cut repeats fades out the same note's last hit in 3 ms", "[sampler][3916]") {
    const auto path =
        import("cut", {"seq_length=2 seq_position=1", "seq_length=2 seq_position=2", "key=36"});
    Running running(path);
    running.sampler.setDisplayValue(Sampler::kRelease, 5.0f);
    const auto after = [&running](bool cut) {
        running.sampler.reset();
        running.sampler.setDisplayValue(Sampler::kVariationCut, cut ? 1.0f : 0.0f);
        running.block({Running::on(36), Running::on(60)});
        // Let go, it still rings in its release.
        running.block({juce::MidiMessage::noteOff(1, 60)});
        return running.block({Running::on(60)});
    };
    // The first hit at 0.01 and the other key at 0.04 ring on under the second at 0.02.
    CHECK(after(false).getSample(0, 200) == Catch::Approx(0.07f).margin(0.002));
    // 3 ms is 132 samples.
    const auto cut = after(true);
    CHECK(cut.getSample(0, 60) > cut.getSample(0, 200) + 0.003f);
    CHECK(cut.getSample(0, 200) == Catch::Approx(0.06f).margin(0.0005));
}

TEST_CASE("With keys on, the last key played picks the variation and there are no turns",
          "[sampler][3918]") {
    const auto path = import("keys", {"seq_length=3 seq_position=1", "seq_length=3 seq_position=2",
                                      "seq_length=3 seq_position=3", "key=36",
                                      "key=37 seq_length=3 seq_position=2"});
    Running running(path);
    const auto off = [](int note) { return juce::MidiMessage::noteOff(1, note); };
    const auto level = [&running](const std::vector<juce::MidiMessage>& midi) {
        running.block(midi);
        return juce::roundToInt(100.0f * running.block({}).getSample(0, 0));
    };
    // Each hit is let go at once, so the next is heard alone.
    running.sampler.setDisplayValue(Sampler::kRelease, 0.001f);
    const auto hit = [&](int note) {
        const int heard = level({Running::on(note)});
        level({off(note)});
        return heard;
    };

    CHECK(hit(60) == 1);

    running.sampler.setDisplayValue(Sampler::kVariationKeys, 1.0f);
    running.sampler.setDisplayValue(Sampler::kVariationKey, 1.0f);
    // Variation 1 before any key, whatever the turn would have been.
    CHECK(hit(60) == 1);
    CHECK(hit(60) == 1);
    CHECK(level({Running::on(3)}) == 0);
    CHECK(running.sampler.getKeyedVariation() == 3);
    CHECK(hit(60) == 4);
    CHECK(hit(60) == 4);
    // All always plays, and a sound without the variation plays its lowest.
    CHECK(hit(36) == 8);
    CHECK(hit(37) == 16);
    // It stays when let go, until another is pressed.
    level({off(3)});
    CHECK(hit(60) == 4);
    level({Running::on(1)});
    CHECK(hit(60) == 1);
    level({Running::on(2), off(1)});
    level({off(2)});
    CHECK(running.sampler.getKeyedVariation() == 2);
    CHECK(hit(60) == 2);
    level({juce::MidiMessage::allNotesOff(1)});
    CHECK(hit(60) == 2);

    // Off again, the notes take turns on from there.
    running.sampler.setDisplayValue(Sampler::kVariationKeys, 0.0f);
    CHECK(hit(60) == 4);
    CHECK(hit(60) == 1);
}

TEST_CASE("A variation key plays no zone, in any voice mode", "[sampler][3918]") {
    const auto path = import("silent", {"lokey=0 hikey=127 seq_length=2 seq_position=1",
                                        "lokey=0 hikey=127 seq_length=2 seq_position=2"});
    for (const float mode : {0.0f, 1.0f, 2.0f}) {
        Running running(path);
        running.sampler.setDisplayValue(Sampler::kVoiceMode, mode);
        // Off, the key is a note like any other.
        running.block({Running::on(1)});
        CHECK(running.block({}).getMagnitude(0, 512) > 0.0f);
        running.sampler.reset();

        running.sampler.setDisplayValue(Sampler::kVariationKeys, 1.0f);
        running.block({Running::on(1)});
        CHECK(running.block({}).getMagnitude(0, 512) == 0.0f);
        running.block({Running::on(60)});
        CHECK(running.block({}).getSample(0, 0) == Catch::Approx(0.02f).margin(0.001));
        // Letting go of it leaves the note alone.
        running.block({juce::MidiMessage::noteOff(1, 1)});
        CHECK(running.block({}).getSample(0, 0) == Catch::Approx(0.02f).margin(0.001));
        // Past the last variation a key is a note again.
        running.sampler.reset();
        running.block({Running::on(2)});
        CHECK(running.block({}).getMagnitude(0, 512) > 0.0f);
        // Turned off again, so is the first key.
        running.sampler.reset();
        running.sampler.setDisplayValue(Sampler::kVariationKeys, 0.0f);
        running.block({Running::on(1)});
        CHECK(running.block({}).getMagnitude(0, 512) > 0.0f);
    }
}

TEST_CASE("An articulation's key keeps switching it, and a variation is picked within it",
          "[sampler][3918]") {
    const auto path = import("articulated", {"sw_last=1 sw_default=1 seq_length=2 seq_position=1",
                                             "sw_last=1 seq_length=2 seq_position=2",
                                             "sw_last=2 seq_length=2 seq_position=1",
                                             "sw_last=2 seq_length=2 seq_position=2"});
    Running running(path);
    // Keys 0 and 1 would pick variations 1 and 2, but 1 is an articulation's.
    running.sampler.setDisplayValue(Sampler::kVariationKeys, 1.0f);
    running.block({Running::on(1)});
    CHECK(running.sampler.getKeyedVariation() == 1);
    running.block({Running::on(2)});
    running.block({Running::on(0), Running::on(60)});
    CHECK(running.sampler.getKeyedVariation() == 1);
    CHECK(running.block({}).getSample(0, 0) == Catch::Approx(0.04f).margin(0.001));
}
