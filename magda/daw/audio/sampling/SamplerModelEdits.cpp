// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sampling/SamplerModelEdits.hpp"

#include <algorithm>
#include <functional>

#include "core/AppPaths.hpp"
#include "core/DeviceState.hpp"
#include "core/SamplerDevices.hpp"
#include "core/TrackManager.hpp"
#include "plugins/MagdaSamplerPlugin.hpp"
#include "project/ProjectManager.hpp"
#include "sampling/SamplerImport.hpp"

namespace magda::sampler_edits {

namespace {

using Sampler = daw::audio::MagdaSamplerPlugin;
using IDs = Sampler::StateIDs;
using Zone = daw::audio::SamplerZoneSettings;

/// The layout of the device at @p devicePath, or null when it is not built on the Sampler (#3100).
const sampler_devices::Layout* layoutAt(const ChainNodePath& devicePath) {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    return device != nullptr ? sampler_devices::layoutOf(device->pluginId) : nullptr;
}

/// Sampler parameter @p parameter onto the device's slot for it, when it has one.
void setParameter(const ChainNodePath& devicePath, int parameter, float value) {
    if (const auto* layout = layoutAt(devicePath))
        if (const int slot = layout->slot(parameter); slot >= 0)
            TrackManager::getInstance().setDeviceParameterValue(devicePath, slot, value);
}

/// Patch the device's state document on the model; the projection pushes the
/// result into the live device. The model is what autosave writes and what both
/// engines build from, so a change also dirties the project.
bool authorState(const ChainNodePath& devicePath,
                 const std::function<void(device_state::Doc&)>& patch) {
    if (layoutAt(devicePath) == nullptr ||
        !TrackManager::getInstance().updateDeviceAuthoredState(devicePath, patch))
        return false;
    ProjectManager::getInstance().markDirty();
    return true;
}

constexpr int kMarkers[] = {Sampler::kSampleStart, Sampler::kSampleEnd, Sampler::kLoopStart,
                            Sampler::kLoopEnd};

Zone readZone(const device_state::Node& node) {
    const auto& props = node.props;
    const auto number = [&props](const juce::Identifier& id, double fallback) {
        return props.contains(id) ? static_cast<double>(props[id]) : fallback;
    };
    Zone zone;
    zone.source = props[IDs::source].toString();
    zone.rootNote = static_cast<int>(number(IDs::rootNote, 60));
    for (const auto& field : daw::audio::kSamplerZoneFields)
        zone.zones.*field.member = static_cast<int>(number(field.key, field.fallback));
    zone.zones.roundRobin = static_cast<bool>(props[IDs::roundRobin]);
    zone.variation = static_cast<int>(number(IDs::variation, 0));
    zone.tuneCents = static_cast<float>(number(IDs::tune, 0.0));
    zone.gainDb = static_cast<float>(number(IDs::gain, 0.0));
    zone.region.start = number(IDs::start, 0.0);
    zone.region.end = number(IDs::end, 0.0);
    zone.region.loop = static_cast<bool>(props[IDs::loopEnabled]);
    zone.region.loopStart = number(IDs::loopStart, 0.0);
    zone.region.loopEnd = number(IDs::loopEnd, 0.0);
    constexpr auto kChokeMask = (1u << daw::audio::kSamplerChokeGroups) - 1u;
    zone.chokeGroups = static_cast<std::uint32_t>(number(IDs::chokeGroups, 0.0)) & kChokeMask;
    zone.chokedBy = static_cast<std::uint32_t>(number(IDs::chokedBy, 0.0)) & kChokeMask;
    zone.switchLow = static_cast<int>(number(IDs::switchLow, -1));
    zone.switchHigh = static_cast<int>(number(IDs::switchHigh, -1));
    return zone;
}

/// A zone's settings onto @p node. The one-zone sampler's root leaves out what is at its
/// default, so its document reads as it did before zones, and its markers are parameters.
void writeZone(device_state::Node& node, const Zone& zone, bool isRoot) {
    auto& props = node.props;
    const auto set = [&props, isRoot](const juce::Identifier& id, const juce::var& value,
                                      const juce::var& fallback) {
        if (isRoot && value == fallback)
            props.remove(id);
        else
            props.set(id, value);
    };
    props.set(IDs::source, zone.source);
    props.set(IDs::rootNote, zone.rootNote);
    for (const auto& field : daw::audio::kSamplerZoneFields)
        set(field.key, zone.zones.*field.member, field.fallback);
    set(IDs::tune, zone.tuneCents, 0.0f);
    set(IDs::gain, zone.gainDb, 0.0f);
    props.remove(IDs::roundRobin);
    set(IDs::variation, zone.variation, 0);
    for (const auto& [id, mask] :
         {std::pair{IDs::chokeGroups, zone.chokeGroups}, std::pair{IDs::chokedBy, zone.chokedBy}}) {
        if (mask == 0)
            props.remove(id);
        else
            props.set(id, static_cast<int>(mask));
    }
    for (const auto& [id, key] :
         {std::pair{IDs::switchLow, zone.switchLow}, std::pair{IDs::switchHigh, zone.switchHigh}}) {
        if (zone.isSwitched())
            props.set(id, key);
        else
            props.remove(id);
    }
    props.set(IDs::loopEnabled, zone.region.loop);
    if (isRoot)
        return;
    props.set(IDs::start, zone.region.start);
    props.set(IDs::end, zone.region.end);
    props.set(IDs::loopStart, zone.region.loopStart);
    props.set(IDs::loopEnd, zone.region.loopEnd);
}

bool isZoneNode(const device_state::Node& node) {
    return node.type == IDs::zone.toString();
}

bool isArticulationNode(const device_state::Node& node) {
    return node.type == IDs::articulation.toString();
}

void clearArticulations(device_state::Doc& doc) {
    std::erase_if(doc.root.children, isArticulationNode);
    doc.root.props.remove(IDs::articulationKey);
}

void writeArticulations(device_state::Doc& doc, const sampler_import::Instrument& instrument) {
    clearArticulations(doc);
    if (instrument.articulations.empty())
        return;
    for (const auto& articulation : instrument.articulations) {
        device_state::Node node;
        node.type = IDs::articulation.toString();
        node.props.set(IDs::name, articulation.name);
        node.props.set(IDs::key, articulation.key);
        doc.root.children.push_back(std::move(node));
    }
    doc.root.props.set(IDs::articulationKey, instrument.articulationKey);
}

/// Forget the articulations none of @p zones plays any more.
void pruneArticulations(device_state::Doc& doc, const std::vector<Zone>& zones) {
    const auto plays = [&zones](int key) {
        return std::ranges::any_of(zones, [key](const Zone& zone) {
            return zone.isSwitched() && zone.playsOnSwitch(key);
        });
    };
    std::erase_if(doc.root.children, [&plays](const device_state::Node& node) {
        return isArticulationNode(node) && !plays(static_cast<int>(node.props[IDs::key]));
    });
    if (std::ranges::none_of(doc.root.children, isArticulationNode))
        doc.root.props.remove(IDs::articulationKey);
}

/// What a newly chosen @p file plays: all of it, rooted where its metadata says.
std::optional<Zone> zoneFor(const juce::File& file) {
    const auto choice = Sampler::readSampleChoice(file);
    if (!choice.valid)
        return std::nullopt;
    Zone zone;
    zone.source = file.getFullPathName();
    zone.rootNote = choice.rootNote;
    zone.region.end = choice.markerSeconds;
    zone.region.loopEnd = choice.markerSeconds;
    return zone;
}

/// The samples among @p files, folders opened.
juce::Array<juce::File> samplesIn(const juce::Array<juce::File>& files) {
    juce::Array<juce::File> samples;
    for (const auto& file : files) {
        if (file.isDirectory()) {
            auto inside = file.findChildFiles(juce::File::findFiles, true);
            inside.sort();
            for (const auto& child : inside)
                if (Sampler::readSampleChoice(child).valid)
                    samples.add(child);
        } else if (Sampler::readSampleChoice(file).valid) {
            samples.add(file);
        }
    }
    return samples;
}

}  // namespace

bool setLoopEnabled(const ChainNodePath& devicePath, bool enabled) {
    return authorState(devicePath, [enabled](device_state::Doc& doc) {
        doc.root.props.set(Sampler::StateIDs::loopEnabled, enabled);
    });
}

bool setRootNote(const ChainNodePath& devicePath, int note) {
    return authorState(devicePath, [note](device_state::Doc& doc) {
        doc.root.props.set(Sampler::StateIDs::rootNote, note);
    });
}

bool loadSample(const ChainNodePath& devicePath, const juce::File& file) {
    const auto choice = Sampler::readSampleChoice(file);
    if (!choice.valid)
        return false;

    const auto& path = file.getFullPathName();
    if (!authorState(devicePath, [&path, &choice](device_state::Doc& doc) {
            // A swap keeps the Root already set, e.g. a pad's (#3431).
            auto& props = doc.root.props;
            const bool keepRoot =
                props[IDs::source].toString().isNotEmpty() && props.contains(IDs::rootNote);
            std::erase_if(doc.root.children, isZoneNode);
            clearArticulations(doc);
            for (const auto& id : {IDs::instrument, IDs::switchLow, IDs::switchHigh})
                props.remove(id);
            props.set(IDs::source, path);
            if (!keepRoot)
                props.set(IDs::rootNote, choice.rootNote);
        }))
        return false;

    // After the state, because the projection seats the model's markers on the
    // device on its way in: written first, they would be the ones the new
    // sample inherits rather than the ones it replaces.
    setParameter(devicePath, Sampler::kSampleStart, 0.0f);
    setParameter(devicePath, Sampler::kSampleEnd, choice.markerSeconds);
    setParameter(devicePath, Sampler::kLoopStart, 0.0f);
    setParameter(devicePath, Sampler::kLoopEnd, choice.markerSeconds);
    return true;
}

std::vector<Zone> zones(const ChainNodePath& devicePath) {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    const auto* layout = layoutAt(devicePath);
    if (device == nullptr || layout == nullptr)
        return {};
    const auto doc = device_state::decode(device->pluginState);
    if (!doc)
        return {};

    std::vector<Zone> found;
    for (const auto& child : doc->root.children)
        if (isZoneNode(child))
            found.push_back(readZone(child));
    daw::audio::numberVariations(found);
    if (!found.empty() || doc->root.props[IDs::source].toString().isEmpty())
        return found;

    auto zone = readZone(doc->root);
    double* const markers[] = {&zone.region.start, &zone.region.end, &zone.region.loopStart,
                               &zone.region.loopEnd};
    for (size_t i = 0; i < std::size(kMarkers); ++i)
        if (const auto* param = device->findParameterByIndex(layout->slot(kMarkers[i])))
            *markers[i] = param->currentValue;
    found.push_back(zone);
    daw::audio::numberVariations(found);
    return found;
}

namespace {

/// setZones(), with @p also written into the same document.
bool writeZones(const ChainNodePath& devicePath, const std::vector<Zone>& zones,
                const std::function<void(device_state::Doc&)>& also) {
    // An empty zone stays a list entry: the one-zone sampler without a source is no zone at all.
    const bool list = zones.size() > 1 || std::ranges::any_of(zones, [](const Zone& zone) {
                          return zone.source.isEmpty();
                      });
    if (!authorState(devicePath, [&zones, list, &also](device_state::Doc& doc) {
            std::erase_if(doc.root.children, isZoneNode);
            if (list) {
                for (const auto& id : {IDs::source, IDs::rootNote, IDs::loopEnabled, IDs::tune,
                                       IDs::gain, IDs::roundRobin, IDs::variation, IDs::chokeGroups,
                                       IDs::chokedBy, IDs::switchLow, IDs::switchHigh})
                    doc.root.props.remove(id);
                for (const auto& field : daw::audio::kSamplerZoneFields)
                    doc.root.props.remove(field.key);
                for (const auto& zone : zones) {
                    device_state::Node node;
                    node.type = IDs::zone.toString();
                    writeZone(node, zone, false);
                    doc.root.children.push_back(std::move(node));
                }
            } else if (zones.empty()) {
                doc.root.props.remove(IDs::source);
            } else {
                writeZone(doc.root, zones.front(), true);
            }
            also(doc);
        }))
        return false;

    // The one zone's markers are the parameters, written after the state for loadSample()'s
    // reason.
    if (zones.size() == 1) {
        const auto& region = zones.front().region;
        const double markers[] = {region.start, region.end, region.loopStart, region.loopEnd};
        for (size_t i = 0; i < std::size(kMarkers); ++i)
            setParameter(devicePath, kMarkers[i], static_cast<float>(markers[i]));
    }
    return true;
}

}  // namespace

bool setZones(const ChainNodePath& devicePath, const std::vector<Zone>& zones) {
    return writeZones(devicePath, zones,
                      [&zones](device_state::Doc& doc) { pruneArticulations(doc, zones); });
}

bool loadSamples(const ChainNodePath& devicePath, const juce::Array<juce::File>& files) {
    const auto samples = samplesIn(files);
    if (samples.isEmpty())
        return false;
    if (samples.size() == 1)
        return loadSample(devicePath, samples.getFirst());

    const auto mapped =
        daw::audio::mapSamplesByName(samples, [](const juce::File& file) -> std::optional<int> {
            const auto choice = Sampler::readSampleChoice(file);
            if (choice.rootFromMetadata)
                return choice.rootNote;
            return std::nullopt;
        });
    std::vector<Zone> zones;
    for (const auto& sample : mapped) {
        auto zone = sample.zone;
        const auto seconds = Sampler::readSampleChoice(sample.file).markerSeconds;
        zone.region.end = seconds;
        zone.region.loopEnd = seconds;
        zones.push_back(zone);
    }
    return setZones(devicePath, zones) && authorState(devicePath, [](device_state::Doc& doc) {
               doc.root.props.remove(IDs::instrument);
           });
}

juce::File soundFontSampleFolder(const juce::File& font) {
    // Named for the file and its version, so an edited SoundFont writes its samples afresh.
    const auto version = font.getFullPathName() + juce::String(font.getSize()) +
                         juce::String(font.getLastModificationTime().toMilliseconds());
    return paths::dataDir()
        .getChildFile("SoundFonts")
        .getChildFile(juce::File::createLegalFileName(font.getFileNameWithoutExtension()) + "-" +
                      juce::String::toHexString(version.hashCode64()));
}

sampler_import::Instrument importInstrument(const ChainNodePath& devicePath, const juce::File& file,
                                            int preset) {
    auto instrument =
        sampler_import::isSoundFont(file)
            ? sampler_import::importSoundFont(file, preset, soundFontSampleFolder(file))
            : sampler_import::importInstrument(file);
    if (instrument.error.isNotEmpty())
        return instrument;
    const auto& path = file.getFullPathName();
    if (!writeZones(devicePath, instrument.zones, [&path, &instrument](device_state::Doc& doc) {
            doc.root.props.set(IDs::instrument, path);
            writeArticulations(doc, instrument);
        })) {
        instrument.error = "The sampler could not be written";
        return instrument;
    }

    // What the formats describe starts from its default, so a previous patch's filter does not
    // colour the instrument.
    constexpr int kImported[] = {Sampler::kAttack,           Sampler::kDecay,
                                 Sampler::kSustain,          Sampler::kRelease,
                                 Sampler::kVelAmount,        Sampler::kPitchEnvAttack,
                                 Sampler::kPitchEnvDecay,    Sampler::kPitchEnvSustain,
                                 Sampler::kPitchEnvRelease,  Sampler::kPitchEnvAmount,
                                 Sampler::kFilterType,       Sampler::kFilterMode,
                                 Sampler::kFilterPoles,      Sampler::kFilterCutoff,
                                 Sampler::kFilterResonance,  Sampler::kFilterKeyTrack,
                                 Sampler::kFilterVelocity,   Sampler::kFilterEnvAttack,
                                 Sampler::kFilterEnvDecay,   Sampler::kFilterEnvSustain,
                                 Sampler::kFilterEnvRelease, Sampler::kFilterEnvAmount,
                                 Sampler::kVariationOrder};
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    const auto* layout = layoutAt(devicePath);
    for (const int parameter : kImported) {
        const auto* slot = device != nullptr && layout != nullptr
                               ? device->findParameterByIndex(layout->slot(parameter))
                               : nullptr;
        if (slot == nullptr)
            continue;
        const auto it = instrument.parameters.find(parameter);
        setParameter(devicePath, parameter,
                     it != instrument.parameters.end() ? it->second : slot->defaultValue);
    }
    return instrument;
}

bool addZones(const ChainNodePath& devicePath, const juce::Array<juce::File>& dropped) {
    const auto files = samplesIn(dropped);
    auto all = zones(devicePath);
    if (all.empty() && files.size() == 1)
        return loadSample(devicePath, files.getFirst());

    const auto before = all.size();
    for (const auto& file : files)
        if (auto added = zoneFor(file)) {
            if (const auto named = daw::audio::noteFromFileName(file.getFileNameWithoutExtension()))
                added->rootNote = *named;
            all.push_back(*added);
        }
    return all.size() > before && setZones(devicePath, all);
}

bool addZone(const ChainNodePath& devicePath, const juce::File& file, int key) {
    auto added = zoneFor(file);
    if (!added)
        return false;
    added->rootNote = added->zones.keyLow = added->zones.keyHigh = juce::jlimit(0, 127, key);
    auto all = zones(devicePath);
    all.push_back(*added);
    return setZones(devicePath, all);
}

bool addEmptyZone(const ChainNodePath& devicePath) {
    auto all = zones(devicePath);
    all.emplace_back();
    return setZones(devicePath, all);
}

bool setZoneSample(const ChainNodePath& devicePath, int index, const juce::File& file) {
    auto all = zones(devicePath);
    const auto chosen = zoneFor(file);
    if (!chosen || index < 0 || index >= static_cast<int>(all.size()))
        return false;
    auto& zone = all[static_cast<size_t>(index)];
    // The zone keeps its ranges, tune and gain; its root moves only when the file names one.
    const auto choice = Sampler::readSampleChoice(file);
    if (const auto named = daw::audio::noteFromFileName(file.getFileNameWithoutExtension()))
        zone.rootNote = *named;
    else if (choice.rootFromMetadata)
        zone.rootNote = choice.rootNote;
    const bool loop = zone.region.loop;
    zone.source = chosen->source;
    zone.region = chosen->region;
    zone.region.loop = loop;
    return setZones(devicePath, all);
}

bool updateZone(const ChainNodePath& devicePath, int index, const Zone& zone) {
    auto all = zones(devicePath);
    if (index < 0 || index >= static_cast<int>(all.size()))
        return false;
    all[static_cast<size_t>(index)] = zone;
    return setZones(devicePath, all);
}

bool removeZone(const ChainNodePath& devicePath, int index) {
    auto all = zones(devicePath);
    if (index < 0 || index >= static_cast<int>(all.size()))
        return false;
    all.erase(all.begin() + index);
    return setZones(devicePath, all);
}

}  // namespace magda::sampler_edits
