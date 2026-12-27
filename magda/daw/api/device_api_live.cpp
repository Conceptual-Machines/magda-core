// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "device_api_live.hpp"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "../audio/DeviceParameterDisplayTextProvider.hpp"
#include "../audio/DeviceParameterList.hpp"
#include "../audio/plugins/DeviceCatalogParameters.hpp"
#include "../audio/plugins/DevicePatchCompiler.hpp"
#include "../audio/plugins/DeviceStateHydration.hpp"
#include "../audio/plugins/InternalPluginRegistry.hpp"
#include "../audio/plugins/MagdaDevice.hpp"
#include "../audio/plugins/compiled/CompiledPluginRegistry.hpp"
#include "../core/AutomationManager.hpp"
#include "../core/ChainWalk.hpp"
#include "../core/DrumGridPads.hpp"
#include "../core/InsertCcKnobs.hpp"
#include "../core/PadCommands.hpp"
#include "../core/ParameterUtils.hpp"
#include "../core/PluginCapabilities.hpp"
#include "../core/PluginParameterConfigStore.hpp"
#include "../core/PluginPresetScanner.hpp"
#include "../core/PresetManager.hpp"
#include "../core/TrackCommands.hpp"
#include "../core/TrackManager.hpp"
#include "../core/TrackPropertyCommands.hpp"
#include "../core/UndoManager.hpp"
#include "../core/controllers/BindingRegistry.hpp"
#include "../engine/AudioEngine.hpp"
#include "../engine/PluginService.hpp"
#include "../project/serialization/ProjectSerializer.hpp"
#include "devices/DeviceReadings.hpp"
#include "plugin_api_live.hpp"

