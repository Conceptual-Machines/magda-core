// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>

#include "core/VariationPicker.hpp"
#include "plugins/MagdaSamplerPlugin.hpp"
#include "sampling/SamplerImport.hpp"

/**
 * @file SamplerImportBuilder.hpp
 * @brief What every instrument importer shares (#3099, #2210): a region in its file's frames into
 *        a zone, and the device-wide values, first come first kept. Internal to the importers.
 */

namespace magda::sampler_import::detail {

using Sampler = daw::audio::MagdaSamplerPlugin;
using Zone = daw::audio::SamplerZoneSettings;

/// A sample file's rate and length, and the root and loop its metadata names.
struct SampleFacts {
    double rate = 0.0;
    juce::int64 length = 0;
    std::optional<int> root;
    std::optional<std::pair<juce::int64, juce::int64>> loop;  ///< End exclusive.
};

/// A region in its file's frames, before it is a zone.
struct Region {
    juce::File file;
    std::optional<int> root;  ///< Unset: the file's metadata, else middle C.
    magda::ChainZones zones;
    float tuneCents = 0.0f;
    float gainDb = 0.0f;
    juce::int64 offset = 0;
    std::optional<juce::int64> end;  ///< Exclusive.
    std::optional<bool> loop;        ///< Unset: whether the file names a loop.
    std::optional<juce::int64> loopStart, loopEnd;
    /// The file's names for the choke groups the region silences and is silenced by (#3534).
    juce::StringArray chokeGroups, chokedBy;
    /// Its place in a round robin the file numbers, from 1, and the start of its range of random
    /// numbers (#3916). Regions alike in both play together.
    int turn = 0;
    std::optional<double> random;
    /// The file's name for the articulation the region belongs to (#3892).
    juce::String articulation;
};

inline float decibels(double linear) {
    return static_cast<float>(20.0 * std::log10(std::max(linear, 1.0e-5)));
}

class Builder {
  public:
    Builder() {
        formats_.registerBasicFormats();
    }

    void drop(const juce::String& what) {
        out.dropped.addIfNotAlreadyThere(what);
    }

    /// A device-wide value: the first region's is kept, a different one later is reported.
    void parameter(int index, double value, const juce::String& name) {
        const auto info = Sampler::slotDescriptor(index);
        const auto clamped = juce::jlimit(info.minValue, info.maxValue, static_cast<float>(value));
        auto& values = playsAtLoad ? out.parameters : otherParameters_;
        const auto [it, added] = values.emplace(index, clamped);
        if (!added && std::abs(it->second - clamped) > 1.0e-4f)
            conflicts_.addIfNotAlreadyThere(name);
        parameterNames_.emplace(index, name);
    }

    void add(const Region& region) {
        const auto* facts = factsFor(region.file);
        if (facts == nullptr) {
            ++missing_;
            return;
        }
        const auto seconds = [facts](juce::int64 frames) {
            const auto limit =
                static_cast<double>(Sampler::slotDescriptor(Sampler::kSampleEnd).maxValue);
            return std::min(limit,
                            static_cast<double>(std::clamp<juce::int64>(frames, 0, facts->length)) /
                                facts->rate);
        };
        Zone zone;
        zone.source = region.file.getFullPathName();
        zone.rootNote = juce::jlimit(0, 127, region.root.value_or(facts->root.value_or(60)));
        zone.zones = region.zones.clamped();
        zone.tuneCents = region.tuneCents;
        zone.gainDb = region.gainDb;
        zone.region.start = seconds(region.offset);
        zone.region.end = seconds(region.end.value_or(facts->length));
        zone.region.loop = region.loop.value_or(facts->loop.has_value());
        const auto fileLoop =
            facts->loop.value_or(std::pair<juce::int64, juce::int64>{0, facts->length});
        zone.region.loopStart = seconds(region.loopStart.value_or(fileLoop.first));
        zone.region.loopEnd = seconds(region.loopEnd.value_or(fileLoop.second));
        zone.switchLow = switchLow;
        zone.switchHigh = switchHigh;
        out.zones.push_back(std::move(zone));
        labels_.push_back(region.articulation);
        chokes_.push_back({region.chokeGroups, region.chokedBy});
        turns_.emplace_back(region.turn, region.random);
    }

