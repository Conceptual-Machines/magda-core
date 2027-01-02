// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackCommands.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <limits>
#include <ranges>
#include <tuple>
#include <utility>

#include "../engine/AudioEngine.hpp"
#include "../engine/PluginService.hpp"
#include "../project/ProjectManager.hpp"
#include "../project/serialization/ProjectSerializer.hpp"
#include "AutomationManager.hpp"
#include "ChainWalk.hpp"
#include "ClipArticulations.hpp"
#include "ClipManager.hpp"
#include "Config.hpp"
#include "RackDevices.hpp"
#include "RangesHelpers.hpp"
#include "SelectionManager.hpp"
#include "TempoUtils.hpp"
#include "TrackPropertyCommands.hpp"
#include "controllers/BindingRegistry.hpp"

namespace magda {

namespace {
ChainNodePath parentChainOf(const ChainNodePath& path) {
    return path.parentChain();
}

std::vector<ChainElement> deepCopyChainElements(const std::vector<ChainElement>& elements) {
    return elements | std::views::transform(deepCopyElement) | toStd<std::vector<ChainElement>>();
}

/// Container order for the move records: same parent chain first, then the
/// index each element sat at inside it.
const auto byParentThenIndex = [](const auto& a, const auto& b) {
    const auto& parentA = a.originalParentPath;
    const auto& parentB = b.originalParentPath;
    if (parentA == parentB)
        return a.originalIndex < b.originalIndex;
    if (parentA.trackId != parentB.trackId)
        return parentA.trackId < parentB.trackId;
    return parentA.toString() < parentB.toString();
};

const auto sameParent = [](const auto& a, const auto& b) {
    return a.originalParentPath == b.originalParentPath;
};

void remapParameterTarget(ControlTarget& target, const ChainNodePath& devicePath,
                          const std::vector<std::pair<int, int>>& remaps) {
    if (target.kind != ControlTarget::Kind::PluginParam || target.devicePath != devicePath)
        return;
    const auto found = std::ranges::find(remaps, target.paramIndex, &std::pair<int, int>::first);
    if (found != remaps.end())
        target.paramIndex = found->second;
}

void remapLinks(MacroArray& macros, ModArray& mods, const ChainNodePath& devicePath,
                const std::vector<std::pair<int, int>>& remaps) {
    for (auto& macro : macros)
        for (auto& link : macro.links)
            remapParameterTarget(link.target, devicePath, remaps);
    for (auto& mod : mods)
        for (auto& link : mod.links)
            remapParameterTarget(link.target, devicePath, remaps);
}

void remapParameterReferences(const ChainNodePath& devicePath,
                              const std::vector<std::pair<int, int>>& remaps) {
    if (remaps.empty())
        return;

    auto& tracks = TrackManager::getInstance();
    tracks.forEachTrackIncludingMaster([&](TrackInfo& track) {
        remapLinks(track.macros, track.mods, devicePath, remaps);
        chain_walk::forEachNode(
            track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
            chain_walk::Pads::Enter,
            [&](DeviceInfo& device, const ChainNodePath&) {
                remapLinks(device.macros, device.mods, devicePath, remaps);
            },
            [&](RackInfo& rack, const ChainNodePath&) {
                remapLinks(rack.macros, rack.mods, devicePath, remaps);
                return chain_walk::Descend::Into;
            });
        for (auto& element : track.chain.postFxChainElements)
            remapLinks(element.device.macros, element.device.mods, devicePath, remaps);
        for (auto& element : track.chain.mixerAnalysisElements)
            remapLinks(element.device.macros, element.device.mods, devicePath, remaps);
    });

    auto& automation = AutomationManager::getInstance();
    const auto lanes = automation.getLanes();
    for (const auto& laneSnapshot : lanes) {
        auto* lane = automation.getLane(laneSnapshot.id);
        if (lane == nullptr)
            continue;
        const auto before = lane->target;
        remapParameterTarget(lane->target, devicePath, remaps);
        if (lane->target != before)
            automation.invalidateLane(lane->id);
    }

    auto& bindings = BindingRegistry::getInstance();
    for (const auto scope : {BindingScope::Global, BindingScope::Project}) {
        for (auto binding : bindings.bindings(scope)) {
            auto* target = std::get_if<ControlTarget>(&binding.target);
            if (target == nullptr)
                continue;
            const auto before = *target;
            remapParameterTarget(*target, devicePath, remaps);
            if (*target != before)
                bindings.update(scope, binding);
        }
    }

    tracks.notifyModulationChanged();
}

bool remapControlTarget(ControlTarget& target,
                        const std::vector<ReferenceTargetMapping>& mappings) {
    for (const auto& mapping : mappings) {
        if (!mapping.from.devicePath || !mapping.to.devicePath ||
            target.devicePath != *mapping.from.devicePath)
            continue;

        switch (target.kind) {
            case ControlTarget::Kind::PluginParam:
                if (mapping.from.kind != ReferenceAddressKind::Parameter ||
                    mapping.from.parameterIndex != target.paramIndex || !mapping.to.parameterIndex)
                    continue;
                target.devicePath = *mapping.to.devicePath;
                target.paramIndex = *mapping.to.parameterIndex;
                return true;
            case ControlTarget::Kind::DeviceMacro:
                if (mapping.from.kind != ReferenceAddressKind::Macro ||
                    mapping.from.macroId != target.paramIndex || !mapping.to.macroId)
                    continue;
                target.devicePath = *mapping.to.devicePath;
                target.paramIndex = *mapping.to.macroId;
                return true;
            case ControlTarget::Kind::ModParam:
                if (mapping.from.kind != ReferenceAddressKind::Modulator ||
                    mapping.from.modId != target.modId ||
                    mapping.from.parameterIndex != target.modParamIndex || !mapping.to.modId ||
                    !mapping.to.parameterIndex)
                    continue;
                target.devicePath = *mapping.to.devicePath;
                target.modId = *mapping.to.modId;
                target.modParamIndex = *mapping.to.parameterIndex;
                return true;
            case ControlTarget::Kind::TrackVolume:
            case ControlTarget::Kind::TrackPan:
            case ControlTarget::Kind::SendLevel:
            case ControlTarget::Kind::Tempo:
            case ControlTarget::Kind::RackChainSelector:
            case ControlTarget::Kind::RackChainNoteDelay:
            case ControlTarget::Kind::RackChainVolume:
            case ControlTarget::Kind::RackChainPan:
                break;
        }
    }
    return false;
}

void remapLinks(MacroArray& macros, ModArray& mods,
                const std::vector<ReferenceTargetMapping>& mappings) {
    for (auto& macro : macros)
        for (auto& link : macro.links)
            remapControlTarget(link.target, mappings);
    for (auto& mod : mods)
        for (auto& link : mod.links)
            remapControlTarget(link.target, mappings);
}

void remapReferences(const std::vector<ReferenceTargetMapping>& mappings) {
    if (mappings.empty())
        return;

    auto& tracks = TrackManager::getInstance();
    tracks.forEachTrackIncludingMaster([&](TrackInfo& track) {
        remapLinks(track.macros, track.mods, mappings);
        chain_walk::forEachNode(
            track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
            chain_walk::Pads::Enter,
            [&](DeviceInfo& device, const ChainNodePath&) {
                remapLinks(device.macros, device.mods, mappings);
            },
            [&](RackInfo& rack, const ChainNodePath&) {
                remapLinks(rack.macros, rack.mods, mappings);
                return chain_walk::Descend::Into;
            });
        for (auto& element : track.chain.postFxChainElements)
            remapLinks(element.device.macros, element.device.mods, mappings);
        for (auto& element : track.chain.mixerAnalysisElements)
            remapLinks(element.device.macros, element.device.mods, mappings);

        if (track.multiOutLink) {
            for (const auto& mapping : mappings) {
                if (mapping.from.kind != ReferenceAddressKind::Device || !mapping.from.devicePath ||
                    !mapping.to.devicePath)
                    continue;
                const auto& from = *mapping.from.devicePath;
                if (track.multiOutLink->sourceTrackId != from.trackId ||
                    track.multiOutLink->sourceDeviceId != from.getDeviceId())
                    continue;
                track.multiOutLink->sourceTrackId = mapping.to.devicePath->trackId;
                track.multiOutLink->sourceDeviceId = mapping.to.devicePath->getDeviceId();
                break;
            }
        }
    });

    auto& automation = AutomationManager::getInstance();
    const auto lanes = automation.getLanes();
    for (const auto& laneSnapshot : lanes) {
        auto* lane = automation.getLane(laneSnapshot.id);
        if (lane != nullptr && remapControlTarget(lane->target, mappings))
            automation.invalidateLane(lane->id);
    }

    auto& bindings = BindingRegistry::getInstance();
    for (const auto scope : {BindingScope::Global, BindingScope::Project}) {
        for (auto binding : bindings.bindings(scope)) {
            auto* target = std::get_if<ControlTarget>(&binding.target);
            if (target != nullptr && remapControlTarget(*target, mappings))
                bindings.update(scope, binding);
        }
    }

    tracks.notifyModulationChanged();
}

bool remapSendTarget(ControlTarget& target, TrackId trackId, int fromBus, int toBus) {
    if (target.kind != ControlTarget::Kind::SendLevel || target.devicePath.trackId != trackId ||
        target.sendBusIndex != fromBus)
        return false;
    target.sendBusIndex = toBus;
    return true;
}

void remapSendLinks(MacroArray& macros, ModArray& mods, TrackId trackId, int fromBus, int toBus) {
    for (auto& macro : macros)
        for (auto& link : macro.links)
            remapSendTarget(link.target, trackId, fromBus, toBus);
    for (auto& mod : mods)
        for (auto& link : mod.links)
            remapSendTarget(link.target, trackId, fromBus, toBus);
}

void remapSendReferences(TrackId trackId, int fromBus, int toBus) {
    if (fromBus == toBus)
        return;

    auto& tracks = TrackManager::getInstance();
    tracks.forEachTrackIncludingMaster([&](TrackInfo& track) {
        remapSendLinks(track.macros, track.mods, trackId, fromBus, toBus);
        chain_walk::forEachNode(
            track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
            chain_walk::Pads::Enter,
            [&](DeviceInfo& device, const ChainNodePath&) {
                remapSendLinks(device.macros, device.mods, trackId, fromBus, toBus);
            },
            [&](RackInfo& rack, const ChainNodePath&) {
                remapSendLinks(rack.macros, rack.mods, trackId, fromBus, toBus);
                return chain_walk::Descend::Into;
            });
        for (auto& element : track.chain.postFxChainElements)
            remapSendLinks(element.device.macros, element.device.mods, trackId, fromBus, toBus);
        for (auto& element : track.chain.mixerAnalysisElements)
            remapSendLinks(element.device.macros, element.device.mods, trackId, fromBus, toBus);
    });

    auto& automation = AutomationManager::getInstance();
    for (const auto& snapshot : automation.getLanes()) {
        auto* lane = automation.getLane(snapshot.id);
        if (lane != nullptr && remapSendTarget(lane->target, trackId, fromBus, toBus))
            automation.invalidateLane(lane->id);
    }

    auto& bindings = BindingRegistry::getInstance();
    for (const auto scope : {BindingScope::Global, BindingScope::Project}) {
        for (auto binding : bindings.bindings(scope)) {
            auto* target = std::get_if<ControlTarget>(&binding.target);
            if (target != nullptr && remapSendTarget(*target, trackId, fromBus, toBus))
                bindings.update(scope, binding);
        }
    }
    tracks.notifyModulationChanged();
}

std::vector<ReferenceTargetMapping> reverseMappings(
    const std::vector<ReferenceTargetMapping>& mappings) {
    std::vector<ReferenceTargetMapping> reverse;
    reverse.reserve(mappings.size());
    for (const auto& mapping : mappings)
        reverse.push_back(
            {mapping.to, mapping.from, mapping.targetStableIdentity, mapping.sourceStableIdentity});
    return reverse;
}

ChainNodePath findChainElementPathRecursive(const ChainNodePath& parentPath,
                                            const std::vector<ChainElement>& elements,
                                            ChainStepType type, int id) {
    for (const auto& element : elements) {
        if (isDevice(element)) {
            const auto& device = getDevice(element);
            if (type == ChainStepType::Device && device.id == id) {
                if (parentPath.steps.empty())
                    return ChainNodePath::topLevelDevice(parentPath.trackId, device.id);
                return parentPath.withDevice(device.id);
            }
            continue;
        }

        const auto& rack = getRack(element);
        auto rackPath = parentPath.withRack(rack.id);
        if (type == ChainStepType::Rack && rack.id == id)
            return rackPath;

        for (const auto& chain : rack.chains) {
            if (auto path = findChainElementPathRecursive(rackPath.withChain(chain.id),
                                                          chain.elements, type, id);
                path.isValid())
                return path;
        }
    }

    return {};
}

ChainNodePath findChainElementPath(TrackManager& tm, ChainStepType type, int id) {
    for (const auto& track : tm.getTracks()) {
        ChainNodePath trackPath;
        trackPath.trackId = track.id;
        if (auto path =
                findChainElementPathRecursive(trackPath, track.chain.fxChainElements, type, id);
            path.isValid())
            return path;
    }

    if (const auto* masterTrack = tm.getTrack(MASTER_TRACK_ID)) {
        ChainNodePath masterPath;
        masterPath.trackId = MASTER_TRACK_ID;
        if (auto path = findChainElementPathRecursive(masterPath,
                                                      masterTrack->chain.fxChainElements, type, id);
            path.isValid())
            return path;
    }

    return {};
}

bool describeChainElementPath(const ChainNodePath& path, ChainStepType& type, int& id) {
    if (path.topLevelDeviceId != INVALID_DEVICE_ID) {
        type = ChainStepType::Device;
        id = path.topLevelDeviceId;
        return true;
    }

    if (!path.steps.empty() && (path.steps.back().type == ChainStepType::Device ||
                                path.steps.back().type == ChainStepType::Rack)) {
        type = path.steps.back().type;
        id = path.steps.back().id;
        return true;
    }

    return false;
}

/// The index to hand `moveChainElement()` so @p elementPath comes to rest at
/// @p homeIndex of @p homeChain.
///
/// The two are not the same number. `homeIndex` is where the element stood,
/// counted with itself still in the list. `moveChainElement()` takes a drop
/// position -- insert before whatever stands there now -- and drops one when
/// the element is travelling up a list it is already in, because removing it
/// first shifts everything past it down. So an element on its way back up its
/// own container has to aim one slot past its home to land on it.
///
/// One conversion, because it was written twice and only one of them was right:
/// the multi-element undo made the correction, the single-element one passed the
/// home index straight through, and so undoing a drag that moved a device
/// towards the front of its chain put it back one slot too early
/// (#2229). `WrapChainElementsInRackCommand::undo()` makes the same correction
/// against the standing rack.
int dropIndexForHome(TrackManager& tm, const ChainNodePath& elementPath,
                     const ChainNodePath& homeChain, int homeIndex) {
    if (parentChainOf(elementPath) != homeChain)
        return homeIndex;

    const int currentIndex = tm.getChainElementIndex(elementPath);
    return currentIndex >= 0 && currentIndex < homeIndex ? homeIndex + 1 : homeIndex;
}
}  // namespace

namespace {

juce::var routingStatesParam(const std::vector<TrackRoutingState>& states) {
    juce::Array<juce::var> out;
    for (const auto& state : states)
        out.add(editParams({{"trackId", state.trackId},
                            {"audioInput", state.audioInput},
                            {"midiInput", state.midiInput},
                            {"audioOutput", state.audioOutput},
                            {"midiOutput", state.midiOutput},
                            {"midiInputChannel", state.midiInputChannel},
                            {"midiOutputChannel", state.midiOutputChannel}}));
    return out;
}

juce::var zonesParam(const ChainZones& zones) {
    return editParams({{"keyLow", zones.keyLow},
                       {"keyHigh", zones.keyHigh},
                       {"keyFadeLow", zones.keyFadeLow},
                       {"keyFadeHigh", zones.keyFadeHigh},
                       {"velocityLow", zones.velocityLow},
                       {"velocityHigh", zones.velocityHigh},
                       {"velocityFadeLow", zones.velocityFadeLow},
                       {"velocityFadeHigh", zones.velocityFadeHigh},
                       {"selectorLow", zones.selectorLow},
                       {"selectorHigh", zones.selectorHigh},
                       {"selectorFadeLow", zones.selectorFadeLow},
                       {"selectorFadeHigh", zones.selectorFadeHigh}});
}

juce::var colourParam(std::uint32_t argb) {
    return static_cast<juce::int64>(argb);
}

juce::var noteDelayParam(const ChainNoteDelay& delay) {
    return editParams({{"mode", delay.mode == ChainNoteDelay::Mode::Synced ? "synced" : "time"},
                       {"ms", delay.ms},
                       {"noteValue", delay.noteValue}});
}

juce::var parameterRemapsParam(const std::vector<std::pair<int, int>>& remaps) {
    juce::Array<juce::var> out;
    for (const auto& [from, to] : remaps)
        out.add(juce::Array<juce::var>{from, to});
    return out;
}

std::vector<std::pair<int, int>> reversedRemaps(const std::vector<std::pair<int, int>>& remaps) {
    std::vector<std::pair<int, int>> reverse;
    reverse.reserve(remaps.size());
    for (const auto& [from, to] : remaps)
        reverse.emplace_back(to, from);
    return reverse;
}

/// Void when a path in it cannot be written.
juce::var referenceAddressParam(const ReferenceAddress& address) {
    auto* object = new juce::DynamicObject();
    juce::var result(object);
    object->setProperty("kind", static_cast<int>(address.kind));
    if (address.devicePath) {
        const auto path = devicePathParam(*address.devicePath);
        if (path.isVoid())
            return {};
        object->setProperty("devicePath", path);
    }
    if (address.parameterIndex)
        object->setProperty("parameterIndex", *address.parameterIndex);
    if (address.macroId)
        object->setProperty("macroId", *address.macroId);
    if (address.modId)
        object->setProperty("modId", *address.modId);
    return result;
}

std::optional<juce::var> referenceRemapsParam(const std::vector<ReferenceTargetMapping>& mappings) {
    juce::Array<juce::var> out;
    for (const auto& mapping : mappings) {
        const auto from = referenceAddressParam(mapping.from);
        const auto to = referenceAddressParam(mapping.to);
        if (from.isVoid() || to.isVoid())
            return std::nullopt;
        out.add(editParams({{"from", from},
                            {"to", to},
                            {"sourceStableIdentity", mapping.sourceStableIdentity},
                            {"targetStableIdentity", mapping.targetStableIdentity}}));
    }
    return juce::var(out);
}

/// The restore that adds @p element at @p index of @p chainPath, undone by removing it.
std::optional<EditForm> additionForm(const ChainNodePath& chainPath, const ChainElement& element,
                                     int index) {
    auto restore = elementRestoreOperation(chainPath, element, index);
    auto removal = elementRemovalOperation(elementPathIn(chainPath, element));
    if (!restore || !removal)
        return std::nullopt;
    return EditForm{{std::move(*restore)}, {std::move(*removal)}};
}

}  // namespace

// ============================================================================
// SetTrackRoutingCommand
// ============================================================================

SetTrackRoutingCommand::SetTrackRoutingCommand(std::vector<TrackRoutingState> before,
                                               std::vector<TrackRoutingState> after)
    : before_(std::move(before)), after_(std::move(after)) {}

void SetTrackRoutingCommand::execute() {
    applied_ = TrackManager::getInstance().applyTrackRoutingStates(after_);
}

void SetTrackRoutingCommand::undo() {
    if (applied_)
        TrackManager::getInstance().applyTrackRoutingStates(before_);
}

std::optional<EditForm> SetTrackRoutingCommand::editForm() const {
    if (!applied_)
        return EditForm{};
    return setterForm("routing.setStates", editParams({{"states", routingStatesParam(after_)}}),
                      editParams({{"states", routingStatesParam(before_)}}));
}

// ============================================================================
// SetTrackSendsCommand
// ============================================================================

SetTrackSendsCommand::SetTrackSendsCommand(TrackId trackId, std::vector<SendInfo> before,
                                           std::vector<SendInfo> after)
    : trackId_(trackId), before_(std::move(before)), after_(std::move(after)) {}

void SetTrackSendsCommand::remapTargets(const std::vector<SendInfo>& from,
                                        const std::vector<SendInfo>& to) {
    for (const auto& oldSend : from) {
        const auto found = std::ranges::find(to, oldSend.id, &SendInfo::id);
        if (found != to.end())
            remapSendReferences(trackId_, oldSend.busIndex, found->busIndex);
    }
}

void SetTrackSendsCommand::execute() {
    applied_ = TrackManager::getInstance().applyTrackSends(trackId_, after_);
    if (applied_)
        remapTargets(before_, after_);
}

void SetTrackSendsCommand::undo() {
    if (!applied_)
        return;
    if (TrackManager::getInstance().applyTrackSends(trackId_, before_))
        remapTargets(after_, before_);
}

std::optional<EditForm> SetTrackSendsCommand::editForm() const {
    if (!applied_)
        return EditForm{};
    return trackSendsForm(trackId_, before_, after_);
}

// ============================================================================
// CreateTrackCommand
// ============================================================================

CreateTrackCommand::CreateTrackCommand(TrackType type, juce::String name, TrackId afterTrackId,
                                       TrackId trackId)
    : type_(type),
      name_(std::move(name)),
      afterTrackId_(afterTrackId),
      requestedTrackId_(trackId) {}

void CreateTrackCommand::execute() {
    auto& trackManager = TrackManager::getInstance();

    // TrackManager enforces the singleton too, but the command must know
    // whether it actually created anything: undoing a no-op must never delete
    // the chord track that was already there.
    if (type_ == TrackType::Chord) {
        if (const auto existing = trackManager.getChordTrackId(); existing != INVALID_TRACK_ID) {
            createdTrackId_ = existing;
            executed_ = false;
            return;
        }
    }

    // A redo takes the id the first run got, so later steps that name the track still find it.
    const auto id = createdTrackId_ != INVALID_TRACK_ID ? createdTrackId_ : requestedTrackId_;
    if (type_ == TrackType::Group) {
        createdTrackId_ = trackManager.createGroupTrack(name_, id);
    } else {
        createdTrackId_ = trackManager.createTrack(name_, type_, id);
    }
    if (createdTrackId_ == INVALID_TRACK_ID) {
        executed_ = false;
        return;
    }
    if (const auto* created = trackManager.getTrack(createdTrackId_))
        createdName_ = created->name;

    // Move next to the specified track if provided
    if (afterTrackId_ != INVALID_TRACK_ID && createdTrackId_ != INVALID_TRACK_ID) {
        int afterIndex = trackManager.getTrackIndex(afterTrackId_);
        placedAfter_ = afterIndex >= 0;
        if (placedAfter_) {
            trackManager.moveTrack(createdTrackId_, afterIndex + 1);
        }
    }

    executed_ = true;
    DBG("UNDO: Created track " << createdTrackId_);
}

void CreateTrackCommand::undo() {
    if (!executed_ || createdTrackId_ == INVALID_TRACK_ID) {
        return;
    }

    // Delete all clips on this track before deleting the track
    auto& clipManager = ClipManager::getInstance();
    auto clipIds = clipManager.getClipsOnTrack(createdTrackId_);
    for (auto clipId : clipIds) {
        clipManager.deleteClip(clipId);
    }

    TrackManager::getInstance().deleteTrack(createdTrackId_);
    DBG("UNDO: Undid create track " << createdTrackId_);
}

std::optional<EditForm> CreateTrackCommand::editForm() const {
    const char* type = type_ == TrackType::Media   ? "audio"
                       : type_ == TrackType::Group ? "group"
                       : type_ == TrackType::Aux   ? "aux"
                                                   : nullptr;
    if (type == nullptr || createdTrackId_ == INVALID_TRACK_ID)
        return std::nullopt;
    auto create =
        editParams({{"name", createdName_}, {"type", type}, {"trackId", createdTrackId_}});
    // Only an anchor that placed it: the master's id is not one tracks.create takes (#3667).
    if (placedAfter_)
        create.getDynamicObject()->setProperty("afterTrackId", afterTrackId_);
    return EditForm{{{"tracks.create", create}},
                    {{"tracks.delete", editParams({{"trackId", createdTrackId_}})}}};
}

juce::String CreateTrackCommand::getDescription() const {
    switch (type_) {
        case TrackType::Media:
            return "Create Track";
        case TrackType::Group:
            return "Create Group Track";
        case TrackType::Aux:
            return "Create Aux Track";
        case TrackType::Master:
            return "Create Master Track";
        case TrackType::Separator:
            return "Create Separator";
        default:
            return "Create Track";
    }
}

// ============================================================================
// EnsureChordTrackCommand
// ============================================================================

void EnsureChordTrackCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    if (made_) {
        restoreTracks(*made_);
        created_ = true;
        return;
    }
    const auto existing = tracks.getChordTrackId();
    chordTrackId_ = tracks.ensureChordTrack();
    created_ = existing == INVALID_TRACK_ID && chordTrackId_ != INVALID_TRACK_ID;
    if (created_)
        made_ = TrackRestore{chordTrackId_, collectTrackSubtree(chordTrackId_), {}};
}