namespace magda {

namespace {

std::vector<BoundControlReference> boundControlReferences();

juce::String sidechainEndpointId(TrackId trackId) {
    return "track:" + juce::String(trackId);
}

std::optional<TrackId> sidechainTrackId(const juce::String& endpointId) {
    if (!endpointId.startsWith("track:"))
        return std::nullopt;
    const auto suffix = endpointId.substring(6);
    if (suffix.isEmpty() || suffix.containsOnly("0123456789") == false)
        return std::nullopt;
    return static_cast<TrackId>(suffix.getIntValue());
}

SidechainCapabilities sidechainCapabilities(const DeviceInfo& device) {
    SidechainCapabilities result;
    result.audio = device.sidechainPort.takesAudio();
    result.midi = supportsMidiSidechainSource(device);
    result.noteRange = result.midi;
    result.audioChannels = result.audio ? device.sidechainPort.channels : 0;
    if (result.audio) {
        result.tapPoints = {ModTapPoint::PreFx, ModTapPoint::PostFx, ModTapPoint::PostFader};
        result.gain = true;
        result.listen = true;
        result.keyFilter = true;
        // The engine adapts the source width to the declared port, so that is the
        // one mapping advertised.
        result.channelMappings = {"automatic"};
    }
    return result;
}

SidechainCapabilities rackSidechainCapabilities() {
    SidechainCapabilities result;
    result.audio = true;
    result.midi = true;
    result.noteRange = true;
    return result;
}

SidechainView makeSidechainView(const ChainNodePath& ownerPath, SidechainOwnerKind kind,
                                const SidechainCapabilities& capabilities,
                                const SidechainConfig& sidechain) {
    SidechainView result;
    result.ownerPath = ownerPath;
    result.ownerKind = kind;
    result.capabilities = capabilities;
    if (sidechain.isConfigured())
        result.sourceEndpointId = sidechainEndpointId(sidechain.sourceTrackId);
    result.type = sidechain.type;
    result.tapPoint = sidechain.tapPoint;
    result.gainDb = sidechain.gainDb;
    result.enabled = sidechain.enabled && sidechain.isConfigured();
    result.listen = sidechain.listen;
    result.highPassEnabled = sidechain.highPassEnabled;
    result.highPassHz = sidechain.highPassHz;
    result.lowPassEnabled = sidechain.lowPassEnabled;
    result.lowPassHz = sidechain.lowPassHz;
    result.noteLow = sidechain.noteLow;
    result.noteHigh = sidechain.noteHigh;
    return result;
}

std::optional<TrackId> routeTrackId(const juce::String& route) {
    return sidechainTrackId(route);
}

bool sidechainWouldCreateCycle(const ChainNodePath& ownerPath, const SidechainConfig& proposed) {
    if (!proposed.isActive())
        return false;

    auto& manager = TrackManager::getInstance();
    std::unordered_map<TrackId, std::vector<TrackId>> edges;
    std::unordered_set<TrackId> known;
    manager.forEachTrackIncludingMaster([&](const TrackInfo& track) { known.insert(track.id); });
    const auto addEdge = [&](TrackId source, TrackId destination) {
        if (known.contains(source) && known.contains(destination))
            edges[source].push_back(destination);
    };

    manager.forEachTrackIncludingMaster([&](const TrackInfo& track) {
        if (track.parentId != INVALID_TRACK_ID)
            addEdge(track.id, track.parentId);
        for (const auto& send : track.sends)
            addEdge(track.id, send.destTrackId);
        if (track.multiOutLink)
            addEdge(track.multiOutLink->sourceTrackId, track.id);
        if (const auto source = routeTrackId(track.audioInputDevice))
            addEdge(*source, track.id);
        if (const auto source = routeTrackId(track.midiInputDevice))
            addEdge(*source, track.id);
        if (const auto destination = routeTrackId(track.audioOutputDevice))
            addEdge(track.id, *destination);
        if (const auto destination = routeTrackId(track.midiOutputDevice))
            addEdge(track.id, *destination);

        chain_walk::forEachNode(
            track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
            chain_walk::Pads::Enter,
            [&](const DeviceInfo& device, const ChainNodePath& path) {
                const auto& sidechain = path == ownerPath ? proposed : device.sidechain;
                if (sidechain.isActive())
                    addEdge(sidechain.sourceTrackId, track.id);
            },
            [&](const RackInfo& rack, const ChainNodePath& path) {
                const auto& sidechain = path == ownerPath ? proposed : rack.sidechain;
                if (sidechain.isActive())
                    addEdge(sidechain.sourceTrackId, track.id);
                return chain_walk::Descend::Into;
            });
        for (const auto& element : track.chain.postFxChainElements) {
            const auto path = ChainNodePath::postFxDevice(track.id, element.device.id);
            const auto& sidechain = path == ownerPath ? proposed : element.device.sidechain;
            if (sidechain.isActive())
                addEdge(sidechain.sourceTrackId, track.id);
        }
        for (const auto& element : track.chain.mixerAnalysisElements) {
            const auto path = ChainNodePath::mixerAnalysisDevice(track.id, element.device.id);
            const auto& sidechain = path == ownerPath ? proposed : element.device.sidechain;
            if (sidechain.isActive())
                addEdge(sidechain.sourceTrackId, track.id);
        }
    });

    std::unordered_map<TrackId, int> colour;
    const std::function<bool(TrackId)> visit = [&](TrackId id) {
        if (colour[id] == 1)
            return true;
        if (colour[id] == 2)
            return false;
        colour[id] = 1;
        for (const auto next : edges[id])
            if (visit(next))
                return true;
        colour[id] = 2;
        return false;
    };
    for (const auto id : known)
        if (visit(id))
            return true;
    return false;
}

ReferenceImpactPlan sidechainReferenceImpact(const ChainNodePath& ownerPath,
                                             const SidechainConfig& before,
                                             const SidechainConfig& after) {
    ReferenceImpactPlan result;
    if (!before.isConfigured())
        return result;

    auto& tracks = TrackManager::getInstance();
    const auto bound = boundControlReferences();
    const auto inventory =
        inventoryReferences({tracks.getTracks(), tracks.getTrack(MASTER_TRACK_ID),
                             AutomationManager::getInstance().getLanes(), bound});
    const auto found = std::ranges::find_if(inventory, [&](const ReferenceDescriptor& reference) {
        return reference.kind == ReferenceKind::Sidechain && reference.source.devicePath &&
               *reference.source.devicePath == ownerPath;
    });
    if (found == inventory.end())
        return result;

    const std::array reference{*found};
    ReferencePolicySet policy;
    const bool sameLink = after.isConfigured() && before.type == after.type &&
                          before.sourceTrackId == after.sourceTrackId;
    policy.set(ReferenceKind::Sidechain,
               sameLink ? ReferencePolicy::Preserve : ReferencePolicy::Drop);
    return planReferenceImpacts(reference, {}, policy);
}

juce::String safeText(const char* text) {
    return text != nullptr ? juce::String(text) : juce::String();
}

DeviceCatalogEntry entryFromCompiledSpec(const daw::audio::compiled::CompiledPluginSpec& spec) {
    DeviceCatalogEntry entry;
    entry.catalogId = safeText(spec.pluginId);
    entry.name = safeText(spec.displayName);
    entry.category = safeText(spec.browserCategory);
    entry.description = safeText(spec.description);
    entry.format = PluginFormat::Internal;
    entry.isInstrument = spec.isInstrument;
    entry.type = spec.isInstrument ? DeviceType::Instrument : DeviceType::Effect;
    return entry;
}

DeviceCatalogEntry entryFromInternalSpec(const daw::audio::InternalPluginSpec& spec) {
    DeviceCatalogEntry entry;
    entry.catalogId = safeText(spec.pluginId);
    entry.name = safeText(spec.displayName);
    entry.category = safeText(spec.browserCategory);
    entry.description = safeText(spec.description);
    entry.format = PluginFormat::Internal;
    entry.isInstrument = spec.isInstrument;
    entry.type = spec.isInstrument ? DeviceType::Instrument : DeviceType::Effect;
    return entry;
}

/// The External Insert's two variants, as the browser lists them: one device id, told apart by
/// whether it is an instrument (#3164).
constexpr std::pair<const char*, bool> kInsertVariants[] = {{"external_fx", false},
                                                            {"external_instrument", true}};

std::vector<DeviceCatalogEntry> insertEntries() {
    std::vector<DeviceCatalogEntry> entries;
    const auto* spec = daw::audio::findInternalPluginSpecWithTag("external-insert");
    if (spec == nullptr)
        return entries;
    for (const auto& [catalogId, isInstrument] : kInsertVariants) {
        auto entry = entryFromInternalSpec(*spec);
        entry.catalogId = catalogId;
        entry.name = isInstrument ? "External Instrument" : "External FX";
        entry.isInstrument = isInstrument;
        entry.type = isInstrument ? DeviceType::Instrument : DeviceType::Effect;
        entries.push_back(entry);
    }
    return entries;
}

// External plugins arrive as DeviceInfo from the scan. Only the identifying and
// descriptive fields cross into the catalogue; fileOrIdentifier deliberately
// does not, so a caller can name a plugin without learning where it lives.
DeviceCatalogEntry entryFromScannedPlugin(const DeviceInfo& device) {
    DeviceCatalogEntry entry;
    entry.catalogId = device.pluginId.isNotEmpty() ? device.pluginId : device.uniqueId;
    entry.name = device.name;
    entry.manufacturer = device.manufacturer;
    entry.category = device.browserCategoryOverride;
    entry.format = device.format;
    entry.isInstrument = device.isInstrument;
    entry.type = device.deviceType;
    return entry;
}

/**
 * Build the `DeviceInfo` the model needs from a catalogue id.
 *
 * This is the boundary the catalogue exists to create: a caller names a device
 * by id, and the host supplies the loader details — including the plugin's
 * filesystem location for external plugins, which never leaves this layer.
 */
std::optional<DeviceInfo> deviceFromCatalogId(const juce::String& catalogId) {
    if (catalogId.isEmpty())
        return std::nullopt;

    const auto fromSpec = [&catalogId](const char* displayName, bool isInstrument) {
        DeviceInfo device;
        device.pluginId = catalogId;
        device.name = safeText(displayName);
        device.format = PluginFormat::Internal;
        device.isInstrument = isInstrument;
        device.deviceType = isInstrument ? DeviceType::Instrument : DeviceType::Effect;
        return device;
    };

    if (const auto* spec = daw::audio::compiled::findCompiledPluginSpec(catalogId))
        return fromSpec(spec->displayName, spec->isInstrument);

    for (const auto& [variantId, isInstrument] : kInsertVariants)
        if (catalogId == variantId)
            if (const auto* spec = daw::audio::findInternalPluginSpecWithTag("external-insert")) {
                auto device =
                    fromSpec(isInstrument ? "External Instrument" : "External FX", isInstrument);
                device.pluginId = spec->pluginId;
                return device;
            }

    if (const auto* spec = daw::audio::findInternalPluginSpec(catalogId);
        spec != nullptr && spec->showInBrowser)
        return fromSpec(spec->displayName, spec->isInstrument);

    // External plugins are loaded from the scan record, which carries the
    // fileOrIdentifier the host needs and the catalogue deliberately omits.
    PluginApiLive plugins;
    for (const auto& scanned : plugins.getAllExternalPlugins()) {
        if (scanned.pluginId == catalogId || scanned.uniqueId == catalogId)
            return scanned;
    }

    return std::nullopt;
}

std::optional<ChainNodePath> owningGridPath(const ChainNodePath& padPath) {
    if (!padPath.isPadOwned())
        return std::nullopt;
    const auto* track = TrackManager::getInstance().getTrack(padPath.trackId);
    if (track == nullptr)
        return std::nullopt;
    std::optional<ChainNodePath> result;
    chain_walk::forEachDevice(
        track->chain.fxChainElements, ChainNodePath::trackLevel(padPath.trackId),
        chain_walk::Pads::Enter, [&](const DeviceInfo& device, const ChainNodePath& path) {
            if (device.id != padPath.getPadOwnerDeviceId() || !isPadRackDevice(device.pluginId))
                return true;
            result = path;
            return false;
        });
    return result;
}

/// A preset file's content hash, read again only when its size or time changes (#3736).
juce::String presetContentHash(const juce::File& file) {
    struct Hashed {
        juce::int64 size = 0;
        juce::Time modified;
        juce::String hash;
    };
    static std::mutex mutex;
    static std::map<juce::String, Hashed> hashes;

    const auto path = file.getFullPathName();
    const auto size = file.getSize();
    const auto modified = file.getLastModificationTime();
    {
        const std::scoped_lock lock(mutex);
        const auto found = hashes.find(path);
        if (found != hashes.end() && found->second.size == size &&
            found->second.modified == modified)
            return found->second.hash;
    }
    auto stream = file.createInputStream();
    if (stream == nullptr)
        return {};
    auto hash = juce::SHA256(*stream).toHexString();
    const std::scoped_lock lock(mutex);
    if (hashes.size() >= 8192)
        hashes.clear();
    hashes[path] = {size, modified, hash};
    return hash;
}

juce::String pluginPresetId(const DeviceInfo& device, const juce::File& file) {
    const auto contentHash = presetContentHash(file);
    if (contentHash.isEmpty())
        return {};
    const auto identity = device.getFormatString() + "|" + device.manufacturer + "|" + device.name +
                          "|" + device.pluginId + "|" + contentHash;
    return "plugin-preset:" + juce::SHA256(identity.toUTF8()).toHexString();
}

void appendPluginPresets(const DeviceInfo& device,
                         const std::vector<PluginPresetScanner::Entry>& entries,
                         const juce::String& category, std::vector<DevicePresetEntry>& out) {
    for (const auto& entry : entries) {
        if (entry.isFolder) {
            const auto childCategory =
                category.isEmpty() ? entry.name : category + "/" + entry.name;
            appendPluginPresets(device, entry.children, childCategory, out);
            continue;
        }

        const auto id = pluginPresetId(device, entry.file);
        if (id.isEmpty())
            continue;
        out.push_back({id, entry.name, category, "plugin"});
    }
}

std::optional<juce::File> findPluginPresetFile(
    const DeviceInfo& device, const std::vector<PluginPresetScanner::Entry>& entries,
    const juce::String& presetId) {
    for (const auto& entry : entries) {
        if (entry.isFolder) {
            if (auto found = findPluginPresetFile(device, entry.children, presetId))
                return found;
        } else if (pluginPresetId(device, entry.file) == presetId) {
            return entry.file;
        }
    }
    return std::nullopt;
}

std::vector<BoundControlReference> boundControlReferences() {
    std::vector<BoundControlReference> result;
    auto& bindings = BindingRegistry::getInstance();
    for (const auto scope : {BindingScope::Global, BindingScope::Project})
        for (const auto& binding : bindings.bindings(scope))
            if (const auto* target = std::get_if<ControlTarget>(&binding.target))
                result.push_back({binding.id.toString(), *target});
    return result;
}

void appendImpact(ReferenceImpactPlan& destination, ReferenceImpactPlan source) {
    destination.preserved.insert(destination.preserved.end(),
                                 std::make_move_iterator(source.preserved.begin()),
                                 std::make_move_iterator(source.preserved.end()));
    destination.remapped.insert(destination.remapped.end(),
                                std::make_move_iterator(source.remapped.begin()),
                                std::make_move_iterator(source.remapped.end()));
    destination.dropped.insert(destination.dropped.end(),
                               std::make_move_iterator(source.dropped.begin()),
                               std::make_move_iterator(source.dropped.end()));
    destination.rejected.insert(destination.rejected.end(),
                                std::make_move_iterator(source.rejected.begin()),
                                std::make_move_iterator(source.rejected.end()));
}

struct PresetReferencePreflight {
    ReferenceImpactPlan impact;
    std::vector<std::pair<int, int>> parameterRemaps;
};

struct ReplacementReferencePreflight {
    ReferenceImpactPlan impact;
    std::vector<ReferenceTargetMapping> mappings;
};

ReplacementReferencePreflight preflightReplacementReferences(const ChainNodePath& devicePath,
                                                             const ChainNodePath& replacementPath,
                                                             const DeviceInfo& replacement) {
    auto& tracks = TrackManager::getInstance();
    const auto bound = boundControlReferences();
    const auto inventory =
        inventoryReferences({tracks.getTracks(), tracks.getTrack(MASTER_TRACK_ID),
                             AutomationManager::getInstance().getLanes(), bound});
    const std::array paths{devicePath};
    const auto affected = referencesAffectedBy(inventory, paths);
    const auto* deviceInfo = tracks.getDeviceInChainByPath(devicePath);
    const bool stableDeviceIdentity = deviceInfo != nullptr &&
                                      deviceInfo->pluginId == replacement.pluginId &&
                                      deviceInfo->format == replacement.format;

    ReplacementReferencePreflight result;
    for (const auto& reference : affected) {
        const std::array one{reference};

        // Links and sidechains owned by the old device leave with its saved
        // state. Undo restores them with that device, so report the drop rather
        // than pretending an unrelated replacement owns them.
        if (reference.source.devicePath == devicePath) {
            ReferencePolicySet policy;
            policy.set(reference.kind, ReferencePolicy::Drop);
            appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
            continue;
        }

        if (reference.target.devicePath != devicePath) {
            ReferencePolicySet policy;
            policy.set(reference.kind, ReferencePolicy::Preserve);
            appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
            continue;
        }

        // An index alone is not identity. Only a non-empty parameter stable id
        // present on the replacement proves that automation, links, or a bound
        // control may follow the new device path.
        if (stableDeviceIdentity && reference.target.kind == ReferenceAddressKind::Parameter &&
            reference.target.parameterStableId.isNotEmpty()) {
            const auto found =
                std::ranges::find(replacement.parameters, reference.target.parameterStableId,
                                  &ParameterInfo::stableId);
            if (found != replacement.parameters.end()) {
                auto mapped = reference.target;
                mapped.devicePath = replacementPath;
                mapped.parameterIndex = found->paramIndex;
                const ReferenceTargetMapping mapping{
                    reference.target, mapped, reference.target.parameterStableId, found->stableId};
                const std::array mappings{mapping};
                ReferencePolicySet policy;
                policy.set(reference.kind, ReferencePolicy::Remap);
                appendImpact(result.impact, planReferenceImpacts(one, mappings, policy));
                if (result.impact.rejected.empty() &&
                    std::ranges::find(result.mappings, mapping.from,
                                      &ReferenceTargetMapping::from) == result.mappings.end())
                    result.mappings.push_back(mapping);
                continue;
            }
        }

        // Device-level routing, macros, and modulators have no stable identity
        // shared by arbitrary catalogue entries. Refuse instead of silently
        // attaching them to a different semantic target.
        ReferencePolicySet policy;
        policy.set(reference.kind, ReferencePolicy::Remap);
        appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
    }
    return result;
}

PresetReferencePreflight preflightPresetReferences(const ChainNodePath& devicePath,
                                                   const DeviceInfo& prepared) {
    auto& tracks = TrackManager::getInstance();
    const auto bound = boundControlReferences();
    const auto inventory =
        inventoryReferences({tracks.getTracks(), tracks.getTrack(MASTER_TRACK_ID),
                             AutomationManager::getInstance().getLanes(), bound});
    const std::array paths{devicePath};
    const auto affected = referencesAffectedBy(inventory, paths);

    PresetReferencePreflight result;
    for (const auto& reference : affected) {
        const std::array one{reference};
        const bool ownedLink = reference.source.devicePath == devicePath &&
                               (reference.kind == ReferenceKind::MacroLink ||
                                reference.kind == ReferenceKind::ModulatorLink);
        if (ownedLink) {
            ReferencePolicySet policy;
            policy.set(reference.kind, ReferencePolicy::Drop);
            appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
            continue;
        }

        if (reference.target.devicePath != devicePath) {
            ReferencePolicySet policy;
            policy.set(reference.kind, ReferencePolicy::Preserve);
            appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
            continue;
        }

        if (reference.target.kind == ReferenceAddressKind::Parameter) {
            const auto oldIndex = reference.target.parameterIndex.value_or(-1);
            const auto stableId = reference.target.parameterStableId;
            const ParameterInfo* target = nullptr;
            const auto* sameIndex = prepared.findParameterByIndex(oldIndex);
            if (sameIndex != nullptr && (stableId.isEmpty() || sameIndex->stableId == stableId)) {
                target = sameIndex;
            } else if (stableId.isNotEmpty()) {
                const auto matching =
                    std::ranges::find(prepared.parameters, stableId, &ParameterInfo::stableId);
                target = matching != prepared.parameters.end() ? &*matching : nullptr;
            }

            if (target != nullptr && target->paramIndex == oldIndex) {
                ReferencePolicySet policy;
                policy.set(reference.kind, ReferencePolicy::Preserve);
                appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
            } else if (target != nullptr && stableId.isNotEmpty()) {
                auto mapped = reference.target;
                mapped.parameterIndex = target->paramIndex;
                const std::array mappings{
                    ReferenceTargetMapping{reference.target, mapped, stableId, target->stableId}};
                ReferencePolicySet policy;
                policy.set(reference.kind, ReferencePolicy::Remap);
                appendImpact(result.impact, planReferenceImpacts(one, mappings, policy));
                if (result.impact.rejected.empty())
                    result.parameterRemaps.emplace_back(oldIndex, target->paramIndex);
            } else {
                ReferencePolicySet policy;
                policy.set(reference.kind, ReferencePolicy::Remap);
                appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
            }
            continue;
        }

        bool targetSurvives = true;
        if (reference.target.kind == ReferenceAddressKind::Macro) {
            const auto id = reference.target.macroId.value_or(INVALID_MACRO_ID);
            targetSurvives = std::ranges::contains(prepared.macros, id, &MacroInfo::id);
        } else if (reference.target.kind == ReferenceAddressKind::Modulator) {
            const auto id = reference.target.modId.value_or(INVALID_MOD_ID);
            targetSurvives = std::ranges::contains(prepared.mods, id, &ModInfo::id);
        }

        ReferencePolicySet policy;
        policy.set(reference.kind,
                   targetSurvives ? ReferencePolicy::Preserve : ReferencePolicy::Reject);
        appendImpact(result.impact, planReferenceImpacts(one, {}, policy));
    }

    std::ranges::sort(result.parameterRemaps);
    result.parameterRemaps.erase(
        std::unique(result.parameterRemaps.begin(), result.parameterRemaps.end()),
        result.parameterRemaps.end());
    return result;
}

bool samePresetState(const DeviceInfo& left, const DeviceInfo& right) {
    return juce::JSON::toString(ProjectSerializer::serializeDeviceInfo(left), true) ==
           juce::JSON::toString(ProjectSerializer::serializeDeviceInfo(right), true);
}

/**
 * @brief A hosted preset file's state, decoded by its plugin. It is staged on the instance,
 * captured, and the instance put back to @p before, so the caller commits one undoable edit.
 */
std::optional<DeviceInfo> stagePluginPresetFile(const ChainNodePath& devicePath,
                                                const DeviceInfo& before, const juce::File& file) {
    auto& tracks = TrackManager::getInstance();
    auto* engine = tracks.getAudioEngine();
    if (engine == nullptr)
        return std::nullopt;
    if (!engine->loadPluginPresetFile(devicePath, file)) {
        tracks.applyDevicePreset(devicePath, before);
        return std::nullopt;
    }
    PluginService::getInstance().capturePluginStateAt(devicePath);
    const auto* staged = tracks.getDeviceInChainByPath(devicePath);
    if (staged == nullptr) {
        tracks.applyDevicePreset(devicePath, before);
        return std::nullopt;
    }
    auto prepared = *staged;
    prepared.presetName = file.getFileNameWithoutExtension();
    if (!tracks.applyDevicePreset(devicePath, before))
        return std::nullopt;
    return prepared;
}

/** @brief Preflight @p prepared's references and apply it as one undo step. */
ApplyDevicePresetResult commitPresetState(const ChainNodePath& devicePath, const DeviceInfo& before,
                                          DeviceInfo prepared) {
    auto preflight = preflightPresetReferences(devicePath, prepared);
    if (!preflight.impact.canCommit())
        return {ApplyDevicePresetStatus::ReferenceConflict, std::move(preflight.impact)};
    if (samePresetState(before, prepared))
        return {ApplyDevicePresetStatus::Unchanged, std::move(preflight.impact)};

    auto command = std::make_unique<ApplyDevicePresetCommand>(devicePath, std::move(prepared),
                                                              std::move(preflight.parameterRemaps));
    auto* raw = command.get();
    UndoManager::getInstance().executeCommand(std::move(command));
    return {raw->didApply() ? ApplyDevicePresetStatus::Applied
                            : ApplyDevicePresetStatus::LoadFailed,
            std::move(preflight.impact)};
}

}  // namespace

std::vector<DeviceCatalogEntry> DeviceApiLive::getCatalog(CatalogFormats formats) const {
    std::vector<DeviceCatalogEntry> catalog;

    for (const auto* spec : daw::audio::compiled::getAllCompiledPluginSpecs()) {
        if (spec != nullptr)
            catalog.push_back(entryFromCompiledSpec(*spec));
    }

    // showInBrowser is the single source of truth for what the user can add;
    // the registry also holds internal devices that exist only as host wiring.
    for (const auto* spec : daw::audio::getAllInternalPluginSpecs()) {
        if (spec != nullptr && spec->showInBrowser)
            catalog.push_back(entryFromInternalSpec(*spec));
    }
    for (auto& entry : insertEntries())
        catalog.push_back(std::move(entry));

    PluginApiLive plugins;
    for (const auto& device : formats == CatalogFormats::Every ? plugins.getAllExternalPlugins()
                                                               : plugins.getExternalPlugins())
        catalog.push_back(entryFromScannedPlugin(device));

    // A device pack and a scanned plugin can claim the same id. Keep the first,
    // which is the built-in, so a third-party plugin cannot shadow it.
    std::vector<DeviceCatalogEntry> unique;
    unique.reserve(catalog.size());
    for (auto& entry : catalog) {
        if (entry.catalogId.isEmpty())
            continue;
        if (!std::ranges::contains(unique, entry.catalogId, &DeviceCatalogEntry::catalogId))
            unique.push_back(std::move(entry));
    }

    return unique;
}

std::optional<DeviceCatalogEntry> DeviceApiLive::findCatalogEntry(
    const juce::String& catalogId) const {
    if (catalogId.isEmpty())
        return std::nullopt;

    for (const auto& entry : getCatalog(CatalogFormats::Every)) {
        if (entry.catalogId == catalogId)
            return entry;
    }
    return std::nullopt;
}

const DeviceInfo* DeviceApiLive::getDevice(const ChainNodePath& devicePath) const {
    if (!devicePath.isValid())
        return nullptr;
    return TrackManager::getInstance().getDeviceInChainByPath(devicePath);
}

std::vector<DeviceParameter> DeviceApiLive::getDeviceParameters(
    const ChainNodePath& devicePath) const {
    const auto* device = getDevice(devicePath);
    if (device == nullptr)
        return {};

    std::vector<DeviceParameter> parameters;
    parameters.reserve(device->parameters.size());
    for (const auto& info : device->parameters) {
        // The model stores native values for externals with a display-range
        // override; this surface promises real units, so project.
        parameters.push_back({info.paramIndex, info.stableId, info.name, info.unit, info.minValue,
                              info.maxValue,
                              ParameterUtils::modelToRealValue({info.defaultValue}, info),
                              ParameterUtils::modelToRealValue({info.currentValue}, info)});
    }
    return parameters;
}

std::vector<DevicePresetEntry> DeviceApiLive::getDevicePresets(
    const ChainNodePath& devicePath) const {
    const auto* device = getDevice(devicePath);
    if (device == nullptr)
        return {};

    std::vector<DevicePresetEntry> presets;
    for (const auto& preset : PresetManager::getInstance().getDevicePresetMetadata(device->name)) {
        presets.push_back({preset.id, preset.name, preset.category, "magda"});
    }

    const auto& pluginPresets = PluginPresetScanner::getInstance().getPresets(*device);
    appendPluginPresets(*device, pluginPresets.roots, {}, presets);
    return presets;
}

SaveDevicePresetResult DeviceApiLive::savePreset(const ChainNodePath& devicePath,
                                                 const juce::String& name,
                                                 const juce::String& category, bool overwrite) {
    auto& tracks = TrackManager::getInstance();
    if (tracks.getDeviceInChainByPath(devicePath) == nullptr)
        return {SaveDevicePresetStatus::DeviceNotFound, {}, {}};

    // A hosted plug-in's state is only in the model once captured.
    PluginService::getInstance().capturePluginStateAt(devicePath);
    const auto* live = tracks.getDeviceInChainByPath(devicePath);
    if (live == nullptr)
        return {SaveDevicePresetStatus::DeviceNotFound, {}, {}};

    auto& presets = PresetManager::getInstance();
    const auto relativePath = category.isEmpty() ? name : category + "/" + name;
    if (!overwrite && presets.findDevicePresetMetadata(live->name, relativePath))
        return {SaveDevicePresetStatus::AlreadyExists, {}, {}};
    if (!presets.saveDevicePreset(*live, relativePath))
        return {SaveDevicePresetStatus::WriteFailed, {}, presets.getLastError()};

    const auto saved = presets.findDevicePresetMetadata(live->name, relativePath);
    if (!saved)
        return {SaveDevicePresetStatus::WriteFailed, {}, "The saved preset could not be read"};
    return {SaveDevicePresetStatus::Saved, {saved->id, saved->name, saved->category, "magda"}, {}};
}

ApplyDevicePresetResult DeviceApiLive::applyPreset(const ChainNodePath& devicePath,
                                                   const juce::String& presetId) {
    auto& tracks = TrackManager::getInstance();
    const auto* live = tracks.getDeviceInChainByPath(devicePath);
    if (live == nullptr)
        return {ApplyDevicePresetStatus::DeviceNotFound, {}};

    const auto listed = getDevicePresets(devicePath);
    const auto entry = std::ranges::find(listed, presetId, &DevicePresetEntry::id);
    if (entry == listed.end())
        return {ApplyDevicePresetStatus::PresetNotFound, {}};

    const auto before = *live;
    DeviceInfo prepared;
    if (entry->source == "magda") {
        DeviceInfo preset;
        if (!PresetManager::getInstance().loadDevicePresetById(live->name, presetId, preset))
            return {ApplyDevicePresetStatus::LoadFailed, {}};
        if (preset.pluginId != live->pluginId)
            return {ApplyDevicePresetStatus::Incompatible, {}};
        const auto staged = tracks.prepareDevicePresetState(devicePath, preset);
        if (!staged)
            return {ApplyDevicePresetStatus::Incompatible, {}};
        prepared = *staged;
    } else if (entry->source == "plugin") {
        const auto& roots = PluginPresetScanner::getInstance().getPresets(*live).roots;
        const auto file = findPluginPresetFile(*live, roots, presetId);
        if (!file)
            return {ApplyDevicePresetStatus::LoadFailed, {}};
        auto staged = stagePluginPresetFile(devicePath, before, *file);
        if (!staged)
            return {ApplyDevicePresetStatus::LoadFailed, {}};
        prepared = std::move(*staged);
    } else {
        return {ApplyDevicePresetStatus::PresetNotFound, {}};
    }

    return commitPresetState(devicePath, before, std::move(prepared));
}

SaveDevicePresetResult DeviceApiLive::saveStateToFile(const ChainNodePath& devicePath,
                                                      const juce::File& file) {
    auto& tracks = TrackManager::getInstance();
    if (tracks.getDeviceInChainByPath(devicePath) == nullptr)
        return {SaveDevicePresetStatus::DeviceNotFound, {}, {}};

    PluginService::getInstance().capturePluginStateAt(devicePath);
    const auto* live = tracks.getDeviceInChainByPath(devicePath);
    if (live == nullptr)
        return {SaveDevicePresetStatus::DeviceNotFound, {}, {}};

    auto& presets = PresetManager::getInstance();
    if (!presets.writeDevicePresetFile(*live, file))
        return {SaveDevicePresetStatus::WriteFailed, {}, presets.getLastError()};
    return {
        SaveDevicePresetStatus::Saved, {{}, file.getFileNameWithoutExtension(), {}, "magda"}, {}};
}

ApplyDevicePresetResult DeviceApiLive::loadStateFromFile(const ChainNodePath& devicePath,
                                                         const juce::File& file) {
    auto& tracks = TrackManager::getInstance();
    const auto* live = tracks.getDeviceInChainByPath(devicePath);
    if (live == nullptr)
        return {ApplyDevicePresetStatus::DeviceNotFound, {}};

    const auto refuse = [](const juce::String& error) {
        return ApplyDevicePresetResult{ApplyDevicePresetStatus::Incompatible, {}, error};
    };
    const auto before = *live;
    const auto extension = file.getFileExtension().toLowerCase();
    if (extension == ".mps") {
        auto& presets = PresetManager::getInstance();
        DeviceInfo preset;
        if (!presets.readDevicePresetFile(file, preset))
            return {ApplyDevicePresetStatus::LoadFailed, {}, presets.getLastError()};
        if (preset.pluginId != live->pluginId)
            return refuse("the file holds a state for " + preset.name + ", not for " + live->name);
        const auto staged = tracks.prepareDevicePresetState(devicePath, preset);
        if (!staged)
            return refuse("the file's state does not fit " + live->name);
        return commitPresetState(devicePath, before, *staged);
    }

    const auto wanted = extension == ".vstpreset"  ? std::optional(PluginFormat::VST3)
                        : extension == ".aupreset" ? std::optional(PluginFormat::AU)
                                                   : std::nullopt;
    if (!wanted)
        return refuse("only .mps, .vstpreset and .aupreset files load");
    const auto formatName = *wanted == PluginFormat::VST3 ? "VST3" : "AU";
    if (live->format != *wanted)
        return refuse("a " + extension + " loads only into a " + formatName + " plug-in, and " +
                      live->name + " is not one");
    const auto owner = PluginPresetScanner::describePresetOwner(file);
    // JUCE drops an AU's refusal, so a file that names no plug-in could report a load it never
    // made.
    if (*wanted == PluginFormat::AU && owner.isEmpty())
        return refuse("the file does not say which plug-in it was made for");
    if (!PluginPresetScanner::presetFitsDevice(file, *live)) {
        return refuse("the file was made for " + (owner.isEmpty() ? "another plug-in" : owner) +
                      ", not for " + live->name);
    }
    auto staged = stagePluginPresetFile(devicePath, before, file);
    if (!staged)
        return {ApplyDevicePresetStatus::LoadFailed, {}, live->name + " refused the file"};
    return commitPresetState(devicePath, before, std::move(*staged));
}

ReplaceDeviceResult DeviceApiLive::replaceDevice(const ChainNodePath& devicePath,
                                                 const juce::String& catalogId,
                                                 const std::optional<juce::String>& presetId) {
    auto& tracks = TrackManager::getInstance();
    if (tracks.getDeviceInChainByPath(devicePath) == nullptr)
        return {ReplaceDeviceStatus::DeviceNotFound, {}, {}};

    auto replacement = deviceFromCatalogId(catalogId);
    if (!replacement)
        return {ReplaceDeviceStatus::CatalogNotFound, {}, {}};

    // Declarations hydrate the parameter schema without touching the project;
    // that schema is enough to prove (or refuse) stable parameter remaps.
    daw::audio::applyDeviceDeclaration(*replacement);
    std::optional<DeviceInfo> presetState;
    std::optional<juce::File> pluginPresetFile;
    if (presetId && presetId->isNotEmpty()) {
        std::vector<DevicePresetEntry> listed;
        for (const auto& preset :
             PresetManager::getInstance().getDevicePresetMetadata(replacement->name))
            listed.push_back({preset.id, preset.name, preset.category, "magda"});
        const auto& pluginPresets = PluginPresetScanner::getInstance().getPresets(*replacement);
        appendPluginPresets(*replacement, pluginPresets.roots, {}, listed);

        const auto entry = std::ranges::find(listed, *presetId, &DevicePresetEntry::id);
        if (entry == listed.end())
            return {ReplaceDeviceStatus::PresetNotFound, {}, {}};
        if (entry->source == "magda") {
            DeviceInfo loaded;
            if (!PresetManager::getInstance().loadDevicePresetById(replacement->name, *presetId,
                                                                   loaded))
                return {ReplaceDeviceStatus::LoadFailed, {}, {}};
            if (loaded.pluginId != replacement->pluginId)
                return {ReplaceDeviceStatus::Incompatible, {}, {}};
            // The remaps below are proven against its parameters, so a preset that recorded none
            // cannot wait for its patch.
            if (auto* patches = daw::audio::DevicePatchCompiler::active();
                patches != nullptr && loaded.loadState == DeviceLoadState::Loading &&
                loaded.parameters.empty()) {
                patches->compileNow(loaded);
                daw::audio::device_state_hydration::completeReadyDevice(loaded);
                loaded.loadState = DeviceLoadState::Loaded;
            }
            replacement->parameters = loaded.parameters;
            presetState = std::move(loaded);
        } else if (entry->source == "plugin") {
            pluginPresetFile = findPluginPresetFile(*replacement, pluginPresets.roots, *presetId);
            if (!pluginPresetFile)
                return {ReplaceDeviceStatus::LoadFailed, {}, {}};
        } else {
            return {ReplaceDeviceStatus::PresetNotFound, {}, {}};
        }
    }

    // The provisional destination is deliberately the old path: planning only
    // needs the target schema and stable identities. The command substitutes
    // the fresh path after the replacement has materialised, and the returned
    // plan is rebuilt with that real path.
    auto preflight = preflightReplacementReferences(devicePath, devicePath, *replacement);
    if (!preflight.impact.canCommit())
        return {ReplaceDeviceStatus::ReferenceConflict, {}, std::move(preflight.impact)};

    auto command = std::make_unique<ReplaceDeviceByPathCommand>(
        devicePath, std::move(*replacement), std::move(preflight.mappings), std::move(presetState),
        std::move(pluginPresetFile));
    auto* raw = command.get();
    if (!UndoManager::getInstance().executeCommand(std::move(command)))
        return {ReplaceDeviceStatus::LoadFailed, {}, {}};

    const auto newPath = raw->getReplacementPath();
    for (auto& remapped : preflight.impact.remapped)
        remapped.newTarget.devicePath = newPath;
    return {ReplaceDeviceStatus::Replaced, newPath, std::move(preflight.impact)};
}

DeviceId DeviceApiLive::addDevice(const ChainNodePath& requestedPath, const juce::String& catalogId,
                                  int index) {
    const auto device = deviceFromCatalogId(catalogId);
    if (!device.has_value())
        return INVALID_DEVICE_ID;

    // A pad channel's chain is its pad's (#3144).
    auto parentPath = requestedPath;
    if (parentPath.getType() == ChainNodeType::Track)
        if (const auto padPath =
                TrackManager::getInstance().getPadChannelChainPath(parentPath.trackId);
            padPath.isValid())
            parentPath = padPath;

    if (parentPath.isPadOwned() && parentPath.steps.size() == 2 &&
        parentPath.getType() == ChainNodeType::Chain) {
        const auto gridPath = owningGridPath(parentPath);
        auto& tm = TrackManager::getInstance();
        if (!gridPath || tm.getPadChain(*gridPath, parentPath.getPadChainId()) == nullptr)
            return INVALID_DEVICE_ID;
        const auto* track = tm.getTrack(parentPath.trackId);
        if (track == nullptr || (device->isInstrument && !track->canHostInstrument()))
            return INVALID_DEVICE_ID;
        DeviceId id = INVALID_DEVICE_ID;
        editPads(*gridPath, "Add Pad Device", [&] {
            id = tm.addDeviceToPad(*gridPath, parentPath.getPadChainId(), *device, index);
        });
        return id;
    }

    // Track-level addresses the main FX chain and the post-fx section its flat
    // list; anything else must be a chain.
    const auto type = parentPath.getType();
    const bool isPostFxSection = parentPath.isPostFx() && parentPath.steps.size() == 1;
    if (!isPostFxSection && type != ChainNodeType::Track && type != ChainNodeType::Chain)
        return INVALID_DEVICE_ID;
    if (type == ChainNodeType::Chain &&
        TrackManager::getInstance().getChainByPath(parentPath) == nullptr)
        return INVALID_DEVICE_ID;
    if ((type == ChainNodeType::Track || isPostFxSection) &&
        TrackManager::getInstance().getTrack(parentPath.trackId) == nullptr)
        return INVALID_DEVICE_ID;

    auto command = std::make_unique<AddDeviceByPathCommand>(parentPath, *device, index);
    auto* raw = command.get();
    UndoManager::getInstance().executeCommand(std::move(command));
    return raw->getCreatedDeviceId();
}

ChainId DeviceApiLive::createPad(const ChainNodePath& gridPath, int padIndex) {
    const auto* grid = getDevice(gridPath);
    if (grid == nullptr || !isPadRackDevice(grid->pluginId) || padIndex < 0 ||
        padIndex >= kPadCount)
        return INVALID_CHAIN_ID;
    auto& tm = TrackManager::getInstance();
    if (const auto* existing = tm.getPad(gridPath, padIndex))
        return existing->id;
    ChainId id = INVALID_CHAIN_ID;
    editPads(gridPath, "Create Pad", [&] { id = tm.ensurePad(gridPath, padIndex); });
    return id;
}

DeviceId DeviceApiLive::setPadVoice(const ChainNodePath& gridPath, int padIndex,
                                    const juce::String& catalogId) {
    const auto* grid = getDevice(gridPath);
    const auto device = deviceFromCatalogId(catalogId);
    if (grid == nullptr || !isPadRackDevice(grid->pluginId) || !device || padIndex < 0 ||
        padIndex >= kPadCount)
        return INVALID_DEVICE_ID;
    auto& tm = TrackManager::getInstance();
    const auto* track = tm.getTrack(gridPath.trackId);
    if (track == nullptr || (device->isInstrument && !track->canHostInstrument()))
        return INVALID_DEVICE_ID;
    if (const auto* existing = tm.getPad(gridPath, padIndex);
        existing != nullptr &&
        (existing->lowNote != padNoteFor(padIndex) || existing->highNote != padNoteFor(padIndex)))
        return INVALID_DEVICE_ID;
    DeviceId id = INVALID_DEVICE_ID;
    editPads(gridPath, "Set Pad Device",
             [&] { id = tm.setPadDevice(gridPath, padIndex, *device); });
    return id;
}

DeviceId DeviceApiLive::setPadSample(const ChainNodePath& gridPath, int padIndex,
                                     const juce::String& samplePath) {
    const juce::File file(samplePath);
    if (!juce::File::isAbsolutePath(samplePath) || !file.existsAsFile())
        return INVALID_DEVICE_ID;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader || reader->lengthInSamples <= 0)
        return INVALID_DEVICE_ID;
    const auto* grid = getDevice(gridPath);
    if (grid == nullptr || !isPadRackDevice(grid->pluginId) || padIndex < 0 ||
        padIndex >= kPadCount)
        return INVALID_DEVICE_ID;
    auto& tm = TrackManager::getInstance();
    const auto* track = tm.getTrack(gridPath.trackId);
    if (track == nullptr || !track->canHostInstrument())
        return INVALID_DEVICE_ID;
    const auto* existing = tm.getPad(gridPath, padIndex);
    if (existing != nullptr &&
        (existing->lowNote != padNoteFor(padIndex) || existing->highNote != padNoteFor(padIndex)))
        return INVALID_DEVICE_ID;
    const auto sampler = padSamplerDevice(file.getFullPathName(), padRootNote(existing));
    DeviceId id = INVALID_DEVICE_ID;
    editPads(gridPath, "Set Pad Sample",
             [&] { id = tm.setPadDevice(gridPath, padIndex, sampler); });
    return id;
}

