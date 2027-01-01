// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackManager.hpp"

#include <algorithm>
#include <limits>
#include <magda/sdk/lockfree/SidechainTriggerBus.hpp>
#include <map>
#include <ranges>
#include <set>
#include <unordered_set>

#include "../audio/MidiBridge.hpp"
#include "../engine/AudioEngine.hpp"
#include "../engine/PluginService.hpp"
#include "../project/ProjectManager.hpp"
#include "ChainWalk.hpp"
#include "ClipManager.hpp"
#include "DeviceState.hpp"
#include "DrumGridPads.hpp"
#include "LegacyDeviceAliases.hpp"
#include "MidiEventGenerators.hpp"
#include "PadChannels.hpp"
#include "PluginCapabilities.hpp"
#include "PluginPreferences.hpp"
#include "RackChannels.hpp"
#include "RackDevices.hpp"
#include "RackInfo.hpp"
#include "RangesHelpers.hpp"
#include "SelectionManager.hpp"
#include "TrackAvailability.hpp"
#include "audio/plugins/DeviceCatalogParameters.hpp"
#include "audio/plugins/InternalPluginRegistry.hpp"

namespace magda {

namespace {

struct DuplicateIdRemap {
    TrackId oldTrackId = INVALID_TRACK_ID;
    TrackId newTrackId = INVALID_TRACK_ID;
    std::map<DeviceId, DeviceId> devices;
    std::map<RackId, RackId> racks;
    std::map<ChainId, ChainId> chains;
};

template <typename Id> bool remapDuplicateId(const std::map<Id, Id>& ids, int& value) {
    auto it = ids.find(value);
    if (it == ids.end())
        return false;
    value = it->second;
    return true;
}

void remapDuplicatedPath(ChainNodePath& path, const DuplicateIdRemap& remap) {
    if (!path.isValid())
        return;

    bool touched = false;
    if (path.trackId == remap.oldTrackId) {
        path.trackId = remap.newTrackId;
        touched = true;
    }

    if (path.topLevelDeviceId != INVALID_DEVICE_ID)
        touched = remapDuplicateId(remap.devices, path.topLevelDeviceId) || touched;

    for (auto& step : path.steps) {
        switch (step.type) {
            case ChainStepType::Rack:
                touched = remapDuplicateId(remap.racks, step.id) || touched;
                break;
            case ChainStepType::Chain:
                touched = remapDuplicateId(remap.chains, step.id) || touched;
                break;
            case ChainStepType::Device:
                touched = remapDuplicateId(remap.devices, step.id) || touched;
                break;
            case ChainStepType::PadRack:
                // A PadRack step carries the owning grid's DeviceId, so it moves
                // with the devices map like any other device id. Saying so in
                // the type is what removed the shape-matching pad remapper this
                // used to need (#2219).
                touched = remapDuplicateId(remap.devices, step.id) || touched;
                break;
            case ChainStepType::PadChain:
                break;  // Pad chain ids are rack-local and survive duplication
            case ChainStepType::Segment:
                break;  // Segment steps carry no remappable ID
        }
    }

    if (touched || path.trackId == 0)
        path.trackId = remap.newTrackId;
}

void remapDuplicatedTarget(ControlTarget& target, const ChainNodePath& ownerPath,
                           const DuplicateIdRemap& remap) {
    if (target.kind == ControlTarget::Kind::ModParam && !target.devicePath.isValid()) {
        target.devicePath = ownerPath;
        return;
    }

    if (!target.devicePath.isValid())
        return;

    remapDuplicatedPath(target.devicePath, remap);
}

void remapDuplicatedLinks(MacroArray& macros, ModArray& mods, const ChainNodePath& ownerPath,
                          const DuplicateIdRemap& remap) {
    for (auto& macro : macros) {
        for (auto& link : macro.links)
            remapDuplicatedTarget(link.target, ownerPath, remap);
    }

    for (auto& mod : mods) {
        for (auto& link : mod.links)
            remapDuplicatedTarget(link.target, ownerPath, remap);
    }
}

juce::String formatClipIds(const std::vector<ClipId>& clipIds) {
    juce::String text("[");
    for (size_t i = 0; i < clipIds.size(); ++i) {
        if (i > 0)
            text << ",";
        text << clipIds[i];
    }
    text << "]";
    return text;
}

// v2 device state is captured already stripped of engine ids and modifier
// assignments, so only legacy engine XML needs cleaning here.
juce::String stripDuplicateRuntimePluginState(const juce::String& pluginState) {
    if (pluginState.isEmpty() || !device_state::looksLikeLegacyEngineState(pluginState))
        return pluginState;

    auto state = device_state::legacyEngineStateTree(pluginState);
    if (!state.isValid())
        return pluginState;

    if (auto strippedXml = state.createXml())
        return strippedXml->toString();

    return pluginState;
}

void scanEmbeddedDeviceIds(const juce::ValueTree& tree, IdAllocator& deviceIds) {
    static const juce::Identifier embeddedDeviceIdProp("magdaDeviceId");

    if (tree.hasProperty(embeddedDeviceIdProp)) {
        const int embeddedDeviceId = static_cast<int>(tree.getProperty(embeddedDeviceIdProp));
        if (embeddedDeviceId != INVALID_DEVICE_ID)
            deviceIds.note(embeddedDeviceId);
    }

    for (auto child : children(tree))
        scanEmbeddedDeviceIds(child, deviceIds);
}

void scanEmbeddedDeviceIds(const juce::String& pluginState, IdAllocator& deviceIds) {
    static const juce::Identifier embeddedDeviceIdProp("magdaDeviceId");

    if (pluginState.isEmpty())
        return;

    // v2 device state: walk the MAGDA document (DrumGrid embeds a device id per
    // pad chain, which the id allocator has to see).
    if (auto doc = device_state::decode(pluginState)) {
        device_state::forEachNode(doc->root, [&](const device_state::Node& node) {
            if (const auto* value = node.props.getVarPointer(embeddedDeviceIdProp)) {
                const int embeddedDeviceId = static_cast<int>(*value);
                if (embeddedDeviceId != INVALID_DEVICE_ID)
                    deviceIds.note(embeddedDeviceId);
            }
        });
        return;
    }

    auto xml = juce::parseXML(pluginState);
    if (!xml)
        return;

    auto state = juce::ValueTree::fromXml(*xml);
    if (state.isValid())
        scanEmbeddedDeviceIds(state, deviceIds);
}

/// Point a duplicated track's links at the copy, and strip the runtime state
/// its devices carried over.
///
/// The walk addresses everything, including a device's pads: they are chains it
/// owns, their devices carry state to strip, and the address it builds is
/// stamped into any mod link that carries none of its own. This built pad
/// addresses as `Rack(deviceId) > Chain(padId)`, the untyped spelling #2219
/// removed, so a duplicated pad device's self-targeted modifier named a rack
/// step holding a DeviceId -- which resolves down the rack walk that no pad
/// answers to (#2204).
void remapDuplicatedElements(std::vector<ChainElement>& elements, const ChainNodePath& parentPath,
                             const DuplicateIdRemap& remap) {
    chain_walk::forEachNode(
        elements, parentPath, chain_walk::Pads::Enter,
        [&remap](DeviceInfo& device, const ChainNodePath& devicePath) {
            remapDuplicatedLinks(device.macros, device.mods, devicePath, remap);
            device.pluginState = stripDuplicateRuntimePluginState(device.pluginState);
        },
        [&remap](RackInfo& rack, const ChainNodePath& rackPath) {
            remapDuplicatedLinks(rack.macros, rack.mods, rackPath, remap);
            return chain_walk::Descend::Into;
        });
}

void enforcePostFxAnalysisDeviceOrder(std::vector<PostFxChainElement>& elements) {
    // Keep the analysis devices (oscilloscope, spectrum, levels) in a stable,
    // canonical order among themselves without disturbing any non-analysis
    // post-FX devices' relative positions.
    std::stable_sort(elements.begin(), elements.end(), [](const auto& a, const auto& b) {
        const int oa = daw::audio::internalPostFxAnalysisOrder(a.device.pluginId);
        const int ob = daw::audio::internalPostFxAnalysisOrder(b.device.pluginId);
        if (oa < 0 || ob < 0)
            return false;  // leave non-analysis devices where they are
        return oa < ob;
    });
    // What corrects the output is heard after everything else, so it is shown last too.
    std::stable_partition(elements.begin(), elements.end(), [](const auto& element) {
        return !daw::audio::isMasterOutputDevice(element.device.pluginId);
    });
}

}  // namespace

TrackManager& TrackManager::getInstance() {
    static TrackManager instance;
    return instance;
}

TrackManager::TrackManager() {
    // Initialize master track info
    masterTrack_.id = MASTER_TRACK_ID;
    masterTrack_.type = TrackType::Master;
    masterTrack_.name = "Master";
    masterTrack_.colour = juce::Colours::grey;
}

// ============================================================================
// Plugin Drop → New Track Helper
// ============================================================================

DeviceInfo TrackManager::deviceInfoFromPluginObject(const juce::DynamicObject& pluginObj) {
    DeviceInfo device;
    device.name = pluginObj.getProperty("name").toString().toStdString();
    device.manufacturer = pluginObj.getProperty("manufacturer").toString().toStdString();
    auto uniqueId = pluginObj.getProperty("uniqueId").toString();
    device.pluginId = uniqueId.isNotEmpty() ? uniqueId
                                            : pluginObj.getProperty("name").toString() + "_" +
                                                  pluginObj.getProperty("format").toString();
    const auto rawCategory = pluginObj.hasProperty("rawCategory")
                                 ? pluginObj.getProperty("rawCategory").toString()
                                 : pluginObj.getProperty("category").toString();
    const auto rawSubcategory = pluginObj.hasProperty("rawSubcategory")
                                    ? pluginObj.getProperty("rawSubcategory").toString()
                                    : pluginObj.getProperty("subcategory").toString();
    device.isInstrument = rawCategory.isNotEmpty()
                              ? rawCategory == "Instrument"
                              : static_cast<bool>(pluginObj.getProperty("isInstrument"));
    if (pluginObj.hasProperty("deviceType"))
        device.deviceType =
            static_cast<DeviceType>(static_cast<int>(pluginObj.getProperty("deviceType")));
    else if (rawSubcategory == "MIDI")
        device.deviceType = DeviceType::MIDI;
    else
        device.deviceType = device.isInstrument ? DeviceType::Instrument : DeviceType::Effect;
    device.browserCategoryOverride = pluginObj.getProperty("categoryOverride").toString();
    device.uniqueId = pluginObj.getProperty("uniqueId").toString();
    device.fileOrIdentifier = pluginObj.getProperty("fileOrIdentifier").toString();

    juce::String format = pluginObj.getProperty("format").toString();
    if (format == "VST3")
        device.format = PluginFormat::VST3;
    else if (format == "AU")
        device.format = PluginFormat::AU;
    else if (format == "LV2")
        device.format = PluginFormat::LV2;
    else if (format == "Internal")
        device.format = PluginFormat::Internal;

    return device;
}

TrackId TrackManager::createTrackWithPlugin(const juce::DynamicObject& pluginObj) {
    DeviceInfo device = deviceInfoFromPluginObject(pluginObj);

    // Determine track type
    TrackType trackType = TrackType::Media;

    // Create the track named after the plugin
    juce::String pluginName = pluginObj.getProperty("name").toString();
    auto& tm = getInstance();
    TrackId newTrackId = tm.createTrack(pluginName, trackType);
    if (newTrackId == INVALID_TRACK_ID)
        return INVALID_TRACK_ID;

    // Add the device to the new track
    tm.addDeviceToTrack(newTrackId, device);

    // Select the new track
    tm.setSelectedTrack(newTrackId);

    DBG("Created track with plugin: " << pluginName << " (trackId=" << newTrackId << ")");
    return newTrackId;
}

// ============================================================================
// Track Operations
// ============================================================================

TrackId TrackManager::createTrack(const juce::String& name, TrackType type, TrackId id) {
    // The chord track is project-wide state, not a repeatable track kind. Keep
    // the invariant at the model boundary so UI, command, and remote callers
    // cannot accidentally materialise a second one through a lower-level path.
    if (type == TrackType::Chord) {
        if (const auto existing = getChordTrackId(); existing != INVALID_TRACK_ID)
            return existing;
    }

    if (id != INVALID_TRACK_ID && getTrack(id) != nullptr)
        return INVALID_TRACK_ID;

    // The chord track comes with two devices, so it needs their ids as well.
    if (type == TrackType::Chord && !ids_.fxDevices.canTake(2))
        return INVALID_TRACK_ID;

    TrackInfo track;
    if (id != INVALID_TRACK_ID)
        ids_.tracks.note(id);
    track.id = id != INVALID_TRACK_ID ? id : ids_.tracks.take();
    if (track.id == INVALID_TRACK_ID)
        return INVALID_TRACK_ID;
    track.type = type;

    // Allocate an aux return's stable bus number before deriving its default
    // name.  The fixed aux strip has always displayed this number as "Aux N";
    // storing the same name in the model keeps the inspector, mixer and project
    // file from seeing the unrelated generic track index instead.
    if (type == TrackType::Aux)
        track.auxBusIndex = nextAuxBusIndex_++;

    // Chord and aux tracks have role-specific defaults (still renameable);
    // ordinary tracks retain the generic "N Track" name. A separator's name is
    // optional, so it starts without one.
    track.name = !name.isEmpty()                ? name
                 : type == TrackType::Chord     ? juce::String("Chord Track")
                 : type == TrackType::Separator ? juce::String()
                 : type == TrackType::Aux
                     ? juce::String("Aux ") + juce::String(track.auxBusIndex + 1)
                     : generateTrackName();

    if (type == TrackType::Separator) {
        for (const auto mode : {ViewMode::Live, ViewMode::Arrange, ViewMode::Mix, ViewMode::Master})
            track.viewSettings.setHeight(mode, kSeparatorRowHeight);
    }

    const auto& projectDefaults = ProjectManager::getInstance().getCurrentProjectInfo().defaults;
    track.colour = juce::Colour(projectDefaults.colourForIndex(static_cast<int>(tracks_.size())));

    // The chord-track audition (speaker) toggle is the track's mute state. Seed
    // it from the project default so it stays stable across machines.
    if (type == TrackType::Chord)
        track.muted = !projectDefaults.chordPreview;

    // Which side of the fader the post-FX stage starts on. Per track from then
    // on (the fader tag on the post-FX panel); the master track is pinned
    // pre-fader by the compilers whatever this says.
    track.chain.postFxPostFader = projectDefaults.postFxPostFader;

    // Set default routing
    track.audioOutputDevice = "master";  // Audio always routes to master
    track.audioInputDevice = "";         // Audio input disabled by default (enable via UI)
    // midiOutputDevice left empty - requires specific device selection

    // Seed the default "listen to all inputs" and let the single type-invariant
    // boundary clear it (plus monitor/record-arm) for input-less tracks.
    track.midiInputDevice = "all";
    track.normalizeForType();

    TrackId trackId = track.id;
    tracks_.push_back(track);
    notifyTracksChanged();

    DBG("Created track: " << track.name << " (id=" << trackId << ", type=" << getTrackTypeName(type)
                          << ")");

    // Register for MIDI input monitoring (no-op for input-less tracks). Routing is
    // left to AudioBridge::updateMidiInputRouting() based on selection /
    // record-arm.
    startMidiMonitoring(track, "all");

    // The chord track ships with a Chord Engine (the authoring/suggestion UI
    // the chord panel binds to) followed by a default instrument, so chord
    // previews are audible out of the box. Both are internal devices; the
    // pluginIds mirror their xmlTypeNames. Done here so the menu action and
    // ensureChordTrack() both yield a fully-formed chord track.
    if (type == TrackType::Chord) {
        DeviceInfo engine;
        engine.name = "Chord Engine";
        engine.manufacturer = "MAGDA";
        engine.pluginId = "midichordengine";
        engine.uniqueId = "midichordengine";
        engine.fileOrIdentifier = "midichordengine";
        engine.isInstrument = false;

        // A transparent tap that reads the chain's MIDI and writes none
        // (#2427). Not DeviceType::MIDI, which is the role of a device that
        // produces MIDI: DeviceInfo::emitsMidi() reads the type, so declaring
        // it that way gave the engine a MIDI output it never writes to, a thru
        // toggle that does nothing, and a merge behind it that would double
        // every note the moment a chord track compiles.
        engine.deviceType = DeviceType::Analysis;
        engine.canReceiveMidi = true;
        engine.format = PluginFormat::Internal;
        addDeviceToTrack(trackId, engine);

        DeviceInfo instrument;
        instrument.name = "Poly Synth";
        instrument.manufacturer = "MAGDA";
        instrument.pluginId = "magda_polysynth";
        instrument.uniqueId = "magda_polysynth";
        instrument.fileOrIdentifier = "magda_polysynth";
        instrument.isInstrument = true;
        instrument.deviceType = DeviceType::Instrument;
        instrument.format = PluginFormat::Internal;
        addDeviceToTrack(trackId, instrument);
    }

    return trackId;
}

TrackId TrackManager::createGroupTrack(const juce::String& name, TrackId id) {
    juce::String groupName = name.isEmpty() ? "Group" : name;
    return createTrack(groupName, TrackType::Group, id);
}

TrackId TrackManager::getChordTrackId() const {
    const auto isChordTrack = [](const TrackInfo& track) { return track.type == TrackType::Chord; };
    const auto found = std::ranges::find_if(tracks_, isChordTrack);
    return found == tracks_.end() ? INVALID_TRACK_ID : found->id;
}

TrackId TrackManager::ensureChordTrack() {
    if (auto existing = getChordTrackId(); existing != INVALID_TRACK_ID)
        return existing;
    return createTrack("", TrackType::Chord);
}

TrackId TrackManager::groupTracks(const std::vector<TrackId>& trackIds, const juce::String& name) {
    if (trackIds.size() < 2)
        return INVALID_TRACK_ID;

    // createGroupTrack/moveTrack/addTrackToGroup each fire notifyTracksChanged();
    // coalesce them so the UI rebuilds once instead of once per grouped track.
    BatchScope batch;

    std::unordered_set<TrackId> requested(trackIds.begin(), trackIds.end());
    requested.erase(INVALID_TRACK_ID);
    requested.erase(MASTER_TRACK_ID);

    std::vector<TrackId> tracksToGroup;
    tracksToGroup.reserve(requested.size());

    for (const auto& track : tracks_) {
        if (requested.count(track.id) == 0 || !track.canJoinGroup())
            continue;

        bool hasSelectedAncestor = false;
        TrackId parentId = track.parentId;
        while (parentId != INVALID_TRACK_ID) {
            if (requested.count(parentId) != 0) {
                hasSelectedAncestor = true;
                break;
            }

            const auto* parent = getTrack(parentId);
            parentId = parent != nullptr ? parent->parentId : INVALID_TRACK_ID;
        }

        if (!hasSelectedAncestor)
            tracksToGroup.push_back(track.id);
    }

    if (tracksToGroup.size() < 2)
        return INVALID_TRACK_ID;

    int firstSelectedIndex = getTrackIndex(tracksToGroup.front());
    if (firstSelectedIndex < 0)
        return INVALID_TRACK_ID;

    TrackId parentGroupId = INVALID_TRACK_ID;
    bool hasSharedParent = true;
    if (const auto* firstTrack = getTrack(tracksToGroup.front())) {
        parentGroupId = firstTrack->parentId;
        for (auto trackId : tracksToGroup) {
            const auto* track = getTrack(trackId);
            if (!track || track->parentId != parentGroupId) {
                hasSharedParent = false;
                break;
            }
        }
    } else {
        hasSharedParent = false;
    }

    int parentInsertIndex = -1;
    if (hasSharedParent && parentGroupId != INVALID_TRACK_ID) {
        if (const auto* parent = getTrack(parentGroupId)) {
            for (auto trackId : tracksToGroup) {
                auto it = std::ranges::find(parent->childIds, trackId);
                if (it == parent->childIds.end())
                    continue;

                const int childIndex =
                    static_cast<int>(std::distance(parent->childIds.begin(), it));
                parentInsertIndex =
                    parentInsertIndex < 0 ? childIndex : std::min(parentInsertIndex, childIndex);
            }
        }
    }

    TrackId groupId = createGroupTrack(name);
    if (groupId == INVALID_TRACK_ID)
        return INVALID_TRACK_ID;

    moveTrack(groupId, firstSelectedIndex);

    if (hasSharedParent && parentGroupId != INVALID_TRACK_ID) {
        addTrackToGroup(groupId, parentGroupId);

        if (auto* parent = getTrack(parentGroupId)) {
            auto& siblings = parent->childIds;
            std::erase(siblings, groupId);

            auto insertIt = siblings.end();
            if (parentInsertIndex >= 0) {
                insertIt = siblings.begin() +
                           juce::jlimit(0, static_cast<int>(siblings.size()), parentInsertIndex);
            }
            siblings.insert(insertIt, groupId);
        }
    }

    for (auto trackId : tracksToGroup)
        addTrackToGroup(trackId, groupId);

    return groupId;
}

std::vector<TrackId> TrackManager::ungroupTrack(TrackId groupId) {
    auto* group = getTrack(groupId);
    if (!group || !group->isGroup() || group->childIds.empty())
        return {};

    const auto children = group->childIds;
    const TrackId parentGroupId = group->parentId;
    const int groupIndex = getTrackIndex(groupId);
    if (groupIndex < 0)
        return {};

    int groupSiblingIndex = -1;
    if (auto* parent = getTrack(parentGroupId)) {
        auto it = std::ranges::find(parent->childIds, groupId);
        if (it != parent->childIds.end())
            groupSiblingIndex = static_cast<int>(std::distance(parent->childIds.begin(), it));
    }

    for (auto childId : children) {
        auto* child = getTrack(childId);
        if (!child)
            continue;

        child->parentId = parentGroupId;
        child->audioOutputDevice =
            parentGroupId != INVALID_TRACK_ID ? "track:" + juce::String(parentGroupId) : "master";
        notifyTrackPropertyChanged(childId);
        syncMultiOutChildOutputsForSource(childId);
    }

    group = getTrack(groupId);
    if (!group)
        return {};
    group->childIds.clear();

    if (auto* parent = getTrack(parentGroupId)) {
        auto& siblings = parent->childIds;
        std::erase(siblings, groupId);

        auto insertIt = siblings.end();
        if (groupSiblingIndex >= 0) {
            insertIt = siblings.begin() +
                       juce::jlimit(0, static_cast<int>(siblings.size()), groupSiblingIndex);
        }
        siblings.insert(insertIt, children.begin(), children.end());
    }

    int insertAt = groupIndex + 1;
    for (auto childId : children) {
        int currentIndex = getTrackIndex(childId);
        if (currentIndex < 0)
            continue;

        int adjustedTarget = insertAt;
        if (currentIndex < adjustedTarget)
            adjustedTarget--;

        moveTrack(childId, adjustedTarget);
        insertAt = getTrackIndex(childId) + 1;
    }

    deleteTrack(groupId);
    notifyTracksChanged();
    return children;
}

void TrackManager::deleteTrack(TrackId trackId) {
    // The master track is permanent and must never be deleted. getTrack()
    // returns a valid pointer for MASTER_TRACK_ID, so the null check below
    // would not catch it; guard explicitly here, the single choke point all
    // delete entry points funnel through.
    if (trackId == MASTER_TRACK_ID)
        return;

    auto* track = getTrack(trackId);
    if (!track)
        return;

    // Clear selection because anything selected on this track (track, clips, devices, etc.)
    // will become invalid after deletion.
    auto& sm = magda::SelectionManager::getInstance();
    sm.clearSelection();

    // Kept, so a redo that rebuilds the grid's track gives its pads back the
    // same channels (#3010).
    if (track->padLink)
        padChannelStash_[{track->padLink->gridId, track->padLink->padId}] = *track;

    // Copied out: the calls below change tracks_, which can move or remove this entry (#3732).
    const auto parentId = track->hasParent() ? track->parentId : INVALID_TRACK_ID;
    std::vector<DeviceId> multiOutDevices;
    for (const auto& element : track->chain.fxChainElements)
        if (isDevice(element) && magda::getDevice(element).multiOut.isMultiOut)
            multiOutDevices.push_back(magda::getDevice(element).id);
    track = nullptr;

    auto& clipManager = magda::ClipManager::getInstance();
    auto clipIds = clipManager.getClipsOnTrack(trackId);
    DBG("TrackManager::deleteTrack clip cleanup trackId=" << trackId
                                                          << " clipIds=" << formatClipIds(clipIds));
    for (auto clipId : clipIds)
        clipManager.deleteClip(clipId);
    DBG("TrackManager::deleteTrack clip cleanup complete trackId="
        << trackId << " remainingClipIds=" << formatClipIds(clipManager.getClipsOnTrack(trackId)));

    // If this track has a parent, remove it from parent's children
    if (parentId != INVALID_TRACK_ID) {
        if (auto* parent = getTrack(parentId)) {
            std::erase(parent->childIds, trackId);
        }
    }

    // Clean up multi-out pairs for any instruments on this track
    for (const auto deviceId : multiOutDevices)
        deactivateAllMultiOutPairs(trackId, deviceId);

    // If this is a group or instrument with children, recursively delete all children
    if (const auto* remaining = getTrack(trackId); remaining && remaining->hasChildren()) {
        const auto childrenCopy = remaining->childIds;
        for (auto childId : childrenCopy) {
            deleteTrack(childId);
        }
    }

    // Remove sends targeting this track from all other tracks
    for (auto& t : tracks_)
        std::erase_if(t.sends, [trackId](const SendInfo& s) { return s.destTrackId == trackId; });

    // Clear internal track-input routing on tracks listening to this track.
    // Collect ids first: the setters notify listeners, which may mutate tracks_.
    const juce::String trackInputId = "track:" + juce::String(trackId);
    std::vector<TrackId> audioInputListeners;
    std::vector<TrackId> midiInputListeners;
    // First, so clearing an audio input below does not put back a MIDI input naming this track.
    for (auto& t : tracks_)
        if (t.midiInputBeforeAudio == trackInputId)
            t.midiInputBeforeAudio = {};
    for (const auto& t : tracks_) {
        if (t.audioInputDevice == trackInputId)
            audioInputListeners.push_back(t.id);
        if (t.midiInputDevice == trackInputId)
            midiInputListeners.push_back(t.id);
    }
    for (auto listenerId : audioInputListeners)
        setTrackAudioInput(listenerId, "");
    for (auto listenerId : midiInputListeners)
        setTrackMidiInput(listenerId, "");

    std::vector<TrackId> midiOutputSenders;
    for (const auto& t : tracks_)
        if (t.midiOutputDevice == trackInputId)
            midiOutputSenders.push_back(t.id);
    for (auto senderId : midiOutputSenders)
        setTrackMidiOutput(senderId, "");

    // Clear sidechain configs (devices and racks) referencing this track on
    // every other track including master, like the send / input-routing
    // sweeps above - otherwise the UI keeps showing a source that no longer
    // exists and the stale id gets serialized.
    {
        std::vector<DeviceId> clearedDevices;
        auto clearInElements = [&](auto&& self, std::vector<ChainElement>& elements) -> bool {
            bool cleared = false;
            for (auto& element : elements) {
                if (magda::isDevice(element)) {
                    auto& device = magda::getDevice(element);
                    if (device.sidechain.sourceTrackId == trackId) {
                        device.sidechain = {};
                        clearedDevices.push_back(device.id);
                        cleared = true;
                    }
                } else if (magda::isRack(element)) {
                    auto& rack = magda::getRack(element);
                    if (rack.sidechain.sourceTrackId == trackId) {
                        rack.sidechain = {};
                        cleared = true;
                    }
                    for (auto& chain : rack.chains)
                        cleared = self(self, chain.elements) || cleared;
                }
            }
            return cleared;
        };
        std::vector<TrackId> sidechainAffectedTracks;
        for (auto& t : tracks_) {
            if (t.id == trackId)
                continue;
            if (clearInElements(clearInElements, t.chain.fxChainElements))
                sidechainAffectedTracks.push_back(t.id);
        }
        if (clearInElements(clearInElements, masterTrack_.chain.fxChainElements))
            sidechainAffectedTracks.push_back(MASTER_TRACK_ID);
        for (auto deviceId : clearedDevices)
            notifyDevicePropertyChanged(findDevicePath(deviceId));
        // Re-sync the affected tracks' modifiers/sidechain caches (mirrors
        // setSidechainSource / setRackSidechainSource).
        for (auto affectedId : sidechainAffectedTracks)
            notifyDeviceModifiersChanged(affectedId);
    }

    // Remove the track itself
    const auto matchesId = [trackId](const TrackInfo& t) { return t.id == trackId; };
    auto it = std::ranges::find_if(tracks_, matchesId);

    if (it != tracks_.end()) {
        DBG("Deleted track: " << it->name << " (id=" << trackId << ")");
        tracks_.erase(it);
        notifyTracksChanged();
    }
}

// =============================================================================
// Multi-Output Management
// =============================================================================

namespace {

/// The multi-out device @p deviceId names, wherever it sits on @p parentTrackId.
///
/// `getDevice(trackId, deviceId)` walks the track's flat lists only, so a
/// multi-out instrument inside a rack chain answered nothing and its pairs
/// could never be activated. A Drum Grid reaches this on any pad given a bus,
/// and nesting one in a rack is explicitly supported (#2211).
DeviceInfo* multiOutDevice(TrackManager& tm, TrackId parentTrackId, DeviceId deviceId) {
    if (auto* device = tm.getDevice(parentTrackId, deviceId))
        return device;

    const auto path = tm.findDevicePath(deviceId);
    return path.isValid() && path.trackId == parentTrackId ? tm.getDeviceInChainByPath(path)
                                                           : nullptr;
}

}  // namespace

TrackId TrackManager::multiOutChildTrack(TrackId parentTrackId, DeviceId deviceId,
                                         int pairIndex) const {
    // The child tracks are asked, because they own the assignment. A device's
    // description of its pairs says nothing about where they go, so there is no
    // second answer that can disagree with this one (#2220).
    if (parentTrackId == INVALID_TRACK_ID || deviceId == INVALID_DEVICE_ID || pairIndex < 0)
        return INVALID_TRACK_ID;

    const auto isThisPair = [&](const TrackInfo& track) {
        if (!track.multiOutLink)
            return false;
        const auto& link = *track.multiOutLink;
        return link.sourceTrackId == parentTrackId && link.sourceDeviceId == deviceId &&
               link.outputPairIndex == pairIndex;
    };
    const auto found = std::ranges::find_if(tracks_, isThisPair);
    return found == tracks_.end() ? INVALID_TRACK_ID : found->id;
}

TrackId TrackManager::activateMultiOutPair(TrackId parentTrackId, DeviceId deviceId,
                                           int pairIndex) {
    auto* parentTrack = getTrack(parentTrackId);
    if (!parentTrack)
        return INVALID_TRACK_ID;

    // Find the device
    DeviceInfo* device = multiOutDevice(*this, parentTrackId, deviceId);
    if (!device || !device->multiOut.isMultiOut)
        return INVALID_TRACK_ID;

    // Validate pair index
    if (pairIndex < 0 || pairIndex >= static_cast<int>(device->multiOut.outputPairs.size()))
        return INVALID_TRACK_ID;

    const auto& pair = device->multiOut.outputPairs[static_cast<size_t>(pairIndex)];

    // Already driving a child track? Asked of the child tracks, which own the
    // assignment, rather than of a flag on the device (#2220).
    if (const auto existing = multiOutChildTrack(parentTrackId, deviceId, pairIndex);
        existing != INVALID_TRACK_ID)
        return existing;

    // Create the output track
    const TrackId newTrackId = ids_.tracks.take();
    if (newTrackId == INVALID_TRACK_ID)
        return INVALID_TRACK_ID;

    TrackInfo newTrack;
    newTrack.id = newTrackId;
    newTrack.type = TrackType::MultiOut;
    newTrack.name = device->name + ": " + pair.name;
    newTrack.colour = parentTrack->colour;
    newTrack.audioOutputDevice = parentTrack->audioOutputDevice;

    // Set the multi-out link (keeps routing reference — NOT parent-child hierarchy)
    newTrack.multiOutLink = MultiOutTrackLink{parentTrackId, deviceId, pairIndex};

    // Insert after the parent track (and any existing multi-out siblings) for adjacency
    const auto matchesParentId = [parentTrackId](const TrackInfo& t) {
        return t.id == parentTrackId;
    };
    auto parentIt = std::ranges::find_if(tracks_, matchesParentId);
    if (parentIt != tracks_.end()) {
        // Find last consecutive multi-out track for this device after the parent
        auto insertIt = parentIt + 1;
        while (insertIt != tracks_.end() && insertIt->type == TrackType::MultiOut &&
               insertIt->multiOutLink && insertIt->multiOutLink->sourceTrackId == parentTrackId) {
            ++insertIt;
        }
        tracks_.insert(insertIt, std::move(newTrack));
    } else {
        tracks_.push_back(std::move(newTrack));
    }

    // Nothing to write back on the device: inserting the child track with its
    // link IS the assignment, and every reader derives from it (#2220).

    DBG("TrackManager: Activated multi-out pair " << pairIndex << " for device " << deviceId
                                                  << " -> track " << newTrackId);

    notifyTracksChanged();
    return newTrackId;
}

void TrackManager::deactivateMultiOutPair(TrackId parentTrackId, DeviceId deviceId, int pairIndex) {
    auto* parentTrack = getTrack(parentTrackId);
    if (!parentTrack)
        return;

    DeviceInfo* device = multiOutDevice(*this, parentTrackId, deviceId);
    if (!device || !device->multiOut.isMultiOut)
        return;

    if (pairIndex < 0 || pairIndex >= static_cast<int>(device->multiOut.outputPairs.size()))
        return;

    const auto trackToRemove = multiOutChildTrack(parentTrackId, deviceId, pairIndex);
    if (trackToRemove == INVALID_TRACK_ID)
        return;

    // Removing the child track removes the assignment: the link went with it,
    // and there is no second copy to clear (#2220).
    const auto matchesId = [trackToRemove](const TrackInfo& t) { return t.id == trackToRemove; };
    auto it = std::ranges::find_if(tracks_, matchesId);
    if (it != tracks_.end()) {
        tracks_.erase(it);
    }

    DBG("TrackManager: Deactivated multi-out pair " << pairIndex << " for device " << deviceId);

    notifyTracksChanged();
}

void TrackManager::deactivateAllMultiOutPairs(TrackId parentTrackId, DeviceId deviceId) {
    // Re-fetch device pointer each iteration since deactivateMultiOutPair
    // calls tracks_.erase() which can invalidate pointers
    for (int i = 0;; ++i) {
        DeviceInfo* device = multiOutDevice(*this, parentTrackId, deviceId);
        if (!device || !device->multiOut.isMultiOut)
            break;
        if (i >= static_cast<int>(device->multiOut.outputPairs.size()))
            break;
        if (multiOutPairIsActive(parentTrackId, deviceId, i)) {
            deactivateMultiOutPair(parentTrackId, deviceId, i);
        }
    }
}

void TrackManager::startMidiMonitoring(const TrackInfo& track, const juce::String& deviceId) {
    // Input-less tracks (Aux, Group) never receive MIDI. Routing is
    // owned by AudioBridge::updateMidiInputRouting(); this only wires the
    // MidiBridge activity monitor.
    if (!audioEngine_ || !track.takesExternalInput())
        return;
    MidiBridge::getInstance().setTrackMidiInput(track.id, deviceId);
    MidiBridge::getInstance().setTrackMidiInputChannel(track.id, track.midiInputChannel);
    MidiBridge::getInstance().startMonitoring(track.id);
}

TrackRestorePosition TrackManager::restorePositionOf(TrackId trackId) const {
    TrackRestorePosition position;
    position.trackIndex = getTrackIndex(trackId);

    if (const auto* track = getTrack(trackId); track != nullptr && track->hasParent()) {
        if (const auto* parent = getTrack(track->parentId)) {
            const auto found = std::ranges::find(parent->childIds, trackId);
            if (found != parent->childIds.end())
                position.siblingIndex =
                    static_cast<int>(std::distance(parent->childIds.begin(), found));
        }
    }

    return position;
}

namespace {

/// Every device and rack under @p elements that is sidechained to one of
/// @p doomed, with the path that addresses it.
void collectSidechainsInto(const std::vector<ChainElement>& elements,
                           const ChainNodePath& parentChain, const std::set<TrackId>& doomed,
                           std::vector<ExternalTrackRouting::Sidechain>& found) {
    const bool topLevel = parentChain.steps.empty();
    for (const auto& element : elements) {
        if (magda::isDevice(element)) {
            const auto& device = magda::getDevice(element);
            if (doomed.count(device.sidechain.sourceTrackId) == 1)
                found.push_back({topLevel
                                     ? ChainNodePath::topLevelDevice(parentChain.trackId, device.id)
                                     : parentChain.withDevice(device.id),
                                 device.sidechain});
            continue;
        }

        const auto& rack = magda::getRack(element);
        const auto rackPath = topLevel ? ChainNodePath::rack(parentChain.trackId, rack.id)
                                       : parentChain.withRack(rack.id);
        if (doomed.count(rack.sidechain.sourceTrackId) == 1)
            found.push_back({rackPath, rack.sidechain});
        for (const auto& chain : rack.chains)
            collectSidechainsInto(chain.elements, rackPath.withChain(chain.id), doomed, found);
    }
}

}  // namespace

ExternalTrackRouting TrackManager::externalRoutingInto(const std::vector<TrackId>& trackIds) const {
    ExternalTrackRouting routing;
    const std::set<TrackId> doomed(trackIds.begin(), trackIds.end());

    const auto listensToADoomedTrack = [&doomed](const juce::String& input) {
        for (auto id : doomed)
            if (input == "track:" + juce::String(id))
                return true;
        return false;
    };

    const auto record = [&](const TrackInfo& track) {
        if (doomed.count(track.id) == 1)
            return;

        const bool sendsIn = std::ranges::any_of(track.sends, [&doomed](const SendInfo& send) {
            return doomed.count(send.destTrackId) == 1;
        });
        if (sendsIn || listensToADoomedTrack(track.audioInputDevice) ||
            listensToADoomedTrack(track.midiInputDevice) ||
            listensToADoomedTrack(track.midiOutputDevice) ||
            listensToADoomedTrack(track.midiInputBeforeAudio))
            routing.tracks.push_back({track.id, track.sends, track.audioInputDevice,
                                      track.midiInputDevice, track.midiOutputDevice,
                                      track.midiInputBeforeAudio});

        collectSidechainsInto(track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
                              doomed, routing.sidechains);
    };

    for (const auto& track : tracks_)
        record(track);
    record(masterTrack_);

    return routing;
}

void TrackManager::restoreExternalRouting(const ExternalTrackRouting& routing) {
    for (const auto& entry : routing.tracks) {
        if (auto* track = getTrack(entry.trackId)) {
            // Whole, not by difference: the deletion only removed from these.
            track->sends = entry.sends;
            notifyTrackPropertyChanged(entry.trackId);
        }
        // Through the setters, so the engine follows the routing back.
        setTrackAudioInput(entry.trackId, entry.audioInputDevice);
        setTrackMidiInput(entry.trackId, entry.midiInputDevice);
        if (auto* track = getTrack(entry.trackId))
            track->midiInputBeforeAudio = entry.midiInputBeforeAudio;
        if (entry.midiOutputDevice.startsWith("track:"))
            setTrackMidiOutput(entry.trackId, entry.midiOutputDevice);
    }

    for (const auto& entry : routing.sidechains) {
        setSidechainConfigByPath(entry.nodePath, entry.config);
    }
}

void TrackManager::restoreTrack(const TrackInfo& trackInfo, TrackRestorePosition position) {
    // Check if a track with this ID already exists
    const auto matchesId = [&trackInfo](const TrackInfo& t) { return t.id == trackInfo.id; };
    auto it = std::ranges::find_if(tracks_, matchesId);

    if (it != tracks_.end()) {
        DBG("Warning: Track with id=" << trackInfo.id << " already exists, skipping restore");
        return;
    }

    const int at = position.trackIndex < 0
                       ? static_cast<int>(tracks_.size())
                       : std::clamp(position.trackIndex, 0, static_cast<int>(tracks_.size()));
    auto inserted = tracks_.insert(tracks_.begin() + at, trackInfo);

    // Projects saved before the input-less-track invariant existed can carry
    // MIDI/audio input, monitoring, or record-arm on Aux/Group tracks
    // (createTrack used to seed every non-Aux track with "all"). Normalize on
    // restore rather than let stale on-disk state reintroduce it.
    inserted->normalizeForType();

    ids_.tracks.note(trackInfo.id);

    // If track has a parent, add it back to parent's children -- where it stood,
    // not at the end. A group's order is its `childIds` order, so appending a
    // restored middle child reorders the group even when the project order is
    // right (#2229).
    if (trackInfo.hasParent()) {
        if (auto* parent = getTrack(trackInfo.parentId)) {
            auto& children = parent->childIds;
            if (std::ranges::find(children, trackInfo.id) == children.end()) {
                const int amongSiblings =
                    position.siblingIndex < 0
                        ? static_cast<int>(children.size())
                        : std::clamp(position.siblingIndex, 0, static_cast<int>(children.size()));
                children.insert(children.begin() + amongSiblings, trackInfo.id);
            }
        }
    }

    // Register for MIDI input monitoring (no-op for input-less tracks).
    startMidiMonitoring(trackInfo, "all");

    notifyTracksChanged();
    DBG("Restored track: " << trackInfo.name << " (id=" << trackInfo.id << ")");
}

TrackId TrackManager::duplicateTrack(TrackId trackId, bool includeDevices,
                                     DuplicatePathRemap* remapPath) {
    const auto matchesId = [trackId](const TrackInfo& t) { return t.id == trackId; };
    auto it = std::ranges::find_if(tracks_, matchesId);

    if (it == tracks_.end()) {
        return INVALID_TRACK_ID;
    }

    // The chord track is a strict singleton - never duplicate it.
    if (it->type == TrackType::Chord) {
        return INVALID_TRACK_ID;
    }

    const auto savedIds = ids_;
    TrackInfo newTrack = *it;
    newTrack.id = ids_.tracks.take();
    if (it->name.isNotEmpty())
        newTrack.name = it->name + " Copy";
    newTrack.childIds.clear();  // Don't duplicate children references

    // Content-only duplication: strip every device section so the duplicate
    // starts clean. Post-FX and mixer-analysis are flat DeviceInfo lists that
    // the copy above brought along, so they must be cleared too - otherwise a
    // "no plugins / racks / chain elements" duplicate silently keeps them.
    if (!includeDevices) {
        newTrack.chain.fxChainElements.clear();
        newTrack.chain.postFxChainElements.clear();
        newTrack.chain.mixerAnalysisElements.clear();
    }

    // Reassign all device/rack/chain IDs so the duplicate gets its own
    // plugin instances in the audio engine (sharing IDs = no audio).
    DuplicateIdRemap remap;
    remap.oldTrackId = trackId;
    remap.newTrackId = newTrack.id;

    // The shared walk. The duplicate's devices, racks, chains and pads all get
    // fresh ids: left alone, the copy's pad devices would share the original's
    // runtime, and its pad rack id would no longer be the one derived from its
    // device id, which is how every pad path is built (#2207, #2221).
    ChainIdRemap ids;
    reassignChainElementIds(newTrack.chain.fxChainElements, ids);
    remap.devices = std::move(ids.devices);
    remap.racks = std::move(ids.racks);
    remap.chains = std::move(ids.chains);
    remapDuplicateId(remap.devices, newTrack.articulationDevice);
    remapDuplicateId(remap.racks, newTrack.articulationRack);
    remapDuplicatedLinks(newTrack.macros, newTrack.mods, ChainNodePath::trackLevel(newTrack.id),
                         remap);
    remapDuplicatedElements(newTrack.chain.fxChainElements, ChainNodePath::trackLevel(newTrack.id),
                            remap);

    // Flat post-FX / mixer-analysis sections each carry their own section-local
    // DeviceId counter, so the copied devices must be re-stamped with fresh ids
    // from the right counter (sharing ids = sharing audio-engine plugin slots).
    // Empty when !includeDevices, so these loops are no-ops in that case.
    for (auto& element : newTrack.chain.postFxChainElements)
        element.device.id = ids_.postFxDevices.take();
    for (auto& element : newTrack.chain.mixerAnalysisElements)
        element.device.id = ids_.mixerAnalysisDevices.take();
    if (ranOutOfIds(savedIds))
        return INVALID_TRACK_ID;

    // Log all device IDs after reassignment
    DBG("duplicateTrack: original trackId=" << trackId << " -> newTrackId=" << newTrack.id);
    std::function<void(const std::vector<ChainElement>&, int)> logElements;
    logElements = [&](const std::vector<ChainElement>& elements, int depth) {
        for (const auto& element : elements) {
            juce::String indent;
            for (int d = 0; d < depth; ++d)
                indent += "  ";
            if (magda::isDevice(element)) {
                const auto& dev = magda::getDevice(element);
                DBG("  " << indent << "device: " << dev.name << " id=" << dev.id
                         << " pluginState.len=" << dev.pluginState.length());
            } else if (magda::isRack(element)) {
                const auto& rack = magda::getRack(element);
                DBG("  " << indent << "rack id=" << rack.id
                         << " chains=" << (int)rack.chains.size());
                for (const auto& chain : rack.chains) {
                    DBG("  " << indent << "  chain id=" << chain.id);
                    logElements(chain.elements, depth + 2);
                }
            }
        }
    };
    logElements(newTrack.chain.fxChainElements, 0);

    // Aux tracks need a unique bus index
    if (newTrack.type == TrackType::Aux) {
        newTrack.auxBusIndex = nextAuxBusIndex_++;
    }

    // The copy is not a child track of anything. Its devices need no such reset:
    // a DeviceInfo no longer carries which child tracks its pairs drive, so a
    // copy inherits no ownership to begin with (#2220).
    newTrack.multiOutLink.reset();

    TrackId newId = newTrack.id;

    // Insert after the original
    auto insertPos = it + 1;
    tracks_.insert(insertPos, newTrack);

    // If the original had a parent, add the copy to the same parent
    if (newTrack.hasParent()) {
        if (auto* parent = getTrack(newTrack.parentId)) {
            parent->childIds.push_back(newId);
        }
    }

    // Register for MIDI input monitoring (no-op for input-less tracks).
    startMidiMonitoring(newTrack, newTrack.midiInputDevice);

    if (remapPath != nullptr)
        *remapPath = [remap](ChainNodePath& path) { remapDuplicatedPath(path, remap); };

    notifyTracksChanged();
    DBG("Duplicated track: " << newTrack.name << " (id=" << newId << ")");
    return newId;
}

void TrackManager::moveTrack(TrackId trackId, int newIndex) {
    int currentIndex = getTrackIndex(trackId);
    if (currentIndex < 0 || newIndex < 0 || newIndex >= static_cast<int>(tracks_.size())) {
        return;
    }

    if (currentIndex != newIndex) {
        TrackInfo track = tracks_[currentIndex];
        tracks_.erase(tracks_.begin() + currentIndex);
        tracks_.insert(tracks_.begin() + newIndex, track);
        notifyTracksChanged();
    }
}

// ============================================================================
// Hierarchy Operations
// ============================================================================

void TrackManager::syncMultiOutChildOutputsForSource(TrackId sourceTrackId) {
    auto* sourceTrack = getTrack(sourceTrackId);
    if (!sourceTrack)
        return;

    for (auto& track : tracks_) {
        if (track.type != TrackType::MultiOut || !track.multiOutLink ||
            track.multiOutLink->sourceTrackId != sourceTrackId)
            continue;

        // If the multi-out track is explicitly grouped, its own group routing
        // wins. Otherwise it follows the source instrument track's output.
        if (track.hasParent())
            continue;

        if (track.audioOutputDevice == sourceTrack->audioOutputDevice)
            continue;

        track.audioOutputDevice = sourceTrack->audioOutputDevice;
        notifyTrackPropertyChanged(track.id);
    }
}

void TrackManager::addTrackToGroup(TrackId trackId, TrackId groupId) {
    auto* track = getTrack(trackId);
    auto* group = getTrack(groupId);

    if (!track || !group || !group->isGroup()) {
        DBG("addTrackToGroup failed: invalid track or group");
        return;
    }

    if (!track->canJoinGroup())
        return;

    // Prevent adding a group to itself or to its descendants
    if (trackId == groupId)
        return;
    auto descendants = getAllDescendants(trackId);
    if (std::ranges::find(descendants, groupId) != descendants.end()) {
        DBG("Cannot add group to its own descendant");
        return;
    }

    // Remove from current parent if any
    removeTrackFromGroup(trackId);

    // Add to new parent
    track->parentId = groupId;
    group->childIds.push_back(trackId);

    // Auto-route child's audio output to the group track.
    track->audioOutputDevice = "track:" + juce::String(groupId);
    notifyTrackPropertyChanged(trackId);
    syncMultiOutChildOutputsForSource(trackId);

    notifyTracksChanged();
    DBG("Added track " << track->name << " to group " << group->name);
}

void TrackManager::moveChildWithinGroup(TrackId childId, TrackId beforeChildId) {
    if (childId == beforeChildId)
        return;
    auto* track = getTrack(childId);
    if (!track || !track->hasParent())
        return;
    auto* parent = getTrack(track->parentId);
    if (!parent)
        return;

    auto& children = parent->childIds;
    auto cur = std::ranges::find(children, childId);
    if (cur == children.end())
        return;
    children.erase(cur);

    // Insert before beforeChildId, or append when it's absent / INVALID.
    auto insertPos = (beforeChildId == INVALID_TRACK_ID)
                         ? children.end()
                         : std::ranges::find(children, beforeChildId);
    children.insert(insertPos, childId);

    notifyTracksChanged();
}

int TrackManager::getTrackSiblingPosition(TrackId trackId) const {
    const auto* track = getTrack(trackId);
    if (!track)
        return 0;

    const std::vector<TrackId>* siblings = nullptr;
    std::vector<TrackId> topLevel;
    if (track->hasParent()) {
        const auto* parent = getTrack(track->parentId);
        if (!parent)
            return 0;
        siblings = &parent->childIds;
    } else {
        topLevel = getTopLevelTracks();
        siblings = &topLevel;
    }

    for (size_t i = 0; i < siblings->size(); ++i)
        if ((*siblings)[i] == trackId)
            return static_cast<int>(i) + 1;
    return 0;
}

void TrackManager::moveTrackToPosition(TrackId trackId, int oneBasedPosition) {
    auto* track = getTrack(trackId);
    if (!track)
        return;

    // Grouped track: reorder within the parent's childIds (the display order for
    // group children). Compute the sibling that should follow it at the target
    // position and insert before it.
    if (track->hasParent()) {
        const auto* parent = getTrack(track->parentId);
        if (!parent)
            return;
        std::vector<TrackId> order = parent->childIds;
        const int count = static_cast<int>(order.size());
        if (count <= 1)
            return;
        const int pos = juce::jlimit(1, count, oneBasedPosition);
        std::erase(order, trackId);
        const TrackId before = (pos - 1 < static_cast<int>(order.size()))
                                   ? order[static_cast<size_t>(pos - 1)]
                                   : INVALID_TRACK_ID;
        moveChildWithinGroup(trackId, before);  // fires notifyTracksChanged()
        return;
    }

    // Top-level track (incl. a group header): reorder among top-level tracks.
    // Display is tree-derived, so only the header's position relative to other
    // top-level tracks in tracks_ matters; its children follow via childIds.
    auto topLevel = getTopLevelTracks();
    const int count = static_cast<int>(topLevel.size());
    if (count <= 1)
        return;
    const int pos = juce::jlimit(1, count, oneBasedPosition);

    std::vector<TrackId> desired;
    desired.reserve(topLevel.size());
    for (auto id : topLevel)
        if (id != trackId)
            desired.push_back(id);
    const TrackId anchor = (pos - 1 < static_cast<int>(desired.size()))
                               ? desired[static_cast<size_t>(pos - 1)]
                               : INVALID_TRACK_ID;

    const auto matchesId = [&](const TrackInfo& t) { return t.id == trackId; };
    auto self = std::ranges::find_if(tracks_, matchesId);
    if (self == tracks_.end())
        return;
    // Copy, not a reference: the erase below destroys the element it would bind to.
    const TrackInfo info = *self;
    tracks_.erase(self);

    if (anchor == INVALID_TRACK_ID) {
        tracks_.push_back(info);
    } else {
        const auto matchesAnchor = [&](const TrackInfo& t) { return t.id == anchor; };
        auto at = std::ranges::find_if(tracks_, matchesAnchor);
        tracks_.insert(at, info);
    }
    notifyTracksChanged();
}

void TrackManager::removeTrackFromGroup(TrackId trackId) {
    auto* track = getTrack(trackId);
    if (!track || !track->hasParent())
        return;

    if (auto* parent = getTrack(track->parentId)) {
        std::erase(parent->childIds, trackId);
    }

    track->parentId = INVALID_TRACK_ID;

    // Revert audio output to master when removed from group
    track->audioOutputDevice = "master";
    notifyTrackPropertyChanged(trackId);
    syncMultiOutChildOutputsForSource(trackId);

    notifyTracksChanged();
}

TrackId TrackManager::createTrackInGroup(TrackId groupId, const juce::String& name,
                                         TrackType type) {
    auto* group = getTrack(groupId);
    if (!group || !group->isGroup()) {
        DBG("createTrackInGroup failed: invalid group");
        return INVALID_TRACK_ID;
    }

    TrackId newId = createTrack(name, type);
    addTrackToGroup(newId, groupId);
    return newId;
}

std::vector<TrackId> TrackManager::getChildTracks(TrackId groupId) const {
    const auto* group = getTrack(groupId);
    if (!group)
        return {};
    return group->childIds;
}

std::vector<TrackId> TrackManager::getTopLevelTracks() const {
    return tracks_ | std::views::filter(&TrackInfo::isTopLevel) |
           std::views::transform(&TrackInfo::id) | toStd<std::vector<TrackId>>();
}

std::vector<TrackId> TrackManager::getAllDescendants(TrackId trackId) const {
    std::vector<TrackId> result;
    const auto* track = getTrack(trackId);
    if (!track)
        return result;

    // BFS to collect all descendants
    std::vector<TrackId> toProcess = track->childIds;
    while (!toProcess.empty()) {
        TrackId current = toProcess.back();
        toProcess.pop_back();
        result.push_back(current);

        if (const auto* child = getTrack(current)) {
            for (auto grandchildId : child->childIds) {
                toProcess.push_back(grandchildId);
            }
        }
    }
    return result;
}

namespace {

/** @brief The track @p route names, or INVALID_TRACK_ID. */
TrackId routedFrom(const juce::String& route) {
    return route.startsWith("track:")
               ? route.fromFirstOccurrenceOf("track:", false, false).getIntValue()
               : INVALID_TRACK_ID;
}

}  // namespace

bool TrackManager::wouldCreateInputRoutingCycle(TrackId destTrackId, TrackId sourceTrackId) const {
    return tracksFeeding(sourceTrackId).contains(destTrackId);
}

std::set<TrackId> TrackManager::tracksFedBy(TrackId trackId) const {
    return reachableByRouting(trackId, false);
}

std::set<TrackId> TrackManager::tracksFeeding(TrackId trackId) const {
    return reachableByRouting(trackId, true);
}

std::set<TrackId> TrackManager::reachableByRouting(TrackId trackId, bool upstream) const {
    // Every edge into a track: its audio and MIDI inputs, and each MIDI Out that names it (#2209).
    std::map<TrackId, std::vector<TrackId>> next;
    const auto link = [&next, upstream](TrackId from, TrackId to) {
        if (from != INVALID_TRACK_ID && to != INVALID_TRACK_ID)
            next[upstream ? to : from].push_back(upstream ? from : to);
    };
    const auto addEdges = [&link](const TrackInfo& track) {
        link(routedFrom(track.audioInputDevice), track.id);
        link(routedFrom(track.midiInputDevice), track.id);
        link(track.id, routedFrom(track.midiOutputDevice));
    };
    for (const auto& track : tracks_)
        addEdges(track);
    addEdges(masterTrack_);

    std::set<TrackId> reached{trackId};
    std::vector<TrackId> pending{trackId};
    while (!pending.empty()) {
        const auto current = pending.back();
        pending.pop_back();
        if (const auto found = next.find(current); found != next.end())
            for (const auto neighbour : found->second)
                if (reached.insert(neighbour).second)
                    pending.push_back(neighbour);
    }
    return reached;
}

// ============================================================================
// Access
// ============================================================================

TrackInfo* TrackManager::getTrack(TrackId trackId) {
    if (trackId == MASTER_TRACK_ID)
        return &masterTrack_;
    const auto matchesId = [trackId](const TrackInfo& t) { return t.id == trackId; };
    auto it = std::ranges::find_if(tracks_, matchesId);
    return (it != tracks_.end()) ? &(*it) : nullptr;
}

const TrackInfo* TrackManager::getTrack(TrackId trackId) const {
    if (trackId == MASTER_TRACK_ID)
        return &masterTrack_;
    const auto matchesId = [trackId](const TrackInfo& t) { return t.id == trackId; };
    auto it = std::ranges::find_if(tracks_, matchesId);
    return (it != tracks_.end()) ? &(*it) : nullptr;
}

int TrackManager::getTrackIndex(TrackId trackId) const {
    const auto matchesId = [trackId](const TrackInfo& t) { return t.id == trackId; };
    const auto found = std::ranges::find_if(tracks_, matchesId);
    return found == tracks_.end() ? -1 : static_cast<int>(std::distance(tracks_.begin(), found));
}

// ============================================================================
// Track Property Setters
// ============================================================================

void TrackManager::setTrackName(TrackId trackId, const juce::String& name) {
    auto* track = getTrack(trackId);
    if (track == nullptr)
        return;

    // A pad channel is named by its pad (#3010), so the name goes there first.
    if (auto* pad =
            track->type == TrackType::Pad ? pad_channels::findPad(tracks_, *track) : nullptr) {
        auto given = name.trim();
        if (given == padDefaultName(*pad))
            given.clear();
        pad->name = given;
        track->name = padDisplayName(*pad);
        const auto gridTrackId = track->parentId;
        notifyTrackPropertyChanged(trackId);
        notifyTrackDevicesChanged(gridTrackId);
        return;
    }

    track->name = name;
    notifyTrackPropertyChanged(trackId);
}

void TrackManager::setTrackColour(TrackId trackId, juce::Colour colour) {
    if (auto* track = getTrack(trackId)) {
        track->colour = colour;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackRole(TrackId trackId, TrackRole role) {
    if (auto* track = getTrack(trackId)) {
        track->role = role;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackVolume(TrackId trackId, float volume, bool fromAutomation) {
    // The master is authoritative in masterChannel_; route track-level writes to
    // the master setter so every observer (inspector, mixer, headers) stays in sync.
    if (trackId == MASTER_TRACK_ID) {
        setMasterVolume(juce::jlimit(0.0f, 2.0f, volume));
        return;
    }
    if (auto* track = getTrack(trackId)) {
        // Allow up to +6dB gain (10^(6/20) ≈ 2.0)
        track->volume = juce::jlimit(0.0f, 2.0f, volume);
        if (!fromAutomation)
            track->manualVolume = track->volume;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackPan(TrackId trackId, float pan, bool fromAutomation) {
    if (trackId == MASTER_TRACK_ID) {
        setMasterPan(juce::jlimit(-1.0f, 1.0f, pan));
        return;
    }
    if (auto* track = getTrack(trackId)) {
        track->pan = juce::jlimit(-1.0f, 1.0f, pan);
        if (!fromAutomation)
            track->manualPan = track->pan;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackMuted(TrackId trackId, bool muted) {
    if (trackId == MASTER_TRACK_ID) {
        setMasterMuted(muted);
        return;
    }
    if (auto* track = getTrack(trackId)) {
        track->muted = muted;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackSoloed(TrackId trackId, bool soloed) {
    if (trackId == MASTER_TRACK_ID) {
        setMasterSoloed(soloed);
        return;
    }
    if (auto* track = getTrack(trackId)) {
        track->soloed = soloed;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackRecordArmed(TrackId trackId, bool armed) {
    if (auto* track = getTrack(trackId)) {
        // Input-less tracks (Aux, Group) have no clip lane to record into, so
        // they can't be record-armed.
        if (!track->takesExternalInput())
            return;
        track->recordArmed = armed;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackInputMonitor(TrackId trackId, InputMonitorMode mode) {
    if (auto* track = getTrack(trackId)) {
        // Input-less tracks (Aux, Group) take no external input, so input
        // monitoring does not apply to them.
        if (!track->takesExternalInput())
            return;
        track->inputMonitor = mode;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackFrozen(TrackId trackId, bool frozen) {
    if (auto* track = getTrack(trackId)) {
        track->frozen = frozen;
        notifyTrackPropertyChanged(trackId);
    }
}

bool TrackManager::isChainFrozen(TrackId trackId) const {
    std::unordered_set<TrackId> visited;
    for (const auto* track = getTrack(trackId);
         track != nullptr && visited.insert(track->id).second;
         track = getTrack(routedFrom(track->audioOutputDevice)))
        if (track->frozen)
            return true;

    return false;
}

bool TrackManager::isTrackEnabled(TrackId trackId) const {
    const auto* track = getTrack(trackId);
    return track == nullptr || (track->enabled && unregisteredDevicesOn(*track).empty());
}

bool TrackManager::setTrackEnabled(TrackId trackId, bool enabled) {
    auto* track = getTrack(trackId);
    if (track == nullptr)
        return false;

    if (enabled && !unregisteredDevicesOn(*track).empty())
        return false;

    if (track->enabled != enabled) {
        track->enabled = enabled;
        notifyTrackPropertyChanged(trackId);
    }
    return true;
}

juce::StringArray TrackManager::getUnavailableDeviceNames(TrackId trackId) const {
    juce::StringArray names;
    if (const auto* track = getTrack(trackId))
        for (const auto* device : unregisteredDevicesOn(*track))
            names.add(device->name.isNotEmpty() ? device->name : device->pluginId);
    return names;
}

void TrackManager::setTrackPlaybackMode(TrackId trackId, TrackPlaybackMode mode) {
    if (auto* track = getTrack(trackId)) {
        if (track->playbackMode == mode)
            return;
        track->playbackMode = mode;
        notifyTrackPlaybackModeChanged(trackId);
    }
}

void TrackManager::setAllTracksPlaybackMode(TrackPlaybackMode mode) {
    for (const auto& track : tracks_) {
        setTrackPlaybackMode(track.id, mode);
    }
}

bool TrackManager::isAnyTrackInSessionMode() const {
    const auto isSessionMode = [](const TrackInfo& track) {
        return track.playbackMode == TrackPlaybackMode::Session;
    };
    return std::ranges::any_of(tracks_, isSessionMode);
}

void TrackManager::setTrackMixerChannelWidth(TrackId trackId, int width) {
    if (auto* track = getTrack(trackId)) {
        const int clamped = juce::jlimit(0, 180, width);
        if (track->mixerChannelWidth == clamped)
            return;
        track->mixerChannelWidth = clamped;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackMixerFaderTopInset(TrackId trackId, int inset) {
    if (auto* track = getTrack(trackId)) {
        const int clamped = juce::jlimit(0, 400, inset);
        if (track->mixerFaderTopInset == clamped)
            return;
        track->mixerFaderTopInset = clamped;
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackArticulations(TrackId trackId, const ArticulationSet& set,
                                         DeviceId device, RackId rack, bool modulators) {
    auto* track = getTrack(trackId);
    if (track == nullptr ||
        (track->articulationSet == set && track->articulationDevice == device &&
         track->articulationRack == rack && track->articulationModulators == modulators))
        return;
    track->articulationSet = set;
    track->articulationDevice = device;
    track->articulationRack = rack;
    track->articulationModulators = modulators;
    notifyTrackPropertyChanged(trackId);
    MidiEventGenerators::getInstance().changed();
}

void TrackManager::setAudioEngine(AudioEngine* audioEngine) {
    auto& plugins = PluginService::getInstance();
    if (auto* provider = dynamic_cast<PluginStateProvider*>(audioEngine_))
        plugins.forgetStateProvider(*provider);

    audioEngine_ = audioEngine;

    // The state service follows the renderer selected for this project, not every
    // initialized engine that happens to remain alive (notably the shared test engine).
    if (auto* provider = dynamic_cast<PluginStateProvider*>(audioEngine_))
        plugins.useStateProvider(*provider);

    // Sync existing tracks' MIDI routing (in case tracks were created before engine was set)
    // Only set up MidiBridge monitoring; MIDI routing is handled by
    // AudioBridge::updateMidiInputRouting() based on selection/arm state.
    if (audioEngine_) {
        for (const auto& track : tracks_) {
            if (!track.midiInputDevice.isEmpty())
                startMidiMonitoring(track, track.midiInputDevice);
        }
    }
}

void TrackManager::previewNote(TrackId trackId, int noteNumber, int velocity, bool isNoteOn,
                               int rackChannel) {
    DBG("TrackManager::previewNote - Track=" << trackId << ", Note=" << noteNumber << ", Velocity="
                                             << velocity << ", On=" << (isNoteOn ? "YES" : "NO"));

    // Forward to engine wrapper for playback through track's instruments
    if (audioEngine_) {
        auto* track = getTrack(trackId);
        if (track) {
            DBG("TrackManager: Found track, forwarding to engine");
            // Convert TrackId to engine track ID string
            audioEngine_->previewNoteOnTrack(std::to_string(trackId), noteNumber, velocity,
                                             isNoteOn, rackChannel);
        } else {
            DBG("TrackManager: WARNING - Track not found!");
        }
    } else {
        DBG("TrackManager: WARNING - No audio engine!");
    }
}

// ============================================================================
// Track Routing Setters
// ============================================================================

void TrackManager::setTrackMidiInput(TrackId trackId, const juce::String& deviceId) {
    auto* track = getTrack(trackId);
    if (!track) {
        return;
    }

    // Input-less tracks (Aux, Group) never receive external MIDI
    if (!track->takesExternalInput()) {
        DBG("Cannot set MIDI input on input-less track " << trackId);
        return;
    }

    DBG("TrackManager::setTrackMidiInput - trackId=" << trackId << " deviceId='" << deviceId
                                                     << "'");

    // Internal track routing: validate "track:" sources before touching the model
    if (deviceId.startsWith("track:")) {
        const TrackId sourceId =
            deviceId.fromFirstOccurrenceOf("track:", false, false).getIntValue();
        if (!getTrack(sourceId)) {
            DBG("  -> Rejected: source track " << sourceId << " does not exist");
            return;
        }
        if (wouldCreateInputRoutingCycle(trackId, sourceId)) {
            DBG("  -> Rejected: routing track " << sourceId << " into track " << trackId
                                                << " would create an input routing cycle");
            return;
        }
    }

    // A MIDI input chosen here replaces the one an audio input put aside.
    track->midiInputBeforeAudio = {};

    // Audio and MIDI input are mutually exclusive — clear audio input when enabling MIDI
    if (!deviceId.isEmpty() && !track->audioInputDevice.isEmpty()) {
        DBG("  -> Clearing audio input (mutually exclusive with MIDI)");
        setTrackAudioInput(trackId, "");
        // Re-fetch: setTrackAudioInput triggers notifyTrackPropertyChanged which may
        // cause listeners to modify the tracks_ vector, invalidating our pointer.
        track = getTrack(trackId);
        if (!track)
            return;
    }

    // Update track state
    track->midiInputDevice = deviceId;

    // Reset held-note state and flush pending MIDI triggers for this track
    // so stale triggers from the old input don't keep LFOs running
    {
        std::scoped_lock lock(midiTriggerMutex_);
        midiHeldNotes_.erase(trackId);
        pendingMidiNoteOns_.erase(trackId);
        pendingMidiNotes_.erase(trackId);
        pendingMidiNoteOffs_.erase(trackId);
    }

    // Forward to MidiBridge for MIDI activity monitoring (UI indicators).
    // MidiBridge is a hardware MIDI input callback — "track:" sources are
    // routed internally via MidiInputRouter, so clear any hardware routing.
    auto& midiBridge = MidiBridge::getInstance();
    if (deviceId.isEmpty() || deviceId.startsWith("track:")) {
        midiBridge.clearTrackMidiInput(trackId);
        midiBridge.stopMonitoring(trackId);
    } else {
        midiBridge.setTrackMidiInput(trackId, deviceId);
        midiBridge.startMonitoring(trackId);
    }

    notifyTrackMidiInputChanged(trackId);
    notifyTrackPropertyChanged(trackId);
}

void TrackManager::setTrackMidiOutput(TrackId trackId, const juce::String& deviceId) {
    if (!getTrack(trackId))
        return;

    DBG("TrackManager::setTrackMidiOutput - trackId=" << trackId << " deviceId='" << deviceId
                                                      << "'");

    // "track:<id>" sends to another track, which any number of tracks may do (#2209).
    // Validated up front: a rejected route must change nothing.
    if (deviceId.startsWith("track:")) {
        const auto destTrackId =
            deviceId.fromFirstOccurrenceOf("track:", false, false).getIntValue();
        const auto* dest = getTrack(destTrackId);
        if (!dest || dest->type == TrackType::Aux ||
            wouldCreateInputRoutingCycle(destTrackId, trackId)) {
            DBG("  -> Rejected: no such destination, an aux, or a routing cycle");
            return;
        }
    }

    // Only this track's own route: tracks taking it as their MIDI input are theirs to change.
    getTrack(trackId)->midiOutputDevice = deviceId;

    // The engine recompiles on the notification and sends to the port (#3048).
    notifyTrackPropertyChanged(trackId);
}

void TrackManager::routeMidiOutputToTrack(TrackId sourceTrackId, TrackId destTrackId) {
    setTrackMidiOutput(sourceTrackId, "track:" + juce::String(destTrackId));
}

void TrackManager::setTrackMidiInputChannel(TrackId trackId, int channel) {
    auto* track = getTrack(trackId);
    if (!track || track->midiInputChannel == juce::jlimit(0, 16, channel))
        return;
    track->midiInputChannel = juce::jlimit(0, 16, channel);
    if (audioEngine_)
        MidiBridge::getInstance().setTrackMidiInputChannel(trackId, track->midiInputChannel);
    notifyTrackPropertyChanged(trackId);
}

void TrackManager::setTrackMidiOutputChannel(TrackId trackId, int channel) {
    auto* track = getTrack(trackId);
    if (!track || track->midiOutputChannel == juce::jlimit(0, 16, channel))
        return;
    track->midiOutputChannel = juce::jlimit(0, 16, channel);
    notifyTrackPropertyChanged(trackId);
}

void TrackManager::setTrackAudioInput(TrackId trackId, const juce::String& deviceId) {
    auto* track = getTrack(trackId);
    if (!track) {
        return;
    }

    // Input-less tracks (Aux, Group) take no external input.
    if (!track->takesExternalInput()) {
        DBG("Cannot set audio input on input-less track " << trackId);
        return;
    }

    DBG("TrackManager::setTrackAudioInput - trackId=" << trackId << " deviceId='" << deviceId
                                                      << "'");

    // Internal track routing: validate "track:" sources before touching the model
    if (deviceId.startsWith("track:")) {
        const TrackId sourceId =
            deviceId.fromFirstOccurrenceOf("track:", false, false).getIntValue();
        if (!getTrack(sourceId)) {
            DBG("  -> Rejected: source track " << sourceId << " does not exist");
            return;
        }
        if (wouldCreateInputRoutingCycle(trackId, sourceId)) {
            DBG("  -> Rejected: routing track " << sourceId << " into track " << trackId
                                                << " would create an input routing cycle");
            return;
        }
    }

    // Audio and MIDI input are mutually exclusive — clear MIDI input when enabling audio
    if (!deviceId.isEmpty() && !track->midiInputDevice.isEmpty()) {
        DBG("  -> Clearing MIDI input (mutually exclusive with audio)");
        const auto midiInput = track->midiInputDevice;
        setTrackMidiInput(trackId, "");
        // Re-fetch: setTrackMidiInput triggers notifyTrackPropertyChanged which may
        // cause listeners to modify the tracks_ vector, invalidating our pointer.
        track = getTrack(trackId);
        if (!track)
            return;
        track->midiInputBeforeAudio = midiInput;
    }

    // Update track state
    track->audioInputDevice = deviceId;

    notifyTrackAudioInputChanged(trackId);
    notifyTrackPropertyChanged(trackId);
    syncMultiOutChildOutputsForSource(trackId);

    track = getTrack(trackId);
    if (deviceId.isEmpty() && track != nullptr && track->midiInputBeforeAudio.isNotEmpty()) {
        const auto midiInput = track->midiInputBeforeAudio;
        setTrackMidiInput(trackId, midiInput);
    }
}

void TrackManager::setTrackAudioOutput(TrackId trackId, const juce::String& routing) {
    auto* track = getTrack(trackId);
    if (!track) {
        return;
    }

    DBG("TrackManager::setTrackAudioOutput - trackId=" << trackId << " routing='" << routing
                                                       << "'");

    // Update track state
    track->audioOutputDevice = routing;

    notifyTrackPropertyChanged(trackId);
}

bool TrackManager::applyTrackRoutingStates(const std::vector<TrackRoutingState>& states) {
    struct Change {
        TrackId trackId = INVALID_TRACK_ID;
        bool audioInput = false;
        bool midiInput = false;
        bool midiInputChannel = false;
        bool property = false;
    };

    std::vector<Change> changes;
    changes.reserve(states.size());
    for (const auto& state : states) {
        const auto* track = getTrack(state.trackId);
        if (track == nullptr)
            return false;
        changes.push_back({state.trackId, track->audioInputDevice != state.audioInput,
                           track->midiInputDevice != state.midiInput,
                           track->midiInputChannel != state.midiInputChannel,
                           track->audioInputDevice != state.audioInput ||
                               track->midiInputDevice != state.midiInput ||
                               track->audioOutputDevice != state.audioOutput ||
                               track->midiOutputDevice != state.midiOutput ||
                               track->midiInputChannel != state.midiInputChannel ||
                               track->midiOutputChannel != state.midiOutputChannel});
    }

    // Commit the complete model before notifying anything. Engine and UI
    // listeners may read other tracks synchronously from their callbacks.
    for (const auto& state : states) {
        auto* track = getTrack(state.trackId);
        // A state is whole: one that sets the MIDI input or clears the audio input drops what was
        // put aside, and one that turns the audio input on puts the MIDI input aside.
        if (state.midiInput.isNotEmpty() || state.audioInput.isEmpty())
            track->midiInputBeforeAudio = {};
        else if (track->audioInputDevice.isEmpty() && track->midiInputDevice.isNotEmpty())
            track->midiInputBeforeAudio = track->midiInputDevice;
        track->audioInputDevice = state.audioInput;
        track->midiInputDevice = state.midiInput;
        track->audioOutputDevice = state.audioOutput;
        track->midiOutputDevice = state.midiOutput;
        track->midiInputChannel = juce::jlimit(0, 16, state.midiInputChannel);
        track->midiOutputChannel = juce::jlimit(0, 16, state.midiOutputChannel);
    }

    for (const auto& change : changes) {
        if (!change.property)
            continue;

        auto* track = getTrack(change.trackId);
        if (track == nullptr)
            continue;

        if (change.midiInput) {
            {
                std::scoped_lock lock(midiTriggerMutex_);
                midiHeldNotes_.erase(change.trackId);
                pendingMidiNoteOns_.erase(change.trackId);
                pendingMidiNotes_.erase(change.trackId);
                pendingMidiNoteOffs_.erase(change.trackId);
            }
            auto& midiBridge = MidiBridge::getInstance();
            if (track->midiInputDevice.isEmpty() || track->midiInputDevice.startsWith("track:")) {
                midiBridge.clearTrackMidiInput(change.trackId);
                midiBridge.stopMonitoring(change.trackId);
            } else {
                midiBridge.setTrackMidiInput(change.trackId, track->midiInputDevice);
                midiBridge.startMonitoring(change.trackId);
            }
            notifyTrackMidiInputChanged(change.trackId);
        }
        if (change.audioInput)
            notifyTrackAudioInputChanged(change.trackId);
        if (change.midiInputChannel && audioEngine_)
            MidiBridge::getInstance().setTrackMidiInputChannel(change.trackId,
                                                               track->midiInputChannel);
        notifyTrackPropertyChanged(change.trackId);
    }
    return true;
}

// ============================================================================
// Send Management
// ============================================================================

void TrackManager::addSend(TrackId sourceTrackId, TrackId destTrackId) {
    auto* source = getTrack(sourceTrackId);
    auto* dest = getTrack(destTrackId);
    if (!source || !dest || dest->type == TrackType::Master) {
        DBG("addSend failed: invalid source or destination");
        return;
    }

    if (static_cast<int>(source->sends.size()) >= MAX_SENDS_PER_TRACK) {
        DBG("addSend failed: maximum number of sends (" << MAX_SENDS_PER_TRACK << ") reached");
        return;
    }

    // Auto-assign auxBusIndex for non-Aux tracks that don't have one yet
    if (dest->auxBusIndex < 0) {
        dest->auxBusIndex = nextAuxBusIndex_++;
    }

    // Check if send already exists
    for (const auto& send : source->sends) {
        if (send.busIndex == dest->auxBusIndex) {
            return;  // Already exists
        }
    }

    SendInfo send;
    send.busIndex = dest->auxBusIndex;
    send.level = 1.0f;
    send.preFader = false;
    send.destTrackId = destTrackId;
    source->sends.push_back(send);

    notifyTrackDevicesChanged(sourceTrackId);
    notifyTrackDevicesChanged(destTrackId);
    DBG("Added send from track " << sourceTrackId << " to track " << destTrackId << " (bus "
                                 << dest->auxBusIndex << ")");
}

void TrackManager::removeSend(TrackId sourceTrackId, int busIndex) {
    auto* source = getTrack(sourceTrackId);
    if (!source) {
        return;
    }

    std::erase_if(source->sends, [busIndex](const SendInfo& s) { return s.busIndex == busIndex; });

    notifyTrackDevicesChanged(sourceTrackId);
}

void TrackManager::setSendLevel(TrackId sourceTrackId, int busIndex, float level,
                                bool /*fromAutomation*/) {
    auto* source = getTrack(sourceTrackId);
    if (!source) {
        return;
    }

    for (auto& send : source->sends) {
        if (send.busIndex == busIndex) {
            send.level = level;
            notifyTrackPropertyChanged(sourceTrackId);
            return;
        }
    }
}

bool TrackManager::applyTrackSends(TrackId sourceTrackId, std::vector<SendInfo>& sends) {
    auto* source = getTrack(sourceTrackId);
    if (source == nullptr || static_cast<int>(sends.size()) > MAX_SENDS_PER_TRACK)
        return false;

    std::set<TrackId> destinations;
    for (const auto& send : sends) {
        const auto* destination = getTrack(send.destTrackId);
        if (destination == nullptr || destination->type == TrackType::Master ||
            !destinations.insert(send.destTrackId).second)
            return false;
    }

    for (auto& send : sends) {
        auto* destination = getTrack(send.destTrackId);
        if (destination->auxBusIndex < 0)
            destination->auxBusIndex = nextAuxBusIndex_++;
        send.busIndex = destination->auxBusIndex;
    }

    std::set<TrackId> affectedDestinations;
    for (const auto& send : source->sends)
        affectedDestinations.insert(send.destTrackId);
    affectedDestinations.insert(destinations.begin(), destinations.end());

    source->sends = sends;
    notifyTrackDevicesChanged(sourceTrackId);
    notifyTrackPropertyChanged(sourceTrackId);
    for (const auto destination : affectedDestinations)
        if (getTrack(destination) != nullptr)
            notifyTrackDevicesChanged(destination);
    return true;
}

// ============================================================================
// Signal Chain Management (Unified)
// ============================================================================

const std::vector<ChainElement>& TrackManager::getChainElements(TrackId trackId) const {
    static const std::vector<ChainElement> empty;
    if (const auto* track = getTrack(trackId)) {
        return track->chain.fxChainElements;
    }
    return empty;
}

std::string TrackManager::getMixRole(TrackId trackId) const {
    if (const auto* track = getTrack(trackId); track != nullptr && track->role != TrackRole::None)
        return std::string(trackRoleId(track->role));
    return getPrimaryInstrument(trackId) ? "MIDI" : "audio";
}

std::vector<std::string> TrackManager::getChainSummary(TrackId trackId) const {
    std::vector<std::string> out;
    const auto* track = getTrack(trackId);
    if (track == nullptr)
        return out;

    auto add = [&out](const DeviceInfo& d) {
        // Only effect inserts -- the mixing chain. Skip instruments, MIDI
        // processors and analysis (transparent) devices.
        if (d.deviceType != DeviceType::Effect)
            return;
        juce::String s = d.name;
        if (d.bypassed)
            s += " (bypassed)";
        out.push_back(s.toStdString());
    };

    std::function<void(const std::vector<ChainElement>&)> walk =
        [&](const std::vector<ChainElement>& elements) {
            for (const auto& e : elements) {
                if (magda::isDevice(e))
                    add(magda::getDevice(e));
                else
                    for (const auto& chain : magda::getRack(e).chains)
                        walk(chain.elements);
            }
        };
    walk(track->chain.fxChainElements);
    for (const auto& pf : track->chain.postFxChainElements)
        add(pf.device);

    return out;
}

TrackManager::ExternalInstrumentRouting TrackManager::getExternalInstrumentRouting(
    TrackId trackId) const {
    ExternalInstrumentRouting routing;
    const auto* track = getTrack(trackId);
    if (track == nullptr)
        return routing;

    // Inserts can't live inside racks (canCreateDetached=false), so only the
    // top-level chain elements need checking.
    for (const auto& e : track->chain.fxChainElements) {
        if (!magda::isDevice(e))
            continue;
        const auto& d = magda::getDevice(e);
        if (!(d.isInstrument && daw::audio::internalPluginHasTag(d.pluginId, "external-insert")))
            continue;

        routing.present = true;

        // Read from the model rather than from the live plugin (#2245). The two
        // hold the same facts and the model holds them earlier: a project that
        // has loaded but whose plugins have not been built yet would have shown
        // an empty pair here, and a path that would not resolve showed one too.
        routing.midiOut = d.insert.sendDevice;
        routing.audioReturn = d.insert.returnDevice;
        break;
    }
    return routing;
}

void TrackManager::moveNode(TrackId trackId, int fromIndex, int toIndex) {
    DBG("TrackManager::moveNode trackId=" << trackId << " from=" << fromIndex << " to=" << toIndex);
    if (auto* track = getTrack(trackId)) {
        auto& elements = track->chain.fxChainElements;
        int size = static_cast<int>(elements.size());
        DBG("  elements.size()=" << size);

        if (fromIndex >= 0 && fromIndex < size && toIndex >= 0 && toIndex < size &&
            fromIndex != toIndex) {
            DBG("  performing move!");
            ChainElement element = std::move(elements[fromIndex]);
            elements.erase(elements.begin() + fromIndex);
            elements.insert(elements.begin() + toIndex, std::move(element));
            notifyTrackDevicesChanged(trackId);
        } else {
            DBG("  NOT moving: invalid indices or same position");
        }
    }
}

// ============================================================================
// Device Management on Track
// ============================================================================

void TrackManager::stampDefaultKitIfMissing(DeviceInfo& dev) {
    if (!dev.isInstrument || !dev.kitRows.empty())
        return;
    const auto identifier = PluginPreferences::identifierForDevice(dev);
    if (identifier.isEmpty())
        return;
    dev.kitRows = PluginPreferences::getInstance().defaultKitRows(identifier);
}

void TrackManager::seedGainEnvelopeModIfMissing(DeviceInfo& dev, const ChainNodePath& devicePath) {
    const auto* spec = daw::audio::findInternalPluginSpec(dev.pluginId);
    if (spec == nullptr || !daw::audio::internalPluginHasTag(*spec, "sidechain") ||
        spec->defaultModulationParamIndex < 0)
        return;
    if (!dev.mods.empty())
        return;

    ModInfo mod(0);
    mod.name = "Gain Curve";
    mod.waveform = LFOWaveform::Custom;
    mod.curvePreset = CurvePreset::Custom;
    // The drawn curve is the gain: silence at the trigger, easing back to 0 dB at the top.
    CurvePointData start;
    start.phase = 0.0f;
    start.value = 0.0f;
    start.tension = 1.0f;
    CurvePointData end;
    end.phase = 1.0f;
    end.value = 1.0f;
    mod.curvePoints = {start, end};
    // Inverted, so an inactive modifier, which outputs 0, means unity gain.
    mod.invertOutput = true;
    mod.triggerMode = LFOTriggerMode::MIDI;
    mod.tempoSync = true;
    mod.syncDivision = SyncDivision::Quarter;
    mod.oneShot = true;
    mod.playsThrough = true;
    mod.sampleAccurate = true;
    // At full amount the gain is the curve. The faceplate's Depth edits this.
    mod.addLink(ControlTarget::pluginParam(devicePath, spec->defaultModulationParamIndex), -1.0f);
    dev.mods.push_back(mod);
}

DeviceId TrackManager::addDeviceToTrack(TrackId trackId, const DeviceInfo& device) {
    if (isRackDevice(device)) {
        addRackDevice(ChainNodePath::trackLevel(trackId), device, std::numeric_limits<int>::max());
        return INVALID_DEVICE_ID;
    }
    if (auto* track = getTrack(trackId)) {
        if (!track->carriesSignal())
            return INVALID_DEVICE_ID;
        const auto refusal = checkNewDevice(ChainNodePath::trackLevel(trackId), device);
        if (refusal != PlacementRefusal::Allowed) {
            DBG("Cannot add '" << device.name << "' to track " << trackId << ": "
                               << describe(refusal));
            return INVALID_DEVICE_ID;
        }
        const auto savedIds = ids_;
        DeviceInfo newDevice = prepareNewDevice(trackId, device);
        adoptDefaultPresetIfFresh(device, newDevice,
                                  ChainNodePath::topLevelDevice(trackId, newDevice.id));
        if (ranOutOfIds(savedIds))
            return INVALID_DEVICE_ID;
        seedGainEnvelopeModIfMissing(newDevice,
                                     ChainNodePath::topLevelDevice(trackId, newDevice.id));
        track->chain.fxChainElements.push_back(makeDeviceElement(newDevice));
        notifyTrackDevicesChanged(trackId);
        notifyDeviceAdded(ChainNodePath::topLevelDevice(trackId, newDevice.id), newDevice);
        DBG("Added device: " << newDevice.name << " (id=" << newDevice.id << ") to track "
                             << trackId);
        return newDevice.id;
    }
    return INVALID_DEVICE_ID;
}

DeviceId TrackManager::addDeviceToTrack(TrackId trackId, const DeviceInfo& device,
                                        int insertIndex) {
    if (isRackDevice(device)) {
        addRackDevice(ChainNodePath::trackLevel(trackId), device, insertIndex);
        return INVALID_DEVICE_ID;
    }
    if (auto* track = getTrack(trackId)) {
        if (!track->carriesSignal())
            return INVALID_DEVICE_ID;
        const auto refusal = checkNewDevice(ChainNodePath::trackLevel(trackId), device);
        if (refusal != PlacementRefusal::Allowed) {
            DBG("Cannot add '" << device.name << "' to track " << trackId << ": "
                               << describe(refusal));
            return INVALID_DEVICE_ID;
        }
        const auto savedIds = ids_;
        DeviceInfo newDevice = prepareNewDevice(trackId, device);
        adoptDefaultPresetIfFresh(device, newDevice,
                                  ChainNodePath::topLevelDevice(trackId, newDevice.id));
        if (ranOutOfIds(savedIds))
            return INVALID_DEVICE_ID;
        seedGainEnvelopeModIfMissing(newDevice,
                                     ChainNodePath::topLevelDevice(trackId, newDevice.id));

        // Clamp insert index to valid range
        int maxIndex = static_cast<int>(track->chain.fxChainElements.size());
        insertIndex = std::clamp(insertIndex, 0, maxIndex);

        // Insert at specified position
        track->chain.fxChainElements.insert(track->chain.fxChainElements.begin() + insertIndex,
                                            makeDeviceElement(newDevice));
        notifyTrackDevicesChanged(trackId);
        notifyDeviceAdded(ChainNodePath::topLevelDevice(trackId, newDevice.id), newDevice);
        DBG("Added device: " << newDevice.name << " (id=" << newDevice.id << ") to track "
                             << trackId << " at index " << insertIndex);
        return newDevice.id;
    }
    return INVALID_DEVICE_ID;
}

// ============================================================================
// Post-fader FX (flat device list)
// ============================================================================

const std::vector<PostFxChainElement>& TrackManager::getPostFxChainElements(TrackId trackId) const {
    static const std::vector<PostFxChainElement> empty;
    if (const auto* track = getTrack(trackId)) {
        return track->chain.postFxChainElements;
    }
    return empty;
}

DeviceId TrackManager::addDeviceToPostFx(TrackId trackId, const DeviceInfo& device) {
    const auto* track = getTrack(trackId);
    int appendIndex = track ? static_cast<int>(track->chain.postFxChainElements.size()) : 0;
    return addDeviceToPostFx(trackId, device, appendIndex);
}

DeviceId TrackManager::addDeviceToPostFx(TrackId trackId, const DeviceInfo& device,
                                         int insertIndex) {
    auto* track = getTrack(trackId);
    if (!track || !track->carriesSignal() || isRackDevice(device))
        return INVALID_DEVICE_ID;

    // Post-fader FX is effects/analysis only — nothing generates sound after
    // the fader. Instruments are rejected here; racks/nesting are already
    // unrepresentable because PostFxChainElement holds a bare DeviceInfo.
    if (device.isInstrument) {
        DBG("Cannot add instrument plugin to post-fx chain");
        return INVALID_DEVICE_ID;
    }

    // The Gain Envelope cannot work post-fader: device mods only sync for
    // main-chain devices, so its bundled curve would never run (and
    // this path does not seed it). Reject instead of creating a dead insert.
    if (daw::audio::internalPluginHasTag(device.pluginId, "sidechain")) {
        DBG("Cannot add Gain Envelope to post-fx chain");
        return INVALID_DEVICE_ID;
    }

    // Analysis devices (oscilloscope / spectrum) are unique per kind in post-fx:
    // the header toggles rely on a 1:1 mapping. Regular FX may repeat freely.
    if (daw::audio::isInternalAnalysisPlugin(device.pluginId) &&
        findPostFxDevice(trackId, device.pluginId) != INVALID_DEVICE_ID) {
        DBG("Post-fx already has analysis device " << device.pluginId << "; skipping duplicate");
        return INVALID_DEVICE_ID;
    }

    if (const auto refusal = checkMasterOutputDevice(
            ChainNodePath::postFxDevice(trackId, INVALID_DEVICE_ID), device.pluginId);
        refusal != PlacementRefusal::Allowed) {
        DBG("Cannot add '" << device.name << "' to post-fx chain: " << describe(refusal));
        return INVALID_DEVICE_ID;
    }

    DeviceInfo newDevice = device;
    newDevice.id = ids_.postFxDevices.take();
    if (newDevice.id == INVALID_DEVICE_ID)
        return INVALID_DEVICE_ID;
    applyCachedCapabilitiesToDevice(newDevice);
    daw::audio::applyDeviceDeclaration(newDevice);
    adoptDefaultPresetIfFresh(device, newDevice,
                              ChainNodePath::postFxDevice(trackId, newDevice.id));
    if (daw::audio::isInternalAnalysisPlugin(newDevice.pluginId))
        newDevice.deviceType = DeviceType::Analysis;

    // This section stamps its own ids from its own counter and so does not go
    // through prepareNewDevice, which is where the main chain's insertions are
    // corrected. The declaration a browser drop carries is wrong here for the
    // same reason it is wrong there (#2427).
    legacy_devices::normalizeChordEngineRole(newDevice);

    auto& elements = track->chain.postFxChainElements;
    insertIndex = std::clamp(insertIndex, 0, static_cast<int>(elements.size()));
    elements.insert(elements.begin() + insertIndex, PostFxChainElement{newDevice});
    enforcePostFxAnalysisDeviceOrder(elements);
    notifyTrackDevicesChanged(trackId);
    notifyDeviceAdded(ChainNodePath::postFxDevice(trackId, newDevice.id), newDevice);
    DBG("Added post-fx device: " << newDevice.name << " (id=" << newDevice.id << ") to track "
                                 << trackId << " at index " << insertIndex);
    return newDevice.id;
}

void TrackManager::movePostFxDevice(TrackId trackId, int fromIndex, int toIndex) {
    auto* track = getTrack(trackId);
    if (!track)
        return;
    auto& elements = track->chain.postFxChainElements;
    int size = static_cast<int>(elements.size());
    if (fromIndex >= 0 && fromIndex < size && toIndex >= 0 && toIndex < size &&
        fromIndex != toIndex) {
        PostFxChainElement element = std::move(elements[fromIndex]);
        elements.erase(elements.begin() + fromIndex);
        elements.insert(elements.begin() + toIndex, std::move(element));
        enforcePostFxAnalysisDeviceOrder(elements);
        notifyTrackDevicesChanged(trackId);
    }
}

DeviceId TrackManager::findPostFxDevice(TrackId trackId, const juce::String& pluginId) const {
    if (const auto* track = getTrack(trackId)) {
        for (const auto& e : track->chain.postFxChainElements) {
            if (e.device.pluginId == pluginId)
                return e.device.id;
        }
    }
    return INVALID_DEVICE_ID;
}

const std::vector<PostFxChainElement>& TrackManager::getMixerAnalysisElements(
    TrackId trackId) const {
    static const std::vector<PostFxChainElement> empty;
    if (const auto* track = getTrack(trackId))
        return track->chain.mixerAnalysisElements;
    return empty;
}

DeviceId TrackManager::addDeviceToMixerAnalysis(TrackId trackId, const DeviceInfo& device) {
    auto* track = getTrack(trackId);
    if (!track || !track->carriesSignal())
        return INVALID_DEVICE_ID;
    if (device.isInstrument) {
        DBG("Cannot add instrument to mixer-analysis section");
        return INVALID_DEVICE_ID;
    }
    if (daw::audio::isMasterOutputDevice(device.pluginId))
        return INVALID_DEVICE_ID;
    // Mixer-analysis is rail-managed and unique per pluginId on each track.
    if (findMixerAnalysisDevice(trackId, device.pluginId) != INVALID_DEVICE_ID) {
        DBG("Mixer-analysis already has " << device.pluginId << "; skipping duplicate");
        return INVALID_DEVICE_ID;
    }

    DeviceInfo newDevice = device;
    newDevice.id = ids_.mixerAnalysisDevices.take();
    if (newDevice.id == INVALID_DEVICE_ID)
        return INVALID_DEVICE_ID;
    applyCachedCapabilitiesToDevice(newDevice);
    daw::audio::applyDeviceDeclaration(newDevice);
    adoptDefaultPresetIfFresh(device, newDevice,
                              ChainNodePath::mixerAnalysisDevice(trackId, newDevice.id));
    if (daw::audio::isInternalAnalysisPlugin(newDevice.pluginId))
        newDevice.deviceType = DeviceType::Analysis;
    track->chain.mixerAnalysisElements.push_back(PostFxChainElement{newDevice});
    notifyTrackDevicesChanged(trackId);
    notifyDeviceAdded(ChainNodePath::mixerAnalysisDevice(trackId, newDevice.id), newDevice);
    DBG("Added mixer-analysis device: " << newDevice.name << " (id=" << newDevice.id
                                        << ") to track " << trackId);
    return newDevice.id;
}

DeviceId TrackManager::findMixerAnalysisDevice(TrackId trackId,
                                               const juce::String& pluginId) const {
    if (const auto* track = getTrack(trackId)) {
        for (const auto& e : track->chain.mixerAnalysisElements) {
            if (e.device.pluginId == pluginId)
                return e.device.id;
        }
    }
    return INVALID_DEVICE_ID;
}

void TrackManager::removeDeviceFromTrack(TrackId trackId, DeviceId deviceId) {
    if (auto* track = getTrack(trackId)) {
        auto& elements = track->chain.fxChainElements;
        const auto matchesDeviceId = [deviceId](const ChainElement& e) {
            return magda::isDevice(e) && magda::getDevice(e).id == deviceId;
        };
        auto it = std::ranges::find_if(elements, matchesDeviceId);
        if (it != elements.end()) {
            DBG("Removed device: " << magda::getDevice(*it).name << " (id=" << deviceId
                                   << ") from track " << trackId);
            clearSelectionsUnderDevice(magda::getDevice(*it),
                                       ChainNodePath::topLevelDevice(trackId, deviceId));
            elements.erase(it);
            notifyTrackDevicesChanged(trackId);
            return;
        }
        // Post-fader FX list (flat device list).
        auto& postElements = track->chain.postFxChainElements;
        const auto matchesPostDeviceId = [deviceId](const PostFxChainElement& e) {
            return e.device.id == deviceId;
        };
        auto pit = std::ranges::find_if(postElements, matchesPostDeviceId);
        if (pit != postElements.end()) {
            DBG("Removed post-fx device: " << pit->device.name << " (id=" << deviceId
                                           << ") from track " << trackId);
            SelectionManager::getInstance().clearSelectionForDeletedChainNode(
                ChainNodePath::postFxDevice(trackId, deviceId));
            postElements.erase(pit);
            notifyTrackDevicesChanged(trackId);
            return;
        }
        // Mixer-analysis section (rail-managed mini Oscilloscope / Spectrum).
        auto& miniElements = track->chain.mixerAnalysisElements;
        const auto matchesMiniDeviceId = [deviceId](const PostFxChainElement& e) {
            return e.device.id == deviceId;
        };
        auto mit = std::ranges::find_if(miniElements, matchesMiniDeviceId);
        if (mit != miniElements.end()) {
            DBG("Removed mixer-analysis device: " << mit->device.name << " (id=" << deviceId
                                                  << ") from track " << trackId);
            SelectionManager::getInstance().clearSelectionForDeletedChainNode(
                ChainNodePath::mixerAnalysisDevice(trackId, deviceId));
            miniElements.erase(mit);
            notifyTrackDevicesChanged(trackId);
        }
    }
}

void TrackManager::setDeviceBypassed(TrackId trackId, DeviceId deviceId, bool bypassed) {
    if (auto* device = getDevice(trackId, deviceId)) {
        device->bypassed = bypassed;
        if (bypassed)
            device->deltaSolo = false;
        notifyTrackDevicesChanged(trackId);
    }
}

void TrackManager::setDeviceBypassedByPath(const ChainNodePath& devicePath, bool bypassed) {
    if (auto* device = getDeviceInChainByPath(devicePath)) {
        device->bypassed = bypassed;
        if (bypassed)
            device->deltaSolo = false;
        notifyTrackDevicesChanged(devicePath.trackId);
    }
}

bool TrackManager::isChainEnabled(TrackId trackId) const {
    const auto* track = getTrack(trackId);
    return track == nullptr || track->chain.enabled;
}

bool TrackManager::isDeviceEffectivelyEnabled(const ChainNodePath& devicePath,
                                              const DeviceInfo& device) const {
    if (device.bypassed)
        return false;
    // Post-FX and mixer-analysis devices sit outside the insert chain, so the
    // chain power does not gate them.
    if (devicePath.isPostFx() || devicePath.isMixerAnalysis())
        return true;
    return isChainEnabled(devicePath.trackId);
}

void TrackManager::setChainEnabled(TrackId trackId, bool enabled) {
    auto* track = getTrack(trackId);
    if (!track || track->chain.enabled == enabled)
        return;
    track->chain.enabled = enabled;

    // Re-apply effective enablement on every insert-chain device through the
    // regular device sync path (AudioBridge::devicePropertyChanged applies the
    // chain gate on top of each device's own bypassed flag). The flags
    // themselves are untouched, so per-device bypass survives an off/on cycle.
    chain_walk::forEachDevice(track->chain.fxChainElements, ChainNodePath::trackLevel(trackId),
                              chain_walk::Pads::Skip,
                              [this](const DeviceInfo&, const ChainNodePath& devicePath) {
                                  notifyDevicePropertyChanged(devicePath);
                              });
    notifyTrackDevicesChanged(trackId);
}

void TrackManager::setPostFxPostFader(TrackId trackId, bool postFader) {
    auto* track = getTrack(trackId);
    if (!track || track->chain.postFxPostFader == postFader)
        return;
    track->chain.postFxPostFader = postFader;

    // A devices-changed notification rather than a property one: this moves
    // plugins across the fader, which is a change to the shape of the chain and
    // is what PluginManager's reorder pass keys off.
    notifyTrackDevicesChanged(trackId);
}

bool TrackManager::isPostFxPostFader(TrackId trackId) const {
    const auto* track = getTrack(trackId);
    return track == nullptr ? true : track->chain.postFxPostFader;
}

DeviceInfo* TrackManager::getDevice(TrackId trackId, DeviceId deviceId) {
    if (auto* track = getTrack(trackId)) {
        for (auto& element : track->chain.fxChainElements) {
            if (magda::isDevice(element) && magda::getDevice(element).id == deviceId) {
                return &magda::getDevice(element);
            }
        }
        // Post-fader FX list (flat device list).
        for (auto& e : track->chain.postFxChainElements) {
            if (e.device.id == deviceId)
                return &e.device;
        }
        // Mixer-analysis section.
        for (auto& e : track->chain.mixerAnalysisElements) {
            if (e.device.id == deviceId)
                return &e.device;
        }
    }
    return nullptr;
}

// ============================================================================
// Rack Management on Track
// ============================================================================

RackId TrackManager::addRackToTrack(TrackId trackId, const juce::String& name) {
    if (auto* track = getTrack(trackId)) {
        if (!track->carriesSignal())
            return INVALID_RACK_ID;
        const auto savedIds = ids_;
        RackInfo rack;
        rack.id = ids_.racks.take();
        rack.name = name.isEmpty() ? ("Rack " + juce::String(rack.id)) : name;

        // Add a default chain to the new rack
        ChainInfo defaultChain;
        defaultChain.id = ids_.chains.take();
        rack.chains.push_back(std::move(defaultChain));
        if (ranOutOfIds(savedIds))
            return INVALID_RACK_ID;

        RackId newRackId = rack.id;
        track->chain.fxChainElements.push_back(makeRackElement(std::move(rack)));
        notifyTrackDevicesChanged(trackId);
        DBG("Added rack: " << name << " (id=" << newRackId << ") to track " << trackId);
        return newRackId;
    }
    return INVALID_RACK_ID;
}

namespace {

// A band inserted at @p index takes half of the band it lands in, so the crossover between them
// goes in at that band's centre.
bool insertBandCrossover(RackInfo& rack, int index) {
    if (!rack.multiband)
        return true;
    const auto at = static_cast<std::size_t>(std::max(index - 1, 0));
    if (!canSplitBand(rack.crossovers, at))
        return false;
    rack.crossovers.insert(rack.crossovers.begin() + static_cast<std::ptrdiff_t>(at),
                           {bandSplitFrequency(rack.crossovers, at)});
    return true;
}

// A removed band merges into its lower neighbour, the lowest into the one above.
void removeBandCrossover(RackInfo& rack, std::ptrdiff_t index) {
    if (!rack.multiband || rack.crossovers.empty())
        return;
    rack.crossovers.erase(rack.crossovers.begin() + std::max<std::ptrdiff_t>(index - 1, 0));
}

}  // namespace

RackId TrackManager::addMultibandRackToTrack(TrackId trackId, const juce::String& name) {
    auto* track = getTrack(trackId);
    if (track == nullptr)
        return INVALID_RACK_ID;
    const auto savedIds = ids_;
    RackInfo rack;
    rack.id = ids_.racks.take();
    rack.name = name;
    rack.multiband = true;
    rack.crossovers = defaultCrossovers();
    for (std::size_t band = 0; band <= rack.crossovers.size(); ++band) {
        ChainInfo chain;
        chain.id = ids_.chains.take();
        rack.chains.push_back(std::move(chain));
    }
    if (ranOutOfIds(savedIds))
        return INVALID_RACK_ID;
    const auto rackId = rack.id;
    track->chain.fxChainElements.push_back(makeRackElement(std::move(rack)));
    notifyTrackDevicesChanged(trackId);
    return rackId;
}

void TrackManager::setRackCrossover(const ChainNodePath& rackPath, int index, Crossover crossover) {
    auto* rack = getRackByPath(rackPath);
    if (rack == nullptr || index < 0 || index >= static_cast<int>(rack->crossovers.size()))
        return;
    const auto at = static_cast<std::size_t>(index);
    crossover.frequencyHz = clampCrossoverFrequency(rack->crossovers, at, crossover.frequencyHz);
    if (rack->crossovers[at] == crossover)
        return;
    rack->crossovers[at] = crossover;
    notifyTrackPropertyChanged(rackPath.trackId);
}

void TrackManager::setRackCrossovers(const ChainNodePath& rackPath,
                                     std::vector<Crossover> crossovers) {
    auto* rack = getRackByPath(rackPath);
    if (rack == nullptr || !rack->multiband || crossovers == rack->crossovers)
        return;
    rack->crossovers = std::move(crossovers);
    normaliseMultiband(*rack);
    notifyTrackPropertyChanged(rackPath.trackId);
}

ChainId TrackManager::splitRackBand(const ChainNodePath& rackPath, int band) {
    const auto* rack = getRackByPath(rackPath);
    if (rack == nullptr || !rack->multiband || band < 0 ||
        band >= static_cast<int>(rack->chains.size()))
        return INVALID_CHAIN_ID;
    ChainInfo chain;
    chain.id = ids_.chains.take();
    if (chain.id == INVALID_CHAIN_ID)
        return INVALID_CHAIN_ID;
    const auto chainId = chain.id;
    return insertChainIntoRackByPath(rackPath, std::move(chain), band + 1) ? chainId
                                                                           : INVALID_CHAIN_ID;
}

void TrackManager::clearSelectionsUnderDevice(const DeviceInfo& device,
                                              const ChainNodePath& devicePath) {
    SelectionManager::getInstance().clearSelectionForDeletedChainNode(devicePath);

    // A device is not always a leaf: a pad-per-chain device owns chains of its
    // own (#2207), and they are addressed off the track by the device's id
    // rather than through whatever the device itself stands in, so neither the
    // grid's path nor its DeviceId matches anything under it. A selected pad
    // chain, or a device on one, would survive the erase pointing at freed
    // model (#2232).
    const auto* pads = device.pads.get();
    if (pads == nullptr)
        return;

    for (const auto& pad : pads->chains) {
        const auto padPath = ChainNodePath::padChain(devicePath.trackId, device.id, pad.id);
        clearSelectionsUnderPad(pad, padPath);
    }
}

void TrackManager::clearSelectionsUnderPad(const ChainInfo& pad, const ChainNodePath& padPath) {
    clearSelectionsUnderChain(pad.elements, padPath);
    SelectionManager::getInstance().clearSelectionForDeletedChainNode(padPath);
}

void TrackManager::clearSelectionsUnderChain(const std::vector<ChainElement>& elements,
                                             const ChainNodePath& chainPath) {
    for (const auto& element : elements) {
        if (magda::isDevice(element)) {
            const auto& device = magda::getDevice(element);
            clearSelectionsUnderDevice(device, chainPath.withDevice(device.id));
            continue;
        }

        if (magda::isRack(element)) {
            const auto& rack = magda::getRack(element);
            clearSelectionsUnderRack(rack, chainPath.withRack(rack.id));
        }
    }
}

void TrackManager::clearSelectionsUnderRack(const RackInfo& rack, const ChainNodePath& rackPath) {
    auto& selection = SelectionManager::getInstance();
    for (const auto& chain : rack.chains) {
        const auto chainPath = rackPath.withChain(chain.id);
        clearSelectionsUnderChain(chain.elements, chainPath);
        selection.clearSelectionForDeletedChainNode(chainPath);
    }
    selection.clearSelectionForDeletedChainNode(rackPath);
}

void TrackManager::removeRackFromTrack(TrackId trackId, RackId rackId) {
    if (auto* track = getTrack(trackId)) {
        auto& elements = track->chain.fxChainElements;
        const auto matchesRackId = [rackId](const ChainElement& e) {
            return magda::isRack(e) && magda::getRack(e).id == rackId;
        };
        auto it = std::ranges::find_if(elements, matchesRackId);
        if (it != elements.end()) {
            DBG("Removed rack: " << magda::getRack(*it).name << " (id=" << rackId << ") from track "
                                 << trackId);
            clearSelectionsUnderRack(magda::getRack(*it), ChainNodePath::rack(trackId, rackId));
            elements.erase(it);
            notifyTrackDevicesChanged(trackId);
        }
    }
}

RackInfo* TrackManager::getRack(TrackId trackId, RackId rackId) {
    if (auto* track = getTrack(trackId)) {
        for (auto& element : track->chain.fxChainElements) {
            if (magda::isRack(element) && magda::getRack(element).id == rackId) {
                return &magda::getRack(element);
            }
        }
    }
    return nullptr;
}

const RackInfo* TrackManager::getRack(TrackId trackId, RackId rackId) const {
    if (const auto* track = getTrack(trackId)) {
        for (const auto& element : track->chain.fxChainElements) {
            if (magda::isRack(element) && magda::getRack(element).id == rackId) {
                return &magda::getRack(element);
            }
        }
    }
    return nullptr;
}

void TrackManager::setRackBypassed(TrackId trackId, RackId rackId, bool bypassed) {
    if (auto* rack = getRack(trackId, rackId)) {
        rack->bypassed = bypassed;
        if (bypassed)
            rack->deltaSolo = false;
        notifyTrackDevicesChanged(trackId);
    }
}

void TrackManager::setRackBypassedByPath(const ChainNodePath& rackPath, bool bypassed) {
    if (auto* rack = getRackByPath(rackPath)) {
        rack->bypassed = bypassed;
        if (bypassed)
            rack->deltaSolo = false;
        notifyTrackDevicesChanged(rackPath.trackId);
    }
}

void TrackManager::setRackDeltaSoloByPath(const ChainNodePath& rackPath, bool deltaSolo) {
    if (auto* rack = getRackByPath(rackPath)) {
        rack->deltaSolo = deltaSolo;
        if (deltaSolo)
            rack->bypassed = false;
        notifyTrackDevicesChanged(rackPath.trackId);
    }
}

void TrackManager::setRackExpanded(TrackId trackId, RackId rackId, bool expanded) {
    if (auto* rack = getRack(trackId, rackId)) {
        rack->expanded = expanded;
        notifyTrackDevicesChanged(trackId);
    }
}

// ============================================================================
// Chain Management
// ============================================================================

namespace {

/// The rack @p rackId names among @p elements.
///
/// Allocated racks only. A Drum Grid's pads are a rack too, but their address
/// is the grid's own DeviceId, and rack ids and device ids come out of counters
/// that both start at 1, so a Rack step cannot tell the two apart. Nothing
/// resolves a pad through one: `TrackManager::getPads()` reaches them through
/// the device that owns them, which is unambiguous (#2207).
RackInfo* findRackAmong(std::vector<ChainElement>& elements, RackId rackId) {
    const auto isThisRack = [rackId](const ChainElement& element) {
        return magda::isRack(element) && magda::getRack(element).id == rackId;
    };
    const auto found = std::ranges::find_if(elements, isThisRack);
    return found == elements.end() ? nullptr : &magda::getRack(*found);
}

const RackInfo* findRackAmong(const std::vector<ChainElement>& elements, RackId rackId) {
    return findRackAmong(const_cast<std::vector<ChainElement>&>(elements), rackId);
}

}  // namespace

RackInfo* TrackManager::getRackInPadByPath(const ChainNodePath& rackPath) {
    if (!rackPath.isPadOwned() || rackPath.steps.empty())
        return nullptr;

    // `PadRack(grid)` on its own names the grid's own pad rack, which hangs off
    // the device rather than sitting in a chain.
    if (rackPath.steps.size() == 1) {
        const auto gridPath = findDevicePath(rackPath.getPadOwnerDeviceId());
        return gridPath.isValid() && gridPath.trackId == rackPath.trackId ? getPads(gridPath)
                                                                          : nullptr;
    }

    // A path ending on a chain or a device names the rack that encloses it,
    // which is the #2057 leniency the rack walk already has. The node itself has
    // to resolve first, so a route that does not exist answers nothing rather
    // than answering with whatever it passed through.
    const auto& last = rackPath.steps.back();
    if (isChainStep(last.type))
        return getChainInPadByPath(rackPath) != nullptr ? getRackInPadByPath(rackPath.parent())
                                                        : nullptr;
    if (last.type == ChainStepType::Device)
        return getDeviceInPadByPath(rackPath) != nullptr ? getRackInPadByPath(rackPath.parent())
                                                         : nullptr;

    if (last.type != ChainStepType::Rack)
        return nullptr;

    // Anything else ends on an allocated rack, sitting in a chain the pad route
    // reaches: a pad's chain holds racks like any other chain does.
    auto* chain = getChainInPadByPath(rackPath.parent());
    if (chain == nullptr)
        return nullptr;

    const auto isThisRack = [&last](const ChainElement& element) {
        return magda::isRack(element) && magda::getRack(element).id == last.id;
    };
    const auto found = std::ranges::find_if(chain->elements, isThisRack);
    return found == chain->elements.end() ? nullptr : &magda::getRack(*found);
}

RackInfo* TrackManager::getRackByPath(const ChainNodePath& rackPath) {
    // A pad-owned address goes to the pad route, the way `getChainByPath()`
    // already sends one there. The walk below searches chain elements for a
    // rack id, and a `PadRack` step carries neither (#2229).
    if (rackPath.isPadOwned())
        return getRackInPadByPath(rackPath);

    auto* track = getTrack(rackPath.trackId);
    if (!track) {
        return nullptr;
    }

    // Track-level and legacy top-level-device paths cannot name an enclosing
    // rack. Reject contradictory paths too (for example, a top-level device id
    // combined with rack steps) instead of silently ignoring one representation.
    if (rackPath.isTrackLevel || rackPath.topLevelDeviceId != INVALID_DEVICE_ID)
        return nullptr;
    // Strict like getChainByPath: only a path ending on a Rack step names a rack (#2057).
    if (rackPath.steps.empty() || rackPath.steps.back().type != ChainStepType::Rack)
        return nullptr;

    RackInfo* currentRack = nullptr;
    ChainInfo* currentChain = nullptr;

    // A step that resolves to nothing ends the walk, and a step that cannot follow
    // the previous one (Rack after Rack, Chain after Chain) is rejected: a route
    // alternates Rack > Chain > Rack, and anything else moves sideways.
    for (std::size_t index = 0; index < rackPath.steps.size(); ++index) {
        const auto& step = rackPath.steps[index];

        switch (step.type) {
            // A PadRack is answered above, before the walk starts: it is always
            // the first step of a pad-owned path, so one reaching here would be
            // a pad step in a position the model cannot express.
            case ChainStepType::PadRack:
                return nullptr;
            case ChainStepType::Rack: {
                // Valid at track level, or immediately inside a chain. A Rack
                // straight after a Rack is the sideways move above.
                if (currentRack != nullptr && currentChain == nullptr)
                    return nullptr;

                // Top-level racks live in the track's own FX list; a nested one
                // lives in the chain the previous step reached.
                auto& elements =
                    currentChain != nullptr ? currentChain->elements : track->chain.fxChainElements;
                RackInfo* found = findRackAmong(elements, step.id);
                if (found == nullptr)
                    return nullptr;
                currentRack = found;
                currentChain = nullptr;  // Reset chain context
                break;
            }
            case ChainStepType::PadChain:
            case ChainStepType::Chain: {
                // Only ever directly inside a rack. A Chain after a Chain would
                // hop between siblings.
                if (currentRack == nullptr || currentChain != nullptr)
                    return nullptr;

                ChainInfo* found = nullptr;
                for (auto& chain : currentRack->chains) {
                    if (chain.id == step.id) {
                        found = &chain;
                        break;
                    }
                }
                if (found == nullptr)
                    return nullptr;
                currentChain = found;
                break;
            }
            case ChainStepType::Device:
                // A device is a leaf, so it can only end a path, and this one ends on a Rack.
                return nullptr;
            case ChainStepType::Segment:
                // Explicit segments select the flat post-fx or mixer-analysis
                // lists (the main FX segment is implicit). None can contain a
                // rack, so a segmented path has no answer in this resolver.
                return nullptr;
        }
    }

    return currentRack;
}

const RackInfo* TrackManager::getRackByPath(const ChainNodePath& rackPath) const {
    // const version - delegates to non-const via const_cast (safe since we return const*)
    return const_cast<TrackManager*>(this)->getRackByPath(rackPath);
}

ChainId TrackManager::addChainToRack(const ChainNodePath& rackPath, const juce::String& name) {
    if (auto* rack = getRackByPath(rackPath)) {
        if (!ids_.chains.canTake(1) || !hasRoomForChannel(*rack) ||
            !insertBandCrossover(*rack, static_cast<int>(rack->chains.size())))
            return INVALID_CHAIN_ID;
        ChainInfo chain;
        chain.id = ids_.chains.take();
        chain.name = name;
        rack->chains.push_back(chain);
        numberChannels(*rack);
        notifyTrackDevicesChanged(rackPath.trackId);
        return chain.id;
    }
    return INVALID_CHAIN_ID;
}

void TrackManager::removeChainFromRack(TrackId trackId, RackId rackId, ChainId chainId) {
    if (auto* rack = getRack(trackId, rackId)) {
        auto& chains = rack->chains;
        const auto matchesChainId = [chainId](const ChainInfo& c) { return c.id == chainId; };
        auto it = std::ranges::find_if(chains, matchesChainId);
        if (it != chains.end()) {
            DBG("Removed chain: " << it->name << " (id=" << chainId << ") from rack " << rackId);
            const auto chainPath = ChainNodePath::rack(trackId, rackId).withChain(chainId);
            clearSelectionsUnderChain(it->elements, chainPath);
            SelectionManager::getInstance().clearSelectionForDeletedChainNode(chainPath);
            removeBandCrossover(*rack, it - chains.begin());
            chains.erase(it);
            notifyTrackDevicesChanged(trackId);
        }
    }
}

void TrackManager::removeChainByPath(const ChainNodePath& chainPath) {
    // The chainPath should end with a Chain step - we need to find the parent rack
    if (chainPath.steps.empty()) {
        DBG("removeChainByPath FAILED - empty path!");
        return;
    }

    // Extract chainId from the last step (should be Chain type)
    ChainId chainId = INVALID_CHAIN_ID;
    if (chainPath.steps.back().type == ChainStepType::Chain) {
        chainId = chainPath.steps.back().id;
    } else {
        DBG("removeChainByPath FAILED - path doesn't end with Chain step!");
        return;
    }

    // Build path to parent rack (all steps except the last Chain step)
    ChainNodePath rackPath;
    rackPath.trackId = chainPath.trackId;
    for (size_t i = 0; i < chainPath.steps.size() - 1; ++i) {
        rackPath.steps.push_back(chainPath.steps[i]);
    }

    // Find the rack and remove the chain
    if (auto* rack = getRackByPath(rackPath)) {
        auto& chains = rack->chains;
        const auto matchesChainId = [chainId](const ChainInfo& c) { return c.id == chainId; };
        auto it = std::ranges::find_if(chains, matchesChainId);
        if (it != chains.end()) {
            DBG("Removed chain via path: " << it->name << " (id=" << chainId << ")");
            clearSelectionsUnderChain(it->elements, chainPath);
            SelectionManager::getInstance().clearSelectionForDeletedChainNode(chainPath);
            removeBandCrossover(*rack, it - chains.begin());
            chains.erase(it);
            notifyTrackDevicesChanged(chainPath.trackId);
        }
    } else {
        DBG("removeChainByPath FAILED - rack not found via path!");
    }
}

bool TrackManager::insertChainIntoRackByPath(const ChainNodePath& rackPath, ChainInfo chain,
                                             int index) {
    auto* rack = getRackByPath(rackPath);
    if (rack == nullptr || chain.id == INVALID_CHAIN_ID || !hasRoomForChannel(*rack))
        return false;

    index = std::clamp(index, 0, static_cast<int>(rack->chains.size()));
    if (!insertBandCrossover(*rack, index))
        return false;
    rack->chains.insert(rack->chains.begin() + index, std::move(chain));
    numberChannels(*rack);
    notifyTrackDevicesChanged(rackPath.trackId);
    return true;
}

ChainInfo* TrackManager::getChainByPath(const ChainNodePath& chainPath) {
    // A pad chain hangs off a device rather than off a rack in the chain tree,
    // and its typed address says so, so it needs no walk (#2219).
    if (chainPath.isPadOwned())
        return getChainInPadByPath(chainPath);

    if (chainPath.steps.empty() || chainPath.steps.back().type != ChainStepType::Chain)
        return nullptr;

    // A chain hangs directly off a rack, so the step before it has to be one.
    // Checking the prefix through `getRackByPath` is not enough on its own: for
    // `rack > chain1 > chain2` the prefix `rack > chain1` is a perfectly legal
    // route, and the search below would then find `chain2` sitting beside
    // `chain1` in that same rack — a sibling reached by a path that never
    // descended into anything.
    if (chainPath.steps.size() < 2 ||
        chainPath.steps[chainPath.steps.size() - 2].type != ChainStepType::Rack)
        return nullptr;

    const ChainId chainId = chainPath.steps.back().id;

    // Parent rack is the path with the trailing Chain step removed.
    ChainNodePath rackPath;
    rackPath.trackId = chainPath.trackId;
    for (size_t i = 0; i + 1 < chainPath.steps.size(); ++i)
        rackPath.steps.push_back(chainPath.steps[i]);

    if (auto* rack = getRackByPath(rackPath)) {
        for (auto& chain : rack->chains) {
            if (chain.id == chainId)
                return &chain;
        }
    }
    return nullptr;
}

const ChainInfo* TrackManager::getChainByPath(const ChainNodePath& chainPath) const {
    return const_cast<TrackManager*>(this)->getChainByPath(chainPath);
}

void TrackManager::setChainMuted(const ChainNodePath& chainPath, bool muted) {
    if (auto* chain = getChainByPath(chainPath)) {
        chain->muted = muted;
        notifyTrackDevicesChanged(chainPath.trackId);
    }
}

void TrackManager::setChainBypassed(const ChainNodePath& chainPath, bool bypassed) {
    if (auto* chain = getChainByPath(chainPath)) {
        chain->bypassed = bypassed;
        notifyTrackDevicesChanged(chainPath.trackId);
    }
}

void TrackManager::setChainSolo(const ChainNodePath& chainPath, bool solo) {
    if (auto* chain = getChainByPath(chainPath)) {
        chain->solo = solo;
        notifyTrackDevicesChanged(chainPath.trackId);
    }
}

void TrackManager::setChainVolume(const ChainNodePath& chainPath, float volume) {
    if (auto* chain = getChainByPath(chainPath)) {
        chain->volume = juce::jlimit(-60.0f, 6.0f, volume);
        notifyTrackPropertyChanged(chainPath.trackId);
    }
}

void TrackManager::setChainPan(const ChainNodePath& chainPath, float pan) {
    if (auto* chain = getChainByPath(chainPath)) {
        chain->pan = juce::jlimit(-1.0f, 1.0f, pan);
        notifyTrackPropertyChanged(chainPath.trackId);
    }
}

ChainInfo* TrackManager::getChain(TrackId trackId, RackId rackId, ChainId chainId) {
    if (auto* rack = getRack(trackId, rackId)) {
        auto& chains = rack->chains;
        const auto matchesChainId = [chainId](const ChainInfo& c) { return c.id == chainId; };
        auto it = std::ranges::find_if(chains, matchesChainId);
        if (it != chains.end()) {
            return &(*it);
        }
    }
    return nullptr;
}

const ChainInfo* TrackManager::getChain(TrackId trackId, RackId rackId, ChainId chainId) const {
    if (const auto* rack = getRack(trackId, rackId)) {
        const auto& chains = rack->chains;
        const auto matchesChainId = [chainId](const ChainInfo& c) { return c.id == chainId; };
        auto it = std::ranges::find_if(chains, matchesChainId);
        if (it != chains.end()) {
            return &(*it);
        }
    }
    return nullptr;
}

void TrackManager::setChainOutput(const ChainNodePath& chainPath, int outputIndex) {
    if (auto* chain = getChainByPath(chainPath)) {
        chain->outputIndex = outputIndex;
        notifyTrackDevicesChanged(chainPath.trackId);
    }
}

void TrackManager::setChainOutput(TrackId trackId, RackId rackId, ChainId chainId,
                                  int outputIndex) {
    setChainOutput(ChainNodePath::chain(trackId, rackId, chainId), outputIndex);
}

void TrackManager::setChainMuted(TrackId trackId, RackId rackId, ChainId chainId, bool muted) {
    if (auto* chain = getChain(trackId, rackId, chainId)) {
        chain->muted = muted;
        notifyTrackDevicesChanged(trackId);
    }
}

void TrackManager::setChainBypassed(TrackId trackId, RackId rackId, ChainId chainId,
                                    bool bypassed) {
    if (auto* chain = getChain(trackId, rackId, chainId)) {
        chain->bypassed = bypassed;
        notifyTrackDevicesChanged(trackId);
    }
}

void TrackManager::setChainSolo(TrackId trackId, RackId rackId, ChainId chainId, bool solo) {
    if (auto* chain = getChain(trackId, rackId, chainId)) {
        chain->solo = solo;
        notifyTrackDevicesChanged(trackId);
    }
}

void TrackManager::setChainVolume(TrackId trackId, RackId rackId, ChainId chainId, float volume) {
    if (auto* chain = getChain(trackId, rackId, chainId)) {
        chain->volume = juce::jlimit(-60.0f, 6.0f, volume);  // dB range
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setChainPan(TrackId trackId, RackId rackId, ChainId chainId, float pan) {
    if (auto* chain = getChain(trackId, rackId, chainId)) {
        chain->pan = juce::jlimit(-1.0f, 1.0f, pan);
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setChainName(const ChainNodePath& chainPath, const juce::String& name) {
    if (auto* chain = getChainByPath(chainPath)) {
        auto trimmed = name.trim();
        if (trimmed.isEmpty() || trimmed == chain->name)
            return;
        chain->name = std::move(trimmed);
        notifyTrackPropertyChanged(chainPath.trackId);
    }
}

void TrackManager::setChainName(TrackId trackId, RackId rackId, ChainId chainId,
                                const juce::String& name) {
    setChainName(ChainNodePath::chain(trackId, rackId, chainId), name);
}

void TrackManager::setRackVolume(TrackId trackId, RackId rackId, float volume) {
    if (auto* rack = getRack(trackId, rackId)) {
        rack->volume = juce::jlimit(-60.0f, 6.0f, volume);
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setRackVolume(const ChainNodePath& rackPath, float volume) {
    if (auto* rack = getRackByPath(rackPath)) {
        rack->volume = juce::jlimit(-60.0f, 6.0f, volume);
        notifyTrackPropertyChanged(rackPath.trackId);
    }
}

void TrackManager::setRackChainSelector(const ChainNodePath& rackPath, float value) {
    auto* rack = getRackByPath(rackPath);
    const auto clamped = juce::jlimit(0.0f, 127.0f, value);
    if (rack == nullptr || rack->chainSelector == clamped)
        return;
    rack->chainSelector = clamped;
    notifyTrackPropertyChanged(rackPath.trackId);
}

void TrackManager::setRackVariationOrder(const ChainNodePath& rackPath, VariationOrder order) {
    auto* rack = getRackByPath(rackPath);
    if (rack == nullptr || rack->variationOrder == order)
        return;
    rack->variationOrder = order;
    notifyTrackDevicesChanged(rackPath.trackId);
}

void TrackManager::setRackCutRepeats(const ChainNodePath& rackPath, bool cutRepeats) {
    auto* rack = getRackByPath(rackPath);
    if (rack == nullptr || rack->cutRepeats == cutRepeats)
        return;
    rack->cutRepeats = cutRepeats;
    notifyTrackDevicesChanged(rackPath.trackId);
}

void TrackManager::setRackVariationKeys(const ChainNodePath& rackPath, bool on, int firstKey) {
    auto* rack = getRackByPath(rackPath);
    const int clamped = juce::jlimit(0, 127, firstKey);
    if (rack == nullptr || (rack->variationKeys == on && rack->variationKey == clamped))
        return;
    rack->variationKeys = on;
    rack->variationKey = clamped;
    notifyTrackDevicesChanged(rackPath.trackId);
}

bool TrackManager::setRackMultichannel(const ChainNodePath& rackPath, bool multichannel) {
    auto* rack = getRackByPath(rackPath);
    const auto* track = getTrack(rackPath.trackId);
    if (rack == nullptr || track == nullptr ||
        (multichannel && !canBeMultichannel(*track, rack->id)))
        return false;
    if (rack->multichannel == multichannel)
        return true;
    rack->multichannel = multichannel;
    numberChannels(*rack);
    if (multichannel && !rack->chains.empty())
        rack->liveChannel = playedChannel(*rack, rack->liveChannel);
    notifyTrackDevicesChanged(rackPath.trackId);
    return true;
}

// A value of the plan, and changed with every click in the channel list, so no devices change.
void TrackManager::setRackLiveChannel(const ChainNodePath& rackPath, int channel) {
    auto* rack = getRackByPath(rackPath);
    const int clamped = juce::jlimit(0, kMaxRackChannelNumber, channel);
    if (rack == nullptr || rack->liveChannel == clamped)
        return;
    rack->liveChannel = clamped;
    notifyTrackPropertyChanged(rackPath.trackId);
}

void TrackManager::setRackLiveByMidiChannel(const ChainNodePath& rackPath, bool byMidiChannel) {
    auto* rack = getRackByPath(rackPath);
    if (rack == nullptr || rack->liveByMidiChannel == byMidiChannel)
        return;
    rack->liveByMidiChannel = byMidiChannel;
    notifyTrackPropertyChanged(rackPath.trackId);
}

void TrackManager::setChainColour(const ChainNodePath& chainPath, std::uint32_t colour) {
    auto* chain = getChainByPath(chainPath);
    if (chain == nullptr || chain->colour == colour)
        return;
    chain->colour = colour;
    notifyTrackDevicesChanged(chainPath.trackId);
}

void TrackManager::setChainVariation(const ChainNodePath& chainPath, int variation) {
    auto* chain = getChainByPath(chainPath);
    const int clamped = juce::jlimit(0, ChainInfo::kMaxVariation, variation);
    if (chain == nullptr || chain->variation == clamped)
        return;
    chain->variation = clamped;
    notifyTrackDevicesChanged(chainPath.trackId);
}

// Zones are compiled into the plan's split, so a change recompiles rather than republishes.
void TrackManager::setChainZones(const ChainNodePath& chainPath, const ChainZones& zones) {
    auto* chain = getChainByPath(chainPath);
    const auto clamped = zones.clamped();
    if (chain == nullptr || chain->zones == clamped)
        return;
    chain->zones = clamped;
    if (auto* rack = getRackByPath(chainPath.parent()); rack != nullptr)
        numberRoundRobin(*rack);
    notifyTrackDevicesChanged(chainPath.trackId);
}

void TrackManager::setChainNoteDelay(const ChainNodePath& chainPath, const ChainNoteDelay& delay) {
    auto* chain = getChainByPath(chainPath);
    auto clamped = delay;
    clamped.ms = ChainNoteDelay::snapMs(delay.ms);
    clamped.noteValue = ChainNoteDelay::clampedNoteValue(delay.noteValue);
    if (chain == nullptr || chain->noteDelay == clamped)
        return;
    chain->noteDelay = clamped;
    // Not a devices change, which rebuilds the chain UI: a drag sets this at every step (#3590).
    // The engine still compiles and compares, so a delay op coming or going reshapes the plan.
    notifyTrackPropertyChanged(chainPath.trackId);
    // Remote device subscriptions carry the chain's delay.
    notifyDevicePropertyChanged(chainPath);
}

void TrackManager::setChainExpanded(TrackId trackId, RackId rackId, ChainId chainId,
                                    bool expanded) {
    if (auto* chain = getChain(trackId, rackId, chainId)) {
        chain->expanded = expanded;
        notifyTrackDevicesChanged(trackId);
    }
}

// ============================================================================
// Path Resolution
// ============================================================================

TrackManager::ResolvedPath TrackManager::resolvePath(const ChainNodePath& path) const {
    ResolvedPath result;

    const auto* track = getTrack(path.trackId);
    if (!track) {
        return result;
    }

    // Handle top-level device (legacy)
    if (path.topLevelDeviceId != INVALID_DEVICE_ID) {
        const auto matchesTopLevelDeviceId = [&path](const ChainElement& element) {
            return magda::isDevice(element) &&
                   magda::getDevice(element).id == path.topLevelDeviceId;
        };
        const auto found =
            std::ranges::find_if(track->chain.fxChainElements, matchesTopLevelDeviceId);
        if (found != track->chain.fxChainElements.end()) {
            result.valid = true;
            result.device = &magda::getDevice(*found);
            result.displayPath = result.device->name;
        }
        return result;
    }

    // Walk through the path steps
    juce::StringArray pathNames;
    const RackInfo* currentRack = nullptr;
    const ChainInfo* currentChain = nullptr;

    for (auto step : path.steps) {
        switch (step.type) {
            case ChainStepType::PadRack:
                // A pad rack hangs off its grid device; the PadChain step after
                // it resolves through the pad lookups (#2219).
                break;
            case ChainStepType::PadChain: {
                ChainNodePath padPath;
                padPath.trackId = path.trackId;
                padPath.steps = {path.steps.front(), step};
                if (const auto* pad = getChainByPath(padPath)) {
                    currentChain = pad;
                    pathNames.add(pad->displayName());
                }
                break;
            }
            case ChainStepType::Rack: {
                // A top-level rack lives in the track's own list, a nested one
                // in the chain the previous step reached.
                const auto& elements =
                    currentChain != nullptr ? currentChain->elements : track->chain.fxChainElements;
                if (const auto* found = findRackAmong(elements, step.id)) {
                    currentRack = found;
                    currentChain = nullptr;  // Reset chain context
                    pathNames.add(currentRack->name);
                }
                break;
            }
            case ChainStepType::Chain: {
                if (currentRack != nullptr) {
                    const auto matchesChainId = [&step](const ChainInfo& chain) {
                        return chain.id == step.id;
                    };
                    const auto found = std::ranges::find_if(currentRack->chains, matchesChainId);
                    if (found != currentRack->chains.end()) {
                        currentChain = &(*found);
                        pathNames.add(currentChain->displayName());
                    }
                }
                break;
            }
            case ChainStepType::Device: {
                if (currentChain != nullptr) {
                    const auto matchesDeviceId = [&step](const ChainElement& element) {
                        return magda::isDevice(element) && magda::getDevice(element).id == step.id;
                    };
                    const auto found =
                        std::ranges::find_if(currentChain->elements, matchesDeviceId);
                    if (found != currentChain->elements.end()) {
                        result.device = &magda::getDevice(*found);
                        pathNames.add(result.device->name);
                    }
                }
                break;
            }
            case ChainStepType::Segment:
                // Segment steps are structural markers; no display name contribution
                break;
        }
    }

    // Set result based on what we found
    if (!path.steps.empty()) {
        result.displayPath = pathNames.joinIntoString(" > ");
        result.rack = currentRack;
        result.chain = currentChain;
        result.valid = !pathNames.isEmpty();
    }

    return result;
}

// ============================================================================
// View Settings
// ============================================================================

void TrackManager::setTrackVisible(TrackId trackId, ViewMode mode, bool visible) {
    if (auto* track = getTrack(trackId)) {
        track->viewSettings.setVisible(mode, visible);
        // Use tracksChanged since visibility affects which tracks are displayed
        notifyTracksChanged();
    }
}

void TrackManager::setTrackLocked(TrackId trackId, ViewMode mode, bool locked) {
    if (auto* track = getTrack(trackId)) {
        track->viewSettings.setLocked(mode, locked);
        notifyTrackPropertyChanged(trackId);
    }
}

void TrackManager::setTrackCollapsed(TrackId trackId, bool collapsed) {
    if (auto* track = getTrack(trackId)) {
        // Apply to all view modes so collapsed state is consistent across views
        for (auto m : {ViewMode::Live, ViewMode::Arrange, ViewMode::Mix, ViewMode::Master}) {
            track->viewSettings.setCollapsed(m, collapsed);
        }
        // Use tracksChanged since collapsing affects which child tracks are displayed
        notifyTracksChanged();
    }
}

void TrackManager::setTrackHeight(TrackId trackId, ViewMode mode, int height) {
    if (auto* track = getTrack(trackId)) {
        track->viewSettings.setHeight(
            mode, track->isSeparator()
                      ? juce::jlimit(kSeparatorRowHeight, kMaxSeparatorRowHeight, height)
                      : juce::jmax(20, height));
        notifyTrackPropertyChanged(trackId);
    }
}

// ============================================================================
// Query Tracks by View
// ============================================================================

std::vector<TrackId> TrackManager::getVisibleTracks(ViewMode mode) const {
    const auto isVisible = [mode](const TrackInfo& track) { return track.isVisibleIn(mode); };

    return withChordTrackFirst(tracks_ | std::views::filter(isVisible) |
                               std::views::transform(&TrackInfo::id) |
                               toStd<std::vector<TrackId>>());
}

std::vector<TrackId> TrackManager::getVisibleTopLevelTracks(ViewMode mode) const {
    const auto isVisibleAtTopLevel = [mode](const TrackInfo& track) {
        return track.isTopLevel() && track.isVisibleIn(mode);
    };

    return withChordTrackFirst(tracks_ | std::views::filter(isVisibleAtTopLevel) |
                               std::views::transform(&TrackInfo::id) |
                               toStd<std::vector<TrackId>>());
}

std::vector<TrackId> TrackManager::withChordTrackFirst(std::vector<TrackId> trackIds) const {
    const auto chord = std::ranges::find(trackIds, getChordTrackId());
    if (chord != trackIds.end())
        std::rotate(trackIds.begin(), chord, std::next(chord));
    return trackIds;
}

// ============================================================================
// Track Selection
// ============================================================================

void TrackManager::setSelectedTrack(TrackId trackId) {
    if (selectedTrackId_ != trackId) {
        selectedTrackId_ = trackId;
        notifyTrackSelectionChanged(trackId);
    }
}

void TrackManager::setSelectedTracks(const std::unordered_set<TrackId>& trackIds) {
    selectedTrackIds_ = trackIds;
}

void TrackManager::setSelectedChain(TrackId trackId, RackId rackId, ChainId chainId) {
    selectedChainTrackId_ = trackId;
    selectedChainRackId_ = rackId;
    selectedChainId_ = chainId;
}

void TrackManager::clearSelectedChain() {
    selectedChainTrackId_ = INVALID_TRACK_ID;
    selectedChainRackId_ = INVALID_RACK_ID;
    selectedChainId_ = INVALID_CHAIN_ID;
}

// ============================================================================
// Master Channel
// ============================================================================

// masterChannel_ is the source of truth for the master. masterTrack_ (the
// TrackInfo that lets the master appear as a track header) is kept as a mirror
// so track-API readers see the same values, and both observer paths are
// notified so every master UI updates regardless of which it listens to.
void TrackManager::setMasterVolume(float volume) {
    masterChannel_.volume = volume;
    masterTrack_.volume = volume;
    notifyMasterChannelChanged();
    notifyTrackPropertyChanged(MASTER_TRACK_ID);
}

void TrackManager::setMasterPan(float pan) {
    masterChannel_.pan = pan;
    masterTrack_.pan = pan;
    notifyMasterChannelChanged();
    notifyTrackPropertyChanged(MASTER_TRACK_ID);
}

void TrackManager::setMasterMuted(bool muted) {
    masterChannel_.muted = muted;
    masterTrack_.muted = muted;
    notifyMasterChannelChanged();
    notifyTrackPropertyChanged(MASTER_TRACK_ID);
}

void TrackManager::setMasterSoloed(bool soloed) {
    masterChannel_.soloed = soloed;
    masterTrack_.soloed = soloed;
    notifyMasterChannelChanged();
    notifyTrackPropertyChanged(MASTER_TRACK_ID);
}

void TrackManager::setMasterVisible(ViewMode mode, bool visible) {
    masterChannel_.viewSettings.setVisible(mode, visible);
    notifyMasterChannelChanged();
}

// ============================================================================
// Listener Management
// ============================================================================

void TrackManager::addListener(TrackManagerListener* listener) {
    if (listener && std::ranges::find(listeners_, listener) == listeners_.end()) {
        listeners_.push_back(listener);
    }
}

void TrackManager::removeListener(TrackManagerListener* listener) {
    if (notifyDepth_ > 0) {
        // During iteration — nullify instead of erasing to keep iterators valid
        std::replace(listeners_.begin(), listeners_.end(), listener,
                     static_cast<TrackManagerListener*>(nullptr));
    } else {
        std::erase(listeners_, listener);
    }
}

// ============================================================================
// Initialization
// ============================================================================

void TrackManager::createDefaultTracks(int count) {
    clearAllTracks();
    for (int i = 0; i < count; ++i) {
        createTrack();
    }
}

void TrackManager::clearAllTracks() {
    tracks_.clear();
    padChannelStash_.clear();
    masterTrack_.chain.fxChainElements.clear();
    masterTrack_.chain.postFxChainElements.clear();
    masterTrack_.chain.mixerAnalysisElements.clear();
    masterTrack_.audioOutputDevice = {};
    for (auto* ids : {&ids_.tracks, &ids_.fxDevices, &ids_.postFxDevices,
                      &ids_.mixerAnalysisDevices, &ids_.racks, &ids_.chains})
        ids->restart();
    nextAuxBusIndex_ = 0;

    // Reset MIDI trigger state so stale held-note counts don't block
    // first-note-on detection after project close/reopen.
    midiHeldNotes_.clear();
    {
        std::scoped_lock lock(midiTriggerMutex_);
        pendingMidiNoteOns_.clear();
        pendingMidiNotes_.clear();
        pendingMidiNoteOffs_.clear();
        pendingMidiNotesEnded_.clear();
    }

    // Sync lastBus counters to current SidechainTriggerBus values so the
    // first tick after reopen sees a delta of 0 (no phantom note burst).
    auto& bus = SidechainTriggerBus::getInstance();
    for (int i = 0; i < kMaxBusTracks; ++i) {
        lastBusNoteOn_[i] = bus.getNoteOnCounter(i);
        lastBusNoteOff_[i] = bus.getNoteOffCounter(i);
    }

    notifyTracksChanged();
}

void TrackManager::refreshIdCountersFromTracks() {
    for (auto* ids : {&ids_.tracks, &ids_.fxDevices, &ids_.postFxDevices,
                      &ids_.mixerAnalysisDevices, &ids_.racks, &ids_.chains})
        ids->restart();
    noteIdsInUse();
}

void TrackManager::noteIdsInUse() {
    // Every id is noted, not just the highest: one inside a range has to stop that range
    // handing it out again.
    auto scanChainElement = [&](const ChainElement& element, auto& self) -> void {
        if (std::holds_alternative<DeviceInfo>(element)) {
            const auto& device = std::get<DeviceInfo>(element);
            ids_.fxDevices.note(device.id);
            // A pad's devices and racks come out of the same counters, so a Drum
            // Grid's pads have to be scanned or the next one added anywhere on
            // the project reuses one of theirs (#2207).
            if (device.pads)
                for (const auto& pad : device.pads->chains)
                    for (const auto& padElement : pad.elements)
                        self(padElement, self);
            scanEmbeddedDeviceIds(device.pluginState, ids_.fxDevices);
        } else if (std::holds_alternative<std::unique_ptr<RackInfo>>(element)) {
            const auto& rackPtr = std::get<std::unique_ptr<RackInfo>>(element);
            if (rackPtr) {
                ids_.racks.note(rackPtr->id);
                for (const auto& chain : rackPtr->chains) {
                    ids_.chains.note(chain.id);
                    for (const auto& chainElement : chain.elements)
                        self(chainElement, self);
                }
            }
        }
    };

    // Flat sections each have their own section-local DeviceId counter.
    auto scanChain = [&](const TrackChain& chain) {
        for (const auto& element : chain.fxChainElements)
            scanChainElement(element, scanChainElement);
        for (const auto& elem : chain.postFxChainElements) {
            ids_.postFxDevices.note(elem.device.id);
            scanEmbeddedDeviceIds(elem.device.pluginState, ids_.postFxDevices);
        }
        for (const auto& elem : chain.mixerAnalysisElements) {
            ids_.mixerAnalysisDevices.note(elem.device.id);
            scanEmbeddedDeviceIds(elem.device.pluginState, ids_.mixerAnalysisDevices);
        }
    };

    int maxAuxBusIndex = -1;
    for (const auto& track : tracks_) {
        ids_.tracks.note(track.id);
        if (track.auxBusIndex >= 0)
            maxAuxBusIndex = std::max(maxAuxBusIndex, track.auxBusIndex);
        scanChain(track.chain);
    }
    scanChain(masterTrack_.chain);

    nextAuxBusIndex_ = maxAuxBusIndex + 1;
}

bool TrackManager::ranOutOfIds(const IdCounters& saved) {
    if (ids_.misses() == saved.misses())
        return false;
    ids_ = saved;
    return true;
}

IdAllocator* TrackManager::idAllocator(IdKind kind) {
    switch (kind) {
        case IdKind::Track:
            return &ids_.tracks;
        case IdKind::Device:
            return &ids_.fxDevices;
        case IdKind::PostFxDevice:
            return &ids_.postFxDevices;
        case IdKind::MixerAnalysisDevice:
            return &ids_.mixerAnalysisDevices;
        case IdKind::Rack:
            return &ids_.racks;
        case IdKind::Chain:
            return &ids_.chains;
        default:
            return nullptr;
    }
}

// ============================================================================
// Private Helpers
// ============================================================================

void TrackManager::notifyTracksChanged() {
    // While a batch is open, coalesce: record the change and fire once when the
    // outermost scope closes. A multi-track fan-out (group/mute/fx across N
    // tracks) would otherwise rebuild every track/mixer panel N times.
    if (batchDepth_ > 0) {
        tracksChangedPending_ = true;
        return;
    }
    reconcilePadChannels();
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->tracksChanged();
    }
}

void TrackManager::beginBatch() {
    ++batchDepth_;
}

void TrackManager::endBatch() {
    if (batchDepth_ == 0)
        return;
    if (--batchDepth_ == 0 && tracksChangedPending_) {
        tracksChangedPending_ = false;
        notifyTracksChanged();
    }
}

TrackManager::ScopedListenerMuteForTests::ScopedListenerMuteForTests() {
    auto& manager = TrackManager::getInstance();
    savedListeners_ = std::move(manager.listeners_);
    manager.listeners_.clear();
}

TrackManager::ScopedListenerMuteForTests::~ScopedListenerMuteForTests() {
    auto& manager = TrackManager::getInstance();
    manager.listeners_ = std::move(savedListeners_);
}

void TrackManager::notifyTrackPropertyChanged(int trackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->trackPropertyChanged(trackId);
    }
}

void TrackManager::notifyTrackPlaybackModeChanged(TrackId trackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->trackPlaybackModeChanged(trackId);
    }
}

void TrackManager::notifyTrackAudioInputChanged(TrackId trackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->trackAudioInputChanged(trackId);
    }
}

void TrackManager::notifyTrackMidiInputChanged(TrackId trackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->trackMidiInputChanged(trackId);
    }
}

void TrackManager::notifyChainElementMoving(const ChainNodePath& sourcePath,
                                            const ChainNodePath& destinationChain) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->chainElementMoving(sourcePath, destinationChain);
    }
}

void TrackManager::notifyMasterChannelChanged() {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->masterChannelChanged();
    }
}

void TrackManager::notifyTrackSelectionChanged(TrackId trackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->trackSelectionChanged(trackId);
    }
}

void TrackManager::notifyTrackDevicesChanged(TrackId trackId) {
    const auto padChannelsChanged = reconcilePadChannels();
    {
        ScopedNotifyGuard guard(*this);
        for (size_t i = 0; i < listeners_.size(); ++i) {
            if (listeners_[i])
                listeners_[i]->trackDevicesChanged(trackId);
        }
    }
    if (padChannelsChanged)
        notifyTracksChanged();
}

void TrackManager::notifyDeviceAdded(const ChainNodePath& devicePath, const DeviceInfo& device) {
    // A copy: the sync below can reallocate the chain @p device lives in.
    const auto added = device;
    const auto padChannelsChanged = reconcilePadChannels();
    {
        ScopedNotifyGuard guard(*this);
        for (size_t i = 0; i < listeners_.size(); ++i) {
            if (listeners_[i])
                listeners_[i]->deviceAdded(devicePath, added);
        }
    }
    if (padChannelsChanged)
        notifyTracksChanged();
}

void TrackManager::notifyDeviceModifiersChanged(TrackId trackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->deviceModifiersChanged(trackId);
    }
}

void TrackManager::notifyModulationNamesChanged(TrackId trackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->modulationNamesChanged(trackId);
    }
}

void TrackManager::notifyAudioSidechainTriggered(TrackId sourceTrackId) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->audioSidechainTriggered(sourceTrackId);
    }
}

void TrackManager::notifyDevicePropertyChanged(const ChainNodePath& devicePath) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->devicePropertyChanged(devicePath);
    }
}

void TrackManager::notifyDeviceParameterChanged(const ChainNodePath& devicePath, int paramIndex,
                                                float newValue) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->deviceParameterChanged(devicePath, paramIndex, newValue);
    }
}

void TrackManager::notifyDeviceParameterObserved(const ChainNodePath& devicePath, int paramIndex,
                                                 float normalised, ObservationSource source) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->deviceParameterObserved(devicePath, paramIndex, normalised, source);
    }
}

void TrackManager::notifyMacroValueChanged(TrackId trackId, ChainScope scope, int ownerId,
                                           int macroIndex, float value) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->macroValueChanged(trackId, scope, ownerId, macroIndex, value);
    }
}

void TrackManager::notifyModParameterChanged(TrackId trackId, const ChainNodePath& devicePath,
                                             ModId modId, int paramIndex, float value) {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->modParameterChanged(trackId, devicePath, modId, paramIndex, value);
    }
}

void TrackManager::updateRackMods(const RackInfo& rack, double deltaTime) {
    // TODO: Recursively update mods in rack, chains, and nested racks
    (void)rack;
    (void)deltaTime;
}

void TrackManager::notifyModulationChanged() {
    ScopedNotifyGuard guard(*this);
    for (size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i])
            listeners_[i]->tracksChanged();
    }
}

juce::String TrackManager::generateTrackName() const {
    return juce::String(tracks_.size() + 1) + " Track";
}

}  // namespace magda