void EnsureChordTrackCommand::undo() {
    if (!created_ || chordTrackId_ == INVALID_TRACK_ID)
        return;
    TrackManager::getInstance().deleteTrack(chordTrackId_);
    created_ = false;
}

std::optional<EditForm> EnsureChordTrackCommand::editForm() const {
    return made_ ? trackCreationForm(*made_) : EditForm{};
}

// ============================================================================
// CreateTrackFromPresetCommand
// ============================================================================

CreateTrackFromPresetCommand::CreateTrackFromPresetCommand(TrackInfo presetTrack, juce::String name)
    : presetTrack_(std::move(presetTrack)), name_(std::move(name)) {}

void CreateTrackFromPresetCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    if (hasMaterialisedTrack_) {
        tracks.restoreTrack(materialisedTrack_, materialisedPosition_);
        executed_ = tracks.getTrack(createdTrackId_) != nullptr;
        return;
    }

    createdTrackId_ = tracks.createTrackFromPreset(presetTrack_, name_);
    if (const auto* created = tracks.getTrack(createdTrackId_)) {
        materialisedTrack_ = *created;
        materialisedPosition_ = tracks.restorePositionOf(createdTrackId_);
        hasMaterialisedTrack_ = true;
        executed_ = true;
    }
}

void CreateTrackFromPresetCommand::undo() {
    if (!executed_ || createdTrackId_ == INVALID_TRACK_ID)
        return;
    TrackManager::getInstance().deleteTrack(createdTrackId_);
    executed_ = false;
}

std::optional<EditForm> CreateTrackFromPresetCommand::editForm() const {
    if (!hasMaterialisedTrack_)
        return EditForm{};
    TrackRestore restore;
    restore.rootId = createdTrackId_;
    restore.tracks.push_back({materialisedTrack_, materialisedPosition_, {}});
    return EditForm{{tracksRestoreOperation(restore)},
                    {{"tracks.delete", editParams({{"trackId", createdTrackId_}})}}};
}

// ============================================================================
// DeleteTrackCommand
// ============================================================================

DeleteTrackCommand::DeleteTrackCommand(TrackId trackId) : trackId_(trackId) {}

void DeleteTrackCommand::execute() {
    // The master track is permanent. Bail before touching clips or storing undo
    // state so the command is a clean no-op (undo() is gated on executed_).
    if (trackId_ == MASTER_TRACK_ID) {
        return;
    }

    auto& trackManager = TrackManager::getInstance();
    const auto* track = trackManager.getTrack(trackId_);

    if (!track) {
        return;
    }

    // The whole subtree, because deleteTrack() cascades into the children and
    // takes their devices and clips with them (only on first execute).
    if (!executed_) {
        stored_.rootId = trackId_;
        stored_.tracks = collectTrackSubtree(trackId_);

        // And what it will clear on everything that outlives it.
        std::vector<TrackId> doomed;
        doomed.reserve(stored_.tracks.size());
        for (const auto& record : stored_.tracks)
            doomed.push_back(record.track.id);
        stored_.routing = trackManager.externalRoutingInto(doomed);
    }

    // deleteTrack() deletes each track's clips as it goes, children included.
    trackManager.deleteTrack(trackId_);
    executed_ = true;

    DBG("UNDO: Deleted track " << trackId_ << " and " << (int)stored_.tracks.size() - 1
                               << " descendant(s)");
}