bool DeviceApiLive::clearPad(const ChainNodePath& gridPath, int padIndex) {
    auto& tm = TrackManager::getInstance();
    const auto* pad = tm.getPad(gridPath, padIndex);
    if (pad == nullptr || pad->lowNote != padNoteFor(padIndex) ||
        pad->highNote != padNoteFor(padIndex))
        return false;
    editPads(gridPath, "Clear Pad", [&] { tm.clearPad(gridPath, padIndex); });
    return true;
}

bool DeviceApiLive::swapPads(const ChainNodePath& gridPath, int padA, int padB) {
    auto& tm = TrackManager::getInstance();
    if (padA < 0 || padA >= kPadCount || padB < 0 || padB >= kPadCount || padA == padB ||
        tm.getPads(gridPath) == nullptr)
        return false;
    if (tm.getPad(gridPath, padA) == nullptr && tm.getPad(gridPath, padB) == nullptr)
        return true;
    for (const int index : {padA, padB})
        if (const auto* pad = tm.getPad(gridPath, index);
            pad != nullptr &&
            (pad->lowNote != padNoteFor(index) || pad->highNote != padNoteFor(index)))
            return false;
    editPads(gridPath, "Swap Pads", [&] { tm.swapPads(gridPath, padA, padB); });
    return true;
}