    Instrument finish(const juce::String& emptyError) {
        assignChokeGroups();
        nameArticulations();
        mergeOtherParameters();
        numberTurns();
        if (!conflicts_.isEmpty())
            out.dropped.add(conflicts_.joinIntoString(", ") + " varying by " + usedZone);
        for (const auto& last : lastDropped_)
            drop(last);
        if (missing_ > 0)
            out.dropped.add(juce::String(missing_) +
                            (missing_ == 1 ? " missing sample" : " missing samples"));
        if (out.zones.empty() && out.error.isEmpty())
            out.error = missing_ > 0 ? "None of its samples could be found or read" : emptyError;
        return std::move(out);
    }

    Instrument out;
    /// The keyswitch the file starts on: an SFZ's sw_default, else its first.
    std::optional<int> keyswitch;
    /// The key switches of the region being read, -1 when it has none, and whether it plays as
    /// the file loads.
    int switchLow = -1, switchHigh = -1;
    bool playsAtLoad = true;
    /// Whether some of the variations read take turns in order, and some at random.
    bool ordered = false, random = false;
    /// Whose device-wide values are kept when the zones disagree, for the report.
    juce::String usedZone = "region (the first region's are used)";

    /// Reported after everything else, being in nearly every file of its kind.
    void dropLast(const juce::String& what) {
        lastDropped_.addIfNotAlreadyThere(what);
    }

  private:
    /// An articulation for each run of keys that switch to the same zones.
    void nameArticulations() {
        std::vector<size_t> before;
        for (int key = 0; key < 128; ++key) {
            std::vector<size_t> selected;
            for (size_t i = 0; i < out.zones.size(); ++i)
                if (out.zones[i].isSwitched() && out.zones[i].playsOnSwitch(key))
                    selected.push_back(i);
            if (!selected.empty() && selected != before)
                out.articulations.push_back({articulationName(selected, key), key});
            before = std::move(selected);
        }
        if (out.articulations.empty())
            return;
        const int start = keyswitch.value_or(-1);
        const bool plays = std::ranges::any_of(out.zones, [start](const Zone& zone) {
            return zone.isSwitched() && zone.playsOnSwitch(start);
        });
        out.articulationKey = plays ? start : out.articulations.front().key;
    }

    /// The label of the zone with the fewest switches, else the key's name; never one in use.
    juce::String articulationName(const std::vector<size_t>& selected, int key) const {
        const auto keyName = juce::MidiMessage::getMidiNoteName(key, true, true, 3);
        juce::String name;
        int fewest = 128;
        for (const auto i : selected)
            if (const int span = out.zones[i].switchHigh - out.zones[i].switchLow;
                labels_[i].isNotEmpty() && span < fewest) {
                name = labels_[i];
                fewest = span;
            }
        if (name.isEmpty())
            return keyName;
        const bool used =
            std::ranges::contains(out.articulations, name, &daw::audio::SamplerArticulation::name);
        return used ? name + " (" + keyName + ")" : name;
    }

    /// The other articulations' device-wide values only count as differing from those kept.
    void mergeOtherParameters() {
        if (out.parameters.empty())
            out.parameters = otherParameters_;
        for (const auto& [index, value] : otherParameters_) {
            const auto kept = out.parameters.find(index);
            const float plays = kept != out.parameters.end()
                                    ? kept->second
                                    : Sampler::slotDescriptor(index).defaultValue;
            if (std::abs(plays - value) > 1.0e-4f)
                conflicts_.addIfNotAlreadyThere(parameterNames_.at(index));
        }
    }