void DeleteTrackCommand::undo() {
    if (!executed_)
        return;
    restoreTracks(stored_);
    DBG("UNDO: Restored track " << trackId_ << " and its descendants");
}

std::optional<EditForm> DeleteTrackCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    return EditForm{{{"tracks.delete", editParams({{"trackId", trackId_}})}},
                    {tracksRestoreOperation(stored_)}};
}

void deleteTracks(const std::vector<TrackId>& trackIds) {
    std::vector<TrackId> deletable;
    std::ranges::copy_if(trackIds, std::back_inserter(deletable),
                         [](TrackId id) { return id != MASTER_TRACK_ID; });
    if (deletable.empty())
        return;

    auto& undo = UndoManager::getInstance();
    if (deletable.size() > 1)
        undo.beginCompoundOperation("Delete Tracks");
    for (auto id : deletable)
        undo.executeCommand(std::make_unique<DeleteTrackCommand>(id));
    if (deletable.size() > 1)
        undo.endCompoundOperation();
}

void moveTracksToPlace(const std::vector<TrackId>& trackIds, TrackId parentId, TrackId beforeId) {
    auto& tracks = TrackManager::getInstance();
    auto& undo = UndoManager::getInstance();
    CompoundOperationScope scope("Move Tracks");

    for (const auto trackId : trackIds) {
        const auto* track = tracks.getTrack(trackId);
        if (track == nullptr)
            continue;

        if (parentId != INVALID_TRACK_ID) {
            if (track->parentId != parentId)
                undo.executeCommand(std::make_unique<AddTrackToGroupCommand>(trackId, parentId));
            undo.executeCommand(std::make_unique<MoveChildWithinGroupCommand>(trackId, beforeId));
            continue;
        }

        if (track->hasParent())
            undo.executeCommand(std::make_unique<RemoveTrackFromGroupCommand>(trackId));

        int index =
            beforeId != INVALID_TRACK_ID ? tracks.getTrackIndex(beforeId) : tracks.getNumTracks();
        if (tracks.getTrackIndex(trackId) < index)
            --index;
        undo.executeCommand(std::make_unique<MoveTrackToIndexCommand>(trackId, index));
    }
}

// Index 0 of the track list shows second, right after the chord track that leads
// every view, wherever the chord track itself sits in the list.
static constexpr int kSeparatorAfterChordIndex = 0;

void addChordTrackFromMenu() {
    if (TrackManager::getInstance().hasChordTrack())
        return;

    auto& undo = UndoManager::getInstance();
    CompoundOperationScope scope("Add Chord Track");
    undo.executeCommand(std::make_unique<CreateTrackCommand>(TrackType::Chord));

    if (Config::getInstance().getSeparatorAfterChordTrack()) {
        auto separator = std::make_unique<CreateTrackCommand>(TrackType::Separator);
        auto* created = separator.get();
        undo.executeCommand(std::move(separator));
        undo.executeCommand(std::make_unique<MoveTrackToIndexCommand>(created->getCreatedTrackId(),
                                                                      kSeparatorAfterChordIndex));
    }
}

TrackId ensureChordTrackWithSeparator() {
    auto& tracks = TrackManager::getInstance();
    const bool isNew = !tracks.hasChordTrack();
    const auto chord = tracks.ensureChordTrack();
    if (isNew && Config::getInstance().getSeparatorAfterChordTrack()) {
        const auto separator = tracks.createTrack("", TrackType::Separator);
        tracks.moveTrack(separator, kSeparatorAfterChordIndex);
    }
    return chord;
}

void deleteTracksFromMenu(TrackId clicked) {
    auto& selection = SelectionManager::getInstance();
    if (!selection.isTrackSelected(clicked)) {
        deleteTracks({clicked});
        return;
    }

    const std::vector<TrackId> selected(selection.getSelectedTracks().begin(),
                                        selection.getSelectedTracks().end());
    deleteTracks(selected);
    selection.clearSelection();
}

// ============================================================================
// DuplicateTrackCommand
// ============================================================================

namespace {
void capturePluginStatesUnder(const std::vector<ChainElement>& elements,
                              const ChainNodePath& chainPath);

/// Reads back the plugins of one track only, not the whole project (#3735).
void captureTrackPluginStates(TrackId trackId) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (track == nullptr)
        return;
    // Copied: a capture writes into the model and can move the track.
    const auto chain = track->chain;
    capturePluginStatesUnder(chain.fxChainElements, ChainNodePath::trackLevel(trackId));
    for (const auto& element : chain.postFxChainElements)
        PluginService::getInstance().capturePluginStateAt(
            ChainNodePath::postFxDevice(trackId, element.device.id));
    for (const auto& element : chain.mixerAnalysisElements)
        PluginService::getInstance().capturePluginStateAt(
            ChainNodePath::mixerAnalysisDevice(trackId, element.device.id));
}
/// The source track's lanes a duplicate gets. A lane on a device is left out when it has no
/// devices.
std::vector<AutomationLaneState> lanesToDuplicate(TrackId sourceTrackId, bool withDevices) {
    std::vector<AutomationLaneState> lanes;
    for (const auto laneId : AutomationManager::getInstance().getLanesForTrack(sourceTrackId)) {
        auto state = readAutomationLane(laneId);
        if (!state)
            continue;
        const auto& path = state->lane.target.devicePath;
        if (!path.isTrackLevel && (!withDevices || path.isPostFx() || path.isMixerAnalysis()))
            continue;
        lanes.push_back(std::move(*state));
    }
    return lanes;
}

/// Whether the lane, clip and point id ranges have room for a copy of @p lanes.
bool canCopyLanes(const std::vector<AutomationLaneState>& lanes) {
    std::size_t clipCount = 0;
    std::size_t pointCount = 0;
    for (const auto& state : lanes) {
        clipCount += state.clips.size();
        pointCount += state.lane.absolutePoints.size();
        for (const auto& clip : state.clips)
            pointCount += clip.points.size();
    }
    auto& automation = AutomationManager::getInstance();
    return automation.idAllocator(IdKind::AutomationLane)
               ->canTake(static_cast<int>(lanes.size())) &&
           automation.idAllocator(IdKind::AutomationClip)->canTake(static_cast<int>(clipCount)) &&
           automation.idAllocator(IdKind::AutomationPoint)->canTake(static_cast<int>(pointCount));
}

/// Address @p lanes to the duplicate and give them fresh lane, clip and point ids.
void readdressLanes(std::vector<AutomationLaneState>& lanes,
                    const TrackManager::DuplicatePathRemap& remap) {
    auto& automation = AutomationManager::getInstance();
    auto& laneIds = *automation.idAllocator(IdKind::AutomationLane);
    auto& clipIds = *automation.idAllocator(IdKind::AutomationClip);
    auto& pointIds = *automation.idAllocator(IdKind::AutomationPoint);
    auto index = static_cast<int>(automation.getLanes().size());
    for (auto& state : lanes) {
        auto& lane = state.lane;
        remap(lane.target.devicePath);
        lane.id = laneIds.take();
        for (auto& point : lane.absolutePoints)
            point.id = pointIds.take();
        lane.clipIds.clear();
        for (auto& clip : state.clips) {
            clip.id = clipIds.take();
            clip.laneId = lane.id;
            for (auto& point : clip.points)
                point.id = pointIds.take();
            lane.clipIds.push_back(clip.id);
        }
        state.index = index++;
    }
}

std::vector<AutomationLaneId> laneIdsOf(const std::vector<AutomationLaneState>& lanes) {
    std::vector<AutomationLaneId> ids;
    for (const auto& state : lanes)
        ids.push_back(state.lane.id);
    return ids;
}
}  // namespace

DuplicateTrackCommand::DuplicateTrackCommand(TrackId sourceTrackId, bool duplicateContent,
                                             bool duplicateDevices)
    : sourceTrackId_(sourceTrackId),
      duplicateContent_(duplicateContent),
      duplicateDevices_(duplicateDevices) {}

void DuplicateTrackCommand::execute() {
    auto& trackManager = TrackManager::getInstance();
    auto& clipManager = ClipManager::getInstance();

    // A redo puts back what the first run made rather than duplicating again:
    // duplicating again allocates a fresh TrackId and fresh device, rack and
    // chain ids, so undo followed by redo would leave a different project than
    // the one the undo took away (#2229).
    if (executed_) {
        if (duplicatedTrackId_ == INVALID_TRACK_ID)
            return;
        trackManager.restoreTrack(storedTrack_, storedPosition_);
        for (const auto& clip : storedClips_)
            clipManager.restoreClip(clip);
        applyAutomationStates(storedLanes_, {});
        return;
    }

    // Capture current plugin state so the duplicate gets the source's live settings.
    // Skipped when we're stripping the FX chain anyway — nothing to carry over.
    if (duplicateDevices_)
        captureTrackPluginStates(sourceTrackId_);

    // Automation is content: it comes with the clips. Checked first, so a copy never lacks it.
    auto lanes = duplicateContent_ ? lanesToDuplicate(sourceTrackId_, duplicateDevices_)
                                   : std::vector<AutomationLaneState>{};
    if (!canCopyLanes(lanes))
        return;

    TrackManager::DuplicatePathRemap remapPath;
    duplicatedTrackId_ = trackManager.duplicateTrack(sourceTrackId_, duplicateDevices_, &remapPath);

    if (duplicateContent_ && duplicatedTrackId_ != INVALID_TRACK_ID) {
        auto clipIds = clipManager.getClipsOnTrack(sourceTrackId_);
        const double projectBpm = ProjectManager::getInstance().getCurrentProjectInfo().tempo;
        const double bpm = isValidBpm(projectBpm) ? projectBpm : DEFAULT_BPM;
        for (auto clipId : clipIds) {
            const auto* clip = clipManager.getClip(clipId);
            if (clip) {
                clipManager.duplicateClipAtBeats(clipId, clip->placement.startBeat,
                                                 duplicatedTrackId_, bpm);
            }
        }
    }

    if (duplicatedTrackId_ != INVALID_TRACK_ID && !lanes.empty()) {
        readdressLanes(lanes, remapPath);
        applyAutomationStates(lanes, {});
    }

    // What it made, so a redo can make exactly that again.
    if (const auto* made = trackManager.getTrack(duplicatedTrackId_)) {
        storedTrack_ = *made;
        storedPosition_ = trackManager.restorePositionOf(duplicatedTrackId_);
        storedClips_.clear();
        for (auto clipId : clipManager.getClipsOnTrack(duplicatedTrackId_))
            if (const auto* clip = clipManager.getClip(clipId))
                storedClips_.push_back(*clip);
        storedLanes_.clear();
        for (const auto laneId :
             AutomationManager::getInstance().getLanesForTrack(duplicatedTrackId_))
            if (auto lane = readAutomationLane(laneId))
                storedLanes_.push_back(std::move(*lane));
    }

    executed_ = true;
    DBG("UNDO: Duplicated track " << sourceTrackId_ << " -> " << duplicatedTrackId_);
}

void DuplicateTrackCommand::undo() {
    if (!executed_ || duplicatedTrackId_ == INVALID_TRACK_ID) {
        return;
    }

    applyAutomationStates({}, laneIdsOf(storedLanes_));

    // Delete all clips on the duplicated track before deleting the track
    auto& clipManager = ClipManager::getInstance();
    const auto clipIds = clipManager.getClipsOnTrack(duplicatedTrackId_);
    for (auto clipId : clipIds) {
        clipManager.deleteClip(clipId);
    }

    TrackManager::getInstance().deleteTrack(duplicatedTrackId_);
    DBG("UNDO: Undid duplicate track " << duplicatedTrackId_);
}

std::optional<EditForm> DuplicateTrackCommand::editForm() const {
    if (!executed_ || duplicatedTrackId_ == INVALID_TRACK_ID)
        return EditForm{};
    auto form = trackCreationForm(
        {duplicatedTrackId_, {{storedTrack_, storedPosition_, storedClips_}}, {}});
    form.append(automationStatesForm({}, storedLanes_));
    return form;
}

// ============================================================================
// AddDeviceToTrackCommand
// ============================================================================

AddDeviceToTrackCommand::AddDeviceToTrackCommand(TrackId trackId, DeviceInfo device)
    : trackId_(trackId), device_(std::move(device)) {}

void AddDeviceToTrackCommand::execute() {
    auto& trackManager = TrackManager::getInstance();
    if (isRackDevice(device_)) {
        createdRackId_ = trackManager.addRackDevice(ChainNodePath::trackLevel(trackId_), device_,
                                                    std::numeric_limits<int>::max());
        executed_ = createdRackId_ != INVALID_RACK_ID;
        const auto rackPath = ChainNodePath::rack(trackId_, createdRackId_);
        if (const auto* rack = executed_ ? trackManager.getRackByPath(rackPath) : nullptr) {
            materialised_ = makeRackElement(*rack);
            index_ = trackManager.getChainElementIndex(rackPath);
        }
        return;
    }
    createdDeviceId_ = trackManager.addDeviceToTrack(trackId_, device_);
    executed_ = (createdDeviceId_ != INVALID_DEVICE_ID);
    const auto devicePath = ChainNodePath::topLevelDevice(trackId_, createdDeviceId_);
    if (const auto* added = executed_ ? trackManager.getDeviceInChainByPath(devicePath) : nullptr) {
        materialised_ = makeDeviceElement(*added);
        index_ = trackManager.getChainElementIndex(devicePath);
    }
    DBG("UNDO: Added device to track " << trackId_ << " (deviceId=" << createdDeviceId_ << ")");
}

std::optional<EditForm> AddDeviceToTrackCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    if (index_ < 0)
        return std::nullopt;
    ChainNodePath mainChain;
    mainChain.trackId = trackId_;
    return additionForm(mainChain, materialised_, index_);
}