bool DeviceApiLive::updatePad(const ChainNodePath& gridPath, int padIndex,
                              const PadUpdate& update) {
    auto& tm = TrackManager::getInstance();
    const auto* pad = tm.getPad(gridPath, padIndex);
    if (pad == nullptr)
        return false;

    // A pad with a channel is mixed there, and undone the way a track is (#3010).
    const auto* channel = tm.getPadChannel(gridPath, padIndex);
    const auto channelId = channel != nullptr ? channel->id : INVALID_TRACK_ID;
    const float levelDb =
        channel != nullptr ? juce::Decibels::gainToDecibels(channel->volume, -60.0f) : pad->volume;
    const float pan = channel != nullptr ? channel->pan : pad->pan;
    const bool muted = channel != nullptr ? channel->muted : pad->muted;
    const bool solo = channel != nullptr ? channel->soloed : pad->solo;

    const bool changed =
        (update.lowNote && *update.lowNote != pad->lowNote) ||
        (update.highNote && *update.highNote != pad->highNote) ||
        (update.rootNote && *update.rootNote != pad->rootNote) ||
        (update.levelDb && *update.levelDb != levelDb) || (update.pan && *update.pan != pan) ||
        (update.muted && *update.muted != muted) || (update.solo && *update.solo != solo) ||
        (update.bypassed && *update.bypassed != pad->bypassed);
    if (!changed)
        return true;
    const int low = update.lowNote.value_or(pad->lowNote);
    const int high = update.highNote.value_or(pad->highNote);
    const int root = update.rootNote.value_or(pad->rootNote);
    if (low < kPadBaseNote || high >= kPadBaseNote + kPadCount || low > high || root < 0 ||
        root > 127 || !tm.padNoteRangeIsFree(gridPath, padIndex, low, high))
        return false;
    if ((update.levelDb &&
         (!std::isfinite(*update.levelDb) || *update.levelDb < -60.0f || *update.levelDb > 6.0f)) ||
        (update.pan && (!std::isfinite(*update.pan) || *update.pan < -1.0f || *update.pan > 1.0f)))
        return false;

    auto& undo = UndoManager::getInstance();
    undo.beginCompoundOperation("Update Pad");
    if (channelId != INVALID_TRACK_ID) {
        if (update.levelDb)
            undo.executeCommand(std::make_unique<SetTrackVolumeCommand>(
                channelId, juce::Decibels::decibelsToGain(*update.levelDb, -60.0f)));
        if (update.pan)
            undo.executeCommand(std::make_unique<SetTrackPanCommand>(channelId, *update.pan));
        if (update.muted)
            undo.executeCommand(std::make_unique<SetTrackMuteCommand>(channelId, *update.muted));
        if (update.solo)
            undo.executeCommand(std::make_unique<SetTrackSoloCommand>(channelId, *update.solo));
    }
    editPads(gridPath, "Update Pad", [&] {
        if (channelId == INVALID_TRACK_ID) {
            if (update.levelDb)
                tm.setPadVolume(gridPath, padIndex, *update.levelDb);
            if (update.pan)
                tm.setPadPan(gridPath, padIndex, *update.pan);
            if (update.muted)
                tm.setPadMuted(gridPath, padIndex, *update.muted);
            if (update.solo)
                tm.setPadSolo(gridPath, padIndex, *update.solo);
        }
        if (update.bypassed)
            tm.setPadBypassed(gridPath, padIndex, *update.bypassed);
        // A changed range may no longer cover padIndex. Apply the other fields
        // while the chain is still reachable through that index.
        if (update.lowNote || update.highNote || update.rootNote)
            tm.setPadNoteRange(gridPath, padIndex, low, high, root);
    });
    undo.endCompoundOperation();
    return true;
}