    /// The file's own numbers, or each (turn, random) pair's rank where random ranges part them.
    void numberTurns() {
        std::map<std::pair<int, double>, int> ranks;
        bool ranked = false;
        for (const auto& [turn, start] : turns_)
            if (turn > 0 || start) {
                ranks[{turn, start.value_or(0.0)}] = 0;
                ranked = ranked || start.has_value();
            }
        int next = 0;
        for (auto& [_, rank] : ranks)
            rank = ++next;
        for (size_t i = 0; i < out.zones.size(); ++i)
            if (const auto& [turn, start] = turns_[i]; turn > 0 || start)
                out.zones[i].variation =
                    std::clamp(ranked ? ranks.at({turn, start.value_or(0.0)}) : turn, 1,
                               magda::VariationPicker::kMaxVariations);
        daw::audio::numberVariations(out.zones);

        if (random && ordered)
            drop("random variations beside round robin (all play in turn)");
        else if (random)
            out.parameters[Sampler::kVariationOrder] =
                static_cast<float>(magda::VariationOrder::Random);
    }

    const SampleFacts* factsFor(const juce::File& file) {
        const auto& key = file.getFullPathName();
        if (const auto it = facts_.find(key); it != facts_.end())
            return it->second ? &*it->second : nullptr;

        std::optional<SampleFacts> facts;
        if (std::unique_ptr<juce::AudioFormatReader> reader(formats_.createReaderFor(file));
            reader != nullptr && reader->sampleRate > 0.0) {
            facts.emplace();
            facts->rate = reader->sampleRate;
            facts->length = reader->lengthInSamples;
            const auto& metadata = reader->metadataValues;
            if (metadata.containsKey("MidiUnityNote"))
                facts->root = metadata.getValue("MidiUnityNote", "60").getIntValue();
            // A WAV's smpl loop names its last frame.
            if (metadata.getValue("NumSampleLoops", "0").getIntValue() > 0)
                facts->loop = std::pair{metadata.getValue("Loop0Start", "0").getLargeIntValue(),
                                        metadata.getValue("Loop0End", "0").getLargeIntValue() + 1};
        }
        const auto& stored = facts_.emplace(key, std::move(facts)).first->second;
        return stored ? &*stored : nullptr;
    }

    /// A bit for each group some zone is silenced by, in the order the file names them.
    void assignChokeGroups() {
        juce::StringArray silencing;
        for (const auto& [groups, chokedBy] : chokes_)
            for (const auto& name : chokedBy)
                silencing.addIfNotAlreadyThere(name);
        if (silencing.size() > daw::audio::kSamplerChokeGroups)
            drop("choke groups past " + juce::String(daw::audio::kSamplerChokeGroups));
        const auto mask = [&silencing](const juce::StringArray& names) {
            std::uint32_t bits = 0;
            for (const auto& name : names)
                if (const auto bit = silencing.indexOf(name);
                    bit >= 0 && bit < daw::audio::kSamplerChokeGroups)
                    bits |= 1u << bit;
            return bits;
        };
        for (size_t i = 0; i < out.zones.size() && i < chokes_.size(); ++i) {
            out.zones[i].chokeGroups = mask(chokes_[i].first);
            out.zones[i].chokedBy = mask(chokes_[i].second);
        }
    }

    juce::AudioFormatManager formats_;
    std::vector<std::pair<juce::StringArray, juce::StringArray>> chokes_;
    std::vector<std::pair<int, std::optional<double>>> turns_;
    std::map<juce::String, std::optional<SampleFacts>> facts_;
    std::vector<juce::String> labels_;
    std::map<int, float> otherParameters_;
    std::map<int, juce::String> parameterNames_;
    int missing_ = 0;
    juce::StringArray conflicts_;
    juce::StringArray lastDropped_;
};

}  // namespace magda::sampler_import::detail