void AddDeviceToTrackCommand::undo() {
    if (executed_ && createdRackId_ != INVALID_RACK_ID) {
        TrackManager::getInstance().removeRackFromTrack(trackId_, createdRackId_);
        return;
    }
    if (!executed_ || createdDeviceId_ == INVALID_DEVICE_ID) {
        return;
    }

    TrackManager::getInstance().removeDeviceFromTrack(trackId_, createdDeviceId_);
    DBG("UNDO: Removed device " << createdDeviceId_ << " from track " << trackId_);
}

// ============================================================================
// MoveChainElementCommand
// ============================================================================

MoveChainElementCommand::MoveChainElementCommand(ChainNodePath sourceElementPath,
                                                 ChainNodePath destinationChainPath,
                                                 int insertIndex)
    : sourceElementPath_(std::move(sourceElementPath)),
      destinationChainPath_(std::move(destinationChainPath)),
      insertIndex_(insertIndex) {}

ChainNodePath MoveChainElementCommand::buildMovedPath(
    const ChainNodePath& destinationChainPath) const {
    if (sourceType_ == ChainStepType::Device) {
        if (destinationChainPath.steps.empty())
            return ChainNodePath::topLevelDevice(destinationChainPath.trackId, sourceId_);
        return destinationChainPath.withDevice(sourceId_);
    }

    return destinationChainPath.withRack(sourceId_);
}

void MoveChainElementCommand::execute() {
    auto& tm = TrackManager::getInstance();

    if (sourceElementPath_.topLevelDeviceId != INVALID_DEVICE_ID) {
        sourceType_ = ChainStepType::Device;
        sourceId_ = sourceElementPath_.topLevelDeviceId;
        undoChainPath_ = {};
        undoChainPath_.trackId = sourceElementPath_.trackId;
    } else if (!sourceElementPath_.steps.empty() &&
               (sourceElementPath_.steps.back().type == ChainStepType::Device ||
                sourceElementPath_.steps.back().type == ChainStepType::Rack)) {
        sourceType_ = sourceElementPath_.steps.back().type;
        sourceId_ = sourceElementPath_.steps.back().id;
        undoChainPath_ = sourceElementPath_;
        undoChainPath_.steps.pop_back();
    } else {
        executed_ = false;
        return;
    }

    undoIndex_ = tm.getChainElementIndex(sourceElementPath_);
    if (undoIndex_ < 0) {
        executed_ = false;
        return;
    }

    executed_ = tm.moveChainElement(sourceElementPath_, destinationChainPath_, insertIndex_);
    if (executed_) {
        movedElementPath_ = buildMovedPath(destinationChainPath_);
        undoDropIndex_ = dropIndexForHome(tm, movedElementPath_, undoChainPath_, undoIndex_);
    }
}

std::optional<EditForm> MoveChainElementCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    auto forward = placeElementOperation(sourceElementPath_, destinationChainPath_, insertIndex_);
    auto inverse = placeElementOperation(movedElementPath_, undoChainPath_, undoDropIndex_);
    if (!forward || !inverse)
        return std::nullopt;
    return EditForm{{std::move(*forward)}, {std::move(*inverse)}};
}

void MoveChainElementCommand::undo() {
    if (!executed_)
        return;

    auto& tm = TrackManager::getInstance();
    tm.moveChainElement(movedElementPath_, undoChainPath_,
                        dropIndexForHome(tm, movedElementPath_, undoChainPath_, undoIndex_));
}

// ============================================================================
// MoveChainElementsCommand
// ============================================================================

MoveChainElementsCommand::MoveChainElementsCommand(std::vector<ChainNodePath> sourceElementPaths,
                                                   ChainNodePath destinationChainPath,
                                                   int insertIndex)
    : sourceElementPaths_(std::move(sourceElementPaths)),
      destinationChainPath_(std::move(destinationChainPath)),
      insertIndex_(insertIndex) {}

void MoveChainElementsCommand::execute() {
    auto& tm = TrackManager::getInstance();
    std::vector<MovedElementRecord> records;
    records.reserve(sourceElementPaths_.size());

    for (const auto& path : sourceElementPaths_) {
        if (!path.isValid())
            continue;

        ChainStepType type = ChainStepType::Device;
        int id = INVALID_DEVICE_ID;
        if (!describeChainElementPath(path, type, id))
            continue;

        const auto parentPath = parentChainOf(path);
        const int index = tm.getChainElementIndex(path);
        if (index < 0)
            continue;

        const auto namesSameElement = [type, id](const auto& record) {
            return record.type == type && record.id == id;
        };
        if (std::ranges::any_of(records, namesSameElement))
            continue;

        records.push_back({path, parentPath, index, type, id});
    }

    std::ranges::stable_sort(records, byParentThenIndex);

    commands_.clear();
    commands_.reserve(records.size());
    movedElements_.clear();
    movedElements_.reserve(records.size());
    executed_ = false;

    int offset = 0;
    for (const auto& record : records) {
        auto command = std::make_unique<MoveChainElementCommand>(
            record.originalPath, destinationChainPath_, insertIndex_ + offset);
        command->execute();
        if (command->didMove()) {
            executed_ = true;
            ++offset;
            movedElements_.push_back(record);
            commands_.push_back(std::move(command));
        }
    }
}

std::optional<EditForm> MoveChainElementsCommand::editForm() const {
    EditForm form;
    for (const auto& command : commands_) {
        auto part = command->editForm();
        if (!part)
            return std::nullopt;
        form.append(std::move(*part));
    }
    return form;
}

void MoveChainElementsCommand::undo() {
    if (!executed_)
        return;

    auto& tm = TrackManager::getInstance();
    auto records = movedElements_;
    std::ranges::stable_sort(records, byParentThenIndex);

    auto restoreRecord = [&tm](const auto& record) {
        auto currentPath = findChainElementPath(tm, record.type, record.id);
        if (!currentPath.isValid())
            return;

        if (parentChainOf(currentPath) == record.originalParentPath &&
            tm.getChainElementIndex(currentPath) == record.originalIndex)
            return;

        tm.moveChainElement(
            currentPath, record.originalParentPath,
            dropIndexForHome(tm, currentPath, record.originalParentPath, record.originalIndex));
    };

    for (auto chunk : records | std::views::chunk_by(sameParent)) {
        const auto originalIndexOf = [](const auto& record) { return record.originalIndex; };
        const auto lowestOriginal = std::ranges::min_element(chunk, {}, originalIndexOf);

        int minCurrentIndex = std::numeric_limits<int>::max();
        bool allStillInOriginalContainer = true;
        for (const auto& record : chunk) {
            const auto currentPath = findChainElementPath(tm, record.type, record.id);
            if (!currentPath.isValid() || parentChainOf(currentPath) != record.originalParentPath) {
                allStillInOriginalContainer = false;
                break;
            }

            const int currentIndex = tm.getChainElementIndex(currentPath);
            if (currentIndex >= 0)
                minCurrentIndex = std::min(minCurrentIndex, currentIndex);
        }

        // The chunk sits earlier than it started, so restoring front-first
        // would push each element past the one before it.
        const bool restoreFromBack = allStillInOriginalContainer &&
                                     lowestOriginal != std::ranges::end(chunk) &&
                                     minCurrentIndex < lowestOriginal->originalIndex;
        if (restoreFromBack) {
            for (const auto& record : chunk | std::views::reverse)
                restoreRecord(record);
        } else {
            for (const auto& record : chunk)
                restoreRecord(record);
        }
    }
}

// ============================================================================
// PasteChainElementsCommand
// ============================================================================

PasteChainElementsCommand::PasteChainElementsCommand(ChainNodePath destinationChainPath,
                                                     std::vector<ChainElement> elements,
                                                     int insertIndex)
    : destinationChainPath_(std::move(destinationChainPath)),
      templateElements_(std::move(elements)),
      insertIndex_(insertIndex) {}

void PasteChainElementsCommand::execute() {
    auto& tm = TrackManager::getInstance();
    const bool replaying = !materialised_.empty();

    // A redo replays what the first run produced, ids and all. Re-copying the
    // template would re-key it, giving every pasted device a fresh id and
    // orphaning the links, automation lanes and aliases made against the first
    // paste -- the same reason the removal commands restore under the id the
    // device had (#2221).
    auto elements =
        replaying ? deepCopyChainElements(materialised_) : deepCopyChainElements(templateElements_);
    const int elementCount = static_cast<int>(elements.size());

    // The index the insert will actually use, taken against the destination as
    // it is NOW. `insertChainElementsByPath()` clamps against the pre-insertion
    // size, so reading it back afterwards against the larger list would start
    // the bookkeeping past what was inserted: a stale or out-of-range index
    // recorded some of the pasted elements, or none, and undo then left them
    // behind while redo pasted another copy (#2221).
    const auto* destinationBefore =
        destinationChainPath_.steps.empty() ? nullptr : tm.getChainByPath(destinationChainPath_);
    const auto* trackBefore = tm.getTrack(destinationChainPath_.trackId);
    // A top-level path counts the track's own chain, a nested one counts the
    // chain it names. Either can be gone, which counts the same as empty.
    const int destinationSizeBefore = [&]() -> int {
        if (!destinationChainPath_.steps.empty()) {
            return destinationBefore != nullptr
                       ? static_cast<int>(destinationBefore->elements.size())
                       : 0;
        }
        return trackBefore != nullptr ? static_cast<int>(trackBefore->chain.fxChainElements.size())
                                      : 0;
    }();
    const int requestedIndex = std::clamp(insertIndex_, 0, destinationSizeBefore);
    insertedAt_ = requestedIndex;

    executed_ = tm.insertChainElementsByPath(destinationChainPath_, std::move(elements),
                                             requestedIndex, !replaying);
    insertedPaths_.clear();
    if (!executed_)
        return;

    const auto* track = tm.getTrack(destinationChainPath_.trackId);
    if (!track)
        return;

    // By path rather than by extracted ids: the destination can be nested to any
    // depth, and it can be a pad chain, whose owner step is a DeviceId that no
    // rack lookup answers to (#2219).
    const auto* destinationChain =
        destinationChainPath_.steps.empty() ? nullptr : tm.getChainByPath(destinationChainPath_);
    if (!destinationChainPath_.steps.empty() && destinationChain == nullptr)
        return;

    const auto& destinationElements = destinationChainPath_.steps.empty()
                                          ? track->chain.fxChainElements
                                          : destinationChain->elements;
    // `requestedIndex` is already the effective one, so the inserted elements are
    // exactly [start, start + elementCount).
    const int start = requestedIndex;
    for (int i = 0; i < elementCount && start + i < static_cast<int>(destinationElements.size());
         ++i) {
        const auto& element = destinationElements[static_cast<size_t>(start) + i];
        if (isDevice(element)) {
            const auto deviceId = getDevice(element).id;
            insertedPaths_.push_back(
                destinationChainPath_.steps.empty()
                    ? ChainNodePath::topLevelDevice(destinationChainPath_.trackId, deviceId)
                    : destinationChainPath_.withDevice(deviceId));
        } else if (isRack(element)) {
            insertedPaths_.push_back(destinationChainPath_.withRack(getRack(element).id));
        }

        if (!replaying)
            materialised_.push_back(deepCopyElement(element));
    }
}

std::optional<EditForm> PasteChainElementsCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    EditForm form;
    for (std::size_t i = 0; i < materialised_.size(); ++i) {
        auto part = additionForm(destinationChainPath_, materialised_[i],
                                 insertedAt_ + static_cast<int>(i));
        if (!part)
            return std::nullopt;
        form.append(std::move(*part));
    }
    return form;
}

void PasteChainElementsCommand::undo() {
    auto& tm = TrackManager::getInstance();
    for (auto& insertedPath : std::views::reverse(insertedPaths_)) {
        if (insertedPath.getType() == ChainNodeType::TopLevelDevice ||
            insertedPath.getType() == ChainNodeType::Device)
            tm.removeDeviceFromChainByPath(insertedPath);
        else if (insertedPath.getType() == ChainNodeType::Rack)
            tm.removeRackFromChainByPath(insertedPath);
    }
}

// ============================================================================
// WrapChainElementsInRackCommand
// ============================================================================

WrapChainElementsInRackCommand::WrapChainElementsInRackCommand(
    std::vector<ChainNodePath> sourceElementPaths, juce::String rackName, RackId rackId,
    ChainId chainId)
    : sourceElementPaths_(std::move(sourceElementPaths)),
      rackName_(std::move(rackName)),
      rackId_(rackId),
      chainId_(chainId) {}

void WrapChainElementsInRackCommand::execute() {
    auto& tm = TrackManager::getInstance();
    if (sourceElementPaths_.empty()) {
        executed_ = false;
        return;
    }

    sourceChainPath_ = parentChainOf(sourceElementPaths_.front());
    sourceIndex_ = std::numeric_limits<int>::max();
    sourceIndices_.clear();
    for (const auto& path : sourceElementPaths_) {
        if (parentChainOf(path) != sourceChainPath_) {
            executed_ = false;
            return;
        }

        const int index = tm.getChainElementIndex(path);
        if (index >= 0) {
            sourceIndex_ = std::min(sourceIndex_, index);
            sourceIndices_.push_back(index);
        }
    }
    // Ascending, which is the order the wrap itself puts them in the rack, so an
    // index and a child line up.
    std::sort(sourceIndices_.begin(), sourceIndices_.end());
    if (sourceIndex_ == std::numeric_limits<int>::max()) {
        executed_ = false;
        return;
    }

    // A redo reuses the ids the first run allocated, so undo followed by redo
    // leaves the rack with the identity it had rather than a fresh one (#2221).
    const auto newRackId =
        tm.wrapChainElementsInRack(sourceElementPaths_, rackName_, rackId_, chainId_);
    rackId_ = newRackId;
    executed_ = rackId_ != INVALID_RACK_ID;

    if (executed_) {
        auto rackPath = sourceChainPath_.withRack(rackId_);
        if (auto* rack = tm.getRackByPath(rackPath); rack != nullptr && !rack->chains.empty())
            chainId_ = rack->chains.front().id;
    }

    // What undo will do, as it would do it from here: each child to its home, then the rack.
    unwrap_.reset();
    const auto rackPath = sourceChainPath_.withRack(rackId_);
    const auto* rack = executed_ ? tm.getRackByPath(rackPath) : nullptr;
    if (rack == nullptr || rack->chains.empty())
        return;
    const auto chainPath = rackPath.withChain(chainId_);
    std::vector<EditOperation> unwrap;
    int rackIndex = sourceIndex_;
    const auto& children = rack->chains.front().elements;
    for (std::size_t i = 0; i < children.size(); ++i) {
        const int home =
            i < sourceIndices_.size() ? sourceIndices_[i] : sourceIndex_ + static_cast<int>(i);
        const int target = home <= rackIndex ? home : home + 1;
        auto place =
            placeElementOperation(elementPathIn(chainPath, children[i]), sourceChainPath_, target);
        if (!place)
            return;
        unwrap.push_back(std::move(*place));
        if (target <= rackIndex)
            ++rackIndex;
    }
    auto removal = elementRemovalOperation(rackPath);
    if (!removal)
        return;
    unwrap.push_back(std::move(*removal));
    unwrap_ = std::move(unwrap);
}