bool DeviceApiLive::removeDevice(const ChainNodePath& devicePath) {
    if (getDevice(devicePath) == nullptr)
        return false;

    if (devicePath.isPadOwned() && devicePath.steps.size() == 3) {
        const auto gridPath = owningGridPath(devicePath);
        if (!gridPath)
            return false;
        editPads(*gridPath, "Remove Pad Device", [&] {
            TrackManager::getInstance().removeDeviceFromPad(*gridPath, devicePath.getPadChainId(),
                                                            devicePath.getDeviceId());
        });
        return true;
    }

    auto command = std::make_unique<RemoveDeviceByPathCommand>(devicePath);
    auto* raw = command.get();
    UndoManager::getInstance().executeCommand(std::move(command));
    return raw->didRemove();
}

bool DeviceApiLive::moveDevice(const ChainNodePath& devicePath, int toIndex) {
    if (toIndex < 0 || getDevice(devicePath) == nullptr)
        return false;

    if (devicePath.isPadOwned() && devicePath.steps.size() == 3) {
        const auto gridPath = owningGridPath(devicePath);
        auto* pad = gridPath ? TrackManager::getInstance().getPadChain(*gridPath,
                                                                       devicePath.getPadChainId())
                             : nullptr;
        if (pad == nullptr || toIndex >= static_cast<int>(pad->elements.size()))
            return false;
        const auto found = std::ranges::find_if(pad->elements, [&](const ChainElement& element) {
            return isDevice(element) && magda::getDevice(element).id == devicePath.getDeviceId();
        });
        if (found == pad->elements.end())
            return false;
        const auto fromIndex = static_cast<int>(found - pad->elements.begin());
        if (fromIndex == toIndex)
            return true;
        editPads(*gridPath, "Move Pad Device", [&] {
            TrackManager::getInstance().moveDeviceInPad(*gridPath, devicePath.getPadChainId(),
                                                        fromIndex, toIndex);
        });
        return true;
    }

    // A move within one chain is a move to the same parent, which the existing
    // path-based command already models.
    const auto parentPath = devicePath.parentChain();

    auto command = std::make_unique<MoveChainElementCommand>(devicePath, parentPath, toIndex);
    auto* raw = command.get();
    UndoManager::getInstance().executeCommand(std::move(command));
    return raw->didMove();
}

