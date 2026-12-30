// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "CorrectionProfiles.hpp"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <set>
#include <string_view>
#include <utility>

namespace magda::daw::audio::monitor {

namespace {

constexpr const char* kIndexName = "profiles.json";

constexpr std::pair<BandType, const char*> kBandNames[] = {
    {BandType::Peak, "peak"},
    {BandType::LowPass, "lowPass"},
    {BandType::HighPass, "highPass"},
    {BandType::LowPassFirstOrder, "lowPass1"},
    {BandType::HighPassFirstOrder, "highPass1"},
    {BandType::LowShelf, "lowShelf"},
    {BandType::HighShelf, "highShelf"},
    {BandType::Notch, "notch"},
    {BandType::AllPass, "allPass"},
};

juce::var toVar(const Band& band) {
    auto* object = new juce::DynamicObject();
    for (const auto& [type, name] : kBandNames)
        if (type == band.type)
            object->setProperty("type", name);
    object->setProperty("frequency", band.frequency);
    object->setProperty("gainDb", band.gainDb);
    object->setProperty("q", band.q);
    return object;
}

std::optional<Band> bandFromVar(const juce::var& value) {
    for (const auto& [type, name] : kBandNames) {
        if (value["type"].toString() != name)
            continue;
        Band band{.type = type,
                  .frequency = value["frequency"],
                  .gainDb = value["gainDb"],
                  .q = value["q"]};
        if (std::isfinite(band.gainDb) && band.frequency > 0.0 && band.q > 0.0)
            return band;
    }
    return std::nullopt;
}

/// The file @p taps are kept in, named after what they hold, so a rewrite touches no other.
juce::String tapsFileName(const std::vector<float>& taps) {
    const std::string_view bytes(reinterpret_cast<const char*>(taps.data()),
                                 taps.size() * sizeof(float));
    return juce::String::toHexString(static_cast<juce::int64>(std::hash<std::string_view>{}(bytes)))
               .paddedLeft('0', 16) +
           "-" + juce::String(taps.size()) + ".wav";
}

bool writeTaps(const juce::File& file, const SpeakerCorrection& speaker) {
    if (file.existsAsFile())
        return true;
    juce::TemporaryFile temporary(file);
    {
        std::unique_ptr<juce::OutputStream> stream = temporary.getFile().createOutputStream();
        if (stream == nullptr)
            return false;
        const auto writer = juce::WavAudioFormat().createWriterFor(
            stream,
            juce::AudioFormatWriterOptions()
                .withSampleRate(speaker.tapRate)
                .withNumChannels(1)
                .withBitsPerSample(32)
                .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
        const float* samples[] = {speaker.taps.data()};
        if (writer == nullptr ||
            !writer->writeFromFloatArrays(samples, 1, static_cast<int>(speaker.taps.size())))
            return false;
    }
    return temporary.overwriteTargetFileWithTemporary();
}

std::vector<float> readTaps(const juce::File& file) {
    auto stream = file.createInputStream();
    if (stream == nullptr)
        return {};
    const std::unique_ptr<juce::AudioFormatReader> reader(
        juce::WavAudioFormat().createReaderFor(stream.release(), true));
    if (reader == nullptr || reader->numChannels != 1)
        return {};
    std::vector<float> taps(static_cast<std::size_t>(reader->lengthInSamples));
    float* samples[] = {taps.data()};
    if (!reader->read(samples, 1, 0, static_cast<int>(taps.size())))
        return {};
    return taps;
}

juce::var toVar(const SpeakerCorrection& speaker) {
    auto* object = new juce::DynamicObject();
    object->setProperty("source", speaker.source);
    if (speaker.hasTaps()) {
        object->setProperty("impulseResponse", tapsFileName(speaker.taps));
        object->setProperty("sampleRate", speaker.tapRate);
    }
    juce::Array<juce::var> bands;
    for (const auto& band : speaker.bands)
        bands.add(toVar(band));
    if (!bands.isEmpty())
        object->setProperty("bands", bands);
    return object;
}

SpeakerCorrection speakerFromVar(const juce::var& value, const juce::File& directory) {
    SpeakerCorrection speaker{.source = value["source"].toString()};
    if (const auto name = value["impulseResponse"].toString(); name.isNotEmpty()) {
        speaker.taps = readTaps(directory.getChildFile(juce::File::createLegalFileName(name)));
        speaker.tapRate = value["sampleRate"];
    }
    if (const auto* bands = value["bands"].getArray())
        for (const auto& entry : *bands)
            if (const auto band = bandFromVar(entry))
                speaker.bands.push_back(*band);
    return speaker.isEmpty() ? SpeakerCorrection{} : speaker;
}

}  // namespace

CorrectionProfiles& CorrectionProfiles::getInstance() {
    static CorrectionProfiles instance;
    return instance;
}

void CorrectionProfiles::setDirectory(const juce::File& directory) {
    if (directory == directory_)
        return;
    directory_ = directory;
    profiles_ = read(directory);
    notify();
}

void CorrectionProfiles::setCurrentOutput(MonitorOutput output) {
    if (output == output_)
        return;
    output_ = std::move(output);
    notify();
}

std::shared_ptr<const Correction> CorrectionProfiles::current() const {
    const auto found = profiles_.find(output_);
    return found != profiles_.end() ? found->second : nullptr;
}

std::optional<ImportError> CorrectionProfiles::import(const juce::File& file, ImportTarget target) {
    const auto existing = current();
    const auto imported = importCorrection(file, target, existing ? *existing : Correction{});
    return imported ? setCorrection(*imported) : std::optional(imported.error());
}

std::optional<ImportError> CorrectionProfiles::setCorrection(const Correction& correction) {
    if (!output_.isValid())
        return ImportError{ImportProblem::NoOutput, {}};
    auto changed = profiles_;
    if (correction.isEmpty())
        changed.erase(output_);
    else
        changed[output_] = std::make_shared<const Correction>(correction);
    if (directory_ != juce::File() && !write(directory_, changed))
        return ImportError{ImportProblem::NotSaved, directory_.getFullPathName()};
    profiles_ = std::move(changed);
    notify();
    return std::nullopt;
}

void CorrectionProfiles::notify() {
    listeners_.call(&Listener::monitorCorrectionChanged);
}

CorrectionProfiles::Profiles CorrectionProfiles::read(const juce::File& directory) {
    Profiles profiles;
    const auto index = juce::JSON::parse(directory.getChildFile(kIndexName));
    const auto* entries = index["profiles"].getArray();
    if (entries == nullptr)
        return profiles;
    for (const auto& entry : *entries) {
        MonitorOutput output{.device = entry["device"].toString()};
        if (const auto* channels = entry["channels"].getArray())
            for (const auto& channel : *channels)
                output.channels.push_back(channel);
        Correction correction;
        correction.speakers[0] = speakerFromVar(entry["left"], directory);
        correction.speakers[1] = speakerFromVar(entry["right"], directory);
        if (output.isValid() && !correction.isEmpty())
            profiles[output] = std::make_shared<const Correction>(std::move(correction));
    }
    return profiles;
}

bool CorrectionProfiles::write(const juce::File& directory, const Profiles& profiles) {
    if (directory.createDirectory().failed())
        return false;

    juce::Array<juce::var> entries;
    std::set<juce::String> used;
    for (const auto& [output, correction] : profiles) {
        for (const auto& speaker : correction->speakers) {
            if (!speaker.hasTaps())
                continue;
            const auto name = tapsFileName(speaker.taps);
            if (!writeTaps(directory.getChildFile(name), speaker))
                return false;
            used.insert(name);
        }
        juce::Array<juce::var> channels;
        for (const int channel : output.channels)
            channels.add(channel);
        auto* entry = new juce::DynamicObject();
        entry->setProperty("device", output.device);
        entry->setProperty("channels", channels);
        entry->setProperty("left", toVar(correction->speakers[0]));
        entry->setProperty("right", toVar(correction->speakers[1]));
        entries.add(entry);
    }
    auto* index = new juce::DynamicObject();
    index->setProperty("version", 1);
    index->setProperty("profiles", entries);
    if (!directory.getChildFile(kIndexName).replaceWithText(juce::JSON::toString(juce::var(index))))
        return false;

    // Only once the index no longer names them.
    for (const auto& file : directory.findChildFiles(juce::File::findFiles, false, "*.wav"))
        if (!used.contains(file.getFileName()))
            file.deleteFile();
    return true;
}

}  // namespace magda::daw::audio::monitor