std::optional<EditForm> WrapChainElementsInRackCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    if (!unwrap_)
        return std::nullopt;
    juce::Array<juce::var> paths;
    for (const auto& path : sourceElementPaths_) {
        const auto param = devicePathParam(path);
        if (param.isVoid() || path.isPadOwned())
            return std::nullopt;
        paths.add(param);
    }
    return EditForm{{{"racks.wrap", editParams({{"elementPaths", paths},
                                                {"name", rackName_},
                                                {"rackId", rackId_},
                                                {"chainId", chainId_}})}},
                    *unwrap_};
}

void WrapChainElementsInRackCommand::undo() {
    if (!executed_ || rackId_ == INVALID_RACK_ID || chainId_ == INVALID_CHAIN_ID)
        return;

    auto& tm = TrackManager::getInstance();
    auto rackPath = sourceChainPath_.withRack(rackId_);
    auto* rack = tm.getRackByPath(rackPath);
    if (!rack || rack->chains.empty())
        return;

    auto chainPath = rackPath.withChain(chainId_);
    std::vector<ChainNodePath> childPaths;
    for (const auto& element : rack->chains.front().elements) {
        if (isDevice(element))
            childPaths.push_back(chainPath.withDevice(getDevice(element).id));
        else if (isRack(element))
            childPaths.push_back(chainPath.withRack(getRack(element).id));
    }

    // Each child goes back to the index it came from, not to a run starting at
    // the lowest one: a selection can have gaps, and closing them reorders the
    // chain (#2221).
    //
    // The rack is still standing while they move, occupying one slot at
    // `rackIndex`, so a child whose home is past it aims one higher and lands
    // right when the rack goes. `rackIndex` rises as children are put in front
    // of it.
    int rackIndex = sourceIndex_;
    for (std::size_t i = 0; i < childPaths.size(); ++i) {
        const int home =
            i < sourceIndices_.size() ? sourceIndices_[i] : sourceIndex_ + static_cast<int>(i);
        const int target = home <= rackIndex ? home : home + 1;
        tm.moveChainElement(childPaths[i], sourceChainPath_, target);
        if (target <= rackIndex)
            ++rackIndex;
    }

    tm.removeRackFromChainByPath(rackPath);
}

// ============================================================================
// SetMacroNameCommand / SetModNameCommand
// ============================================================================

SetMacroNameCommand::SetMacroNameCommand(ChainNodePath path, int macroIndex, juce::String newName)
    : path_(std::move(path)), macroIndex_(macroIndex), newName_(std::move(newName)) {
    const auto& trackManager = TrackManager::getInstance();
    auto node = trackManager.resolveChainNode(path_);
    if (!node.valid() || node.macros == nullptr || macroIndex_ < 0 ||
        macroIndex_ >= static_cast<int>(node.macros->size()))
        return;

    oldName_ = (*node.macros)[static_cast<size_t>(macroIndex_)].name;
    valid_ = true;
}

void SetMacroNameCommand::execute() {
    applyName(newName_);
}

void SetMacroNameCommand::undo() {
    applyName(oldName_);
}

std::optional<EditForm> SetMacroNameCommand::editForm() const {
    if (!valid_)
        return EditForm{};
    const auto path = devicePathParam(path_);
    if (path.isVoid())
        return std::nullopt;
    return setterForm(
        "macros.setName",
        editParams({{"devicePath", path}, {"macroIndex", macroIndex_}, {"name", newName_}}),
        editParams({{"devicePath", path}, {"macroIndex", macroIndex_}, {"name", oldName_}}));
}

void SetMacroNameCommand::applyName(const juce::String& name) {
    if (!valid_)
        return;

    TrackManager::getInstance().setMacroName(path_, macroIndex_, name);
    TrackManager::getInstance().notifyModulationNamesChanged(path_.trackId);
}

SetModNameCommand::SetModNameCommand(ChainNodePath path, int modIndex, juce::String newName)
    : path_(std::move(path)), modIndex_(modIndex), newName_(std::move(newName)) {
    const auto& trackManager = TrackManager::getInstance();
    auto node = trackManager.resolveChainNode(path_);
    if (!node.valid() || node.mods == nullptr || modIndex_ < 0 ||
        modIndex_ >= static_cast<int>(node.mods->size()))
        return;

    oldName_ = (*node.mods)[static_cast<size_t>(modIndex_)].name;
    valid_ = true;
}

void SetModNameCommand::execute() {
    applyName(newName_);
}

void SetModNameCommand::undo() {
    applyName(oldName_);
}

std::optional<EditForm> SetModNameCommand::editForm() const {
    if (!valid_)
        return EditForm{};
    const auto path = devicePathParam(path_);
    if (path.isVoid())
        return std::nullopt;
    return setterForm(
        "mods.setName",
        editParams({{"devicePath", path}, {"modIndex", modIndex_}, {"name", newName_}}),
        editParams({{"devicePath", path}, {"modIndex", modIndex_}, {"name", oldName_}}));
}

SetModCurveCommand::SetModCurveCommand(ChainNodePath ownerPath, int modIndex,
                                       CurvePreset beforePreset,
                                       std::vector<CurvePointData> beforePoints,
                                       CurvePreset afterPreset,
                                       std::vector<CurvePointData> afterPoints,
                                       juce::String description)
    : ownerPath_(std::move(ownerPath)),
      modIndex_(modIndex),
      beforePreset_(beforePreset),
      beforePoints_(std::move(beforePoints)),
      afterPreset_(afterPreset),
      afterPoints_(std::move(afterPoints)),
      description_(std::move(description)) {}

void SetModCurveCommand::execute() {
    TrackManager::getInstance().setModCurveState(ownerPath_, modIndex_, afterPreset_, afterPoints_);
}

void SetModCurveCommand::undo() {
    TrackManager::getInstance().setModCurveState(ownerPath_, modIndex_, beforePreset_,
                                                 beforePoints_);
}

std::optional<EditForm> SetModCurveCommand::editForm() const {
    const auto path = devicePathParam(ownerPath_);
    if (path.isVoid())
        return std::nullopt;
    const auto curve = [&](CurvePreset preset, const std::vector<CurvePointData>& points) {
        juce::Array<juce::var> written;
        for (const auto& point : points)
            written.add(ProjectSerializer::serializeCurvePointData(point));
        return editParams({{"devicePath", path},
                           {"modIndex", modIndex_},
                           {"preset", static_cast<int>(preset)},
                           {"points", written}});
    };
    return setterForm("mods.setCurve", curve(afterPreset_, afterPoints_),
                      curve(beforePreset_, beforePoints_));
}

EditModArticulationsCommand::EditModArticulationsCommand(ChainNodePath ownerPath, int modIndex,
                                                         Change change, Change undo,
                                                         juce::String description)
    : ownerPath_(std::move(ownerPath)),
      modIndex_(modIndex),
      change_(std::move(change)),
      undo_(std::move(undo)),
      description_(std::move(description)) {}

void EditModArticulationsCommand::execute() {
    TrackManager::getInstance().editModArticulations(ownerPath_, modIndex_, change_);
}

void EditModArticulationsCommand::undo() {
    TrackManager::getInstance().editModArticulations(ownerPath_, modIndex_, undo_);
}

void SetModNameCommand::applyName(const juce::String& name) {
    if (!valid_)
        return;

    TrackManager::getInstance().setModName(path_, modIndex_, name);
    TrackManager::getInstance().notifyModulationNamesChanged(path_.trackId);
}

// ============================================================================
// CreateTrackWithDeviceCommand
// ============================================================================

CreateTrackWithDeviceCommand::CreateTrackWithDeviceCommand(juce::String trackName, TrackType type,
                                                           DeviceInfo device)
    : trackName_(std::move(trackName)), type_(type), device_(std::move(device)) {}

void CreateTrackWithDeviceCommand::execute() {
    auto& trackManager = TrackManager::getInstance();
    if (made_) {
        restoreTracks(*made_);
        executed_ = true;
        return;
    }

    createdTrackId_ = trackManager.createTrack(trackName_, type_);
    if (createdTrackId_ == INVALID_TRACK_ID) {
        return;
    }

    createdDeviceId_ = trackManager.addDeviceToTrack(createdTrackId_, device_);
    trackManager.setSelectedTrack(createdTrackId_);

    // createTrack() built the header before the device existed, and adding the
    // device only fires trackDevicesChanged (which does not re-run the
    // type/routing-dependent header setup). Rebuild now so the new track's
    // header is correct immediately instead of only after a view switch.
    trackManager.notifyTracksChanged();

    executed_ = true;
    made_ = TrackRestore{createdTrackId_, collectTrackSubtree(createdTrackId_), {}};
    DBG("UNDO: Created track " << createdTrackId_ << " with device " << createdDeviceId_);
}

void CreateTrackWithDeviceCommand::undo() {
    if (!executed_ || createdTrackId_ == INVALID_TRACK_ID) {
        return;
    }

    // Remove the device first
    if (createdDeviceId_ != INVALID_DEVICE_ID) {
        TrackManager::getInstance().removeDeviceFromTrack(createdTrackId_, createdDeviceId_);
    }

    // Delete all clips on this track before deleting the track
    auto& clipManager = ClipManager::getInstance();
    auto clipIds = clipManager.getClipsOnTrack(createdTrackId_);
    for (auto clipId : clipIds) {
        clipManager.deleteClip(clipId);
    }

    TrackManager::getInstance().deleteTrack(createdTrackId_);
    DBG("UNDO: Undid create track with device " << createdTrackId_);
}

std::optional<EditForm> CreateTrackWithDeviceCommand::editForm() const {
    return made_ ? trackCreationForm(*made_) : EditForm{};
}

// ============================================================================
// Path-based device commands
// ============================================================================

namespace {

/// Flush every live plugin under @p chainPath into the model before it is taken
/// out, so an undo restores the subtree as it sounded rather than as it was
/// assembled. A Drum Grid's pads ride along in its own state (#2207), so the
/// grid device itself is the whole capture for them.
void capturePluginStatesUnder(const std::vector<ChainElement>& elements,
                              const ChainNodePath& chainPath) {
    for (const auto& element : elements) {
        if (isDevice(element)) {
            PluginService::getInstance().capturePluginStateAt(
                chainPath.withDevice(magda::getDevice(element).id));
            continue;
        }

        if (!isRack(element))
            continue;

        const auto& rack = magda::getRack(element);
        const auto rackPath = chainPath.withRack(rack.id);
        for (const auto& chain : rack.chains)
            capturePluginStatesUnder(chain.elements, rackPath.withChain(chain.id));
    }
}

}  // namespace

AddDeviceByPathCommand::AddDeviceByPathCommand(ChainNodePath parentPath, DeviceInfo device,
                                               int insertIndex)
    : parentPath_(std::move(parentPath)), device_(std::move(device)), insertIndex_(insertIndex) {}

void AddDeviceByPathCommand::execute() {
    auto& tm = TrackManager::getInstance();

    // A redo puts back what the first run made rather than adding again. Every
    // add path stamps a fresh DeviceId, so a second run would hand the device a
    // different identity and orphan every automation lane, macro link and alias
    // named against the first one -- the reason paste and wrap replay what they
    // materialised (#2228, #2232).
    if (executed_ && createdDevicePath_.isValid()) {
        if (createdDevicePath_.isPostFx() || createdDevicePath_.isMixerAnalysis()) {
            tm.insertFlatSectionDeviceByPath(createdDevicePath_, materialised_, insertIndex_);
            return;
        }

        std::vector<ChainElement> elements;
        elements.push_back(makeDeviceElement(materialised_));
        tm.insertChainElementsByPath(createdDevicePath_.parentChain(), std::move(elements),
                                     insertIndex_, /*reassignIds=*/false);
        return;
    }

    const bool postFx = parentPath_.isPostFx();
    if (postFx || parentPath_.isMixerAnalysis()) {
        // The two flat sections hold bare devices in their own list; neither of
        // the chain adds can reach one, so adding an analyzer stayed off the
        // undo stack entirely.
        if (postFx)
            createdDeviceId_ =
                insertIndex_ >= 0 ? tm.addDeviceToPostFx(parentPath_.trackId, device_, insertIndex_)
                                  : tm.addDeviceToPostFx(parentPath_.trackId, device_);
        else
            createdDeviceId_ = tm.addDeviceToMixerAnalysis(parentPath_.trackId, device_);
        if (createdDeviceId_ != INVALID_DEVICE_ID)
            createdDevicePath_ =
                postFx ? ChainNodePath::postFxDevice(parentPath_.trackId, createdDeviceId_)
                       : ChainNodePath::mixerAnalysisDevice(parentPath_.trackId, createdDeviceId_);
    } else if (parentPath_.getType() == ChainNodeType::Track) {
        createdDeviceId_ = insertIndex_ >= 0
                               ? tm.addDeviceToTrack(parentPath_.trackId, device_, insertIndex_)
                               : tm.addDeviceToTrack(parentPath_.trackId, device_);
        if (createdDeviceId_ != INVALID_DEVICE_ID)
            createdDevicePath_ =
                ChainNodePath::topLevelDevice(parentPath_.trackId, createdDeviceId_);
    } else {
        createdDeviceId_ = insertIndex_ >= 0
                               ? tm.addDeviceToChainByPath(parentPath_, device_, insertIndex_)
                               : tm.addDeviceToChainByPath(parentPath_, device_);
        if (createdDeviceId_ != INVALID_DEVICE_ID)
            createdDevicePath_ = parentPath_.withDevice(createdDeviceId_);
    }

    executed_ = createdDeviceId_ != INVALID_DEVICE_ID;
    if (executed_) {
        // Where it actually landed, so a redo restores that index rather than
        // the -1 that meant "append".
        insertIndex_ = tm.getChainElementIndex(createdDevicePath_);
        if (const auto* added = tm.getDeviceInChainByPath(createdDevicePath_))
            materialised_ = *added;
    }
    DBG("UNDO: Added device by path " << parentPath_.toString() << " (deviceId=" << createdDeviceId_
                                      << ")");
}