bool DeviceApiLive::setDeviceBypassed(const ChainNodePath& devicePath, bool bypassed) {
    const auto* device = getDevice(devicePath);
    if (device == nullptr)
        return false;
    if (device->bypassed == bypassed)
        return true;

    auto command = std::make_unique<SetDeviceBypassedCommand>(devicePath, bypassed);
    auto* raw = command.get();
    UndoManager::getInstance().executeCommand(std::move(command));
    return raw->didSet();
}

bool DeviceApiLive::updateInsert(const ChainNodePath& devicePath, const InsertUpdate& update) {
    const auto* device = getDevice(devicePath);
    if (device == nullptr ||
        !daw::audio::internalPluginHasTag(device->pluginId, "external-insert") ||
        (update.ccKnobs && static_cast<int>(update.ccKnobs->size()) > insert_cc::kMaxKnobs))
        return false;

    UndoManager::getInstance().executeCommand(std::make_unique<EditInsertCommand>(
        devicePath, "Edit External Insert", [update](DeviceInfo& edited) {
            using Endpoint = InsertConfig::Endpoint;
            auto& insert = edited.insert;
            if (update.sendDevice) {
                insert.sendDevice = *update.sendDevice;
                insert.sendType = insert.sendDevice.isEmpty() ? Endpoint::None
                                  : edited.isInstrument       ? Endpoint::MIDI
                                                              : Endpoint::Audio;
            }
            if (update.returnDevice) {
                insert.returnDevice = *update.returnDevice;
                insert.returnType =
                    insert.returnDevice.isEmpty() ? Endpoint::None : Endpoint::Audio;
            }
            if (update.midiChannel)
                insert.midiChannel = juce::jlimit(1, 16, *update.midiChannel);
            if (update.ccDevice)
                insert.ccDevice = *update.ccDevice;
            if (update.manualAdjustMs)
                insert.manualAdjustMs = *update.manualAdjustMs;
            if (update.ccKnobs)
                insert_cc::setKnobs(edited, *update.ccKnobs);
        }));
    return true;
}

std::optional<SidechainView> DeviceApiLive::getSidechain(const ChainNodePath& ownerPath) const {
    auto& tracks = TrackManager::getInstance();
    if (const auto* device = tracks.getDeviceInChainByPath(ownerPath))
        return makeSidechainView(ownerPath, SidechainOwnerKind::Device,
                                 sidechainCapabilities(*device), device->sidechain);
    if (const auto* rack = tracks.getRackByPath(ownerPath))
        return makeSidechainView(ownerPath, SidechainOwnerKind::Rack, rackSidechainCapabilities(),
                                 rack->sidechain);
    return std::nullopt;
}

std::vector<SidechainView> DeviceApiLive::getSidechains(std::optional<TrackId> trackId) const {
    std::vector<SidechainView> result;
    TrackManager::getInstance().forEachTrackIncludingMaster([&](const TrackInfo& track) {
        if (trackId && track.id != *trackId)
            return;
        chain_walk::forEachNode(
            track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
            chain_walk::Pads::Enter,
            [&](const DeviceInfo& device, const ChainNodePath& path) {
                result.push_back(makeSidechainView(path, SidechainOwnerKind::Device,
                                                   sidechainCapabilities(device),
                                                   device.sidechain));
            },
            [&](const RackInfo& rack, const ChainNodePath& path) {
                result.push_back(makeSidechainView(path, SidechainOwnerKind::Rack,
                                                   rackSidechainCapabilities(), rack.sidechain));
                return chain_walk::Descend::Into;
            });
        for (const auto& element : track.chain.postFxChainElements) {
            const auto path = ChainNodePath::postFxDevice(track.id, element.device.id);
            result.push_back(makeSidechainView(path, SidechainOwnerKind::Device,
                                               sidechainCapabilities(element.device),
                                               element.device.sidechain));
        }
        for (const auto& element : track.chain.mixerAnalysisElements) {
            const auto path = ChainNodePath::mixerAnalysisDevice(track.id, element.device.id);
            result.push_back(makeSidechainView(path, SidechainOwnerKind::Device,
                                               sidechainCapabilities(element.device),
                                               element.device.sidechain));
        }
    });
    return result;
}