std::optional<EditForm> AddDeviceByPathCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    return reversedForm(deviceRemovalForm(createdDevicePath_, insertIndex_, materialised_));
}

void AddDeviceByPathCommand::undo() {
    if (!executed_ || !createdDevicePath_.isValid())
        return;
    TrackManager::getInstance().removeDeviceFromChainByPath(createdDevicePath_);
    DBG("UNDO: Removed added device " << createdDeviceId_);
}

ReplaceDeviceByPathCommand::ReplaceDeviceByPathCommand(
    ChainNodePath devicePath, DeviceInfo replacement,
    std::vector<ReferenceTargetMapping> referenceRemaps, std::optional<DeviceInfo> presetState,
    std::optional<juce::File> pluginPresetFile)
    : devicePath_(std::move(devicePath)),
      parentPath_(devicePath_.parentChain()),
      replacement_(std::move(replacement)),
      referenceRemaps_(std::move(referenceRemaps)),
      presetState_(std::move(presetState)),
      pluginPresetFile_(std::move(pluginPresetFile)) {}

void ReplaceDeviceByPathCommand::execute() {
    auto& tm = TrackManager::getInstance();
    const auto* deviceInfo = tm.getDeviceInChainByPath(devicePath_);
    if (deviceInfo == nullptr) {
        executed_ = false;
        return;
    }

    const auto insertMaterialised = [&](const ChainNodePath& path, const DeviceInfo& device) {
        if (path.isPostFx() || path.isMixerAnalysis())
            return tm.insertFlatSectionDeviceByPath(path, device, insertIndex_);
        std::vector<ChainElement> elements;
        elements.push_back(makeDeviceElement(device));
        return tm.insertChainElementsByPath(path.parentChain(), std::move(elements), insertIndex_,
                                            /*reassignIds=*/false);
    };

    // Redo puts back the exact instance the first execution materialised. Put
    // it beside the replaced device before taking it out, so an insertion
    // refusal cannot turn replacement into deletion.
    if (captured_) {
        if (needsPrevious_) {
            PluginService::getInstance().capturePluginStateAt(devicePath_);
            if (const auto* live = tm.getDeviceInChainByPath(devicePath_))
                previousDevice_ = *live;
            needsPrevious_ = false;
        }
        if (!insertMaterialised(replacementPath_, materialisedReplacement_)) {
            executed_ = false;
            return;
        }
        remapReferences(referenceRemaps_);
        tm.removeDeviceFromChainByPath(devicePath_);
        executed_ = tm.getDeviceInChainByPath(replacementPath_) != nullptr &&
                    tm.getDeviceInChainByPath(devicePath_) == nullptr;
        return;
    }

    PluginService::getInstance().capturePluginStateAt(devicePath_);
    deviceInfo = tm.getDeviceInChainByPath(devicePath_);
    if (deviceInfo == nullptr) {
        executed_ = false;
        return;
    }
    previousDevice_ = *deviceInfo;
    insertIndex_ = tm.getChainElementIndex(devicePath_);
    if (insertIndex_ < 0) {
        executed_ = false;
        return;
    }

    DeviceId replacementId = INVALID_DEVICE_ID;
    if (devicePath_.isPostFx()) {
        replacementId = tm.stageFlatSectionReplacement(devicePath_, replacement_, insertIndex_);
        replacementPath_ = ChainNodePath::postFxDevice(devicePath_.trackId, replacementId);
    } else if (devicePath_.isMixerAnalysis()) {
        replacementId = tm.stageFlatSectionReplacement(devicePath_, replacement_, insertIndex_);
        replacementPath_ = ChainNodePath::mixerAnalysisDevice(devicePath_.trackId, replacementId);
    } else if (parentPath_.isPadOwned() && parentPath_.steps.size() == 2) {
        const auto gridPath = tm.findDevicePath(parentPath_.getPadOwnerDeviceId());
        replacementId =
            tm.addDeviceToPad(gridPath, parentPath_.getPadChainId(), replacement_, insertIndex_);
        replacementPath_ = parentPath_.withDevice(replacementId);
    } else if (devicePath_.topLevelDeviceId != INVALID_DEVICE_ID) {
        replacementId = tm.addDeviceToTrack(devicePath_.trackId, replacement_, insertIndex_);
        replacementPath_ = ChainNodePath::topLevelDevice(devicePath_.trackId, replacementId);
    } else {
        replacementId = tm.addDeviceToChainByPath(parentPath_, replacement_, insertIndex_);
        replacementPath_ = parentPath_.withDevice(replacementId);
    }

    const auto rollbackStaged = [&] {
        if (replacementPath_.isValid())
            tm.removeDeviceFromChainByPath(replacementPath_);
        replacementPath_ = {};
        executed_ = false;
    };
    if (replacementId == INVALID_DEVICE_ID ||
        tm.getChainElementIndex(replacementPath_) != insertIndex_) {
        rollbackStaged();
        return;
    }

    // Decode the optional preset on the replacement instance while the old
    // device is still present. A failure removes only this staged device.
    if (presetState_ && !tm.applyDevicePreset(replacementPath_, *presetState_)) {
        rollbackStaged();
        return;
    }
    if (pluginPresetFile_) {
        auto* engine = tm.getAudioEngine();
        if (engine == nullptr ||
            !engine->loadPluginPresetFile(replacementPath_, *pluginPresetFile_)) {
            rollbackStaged();
            return;
        }
    }

    PluginService::getInstance().capturePluginStateAt(replacementPath_);
    const auto* staged = tm.getDeviceInChainByPath(replacementPath_);
    if (staged == nullptr) {
        rollbackStaged();
        return;
    }
    materialisedReplacement_ = *staged;
    for (auto& mapping : referenceRemaps_)
        mapping.to.devicePath = replacementPath_;

    remapReferences(referenceRemaps_);
    tm.removeDeviceFromChainByPath(devicePath_);
    if (tm.getDeviceInChainByPath(devicePath_) != nullptr) {
        remapReferences(reverseMappings(referenceRemaps_));
        rollbackStaged();
        return;
    }

    captured_ = true;
    executed_ = true;
}

namespace {
std::optional<EditOperation> replaceWithOperation(
    const ChainNodePath& devicePath, const ChainNodePath& replacementPath, int index,
    const DeviceInfo& replacement, const std::vector<ReferenceTargetMapping>& remaps) {
    const auto from = devicePathParam(devicePath);
    const auto to = devicePathParam(replacementPath);
    auto written = referenceRemapsParam(remaps);
    if (from.isVoid() || to.isVoid() || !written || devicePath.isPadOwned())
        return std::nullopt;
    return EditOperation{
        "devices.replaceWith",
        editParams({{"devicePath", from},
                    {"replacementPath", to},
                    {"index", index},
                    {"device", ProjectSerializer::serializeDeviceInfo(replacement)},
                    {"referenceRemaps", *written}})};
}
}  // namespace

std::unique_ptr<ReplaceDeviceByPathCommand> ReplaceDeviceByPathCommand::replaying(
    ChainNodePath devicePath, ChainNodePath replacementPath, DeviceInfo replacement, int index,
    std::vector<ReferenceTargetMapping> referenceRemaps) {
    auto command = std::make_unique<ReplaceDeviceByPathCommand>(std::move(devicePath), DeviceInfo{},
                                                                std::move(referenceRemaps));
    command->replacementPath_ = std::move(replacementPath);
    command->materialisedReplacement_ = std::move(replacement);
    command->insertIndex_ = index;
    command->captured_ = true;
    command->needsPrevious_ = true;
    return command;
}

std::optional<EditForm> ReplaceDeviceByPathCommand::editForm() const {
    if (!captured_)
        return EditForm{};
    auto forward = replaceWithOperation(devicePath_, replacementPath_, insertIndex_,
                                        materialisedReplacement_, referenceRemaps_);
    auto inverse = replaceWithOperation(replacementPath_, devicePath_, insertIndex_,
                                        previousDevice_, reverseMappings(referenceRemaps_));
    if (!forward || !inverse)
        return std::nullopt;
    return EditForm{{std::move(*forward)}, {std::move(*inverse)}};
}

void ReplaceDeviceByPathCommand::undo() {
    if (!executed_ || !captured_)
        return;

    auto& tm = TrackManager::getInstance();
    bool restored = false;
    if (devicePath_.isPostFx() || devicePath_.isMixerAnalysis()) {
        restored = tm.insertFlatSectionDeviceByPath(devicePath_, previousDevice_, insertIndex_);
    } else {
        std::vector<ChainElement> elements;
        elements.push_back(makeDeviceElement(previousDevice_));
        restored = tm.insertChainElementsByPath(parentPath_, std::move(elements), insertIndex_,
                                                /*reassignIds=*/false);
    }
    if (!restored)
        return;

    remapReferences(reverseMappings(referenceRemaps_));
    tm.removeDeviceFromChainByPath(replacementPath_);
    executed_ = false;
}

SetDeviceBypassedCommand::SetDeviceBypassedCommand(ChainNodePath devicePath, bool bypassed,
                                                   std::optional<bool> deltaSolo)
    : devicePath_(std::move(devicePath)), bypassed_(bypassed), deltaSolo_(deltaSolo) {}

void SetDeviceBypassedCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    const auto* device = tracks.getDeviceInChainByPath(devicePath_);
    if (device == nullptr) {
        executed_ = false;
        return;
    }

    if (!captured_) {
        previousBypassed_ = device->bypassed;
        previousDeltaSolo_ = device->deltaSolo;
        captured_ = true;
    }
    tracks.setDeviceBypassedByPath(devicePath_, bypassed_);
    if (deltaSolo_ && tracks.getDeviceInChainByPath(devicePath_)->deltaSolo != *deltaSolo_)
        tracks.setDeviceDeltaSoloByPath(devicePath_, *deltaSolo_);
    deltaSoloAfter_ = tracks.getDeviceInChainByPath(devicePath_)->deltaSolo;
    executed_ = true;
}

std::optional<EditForm> SetDeviceBypassedCommand::editForm() const {
    if (!captured_)
        return EditForm{};
    const auto path = devicePathParam(devicePath_);
    if (path.isVoid())
        return std::nullopt;
    return setterForm(
        "devices.setBypassState",
        editParams({{"devicePath", path}, {"bypassed", bypassed_}, {"deltaSolo", deltaSoloAfter_}}),
        editParams({{"devicePath", path},
                    {"bypassed", previousBypassed_},
                    {"deltaSolo", previousDeltaSolo_}}));
}

void SetDeviceBypassedCommand::undo() {
    if (!executed_ || !captured_)
        return;
    auto& tracks = TrackManager::getInstance();
    tracks.setDeviceBypassedByPath(devicePath_, previousBypassed_);
    tracks.setDeviceDeltaSoloByPath(devicePath_, previousDeltaSolo_);
    executed_ = false;
}

SetSidechainConfigCommand::SetSidechainConfigCommand(ChainNodePath ownerPath,
                                                     SidechainConfig sidechain)
    : ownerPath_(std::move(ownerPath)), sidechain_(sidechain) {}

void SetSidechainConfigCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    const SidechainConfig* current = nullptr;
    if (const auto* device = tracks.getDeviceInChainByPath(ownerPath_))
        current = &device->sidechain;
    else if (const auto* rack = tracks.getRackByPath(ownerPath_))
        current = &rack->sidechain;

    if (current == nullptr || *current == sidechain_) {
        executed_ = false;
        return;
    }
    if (!captured_) {
        previous_ = *current;
        captured_ = true;
    }
    executed_ = tracks.setSidechainConfigByPath(ownerPath_, sidechain_);
}

void SetSidechainConfigCommand::undo() {
    if (!executed_ || !captured_)
        return;
    TrackManager::getInstance().setSidechainConfigByPath(ownerPath_, previous_);
    executed_ = false;
}

std::optional<EditForm> SetSidechainConfigCommand::editForm() const {
    if (!captured_)
        return EditForm{};
    const auto path = devicePathParam(ownerPath_);
    if (path.isVoid())
        return std::nullopt;
    return setterForm(
        "sidechains.setConfig",
        editParams({{"ownerPath", path},
                    {"config", ProjectSerializer::serializeSidechainConfig(sidechain_)}}),
        editParams({{"ownerPath", path},
                    {"config", ProjectSerializer::serializeSidechainConfig(previous_)}}));
}

EditInsertCommand::EditInsertCommand(ChainNodePath devicePath, juce::String description,
                                     std::function<void(DeviceInfo&)> edit)
    : devicePath_(std::move(devicePath)),
      description_(std::move(description)),
      edit_(std::move(edit)) {}

void EditInsertCommand::execute() {
    const auto* live = TrackManager::getInstance().getDeviceInChainByPath(devicePath_);
    if (live == nullptr) {
        executed_ = false;
        return;
    }
    // Edited once, so a redo lands the same parameter indices the first run handed out.
    if (!captured_) {
        previousState_ = *live;
        editedState_ = *live;
        edit_(editedState_);
        captured_ = true;
    }
    apply(editedState_);
    executed_ = true;
}

void EditInsertCommand::undo() {
    if (!executed_)
        return;
    apply(previousState_);
    executed_ = false;
}

std::optional<EditForm> EditInsertCommand::editForm() const {
    if (!captured_)
        return EditForm{};
    const auto path = devicePathParam(devicePath_);
    if (path.isVoid())
        return std::nullopt;
    return setterForm(
        "devices.setInsertState",
        editParams({{"devicePath", path},
                    {"device", ProjectSerializer::serializeDeviceInfo(editedState_)}}),
        editParams({{"devicePath", path},
                    {"device", ProjectSerializer::serializeDeviceInfo(previousState_)}}));
}

void EditInsertCommand::apply(const DeviceInfo& state) {
    auto& tracks = TrackManager::getInstance();
    auto* live = tracks.getDeviceInChainByPath(devicePath_);
    if (live == nullptr)
        return;
    // A knob turned since keeps where it was turned to; only what the edit changed goes back.
    auto restored = state;
    for (auto& param : restored.parameters)
        if (const auto* current = live->findParameterByIndex(param.paramIndex))
            param.currentValue = current->currentValue;
    live->parameters = std::move(restored.parameters);
    live->insert = state.insert;
    tracks.notifyDevicePropertyChanged(devicePath_);
}

ApplyDevicePresetCommand::ApplyDevicePresetCommand(ChainNodePath devicePath, DeviceInfo presetState,
                                                   std::vector<std::pair<int, int>> parameterRemaps)
    : devicePath_(std::move(devicePath)),
      presetState_(std::move(presetState)),
      parameterRemaps_(std::move(parameterRemaps)) {}

void ApplyDevicePresetCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    const auto* live = tracks.getDeviceInChainByPath(devicePath_);
    if (live == nullptr) {
        executed_ = false;
        return;
    }

    if (!captured_) {
        previousState_ = *live;
        captured_ = true;
    }

    remapParameterReferences(devicePath_, parameterRemaps_);
    executed_ = tracks.applyDevicePreset(devicePath_, presetState_);
    applied_ = applied_ || executed_;
    if (!executed_) {
        std::vector<std::pair<int, int>> reverse;
        reverse.reserve(parameterRemaps_.size());
        for (const auto& [from, to] : parameterRemaps_)
            reverse.emplace_back(to, from);
        remapParameterReferences(devicePath_, reverse);
    }
}

void ApplyDevicePresetCommand::undo() {
    if (!executed_ || !captured_)
        return;

    std::vector<std::pair<int, int>> reverse;
    reverse.reserve(parameterRemaps_.size());
    for (const auto& [from, to] : parameterRemaps_)
        reverse.emplace_back(to, from);
    remapParameterReferences(devicePath_, reverse);
    TrackManager::getInstance().applyDevicePreset(devicePath_, previousState_);
    executed_ = false;
}

std::optional<EditForm> ApplyDevicePresetCommand::editForm() const {
    if (!applied_)
        return EditForm{};
    const auto path = devicePathParam(devicePath_);
    if (path.isVoid())
        return std::nullopt;
    return setterForm(
        "devices.applyState",
        editParams({{"devicePath", path},
                    {"device", ProjectSerializer::serializeDeviceInfo(presetState_)},
                    {"parameterRemaps", parameterRemapsParam(parameterRemaps_)}}),
        editParams({{"devicePath", path},
                    {"device", ProjectSerializer::serializeDeviceInfo(previousState_)},
                    {"parameterRemaps", parameterRemapsParam(reversedRemaps(parameterRemaps_))}}));
}

ApplyTrackPresetCommand::ApplyTrackPresetCommand(
    TrackId trackId, TrackInfo presetState, std::vector<ReferenceTargetMapping> referenceRemaps)
    : trackId_(trackId),
      presetState_(std::move(presetState)),
      referenceRemaps_(std::move(referenceRemaps)) {}

void ApplyTrackPresetCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    const auto* live = tracks.getTrack(trackId_);
    if (live == nullptr) {
        executed_ = false;
        return;
    }

    if (!captured_) {
        previousState_ = *live;
        captured_ = true;
    }

    remapReferences(referenceRemaps_);
    executed_ = tracks.applyPreparedTrackPreset(trackId_, presetState_);
    applied_ = applied_ || executed_;
    if (!executed_)
        remapReferences(reverseMappings(referenceRemaps_));
}

void ApplyTrackPresetCommand::undo() {
    if (!executed_ || !captured_)
        return;

    remapReferences(reverseMappings(referenceRemaps_));
    TrackManager::getInstance().applyPreparedTrackPreset(trackId_, previousState_);
    executed_ = false;
}

std::optional<EditForm> ApplyTrackPresetCommand::editForm() const {
    if (!applied_)
        return EditForm{};
    auto forward = referenceRemapsParam(referenceRemaps_);
    auto inverse = referenceRemapsParam(reverseMappings(referenceRemaps_));
    if (!forward || !inverse)
        return std::nullopt;
    return setterForm("tracks.applyChainState",
                      editParams({{"trackId", trackId_},
                                  {"track", ProjectSerializer::serializeTrackInfo(presetState_)},
                                  {"referenceRemaps", *forward}}),
                      editParams({{"trackId", trackId_},
                                  {"track", ProjectSerializer::serializeTrackInfo(previousState_)},
                                  {"referenceRemaps", *inverse}}));
}

AddRackByPathCommand::AddRackByPathCommand(ChainNodePath parentPath, juce::String name)
    : parentPath_(std::move(parentPath)), name_(std::move(name)) {
    // A track-level DTO addresses the track itself, while the model's main FX
    // container is the same track id with no node selector.
    parentPath_.isTrackLevel = false;
}

void AddRackByPathCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    if (hasMaterialisedRack_) {
        std::vector<ChainElement> elements;
        elements.push_back(makeRackElement(materialisedRack_));
        executed_ = tracks.insertChainElementsByPath(parentPath_, std::move(elements), insertIndex_,
                                                     /*reassignIds=*/false);
        return;
    }

    createdRackId_ = parentPath_.steps.empty() ? tracks.addRackToTrack(parentPath_.trackId, name_)
                                               : tracks.addRackToChainByPath(parentPath_, name_);
    if (createdRackId_ == INVALID_RACK_ID)
        return;

    createdRackPath_ = parentPath_.withRack(createdRackId_);
    const auto* rack = tracks.getRackByPath(createdRackPath_);
    insertIndex_ = tracks.getChainElementIndex(createdRackPath_);
    if (rack == nullptr || insertIndex_ < 0) {
        tracks.removeRackFromChainByPath(createdRackPath_);
        createdRackId_ = INVALID_RACK_ID;
        return;
    }

    materialisedRack_ = *rack;
    hasMaterialisedRack_ = true;
    executed_ = true;
}

void AddRackByPathCommand::undo() {
    if (!executed_)
        return;
    TrackManager::getInstance().removeRackFromChainByPath(createdRackPath_);
    executed_ = false;
}

std::optional<EditForm> AddRackByPathCommand::editForm() const {
    if (!hasMaterialisedRack_)
        return EditForm{};
    return reversedForm(rackRemovalForm(createdRackPath_, insertIndex_, materialisedRack_));
}

namespace {
/// A chain added at @p index, with the bands it split when they changed; undone by removing it.
std::optional<EditForm> chainAdditionForm(const ChainNodePath& chainPath, int index,
                                          const ChainInfo& chain,
                                          const std::vector<Crossover>& before,
                                          const std::vector<Crossover>& after) {
    auto form = reversedForm(chainRemovalForm(chainPath, index, chain, after));
    if (form && before == after)
        form->forward[0].params.getDynamicObject()->removeProperty("crossovers");
    return form;
}
}  // namespace

AddChainByPathCommand::AddChainByPathCommand(ChainNodePath rackPath, juce::String name)
    : rackPath_(std::move(rackPath)), name_(std::move(name)) {}

void AddChainByPathCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    if (hasMaterialisedChain_) {
        executed_ = tracks.insertChainIntoRackByPath(rackPath_, materialisedChain_, insertIndex_);
        return;
    }

    if (const auto* rack = tracks.getRackByPath(rackPath_))
        crossoversBefore_ = rack->crossovers;
    createdChainId_ = tracks.addChainToRack(rackPath_, name_);
    if (createdChainId_ == INVALID_CHAIN_ID)
        return;

    createdChainPath_ = rackPath_.withChain(createdChainId_);
    const auto* chain = tracks.getChainByPath(createdChainPath_);
    const auto* rack = tracks.getRackByPath(rackPath_);
    if (chain == nullptr || rack == nullptr) {
        tracks.removeChainByPath(createdChainPath_);
        createdChainId_ = INVALID_CHAIN_ID;
        return;
    }
    const auto found = std::ranges::find(rack->chains, createdChainId_, &ChainInfo::id);
    if (found == rack->chains.end()) {
        tracks.removeChainByPath(createdChainPath_);
        createdChainId_ = INVALID_CHAIN_ID;
        return;
    }

    insertIndex_ = static_cast<int>(std::distance(rack->chains.begin(), found));
    materialisedChain_ = *chain;
    crossoversAfter_ = rack->crossovers;
    hasMaterialisedChain_ = true;
    executed_ = true;
}

std::optional<EditForm> AddChainByPathCommand::editForm() const {
    if (!hasMaterialisedChain_)
        return EditForm{};
    return chainAdditionForm(createdChainPath_, insertIndex_, materialisedChain_, crossoversBefore_,
                             crossoversAfter_);
}

void AddChainByPathCommand::undo() {
    if (!executed_)
        return;
    TrackManager::getInstance().removeChainByPath(createdChainPath_);
    executed_ = false;
}

SplitRackBandCommand::SplitRackBandCommand(ChainNodePath rackPath, int band)
    : rackPath_(std::move(rackPath)), band_(band) {}

// The split is the inverse of removing the new band, so undo and redo land on the same crossover.
void SplitRackBandCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    if (hasCreatedChain_) {
        executed_ = tracks.insertChainIntoRackByPath(rackPath_, createdChain_, band_ + 1);
        return;
    }
    if (const auto* rack = tracks.getRackByPath(rackPath_))
        crossoversBefore_ = rack->crossovers;
    const auto chainId = tracks.splitRackBand(rackPath_, band_);
    if (const auto* chain = tracks.getChainByPath(rackPath_.withChain(chainId))) {
        createdChain_ = *chain;
        crossoversAfter_ = tracks.getRackByPath(rackPath_)->crossovers;
        hasCreatedChain_ = true;
        executed_ = true;
    }
}

std::optional<EditForm> SplitRackBandCommand::editForm() const {
    if (!hasCreatedChain_)
        return EditForm{};
    return chainAdditionForm(rackPath_.withChain(createdChain_.id), band_ + 1, createdChain_,
                             crossoversBefore_, crossoversAfter_);
}

void SplitRackBandCommand::undo() {
    if (!executed_)
        return;
    TrackManager::getInstance().removeChainByPath(rackPath_.withChain(createdChain_.id));
    executed_ = false;
}

SetRackPropertiesByPathCommand::SetRackPropertiesByPathCommand(ChainNodePath rackPath,
                                                               RackPropertyPatch patch)
    : rackPath_(std::move(rackPath)), patch_(std::move(patch)) {}

void SetRackPropertiesByPathCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    const auto* rack = tracks.getRackByPath(rackPath_);
    if (rack == nullptr)
        return;
    if (!captured_) {
        previousBypassed_ = rack->bypassed;
        previousDeltaSolo_ = rack->deltaSolo;
        previousVolumeDb_ = rack->volume;
        previousChainSelector_ = rack->chainSelector;
        previousCrossovers_ = rack->crossovers;
        previousVariationOrder_ = rack->variationOrder;
        previousCutRepeats_ = rack->cutRepeats;
        previousVariationKeys_ = rack->variationKeys;
        previousVariationKey_ = rack->variationKey;
        previousMultichannel_ = rack->multichannel;
        previousLiveChannel_ = rack->liveChannel;
        previousLiveByMidiChannel_ = rack->liveByMidiChannel;
        captured_ = true;
    }
    if (patch_.bypassed)
        tracks.setRackBypassedByPath(rackPath_, *patch_.bypassed);
    if (patch_.deltaSolo && tracks.getRackByPath(rackPath_)->deltaSolo != *patch_.deltaSolo)
        tracks.setRackDeltaSoloByPath(rackPath_, *patch_.deltaSolo);
    deltaSoloAfter_ = tracks.getRackByPath(rackPath_)->deltaSolo;
    if (patch_.volumeDb)
        tracks.setRackVolume(rackPath_, *patch_.volumeDb);
    if (patch_.chainSelector)
        tracks.setRackChainSelector(rackPath_, *patch_.chainSelector);
    if (patch_.crossovers)
        tracks.setRackCrossovers(rackPath_, *patch_.crossovers);
    if (patch_.variationOrder)
        tracks.setRackVariationOrder(rackPath_, *patch_.variationOrder);
    if (patch_.cutRepeats)
        tracks.setRackCutRepeats(rackPath_, *patch_.cutRepeats);
    if (patch_.variationKeys || patch_.variationKey)
        tracks.setRackVariationKeys(rackPath_,
                                    patch_.variationKeys.value_or(previousVariationKeys_),
                                    patch_.variationKey.value_or(previousVariationKey_));
    if (patch_.multichannel)
        tracks.setRackMultichannel(rackPath_, *patch_.multichannel);
    if (patch_.liveChannel)
        tracks.setRackLiveChannel(rackPath_, *patch_.liveChannel);
    if (patch_.liveByMidiChannel)
        tracks.setRackLiveByMidiChannel(rackPath_, *patch_.liveByMidiChannel);
    executed_ = true;
}

void SetRackPropertiesByPathCommand::undo() {
    if (!executed_ || !captured_)
        return;
    auto& tracks = TrackManager::getInstance();
    tracks.setRackBypassedByPath(rackPath_, previousBypassed_);
    tracks.setRackDeltaSoloByPath(rackPath_, previousDeltaSolo_);
    tracks.setRackVolume(rackPath_, previousVolumeDb_);
    tracks.setRackChainSelector(rackPath_, previousChainSelector_);
    tracks.setRackCrossovers(rackPath_, previousCrossovers_);
    tracks.setRackVariationOrder(rackPath_, previousVariationOrder_);
    tracks.setRackCutRepeats(rackPath_, previousCutRepeats_);
    tracks.setRackVariationKeys(rackPath_, previousVariationKeys_, previousVariationKey_);
    tracks.setRackMultichannel(rackPath_, previousMultichannel_);
    if (patch_.multichannel || patch_.liveChannel)
        tracks.setRackLiveChannel(rackPath_, previousLiveChannel_);
    tracks.setRackLiveByMidiChannel(rackPath_, previousLiveByMidiChannel_);
    executed_ = false;
}