SetSidechainResult DeviceApiLive::setSidechain(const ChainNodePath& ownerPath,
                                               const SidechainPatch& patch) {
    auto currentView = getSidechain(ownerPath);
    if (!currentView)
        return {SetSidechainStatus::OwnerNotFound, std::nullopt, {}};

    auto& tracks = TrackManager::getInstance();
    const auto* device = tracks.getDeviceInChainByPath(ownerPath);
    const auto* rack = device == nullptr ? tracks.getRackByPath(ownerPath) : nullptr;
    const auto before = device != nullptr ? device->sidechain : rack->sidechain;
    auto after = before;

    if (patch.sourceEndpointId && !*patch.sourceEndpointId) {
        const bool hasOtherFields = patch.type || patch.tapPoint || patch.gainDb || patch.enabled ||
                                    patch.listen || patch.channelMapping || patch.shapesKey() ||
                                    patch.shapesNotes();
        if (hasOtherFields)
            return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
        after = {};
    } else {
        if (patch.sourceEndpointId) {
            const auto sourceTrackId = sidechainTrackId(**patch.sourceEndpointId);
            if (!sourceTrackId || tracks.getTrack(*sourceTrackId) == nullptr)
                return {SetSidechainStatus::EndpointNotFound, std::move(currentView), {}};
            after.sourceTrackId = *sourceTrackId;
        }
        if (patch.type)
            after.type = *patch.type;
        if (patch.tapPoint)
            after.tapPoint = *patch.tapPoint;
        else if (!before.isConfigured() && after.isConfigured())
            after.tapPoint = ModTapPoint::PostFx;  // as TrackManager::setSidechainSource
        if (patch.gainDb)
            after.gainDb = *patch.gainDb;
        if (patch.enabled)
            after.enabled = *patch.enabled;
        if (patch.listen)
            after.listen = *patch.listen;
        if (patch.highPassEnabled)
            after.highPassEnabled = *patch.highPassEnabled;
        if (patch.highPassHz)
            after.highPassHz = *patch.highPassHz;
        if (patch.lowPassEnabled)
            after.lowPassEnabled = *patch.lowPassEnabled;
        if (patch.lowPassHz)
            after.lowPassHz = *patch.lowPassHz;
        if (patch.noteLow)
            after.noteLow = *patch.noteLow;
        if (patch.noteHigh)
            after.noteHigh = *patch.noteHigh;
    }

    const auto& capabilities = currentView->capabilities;
    if (patch.channelMapping &&
        std::ranges::find(capabilities.channelMappings, *patch.channelMapping) ==
            capabilities.channelMappings.end())
        return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
    if (patch.tapPoint &&
        std::ranges::find(capabilities.tapPoints, *patch.tapPoint) == capabilities.tapPoints.end())
        return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
    if (patch.gainDb && (!capabilities.gain || !std::isfinite(*patch.gainDb) ||
                         *patch.gainDb < -60.0f || *patch.gainDb > 24.0f))
        return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
    if (patch.listen && !capabilities.listen)
        return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
    const auto audibleCutoff = [](const std::optional<float>& hz) {
        return !hz || (std::isfinite(*hz) && *hz >= 20.0f && *hz <= 20000.0f);
    };
    if (patch.shapesKey() && (!capabilities.keyFilter || !audibleCutoff(patch.highPassHz) ||
                              !audibleCutoff(patch.lowPassHz)))
        return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
    if (patch.shapesNotes() && (!capabilities.noteRange || after.noteLow < 0 ||
                                after.noteHigh > 127 || after.noteLow > after.noteHigh))
        return {SetSidechainStatus::Incompatible, std::move(currentView), {}};

    if (after.isConfigured()) {
        const auto* source = tracks.getTrack(after.sourceTrackId);
        if (source == nullptr)
            return {SetSidechainStatus::EndpointNotFound, std::move(currentView), {}};
        if (after.sourceTrackId == ownerPath.trackId)
            return {SetSidechainStatus::FeedbackCycle, std::move(currentView), {}};
        if ((after.type == SidechainConfig::Type::Audio && !capabilities.audio) ||
            (after.type == SidechainConfig::Type::MIDI && !capabilities.midi) ||
            after.type == SidechainConfig::Type::None)
            return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
        if ((after.type == SidechainConfig::Type::Audio && source->type == TrackType::Chord) ||
            (after.type == SidechainConfig::Type::MIDI && source->type != TrackType::Media &&
             source->type != TrackType::MultiOut && source->type != TrackType::Chord &&
             source->type != TrackType::Pad))
            return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
    } else if (after.type != SidechainConfig::Type::None ||
               after.sourceTrackId != INVALID_TRACK_ID) {
        return {SetSidechainStatus::Incompatible, std::move(currentView), {}};
    }

    if (sidechainWouldCreateCycle(ownerPath, after))
        return {SetSidechainStatus::FeedbackCycle, std::move(currentView), {}};

    auto impact = sidechainReferenceImpact(ownerPath, before, after);
    if (after == before)
        return {SetSidechainStatus::Unchanged, std::move(currentView), std::move(impact)};

    auto command = std::make_unique<SetSidechainConfigCommand>(ownerPath, after);
    if (!UndoManager::getInstance().executeCommand(std::move(command)))
        return {SetSidechainStatus::ApplyFailed, std::nullopt, std::move(impact)};

    return {SetSidechainStatus::Applied, getSidechain(ownerPath), std::move(impact)};
}

std::optional<float> DeviceApiLive::parameterValueForText(const ChainNodePath& devicePath,
                                                          int paramIndex,
                                                          const juce::String& text) const {
    const auto* device = getDevice(devicePath);
    if (device == nullptr)
        return std::nullopt;
    const auto described = deviceParameterList(*device, devicePath);
    const auto match = std::ranges::find(described, paramIndex, &ParameterInfo::paramIndex);
    if (match == described.end())
        return std::nullopt;

    if (device->format != PluginFormat::Internal) {
        if (const auto native = parseDeviceParameterText(devicePath, paramIndex, text))
            return ParameterUtils::teToRealValue(*native, *match);
        return ParameterUtils::listedValueForText(text, *match);
    }
    return ParameterUtils::typedValueForText(text, *match);
}

bool DeviceApiLive::setDeviceParameter(const ChainNodePath& devicePath, int paramIndex, float value,
                                       ParameterAccess access) {
    const auto* device = getDevice(devicePath);
    if (device == nullptr)
        return false;

    // Described, not from the document: a hosted plugin's ordinary parameters
    // are not mirrored (docs/specs/hosted-plugin-parameter-control.md).
    const auto described = deviceParameterList(*device, devicePath);
    const auto match = std::ranges::find(described, paramIndex, &ParameterInfo::paramIndex);
    if (match == described.end())
        return false;

    // Reject rather than clamp: a clamped write reports success while setting a
    // value the caller did not ask for.
    if (std::isnan(value) || value < match->minValue || value > match->maxValue)
        return false;

    // The user's per-parameter opt-in (Configure Parameters) gates programmatic
    // writes to external plugins; internal devices accept writes on every
    // parameter. Enforced here so every facade consumer — agents, remote, Lua,
    // OSC, CLI — sees the same policy, not just the MCP handler (#2296). The
    // opt-in names slots (#2638). A client granted all-params reaches every one (#3623).
    if (access != ParameterAccess::Any && device->format != PluginFormat::Internal &&
        !std::ranges::contains(device->aiSoundDesignerParameters, match->paramIndex))
        return false;

    // The caller speaks display units; the model may store native values
    // (external plugin with a config display range), so convert before writing.
    TrackManager::getInstance().setDeviceParameterValue(
        devicePath, *match, ParameterUtils::realToModelValue(value, *match));
    return true;
}

bool DeviceApiLive::setDeviceParameterConfig(const ChainNodePath& devicePath,
                                             const DeviceParameterConfigUpdate& update) {
    const auto* live = getDevice(devicePath);
    if (live == nullptr)
        return false;
    if (live->format == PluginFormat::Internal)
        return false;
    const auto uniqueId = live->uniqueId.isNotEmpty() ? live->uniqueId : live->pluginId;
    if (uniqueId.isEmpty())
        return false;

    // Described, not from the document: a hosted plugin's ordinary parameters are not mirrored,
    // and the indices name positions in what it reports (#3607).
    auto described = *live;
    described.parameters = deviceParameterList(*live, devicePath);
    const auto* device = &described;

    const auto count = static_cast<int>(device->parameters.size());
    const auto isKnownIndex = [count](int index) { return index >= 0 && index < count; };
    const auto inRange = [&isKnownIndex](const std::optional<std::vector<int>>& indices) {
        return !indices || std::ranges::all_of(*indices, isKnownIndex);
    };
    if (!inRange(update.visibleParameters) || !inRange(update.miniMixerParameters) ||
        !inRange(update.aiAgentParameters))
        return false;
    if (update.parameterOverrides) {
        for (const auto& override_ : *update.parameterOverrides) {
            if (override_.index < 0 || override_.index >= count)
                return false;
            const auto& info = device->parameters[static_cast<size_t>(override_.index)];
            const auto effectiveMin = override_.minValue.value_or(info.minValue);
            const auto effectiveMax = override_.maxValue.value_or(info.maxValue);
            if (effectiveMin >= effectiveMax)
                return false;
        }
    }

    auto config = PluginParameterConfigStore::editableConfig(*device);

    const auto applySelection = [&config](const std::optional<std::vector<int>>& indices,
                                          bool PluginParameterConfigEntry::*flag) {
        if (!indices)
            return;
        for (auto& entry : config.entries)
            entry.*flag = std::ranges::contains(*indices, entry.index);
    };
    // The list's own order is the knobs' order (#3218).
    if (const auto& knobs = update.visibleParameters)
        for (auto& entry : config.entries) {
            const auto knob = std::ranges::find(*knobs, entry.index);
            entry.visible = knob != knobs->end();
            entry.knobOrder =
                entry.visible
                    ? std::optional<int>(static_cast<int>(std::distance(knobs->begin(), knob)))
                    : std::nullopt;
        }
    applySelection(update.miniMixerParameters, &PluginParameterConfigEntry::miniMixer);
    applySelection(update.aiAgentParameters, &PluginParameterConfigEntry::aiAgent);
    if (update.aiPrompt)
        config.aiPrompt = *update.aiPrompt;
    if (update.parameterOverrides) {
        for (const auto& override_ : *update.parameterOverrides) {
            auto& entry = config.entries[static_cast<size_t>(override_.index)];
            if (override_.unit)
                entry.unit = *override_.unit;
            if (override_.scale)
                entry.scale = override_.scale;
            if (override_.minValue)
                entry.rangeMin = override_.minValue;
            if (override_.maxValue)
                entry.rangeMax = override_.maxValue;
            // A new display range moves the anchor the way a fresh AI-Detect
            // would: to its midpoint.
            if (override_.minValue || override_.maxValue) {
                const auto low = entry.rangeMin.value_or(0.0f);
                const auto high = entry.rangeMax.value_or(1.0f);
                entry.rangeCenter = (low + high) * 0.5f;
            }
            if (override_.choices)
                entry.choices = *override_.choices;
        }
    }

    if (!PluginParameterConfigStore::save(uniqueId, config))
        return false;
    PluginParameterConfigStore::refreshLiveDevices(uniqueId);
    return true;
}