std::optional<EditForm> SetRackPropertiesByPathCommand::editForm() const {
    if (!captured_)
        return EditForm{};
    const auto path = devicePathParam(rackPath_);
    if (path.isVoid())
        return std::nullopt;
    auto* forward = new juce::DynamicObject();
    auto* inverse = new juce::DynamicObject();
    const juce::var forwardParams(forward);
    const juce::var inverseParams(inverse);
    const auto set = [&](const char* name, const juce::var& after, const juce::var& before) {
        forward->setProperty(name, after);
        inverse->setProperty(name, before);
    };
    set("rackPath", path, path);
    if (patch_.bypassed)
        set("bypassed", *patch_.bypassed, previousBypassed_);
    if (patch_.bypassed || patch_.deltaSolo)
        set("deltaSolo", deltaSoloAfter_, previousDeltaSolo_);
    if (patch_.volumeDb)
        set("volumeDb", *patch_.volumeDb, previousVolumeDb_);
    if (patch_.chainSelector)
        set("chainSelector", *patch_.chainSelector, previousChainSelector_);
    if (patch_.crossovers)
        set("crossovers", ProjectSerializer::serializeCrossovers(*patch_.crossovers),
            ProjectSerializer::serializeCrossovers(previousCrossovers_));
    if (patch_.variationOrder)
        set("variationOrder", variationOrderName(*patch_.variationOrder),
            variationOrderName(previousVariationOrder_));
    if (patch_.cutRepeats)
        set("cutRepeats", *patch_.cutRepeats, previousCutRepeats_);
    if (patch_.variationKeys)
        set("variationKeys", *patch_.variationKeys, previousVariationKeys_);
    if (patch_.variationKey)
        set("variationKey", *patch_.variationKey, previousVariationKey_);
    if (patch_.multichannel)
        set("multichannel", *patch_.multichannel, previousMultichannel_);
    if (patch_.liveChannel)
        set("liveChannel", *patch_.liveChannel, previousLiveChannel_);
    if (patch_.liveByMidiChannel)
        set("liveByMidiChannel", *patch_.liveByMidiChannel, previousLiveByMidiChannel_);
    return setterForm("racks.setState", forwardParams, inverseParams);
}

void recordChainNoteDelayDrag(const std::vector<std::pair<ChainNodePath, ChainNoteDelay>>& starts) {
    auto& tracks = TrackManager::getInstance();
    std::vector<std::tuple<ChainNodePath, ChainNoteDelay, ChainNoteDelay>> moved;
    for (const auto& [path, start] : starts)
        if (const auto* chain = tracks.getChainByPath(path);
            chain != nullptr && !(chain->noteDelay == start))
            moved.emplace_back(path, start, chain->noteDelay);
    if (moved.empty())
        return;
    auto& undo = UndoManager::getInstance();
    undo.beginCompoundOperation("Chain Note Delay");
    for (const auto& [path, start, end] : moved) {
        // Back to the start first, so the command captures the chain as the drag found it.
        tracks.setChainNoteDelay(path, start);
        ChainPropertyPatch patch;
        patch.noteDelay = end;
        undo.executeCommand(std::make_unique<SetChainPropertiesByPathCommand>(path, patch));
    }
    undo.endCompoundOperation();
}

namespace {

/// Renames the chain, and with it the articulation the track's clips may call by its name.
std::vector<std::unique_ptr<UndoableCommand>> renameChain(const ChainNodePath& chainPath,
                                                          const juce::String& name) {
    auto& tracks = TrackManager::getInstance();
    const auto* track = tracks.getTrack(chainPath.trackId);
    if (track == nullptr)
        return {};
    const auto before = articulations::choicesFor(*track);
    tracks.setChainName(chainPath, name);
    const auto after = articulations::choicesFor(*track);

    std::map<juce::String, juce::String> renames;
    for (std::size_t i = 0; i < std::min(before.size(), after.size()); ++i)
        if (before[i].name != after[i].name)
            renames[before[i].name] = after[i].name;
    auto commands = articulations::clipRenames(chainPath.trackId, renames);
    for (const auto& command : commands)
        command->execute();
    return commands;
}

}  // namespace

SetChainPropertiesByPathCommand::SetChainPropertiesByPathCommand(ChainNodePath chainPath,
                                                                 ChainPropertyPatch patch)
    : chainPath_(std::move(chainPath)), patch_(std::move(patch)) {}

void SetChainPropertiesByPathCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    const auto* chain = tracks.getChainByPath(chainPath_);
    if (chain == nullptr)
        return;
    if (!captured_) {
        previous_ = *chain;
        captured_ = true;
    }
    if (patch_.name)
        clipRenames_ = renameChain(chainPath_, *patch_.name);
    if (patch_.outputIndex)
        tracks.setChainOutput(chainPath_, *patch_.outputIndex);
    if (patch_.muted)
        tracks.setChainMuted(chainPath_, *patch_.muted);
    if (patch_.solo)
        tracks.setChainSolo(chainPath_, *patch_.solo);
    if (patch_.bypassed)
        tracks.setChainBypassed(chainPath_, *patch_.bypassed);
    if (patch_.volumeDb)
        tracks.setChainVolume(chainPath_, *patch_.volumeDb);
    if (patch_.pan)
        tracks.setChainPan(chainPath_, *patch_.pan);
    if (patch_.zones)
        tracks.setChainZones(chainPath_, *patch_.zones);
    if (patch_.noteDelay)
        tracks.setChainNoteDelay(chainPath_, *patch_.noteDelay);
    if (patch_.variation)
        tracks.setChainVariation(chainPath_, *patch_.variation);
    if (patch_.colour)
        tracks.setChainColour(chainPath_, *patch_.colour);
    // Recorded as the number the old switch became (#3915).
    if (patch_.zones && patch_.zones->roundRobin) {
        patch_.zones->roundRobin = false;
        patch_.variation = tracks.getChainByPath(chainPath_)->variation;
    }
    executed_ = true;
}

void SetChainPropertiesByPathCommand::undo() {
    if (!executed_ || !captured_)
        return;
    auto& tracks = TrackManager::getInstance();
    for (const auto& rename : clipRenames_)
        rename->undo();
    clipRenames_.clear();
    tracks.setChainName(chainPath_, previous_.name);
    tracks.setChainOutput(chainPath_, previous_.outputIndex);
    tracks.setChainMuted(chainPath_, previous_.muted);
    tracks.setChainSolo(chainPath_, previous_.solo);
    tracks.setChainBypassed(chainPath_, previous_.bypassed);
    tracks.setChainVolume(chainPath_, previous_.volume);
    tracks.setChainPan(chainPath_, previous_.pan);
    tracks.setChainZones(chainPath_, previous_.zones);
    tracks.setChainNoteDelay(chainPath_, previous_.noteDelay);
    tracks.setChainVariation(chainPath_, previous_.variation);
    tracks.setChainColour(chainPath_, previous_.colour);
    executed_ = false;
}

std::optional<EditForm> SetChainPropertiesByPathCommand::editForm() const {
    if (!captured_)
        return EditForm{};
    const auto path = devicePathParam(chainPath_);
    if (path.isVoid())
        return std::nullopt;
    auto* forward = new juce::DynamicObject();
    auto* inverse = new juce::DynamicObject();
    const juce::var forwardParams(forward);
    const juce::var inverseParams(inverse);
    const auto set = [&](const char* name, const juce::var& after, const juce::var& before) {
        forward->setProperty(name, after);
        inverse->setProperty(name, before);
    };
    set("chainPath", path, path);
    if (patch_.name)
        set("name", *patch_.name, previous_.name);
    if (patch_.outputIndex)
        set("outputIndex", *patch_.outputIndex, previous_.outputIndex);
    if (patch_.muted)
        set("muted", *patch_.muted, previous_.muted);
    if (patch_.solo)
        set("solo", *patch_.solo, previous_.solo);
    if (patch_.bypassed)
        set("bypassed", *patch_.bypassed, previous_.bypassed);
    if (patch_.volumeDb)
        set("volumeDb", *patch_.volumeDb, previous_.volume);
    if (patch_.pan)
        set("pan", *patch_.pan, previous_.pan);
    if (patch_.zones)
        set("zones", zonesParam(*patch_.zones), zonesParam(previous_.zones));
    if (patch_.noteDelay)
        set("noteDelay", noteDelayParam(*patch_.noteDelay), noteDelayParam(previous_.noteDelay));
    if (patch_.variation)
        set("variation", *patch_.variation, previous_.variation);
    if (patch_.colour)
        set("colourArgb", colourParam(*patch_.colour), colourParam(previous_.colour));
    return setterForm("chains.update", forwardParams, inverseParams);
}

RemoveDeviceByPathCommand::RemoveDeviceByPathCommand(const ChainNodePath& devicePath)
    : devicePath_(devicePath), parentPath_(devicePath.parentChain()) {}

void RemoveDeviceByPathCommand::execute() {
    auto& tm = TrackManager::getInstance();

    const auto* device = tm.getDeviceInChainByPath(devicePath_);
    if (device == nullptr)
        return;

    // Flush live plugin state into DeviceInfo so undo restores how it sounded.
    PluginService::getInstance().capturePluginStateAt(devicePath_);

    device = tm.getDeviceInChainByPath(devicePath_);
    if (device == nullptr)
        return;

    savedDevice_ = *device;
    savedIndex_ = tm.getChainElementIndex(devicePath_);
    if (savedIndex_ < 0)
        return;

    tm.removeDeviceFromChainByPath(devicePath_);
    executed_ = true;
    DBG("UNDO: Removed device " << savedDevice_.name << " at index " << savedIndex_);
}

void RemoveDeviceByPathCommand::undo() {
    if (!executed_)
        return;
    restoreDeviceAt(devicePath_, savedDevice_, savedIndex_);
    DBG("UNDO: Restored device " << savedDevice_.name << " (id=" << savedDevice_.id << ") at index "
                                 << savedIndex_);
}

std::optional<EditForm> RemoveDeviceByPathCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    return deviceRemovalForm(devicePath_, savedIndex_, savedDevice_);
}

RemoveRackByPathCommand::RemoveRackByPathCommand(const ChainNodePath& rackPath)
    : rackPath_(rackPath), parentPath_(rackPath.parentChain()) {}

void RemoveRackByPathCommand::execute() {
    auto& tm = TrackManager::getInstance();

    const auto* rack = tm.getRackByPath(rackPath_);
    if (rack == nullptr)
        return;

    // The whole subtree, not the rack's own properties: every device under it
    // goes with it, and each one's plugin holds state the model has not seen
    // since it was last written.
    for (const auto& chain : rack->chains)
        capturePluginStatesUnder(chain.elements, rackPath_.withChain(chain.id));

    // Capturing writes into the model, which can reallocate the container the
    // rack lives in, so the pointer is taken again rather than reused.
    rack = tm.getRackByPath(rackPath_);
    if (rack == nullptr)
        return;

    savedIndex_ = tm.getChainElementIndex(rackPath_);
    if (savedIndex_ < 0)
        return;

    savedRack_ = *rack;
    tm.removeRackFromChainByPath(rackPath_);
    executed_ = true;
    DBG("UNDO: Removed rack " << savedRack_.name << " (id=" << savedRack_.id << ") at index "
                              << savedIndex_);
}

std::optional<EditForm> RemoveRackByPathCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    return rackRemovalForm(rackPath_, savedIndex_, savedRack_);
}

void RemoveRackByPathCommand::undo() {
    if (!executed_)
        return;

    // Copied rather than moved from: a redo runs execute() again, and the second
    // removal has to have something to save. Restored with `reassignIds=false`
    // for the reason the device command gives -- fresh ids would orphan every
    // automation lane, macro link and alias naming what was in here.
    std::vector<ChainElement> elements;
    elements.push_back(makeRackElement(savedRack_));
    TrackManager::getInstance().insertChainElementsByPath(parentPath_, std::move(elements),
                                                          savedIndex_, /*reassignIds=*/false);

    DBG("UNDO: Restored rack " << savedRack_.name << " (id=" << savedRack_.id << ") at index "
                               << savedIndex_);
}

RemoveChainByPathCommand::RemoveChainByPathCommand(const ChainNodePath& chainPath)
    : chainPath_(chainPath), rackPath_(chainPath.parent()) {}

void RemoveChainByPathCommand::execute() {
    auto& tm = TrackManager::getInstance();

    const auto* rack = tm.getRackByPath(rackPath_);
    if (rack == nullptr)
        return;

    const auto chainId = chainPath_.steps.empty() ? INVALID_CHAIN_ID : chainPath_.steps.back().id;
    const auto found = std::ranges::find_if(
        rack->chains, [chainId](const ChainInfo& chain) { return chain.id == chainId; });
    if (found == rack->chains.end())
        return;

    capturePluginStatesUnder(found->elements, chainPath_);

    rack = tm.getRackByPath(rackPath_);
    if (rack == nullptr)
        return;

    const auto refound = std::ranges::find_if(
        rack->chains, [chainId](const ChainInfo& chain) { return chain.id == chainId; });
    if (refound == rack->chains.end())
        return;

    savedIndex_ = static_cast<int>(std::distance(rack->chains.begin(), refound));
    savedChain_ = *refound;
    savedCrossovers_ = rack->crossovers;
    tm.removeChainByPath(chainPath_);
    executed_ = true;
    DBG("UNDO: Removed chain " << savedChain_.name << " (id=" << savedChain_.id << ") at index "
                               << savedIndex_);
}

std::optional<EditForm> RemoveChainByPathCommand::editForm() const {
    if (!executed_)
        return EditForm{};
    return chainRemovalForm(chainPath_, savedIndex_, savedChain_, savedCrossovers_);
}

void RemoveChainByPathCommand::undo() {
    if (!executed_)
        return;

    auto& tm = TrackManager::getInstance();
    tm.insertChainIntoRackByPath(rackPath_, savedChain_, savedIndex_);
    tm.setRackCrossovers(rackPath_, savedCrossovers_);
    DBG("UNDO: Restored chain " << savedChain_.name << " (id=" << savedChain_.id << ") at index "
                                << savedIndex_);
}

}  // namespace magda