bool DeviceApiLive::openDeviceEditor(const ChainNodePath& devicePath) {
    if (getDevice(devicePath) == nullptr)
        return false;
    auto* engine = TrackManager::getInstance().getAudioEngine();
    if (engine == nullptr)
        return false;

    // Best-effort — an analysis device or a plugin with no native editor shows
    // nothing — so report what actually happened rather than that the request
    // was heard. Asked of whichever engine renders the instance (#2580).
    return engine->showDeviceEditor(devicePath);
}

bool DeviceApiLive::closeDeviceEditor(const ChainNodePath& devicePath) {
    if (getDevice(devicePath) == nullptr)
        return false;
    auto* engine = TrackManager::getInstance().getAudioEngine();
    if (engine == nullptr)
        return true;  // headless: there is no window to close
    engine->hideDeviceEditor(devicePath);
    return true;
}

bool DeviceApiLive::isDeviceEditorOpen(const ChainNodePath& devicePath) const {
    const auto* engine = TrackManager::getInstance().getAudioEngine();
    return getDevice(devicePath) != nullptr && engine != nullptr &&
           engine->isDeviceEditorOpen(devicePath);
}

std::optional<std::vector<DeviceReading>> DeviceApiLive::readDeviceTelemetry(
    const ChainNodePath& devicePath) const {
    auto* engine = TrackManager::getInstance().getAudioEngine();
    const auto device = engine != nullptr ? engine->renderedDevice(devicePath) : nullptr;
    if (device == nullptr)
        return std::nullopt;

    std::vector<DeviceReading> readings;
    const auto* surface = dynamic_cast<const devices::ReadingsTelemetry*>(
        std::as_const(*device).telemetry(devices::ReadingsTelemetry::kKey));
    if (surface != nullptr)
        for (const auto& reading : surface->readings())
            readings.push_back({juce::String(std::string(reading.name)),
                                juce::String(std::string(reading.unit)), reading.value});
    return readings;
}

namespace {

bool ownsModulation(const ChainNodePath& path, const DeviceInfo* device) {
    // Post-FX devices exist in the graph but TrackManager does not expose a
    // modulation array for them.
    return device != nullptr && !path.isPostFx();
}

bool agentMayLink(const DeviceInfo& device, const ChainNodePath& path, int parameterIndex,
                  ParameterAccess access) {
    const auto parameters = deviceParameterList(device, path);
    const auto found = std::ranges::find(parameters, parameterIndex, &ParameterInfo::paramIndex);
    return found != parameters.end() &&
           (access == ParameterAccess::Any || device.format == PluginFormat::Internal ||
            std::ranges::contains(device.aiSoundDesignerParameters, parameterIndex));
}

bool validDepth(float amount) {
    return std::isfinite(amount) && amount >= -1.0f && amount <= 1.0f;
}

}  // namespace

std::vector<ModInfo> DeviceApiLive::getDeviceMods(const ChainNodePath& path) const {
    const auto* device = getDevice(path);
    return ownsModulation(path, device) ? device->mods : std::vector<ModInfo>{};
}

std::vector<MacroInfo> DeviceApiLive::getDeviceMacros(const ChainNodePath& path) const {
    const auto* device = getDevice(path);
    return ownsModulation(path, device) ? device->macros : std::vector<MacroInfo>{};
}

ModId DeviceApiLive::createDeviceMod(const ChainNodePath& path, ModType type, LFOWaveform waveform,
                                     const juce::String& extensionType) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device))
        return INVALID_MOD_ID;
    const auto id = static_cast<ModId>(device->mods.size());
    auto& manager = TrackManager::getInstance();
    manager.addMod(path, id, type, waveform, extensionType);
    if (static_cast<int>(getDevice(path)->mods.size()) == id)
        return INVALID_MOD_ID;
    // addMod deliberately leaves the UI notification to its caller.
    manager.notifyTrackDevicesChanged(path.trackId);
    return id;
}

bool DeviceApiLive::updateDeviceMod(const ChainNodePath& path, ModId id,
                                    const DeviceModUpdate& update) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device) || id < 0 || id >= static_cast<int>(device->mods.size()))
        return false;
    if ((update.rate && (!std::isfinite(*update.rate) || *update.rate <= 0.0f)) ||
        (update.attackMs && (!std::isfinite(*update.attackMs) || *update.attackMs < 0.0f ||
                             *update.attackMs > 30000.0f)) ||
        (update.decayMs && (!std::isfinite(*update.decayMs) || *update.decayMs < 0.0f ||
                            *update.decayMs > 30000.0f)) ||
        (update.sustain &&
         (!std::isfinite(*update.sustain) || *update.sustain < 0.0f || *update.sustain > 1.0f)) ||
        (update.releaseMs && (!std::isfinite(*update.releaseMs) || *update.releaseMs < 0.0f ||
                              *update.releaseMs > 30000.0f)))
        return false;

    auto& manager = TrackManager::getInstance();
    if (update.type)
        manager.setModType(path, id, *update.type);
    if (update.name)
        manager.setModName(path, id, *update.name);
    if (update.waveform)
        manager.setModWaveform(path, id, *update.waveform);
    if (update.rate)
        manager.setModRate(path, id, *update.rate);
    if (update.enabled)
        manager.setModEnabled(path, id, *update.enabled);
    if (update.tempoSync)
        manager.setModTempoSync(path, id, *update.tempoSync);
    if (update.syncDivision)
        manager.setModSyncDivision(path, id, *update.syncDivision);
    if (update.oneShot)
        manager.setModOneShot(path, id, *update.oneShot);
    if (update.startDelay)
        manager.setModStartDelay(path, id, *update.startDelay);
    if (update.velocityDepth)
        manager.setModVelocityDepth(path, id, *update.velocityDepth);
    if (update.velocityCurve)
        manager.setModVelocityCurve(path, id, *update.velocityCurve);
    if (update.extensionState)
        manager.setModExtensionState(path, id, *update.extensionState);
    if (update.attackMs || update.decayMs || update.sustain || update.releaseMs) {
        ModInfo envelope = getDevice(path)->mods[static_cast<size_t>(id)];
        if (update.attackMs)
            envelope.envAttackMs = *update.attackMs;
        if (update.decayMs)
            envelope.envDecayMs = *update.decayMs;
        if (update.sustain)
            envelope.envSustain = *update.sustain;
        if (update.releaseMs)
            envelope.envReleaseMs = *update.releaseMs;
        manager.setModEnvelope(path, id, envelope);
    }
    return true;
}

bool DeviceApiLive::removeDeviceMod(const ChainNodePath& path, ModId id) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device) || id < 0 || id >= static_cast<int>(device->mods.size()))
        return false;
    TrackManager::getInstance().removeMod(path, id);
    return true;
}

bool DeviceApiLive::linkDeviceMod(const ChainNodePath& path, ModId id, int parameterIndex,
                                  float amount, bool bipolar, ParameterAccess access) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device) || id < 0 || id >= static_cast<int>(device->mods.size()) ||
        !validDepth(amount) || !agentMayLink(*device, path, parameterIndex, access))
        return false;
    const auto target = ControlTarget::pluginParam(path, parameterIndex);
    auto& manager = TrackManager::getInstance();
    manager.setModLinkAmount(path, id, target, amount);
    manager.setModLinkBipolar(path, id, target, bipolar);
    return true;
}

bool DeviceApiLive::unlinkDeviceMod(const ChainNodePath& path, ModId id, int parameterIndex) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device) || id < 0 || id >= static_cast<int>(device->mods.size()))
        return false;
    const auto target = ControlTarget::pluginParam(path, parameterIndex);
    if (device->mods[static_cast<size_t>(id)].getLink(target) == nullptr)
        return false;
    TrackManager::getInstance().removeModLink(path, id, target);
    return true;
}

bool DeviceApiLive::setDeviceMacroValue(const ChainNodePath& path, int index, float value) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device) || index < 0 ||
        index >= static_cast<int>(device->macros.size()) || !std::isfinite(value) || value < 0.0f ||
        value > 1.0f)
        return false;
    TrackManager::getInstance().setMacroValue(path, index, value);
    return true;
}

bool DeviceApiLive::linkDeviceMacro(const ChainNodePath& path, int index, int parameterIndex,
                                    float amount, bool bipolar, ParameterAccess access) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device) || index < 0 ||
        index >= static_cast<int>(device->macros.size()) || !validDepth(amount) ||
        !agentMayLink(*device, path, parameterIndex, access))
        return false;
    const auto target = ControlTarget::pluginParam(path, parameterIndex);
    auto& manager = TrackManager::getInstance();
    manager.setMacroLinkAmount(path, index, target, amount);
    manager.setMacroLinkBipolar(path, index, target, bipolar);
    return true;
}

bool DeviceApiLive::unlinkDeviceMacro(const ChainNodePath& path, int index, int parameterIndex) {
    const auto* device = getDevice(path);
    if (!ownsModulation(path, device) || index < 0 ||
        index >= static_cast<int>(device->macros.size()))
        return false;
    const auto target = ControlTarget::pluginParam(path, parameterIndex);
    if (device->macros[static_cast<size_t>(index)].getLink(target) == nullptr)
        return false;
    TrackManager::getInstance().removeMacroLink(path, index, target);
    return true;
}

}  // namespace magda
