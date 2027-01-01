// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <magda/sdk/lockfree/SidechainTriggerBus.hpp>
#include <set>

#include "ArticulationModulator.hpp"
#include "AutomationManager.hpp"
#include "ModulatorEngine.hpp"
#include "ModulatorType.hpp"
#include "ParameterUtils.hpp"
#include "RackInfo.hpp"
#include "TrackManager.hpp"

namespace magda {

namespace {

/// Targets picked from a menu, with no overlay to drag an amount on: they link at 100% so the
/// link is heard at once.
bool pickedFromMenu(ControlTarget::Kind kind) {
    switch (kind) {
        case ControlTarget::Kind::ModParam:
        case ControlTarget::Kind::RackChainSelector:
        case ControlTarget::Kind::RackChainNoteDelay:
        case ControlTarget::Kind::RackChainVolume:
        case ControlTarget::Kind::RackChainPan:
            return true;
        default:
            return false;
    }
}

struct ModTickInputs {
    bool midiTriggered = false;
    bool midiNoteOff = false;
    double bpm = 120.0;
    bool transportPlaying = false;
    bool transportJustStarted = false;
    bool transportJustLooped = false;
    bool transportJustStopped = false;
};

bool computeTriggerRequest(const ModInfo& mod, const ModTickInputs& in) {
    switch (mod.triggerMode) {
        case LFOTriggerMode::Free:
        case LFOTriggerMode::Audio:
            return false;
        case LFOTriggerMode::Transport:
            return in.transportJustStarted || in.transportJustLooped;
        case LFOTriggerMode::MIDI:
            return in.midiTriggered;
    }
    return false;
}

void rearmOneShotIfNeeded(ModInfo& mod, bool triggerRequested) {
    if (!mod.oneShot || !mod.oneShotComplete)
        return;

    if (mod.triggerMode == LFOTriggerMode::MIDI && triggerRequested)
        mod.oneShotComplete = false;
}

bool canRetrigger(const ModInfo& mod) {
    if (!mod.oneShot)
        return true;
    if (!mod.retrigger)
        return false;

    switch (mod.triggerMode) {
        case LFOTriggerMode::MIDI:
        case LFOTriggerMode::Transport:
            return true;
        case LFOTriggerMode::Audio:
        case LFOTriggerMode::Free:
            return false;
    }
    return false;
}

bool shouldApplyTrigger(const ModInfo& mod, bool triggerRequested) {
    if (!triggerRequested || mod.oneShotComplete)
        return false;
    if (!mod.running)
        return true;
    return canRetrigger(mod);
}

bool shouldStopRunning(const ModInfo& mod, const ModTickInputs& in) {
    if (!mod.running)
        return false;
    if (mod.triggerMode == LFOTriggerMode::Transport && in.transportJustStopped)
        return true;
    if (mod.oneShot)
        return false;
    return mod.triggerMode == LFOTriggerMode::MIDI && in.midiNoteOff;
}

}  // namespace

// ============================================================================
// Unified ChainNode-based modulation API (issue #1131 step 1)
// ============================================================================
//
// Path → ChainNode resolver. The TrackManager owns the canonical tree
// (TrackInfo with chainElements, racks, nested chains, devices), and a
// ChainNodePath identifies a single node within it. resolveChainNode walks
// the path once and hands back a non-owning view onto that node's macros /
// mods (and parameters, for devices). Reuses getRackByPath /
// getDeviceInChainByPath so the traversal logic stays in one place.

ChainNode TrackManager::resolveChainNode(const ChainNodePath& path) {
    ChainNode node;
    node.trackId = path.trackId;

    switch (path.getType()) {
        case ChainNodeType::Track: {
            auto* track = getTrack(path.trackId);
            if (!track)
                return ChainNode{};
            node.scope = ChainScope::Track;
            node.macros = &track->macros;
            node.mods = &track->mods;
            return node;
        }
        case ChainNodeType::Rack: {
            auto* rack = getRackByPath(path);
            if (!rack)
                return ChainNode{};
            node.scope = ChainScope::Rack;
            node.rackId = rack->id;
            node.macros = &rack->macros;
            node.mods = &rack->mods;
            return node;
        }
        case ChainNodeType::Device:
        case ChainNodeType::TopLevelDevice: {
            auto* device = getDeviceInChainByPath(path);
            if (!device)
                return ChainNode{};
            node.scope = ChainScope::Device;
            node.deviceId = device->id;
            node.params = &device->parameters;
            if (path.isPostFx())
                return node;
            node.macros = &device->macros;
            node.mods = &device->mods;
            return node;
        }
        case ChainNodeType::Chain:
        case ChainNodeType::None:
            break;
    }
    return ChainNode{};
}

ConstChainNode TrackManager::resolveChainNode(const ChainNodePath& path) const {
    ConstChainNode node;
    node.trackId = path.trackId;

    switch (path.getType()) {
        case ChainNodeType::Track: {
            const auto* track = getTrack(path.trackId);
            if (!track)
                return ConstChainNode{};
            node.scope = ChainScope::Track;
            node.macros = &track->macros;
            node.mods = &track->mods;
            return node;
        }
        case ChainNodeType::Rack: {
            const auto* rack = getRackByPath(path);
            if (!rack)
                return ConstChainNode{};
            node.scope = ChainScope::Rack;
            node.rackId = rack->id;
            node.macros = &rack->macros;
            node.mods = &rack->mods;
            return node;
        }
        case ChainNodeType::Device:
        case ChainNodeType::TopLevelDevice: {
            const auto* device = getDeviceInChainByPath(path);
            if (!device)
                return ConstChainNode{};
            node.scope = ChainScope::Device;
            node.deviceId = device->id;
            node.params = &device->parameters;
            if (path.isPostFx())
                return node;
            node.macros = &device->macros;
            node.mods = &device->mods;
            return node;
        }
        case ChainNodeType::Chain:
        case ChainNodeType::None:
            break;
    }
    return ConstChainNode{};
}

namespace {

// True for paths whose macro/mod index is in range. Centralises the bounds
// check so every unified op below can early-return uniformly.
template <typename Array> bool indexInRange(const Array* arr, int idx) {
    return arr != nullptr && idx >= 0 && idx < static_cast<int>(arr->size());
}

/// Start the links of an Articulations modulator that have no targets yet where their parameters
/// are. A hosted plugin's value is known only once the engine mirrors it, so such a link may wait.
void fillHeldTargets(ModInfo& mod) {
    for (auto& link : mod.links)
        if (link.stateTargets.empty())
            if (const auto value = AutomationManager::getCurrentTargetValue(link.target))
                articulation_modulator::fillTargets(mod, link, static_cast<float>(*value));
}

}  // namespace

// ----------------------------------------------------------------------------
// Unified Macro ops
// ----------------------------------------------------------------------------

void TrackManager::setMacroValue(const ChainNodePath& path, int macroIndex, float value) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.macros, macroIndex))
        return;
    float clampedValue = juce::jlimit(0.0f, 1.0f, value);
    auto& macro = (*node.macros)[macroIndex];
    if (std::abs(macro.value - clampedValue) <= 1.0e-6f)
        return;

    macro.value = clampedValue;
    notifyMacroValueChanged(path.trackId, node.scope, node.notifyId(), macroIndex, clampedValue);
}

void TrackManager::setMacroTarget(const ChainNodePath& path, int macroIndex,
                                  const ControlTarget& target) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.macros, macroIndex))
        return;
    auto& macro = (*node.macros)[macroIndex];

    if (!macro.getLink(target)) {
        MacroLink newLink;
        newLink.target = target;
        // Knob-target picks default to 30% to leave headroom for the overlay drag.
        newLink.amount = pickedFromMenu(target.kind) ? 1.0f : 0.3f;
        newLink.bipolar = false;
        macro.links.push_back(newLink);
        notifyDeviceModifiersChanged(path.trackId);
    }
}

void TrackManager::setMacroLinkAmount(const ChainNodePath& path, int macroIndex,
                                      const ControlTarget& target, float amount) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.macros, macroIndex))
        return;
    auto& macro = (*node.macros)[macroIndex];

    bool created = false;
    if (auto* link = macro.getLink(target)) {
        link->amount = amount;
    } else {
        MacroLink newLink;
        newLink.target = target;
        newLink.amount = amount;
        macro.links.push_back(newLink);
        created = true;
    }
    // Only a new device-parameter or macro link needs a modifier assignment, which
    // trackDevices covers; the rest keep the lighter notification so the UI holding
    // them, such as an open mod editor, is not torn down mid-gesture.
    if (created && (target.kind == ControlTarget::Kind::PluginParam ||
                    target.kind == ControlTarget::Kind::DeviceMacro)) {
        notifyTrackDevicesChanged(path.trackId);
    } else {
        notifyDeviceModifiersChanged(path.trackId);
    }
}

void TrackManager::setMacroLinkBipolar(const ChainNodePath& path, int macroIndex,
                                       const ControlTarget& target, bool bipolar) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.macros, macroIndex))
        return;
    if (auto* link = (*node.macros)[macroIndex].getLink(target)) {
        link->bipolar = bipolar;
        notifyDeviceModifiersChanged(path.trackId);
    }
}

void TrackManager::setMacroName(const ChainNodePath& path, int macroIndex,
                                const juce::String& name) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.macros, macroIndex))
        return;
    (*node.macros)[macroIndex].name = name;
    // Don't notify - rename doesn't need UI rebuild
}

void TrackManager::removeMacroLink(const ChainNodePath& path, int macroIndex,
                                   const ControlTarget& target) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.macros, macroIndex))
        return;
    (*node.macros)[macroIndex].removeLink(target);
    // Lighter notify across all scopes — modifier sync alone is sufficient to
    // drop the assignment, no full device-topology rebuild needed.
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::clearAllMacroLinks(const ChainNodePath& path, int macroIndex) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.macros, macroIndex))
        return;
    auto& macro = (*node.macros)[macroIndex];
    macro.links.clear();
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::addMacroPage(const ChainNodePath& path) {
    auto node = resolveChainNode(path);
    if (!node.valid())
        return;
    magda::addMacroPage(*node.macros);
    notifyTrackDevicesChanged(path.trackId);
}

void TrackManager::removeMacroPage(const ChainNodePath& path) {
    auto node = resolveChainNode(path);
    if (!node.valid())
        return;
    if (magda::removeMacroPage(*node.macros))
        notifyTrackDevicesChanged(path.trackId);
}

// ----------------------------------------------------------------------------
// Unified Mod ops
// ----------------------------------------------------------------------------

void TrackManager::addMod(const ChainNodePath& path, int slotIndex, ModType type,
                          LFOWaveform waveform, const juce::String& extensionType) {
    auto node = resolveChainNode(path);
    if (!node.valid())
        return;
    auto& mods = *node.mods;
    if (slotIndex < 0 || slotIndex > static_cast<int>(mods.size()))
        return;
    const auto* extension = type == ModType::Extension ? findModulatorType(extensionType) : nullptr;
    if (type == ModType::Extension && extension == nullptr)
        return;
    ModInfo newMod(slotIndex);

    // Through setType, so the new modifier takes the tap point its kind wants.
    // Assigning the type on its own leaves a fresh follower listening in front
    // of the source's chain instead of post-fader.
    newMod.setType(type);
    newMod.waveform = waveform;
    // An envelope defaults to note-triggered: free-running would just cycle
    // the A-D-R shape, which is rarely what you want from an ADSR.
    if (type == ModType::Envelope)
        newMod.triggerMode = LFOTriggerMode::MIDI;
    if (extension != nullptr) {
        newMod.extensionType = extension->id;
        newMod.extensionState = extension->defaultState.clone();
        newMod.name = extension->displayName + " " + juce::String(slotIndex + 1);
    } else if (waveform == LFOWaveform::Custom) {
        newMod.name = "Curve " + juce::String(slotIndex + 1);
    } else {
        newMod.name = ModInfo::getDefaultName(slotIndex, type);
    }
    mods.insert(mods.begin() + slotIndex, newMod);
    for (int i = slotIndex + 1; i < static_cast<int>(mods.size()); ++i) {
        mods[i].id = i;
    }
    // Modifiers, not devices: a mods panel open elsewhere (chain or inspector) refreshes in
    // place, where a devices notification would rebuild the chain and close its open editor.
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::removeMod(const ChainNodePath& path, int modIndex) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mods = *node.mods;
    mods.erase(mods.begin() + modIndex);
    for (int i = modIndex; i < static_cast<int>(mods.size()); ++i) {
        mods[i].id = i;
        mods[i].name = ModInfo::getDefaultName(i, mods[i].type);
    }
    // Async notify so the caller can unwind before rebuild.
    auto trackId = path.trackId;
    juce::MessageManager::callAsync([trackId]() {
        if (juce::JUCEApplicationBase::getInstance() == nullptr)
            return;
        TrackManager::getInstance().notifyTrackDevicesChanged(trackId);
    });
}

void TrackManager::setModTarget(const ChainNodePath& path, int modIndex,
                                const ControlTarget& target) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];

    if (target.isValid() && mod.getLink(target) == nullptr) {
        mod.addLink(target, 1.0f);
        if (articulation_modulator::isArticulations(mod))
            fillHeldTargets(mod);
    }
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModLinkAmount(const ChainNodePath& path, int modIndex,
                                    const ControlTarget& target, float amount) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    auto* link = mod.getLink(target);
    if (articulation_modulator::isArticulations(mod)) {
        // A new link starts where the parameter is, whatever amount the caller starts others at.
        if (link == nullptr)
            mod.links.emplace_back(target);
        fillHeldTargets(mod);
        if (link != nullptr)
            articulation_modulator::setTarget(mod, *link, amount);
        showHeldTargets(mod);
    } else if (link != nullptr) {
        link->amount = amount;
    } else {
        mod.links.push_back({target, amount});
    }
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModLinkBipolar(const ChainNodePath& path, int modIndex,
                                     const ControlTarget& target, bool bipolar) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    if (auto* link = (*node.mods)[modIndex].getLink(target)) {
        link->bipolar = bipolar;
        notifyDeviceModifiersChanged(path.trackId);
    }
}

void TrackManager::setModLinkEnabled(const ChainNodePath& path, int modIndex,
                                     const ControlTarget& target, bool enabled) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    if (auto* link = (*node.mods)[modIndex].getLink(target)) {
        link->enabled = enabled;
        notifyDeviceModifiersChanged(path.trackId);
    }
}

void TrackManager::setModName(const ChainNodePath& path, int modIndex, const juce::String& name) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].name = name;
}

void TrackManager::setModType(const ChainNodePath& path, int modIndex, ModType type) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    auto oldType = mod.type;
    mod.type = type;

    // A modifier that has just become another kind is a new modifier as far as
    // the tap point is concerned: a follower wants the far end and a trigger
    // wants the near one, and carrying the old kind's answer over would leave a
    // fresh follower keying off the wrong place with nothing on screen to say
    // why. Re-derived on the type change alone, so a point the user moved
    // afterwards stays where they put it.
    if (oldType != type)
        mod.tapPoint = defaultModTapPoint(type);

    auto defaultOldName = ModInfo::getDefaultName(modIndex, oldType);
    if (mod.name == defaultOldName) {
        mod.name = ModInfo::getDefaultName(modIndex, type);
    }
    notifyTrackDevicesChanged(path.trackId);
}

void TrackManager::setModWaveform(const ChainNodePath& path, int modIndex, LFOWaveform waveform) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].waveform = waveform;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModRate(const ChainNodePath& path, int modIndex, float rate) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.rate = rate;
    notifyDeviceModifiersChanged(path.trackId);
    notifyModParameterChanged(path.trackId, path, mod.id, /*paramIndex=*/0, rate);
}

void TrackManager::setModPhaseOffset(const ChainNodePath& path, int modIndex, float phaseOffset) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].phaseOffset = juce::jlimit(0.0f, 1.0f, phaseOffset);
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModTempoSync(const ChainNodePath& path, int modIndex, bool tempoSync) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].tempoSync = tempoSync;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModSyncDivision(const ChainNodePath& path, int modIndex,
                                      SyncDivision division) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.syncDivision = division;
    notifyDeviceModifiersChanged(path.trackId);
    notifyModParameterChanged(path.trackId, path, mod.id, /*paramIndex=*/1,
                              static_cast<float>(syncDivisionToTeRateOrdinal(division)));
}

void TrackManager::setModStartDelay(const ChainNodePath& path, int modIndex,
                                    const ChainNoteDelay& delay) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.startDelay.mode = delay.mode;
    mod.startDelay.ms = ChainNoteDelay::clampMs(delay.ms);
    mod.startDelay.noteValue = ChainNoteDelay::clampedNoteValue(delay.noteValue);
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModVelocityDepth(const ChainNodePath& path, int modIndex, float depth) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].velocityDepth =
        std::isfinite(depth) ? std::clamp(depth, 0.0f, 1.0f) : 0.0f;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModVelocityCurve(const ChainNodePath& path, int modIndex, float curve) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].velocityCurve =
        std::isfinite(curve) ? std::clamp(curve, -0.5f, 0.5f) : 0.0f;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModExtensionState(const ChainNodePath& path, int modIndex,
                                        const juce::var& state) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    if (mod.type != ModType::Extension)
        return;
    if (articulation_modulator::isArticulations(mod))
        articulation_modulator::setStates(mod, articulation_modulator::States::fromVar(state));
    else
        mod.extensionState = state.clone();
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::editModArticulations(const ChainNodePath& path, int modIndex,
                                        const std::function<void(ModInfo&)>& change) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    if (!articulation_modulator::isArticulations(mod))
        return;
    fillHeldTargets(mod);
    change(mod);
    showHeldTargets(mod);
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::pickModArticulation(const ChainNodePath& path, int modIndex, int state) {
    editModArticulations(path, modIndex,
                         [state](ModInfo& mod) { articulation_modulator::pick(mod, state); });
}

void TrackManager::showHeldTargets(const ModInfo& mod) {
    // Copied: a listener may rebuild the modulator's owner.
    const auto links = mod.links;
    for (const auto& link : links) {
        if (!link.enabled || link.stateTargets.empty() ||
            link.target.kind != ControlTarget::Kind::PluginParam)
            continue;
        auto* device = getDeviceInChainByPath(link.target.devicePath);
        auto* stored =
            device != nullptr ? device->findParameterByIndex(link.target.paramIndex) : nullptr;
        if (stored == nullptr)
            continue;
        const float value =
            ParameterUtils::normalizedToModelValue(ParameterNormalizedValue{link.amount}, *stored)
                .value;
        if (value == stored->currentValue)
            continue;
        stored->currentValue = value;
        notifyDeviceParameterChanged(link.target.devicePath, link.target.paramIndex, value);
    }
}

bool TrackManager::holdTargetFollowsValue(const ChainNodePath& devicePath,
                                          const ParameterInfo& parameter,
                                          ParameterModelValue value) {
    const auto target = ControlTarget::pluginParam(devicePath, parameter.paramIndex);
    const float position = ParameterUtils::modelToNormalizedValue(value, parameter).value;
    bool held = false;
    const auto follow = [&](ModArray* mods) {
        if (mods == nullptr)
            return;
        for (auto& mod : *mods)
            if (articulation_modulator::isArticulations(mod))
                if (auto* link = mod.getLink(target); link != nullptr && link->enabled) {
                    fillHeldTargets(mod);
                    articulation_modulator::setTarget(mod, *link, position);
                    held = true;
                }
    };
    // The scopes that can link to the device: its own, the racks around it, and the track.
    for (auto path = devicePath; !path.steps.empty(); path = path.parent())
        follow(resolveChainNode(path).mods);
    if (devicePath.topLevelDeviceId != INVALID_DEVICE_ID)
        follow(resolveChainNode(devicePath).mods);
    follow(resolveChainNode(ChainNodePath::trackLevel(devicePath.trackId)).mods);
    return held;
}

void TrackManager::setModOneShot(const ChainNodePath& path, int modIndex, bool oneShot) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.oneShot = oneShot;
    // A completed one-shot must rearm when the mode is toggled, in either
    // direction: back to loop it should run again, and re-entering one-shot
    // should wait for the next trigger rather than stay latched complete.
    mod.oneShotComplete = false;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModTapPoint(const ChainNodePath& path, int modIndex, ModTapPoint point) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].tapPoint = point;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModTriggerMode(const ChainNodePath& path, int modIndex, LFOTriggerMode mode) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    if (const auto& mod = (*node.mods)[modIndex]; mod.sampleAccurate) {
        setModCurveTrigger(path, modIndex,
                           {.mode = mode,
                            .retrigger = mod.retrigger,
                            .thresholdDb = mod.audioThresholdDb,
                            .holdMs = mod.audioHoldMs});
        return;
    }
    (*node.mods)[modIndex].triggerMode = mode;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModCurveTrigger(const ChainNodePath& path, int modIndex,
                                      const ModCurveTrigger& trigger) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.triggerMode = trigger.mode;
    mod.retrigger = trigger.retrigger;
    mod.audioThresholdDb = std::clamp(trigger.thresholdDb, -60.0f, 0.0f);
    mod.audioHoldMs = std::clamp(trigger.holdMs, 0.0f, 1000.0f);
    mod.sampleAccurate = true;

    // The source track stays when the trigger moves between its notes and its audio.
    if (auto* device = getDeviceInChainByPath(path);
        device != nullptr && device->sidechain.isActive() &&
        (trigger.mode == LFOTriggerMode::MIDI || trigger.mode == LFOTriggerMode::Audio)) {
        const auto type = trigger.mode == LFOTriggerMode::Audio ? SidechainConfig::Type::Audio
                                                                : SidechainConfig::Type::MIDI;
        if (device->sidechain.type != type)
            setSidechainSource(device->id, device->sidechain.sourceTrackId, type);
    }
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModCurvePreset(const ChainNodePath& path, int modIndex, CurvePreset preset) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].curvePreset = preset;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModCurveState(const ChainNodePath& path, int modIndex, CurvePreset preset,
                                    const std::vector<CurvePointData>& points) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;

    auto& mod = (*node.mods)[modIndex];
    mod.curvePreset = preset;
    mod.curvePoints = points;
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::notifyModCurveChanged(const ChainNodePath& path) {
    DBG("[HardCorner] TrackManager::notifyModCurveChanged path=" << path.toString());
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModAudioAttack(const ChainNodePath& path, int modIndex, float ms) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].audioAttackMs = juce::jlimit(0.1f, 500.0f, ms);
}

void TrackManager::setModAudioRelease(const ChainNodePath& path, int modIndex, float ms) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].audioReleaseMs = juce::jlimit(1.0f, 2000.0f, ms);
}

void TrackManager::setModEnvelope(const ChainNodePath& path, int modIndex, const ModInfo& src) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.envAttackMs = juce::jlimit(0.0f, 30000.0f, src.envAttackMs);
    mod.envDecayMs = juce::jlimit(0.0f, 30000.0f, src.envDecayMs);
    mod.envSustain = juce::jlimit(0.0f, 1.0f, src.envSustain);
    mod.envReleaseMs = juce::jlimit(0.0f, 30000.0f, src.envReleaseMs);
    mod.envAttackCurve = juce::jlimit(-0.5f, 0.5f, src.envAttackCurve);
    mod.envDecayCurve = juce::jlimit(-0.5f, 0.5f, src.envDecayCurve);
    mod.envReleaseCurve = juce::jlimit(-0.5f, 0.5f, src.envReleaseCurve);
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModRandom(const ChainNodePath& path, int modIndex, const ModInfo& src) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.randomType = juce::jlimit(0, 1, src.randomType);
    mod.randomShape = juce::jlimit(0.0f, 1.0f, src.randomShape);
    mod.randomSmooth = juce::jlimit(0.0f, 1.0f, src.randomSmooth);
    mod.randomStepDepth = juce::jlimit(0.0f, 1.0f, src.randomStepDepth);
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModFollower(const ChainNodePath& path, int modIndex, const ModInfo& src) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    auto& mod = (*node.mods)[modIndex];
    mod.followerGainDb = juce::jlimit(-20.0f, 20.0f, src.followerGainDb);
    mod.followerAttackMs = juce::jlimit(1.0f, 5000.0f, src.followerAttackMs);
    mod.followerHoldMs = juce::jlimit(0.0f, 5000.0f, src.followerHoldMs);
    mod.followerReleaseMs = juce::jlimit(1.0f, 5000.0f, src.followerReleaseMs);
    mod.followerHpEnabled = src.followerHpEnabled;
    mod.followerHpFreq = juce::jlimit(20.0f, 20000.0f, src.followerHpFreq);
    mod.followerLpEnabled = src.followerLpEnabled;
    mod.followerLpFreq = juce::jlimit(20.0f, 20000.0f, src.followerLpFreq);
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::removeModLink(const ChainNodePath& path, int modIndex,
                                 const ControlTarget& target) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].removeLink(target);
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::clearAllModLinks(const ChainNodePath& path, int modIndex) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].links.clear();
    notifyDeviceModifiersChanged(path.trackId);
}

void TrackManager::setModEnabled(const ChainNodePath& path, int modIndex, bool enabled) {
    auto node = resolveChainNode(path);
    if (!indexInRange(node.mods, modIndex))
        return;
    (*node.mods)[modIndex].enabled = enabled;
    notifyTrackDevicesChanged(path.trackId);
}

void TrackManager::setModLiveValue(const ChainNodePath& path, ModId modId, ModType type,
                                   const ModLiveValue& live) {
    auto node = resolveChainNode(path);
    if (node.mods == nullptr)
        return;
    const auto mod = std::ranges::find(*node.mods, modId, &ModInfo::id);
    if (mod != node.mods->end() && articulation_modulator::isArticulations(*mod)) {
        if (articulation_modulator::followEngine(*mod, live.reading))
            showHeldTargets(*mod);
        return;
    }
    if (mod == node.mods->end() || mod->type != type || !mod->followsEngine())
        return;
    mod->value = live.value;
    mod->envStage = live.envStage;
    if (type == ModType::LFO) {
        mod->phase = live.phase;
        mod->triggerCount = live.triggerCount;
    }
}

void TrackManager::addModPage(const ChainNodePath& path) {
    auto node = resolveChainNode(path);
    if (!node.valid())
        return;
    magda::addModPage(*node.mods);
    notifyTrackDevicesChanged(path.trackId);
}

void TrackManager::removeModPage(const ChainNodePath& path) {
    auto node = resolveChainNode(path);
    if (!node.valid())
        return;
    if (magda::removeModPage(*node.mods))
        notifyTrackDevicesChanged(path.trackId);
}

void TrackManager::triggerMidiNoteOn(TrackId trackId, int noteNumber) {
    std::scoped_lock lock(midiTriggerMutex_);
    pendingMidiNoteOns_[trackId]++;
    pendingMidiNotes_[trackId].set(static_cast<std::size_t>(std::clamp(noteNumber, 0, 127)));
}

void TrackManager::triggerMidiNotesStarted(TrackId trackId, const std::bitset<128>& notes) {
    std::scoped_lock lock(midiTriggerMutex_);
    pendingMidiNotes_[trackId] |= notes;
}

const ModInfo* TrackManager::getModById(TrackId trackId, ModId modId) const {
    const auto* track = getTrack(trackId);
    if (!track)
        return nullptr;
    // Search track-level mods first
    for (const auto& mod : track->mods) {
        if (mod.id == modId)
            return &mod;
    }
    for (const auto& element : track->chain.fxChainElements) {
        if (std::holds_alternative<DeviceInfo>(element)) {
            for (const auto& mod : std::get<DeviceInfo>(element).mods) {
                if (mod.id == modId)
                    return &mod;
            }
        } else if (std::holds_alternative<std::unique_ptr<RackInfo>>(element)) {
            const auto& rackPtr = std::get<std::unique_ptr<RackInfo>>(element);
            if (rackPtr) {
                for (const auto& mod : rackPtr->mods) {
                    if (mod.id == modId)
                        return &mod;
                }
            }
        }
    }
    return nullptr;
}

void TrackManager::triggerMidiNoteOff(TrackId trackId) {
    std::scoped_lock lock(midiTriggerMutex_);
    pendingMidiNoteOffs_[trackId]++;
}

void TrackManager::triggerMidiNotesEnded(TrackId trackId) {
    std::scoped_lock lock(midiTriggerMutex_);
    pendingMidiNotesEnded_.insert(trackId);
}

TrackManager::TransportSnapshot TrackManager::consumeTransportState() {
    return {transportBpm_.load(std::memory_order_acquire),
            transportPlaying_.load(std::memory_order_acquire),
            transportJustStarted_.exchange(false, std::memory_order_acq_rel),
            transportJustLooped_.exchange(false, std::memory_order_acq_rel),
            transportJustStopped_.exchange(false, std::memory_order_acq_rel)};
}

void TrackManager::updateTransportState(bool playing, double bpm, bool justStarted,
                                        bool justLooped) {
    bool wasPlaying = transportPlaying_.exchange(playing, std::memory_order_acq_rel);
    transportBpm_.store(bpm, std::memory_order_release);
    if (justStarted)
        transportJustStarted_.store(true, std::memory_order_release);
    if (justLooped)
        transportJustLooped_.store(true, std::memory_order_release);
    if (wasPlaying && !playing)
        transportJustStopped_.store(true, std::memory_order_release);
}

// ============================================================================
// Mod Updates
// ============================================================================

void TrackManager::updateAllMods(double deltaTime, double bpm, bool transportJustStarted,
                                 bool transportJustLooped, bool transportJustStopped,
                                 bool transportPlaying) {
    // Snapshot MIDI trigger counts (thread-safe)
    std::map<TrackId, int> noteOnsThisTick;
    std::map<TrackId, int> noteOffsThisTick;
    std::map<TrackId, std::bitset<128>> notesThisTick;
    std::set<TrackId> notesEndedThisTick;
    {
        std::scoped_lock lock(midiTriggerMutex_);
        noteOnsThisTick.swap(pendingMidiNoteOns_);
        noteOffsThisTick.swap(pendingMidiNoteOffs_);
        notesThisTick.swap(pendingMidiNotes_);
        notesEndedThisTick.swap(pendingMidiNotesEnded_);
    }

    // Read audio-thread sidechain triggers from the lock-free bus.
    // These are kept separate from external MIDI — they only feed into
    // sidechain-sourced devices, not into the track's own MIDI trigger signal.
    auto& bus = SidechainTriggerBus::getInstance();
    std::map<TrackId, int> busNoteOnsThisTick;
    std::map<TrackId, int> busNoteOffsThisTick;
    for (const auto& track : tracks_) {
        if (track.id < 0 || track.id >= kMaxBusTracks)
            continue;
        uint64_t currentNoteOn = bus.getNoteOnCounter(track.id);
        uint64_t currentNoteOff = bus.getNoteOffCounter(track.id);
        int busNewNoteOns = static_cast<int>(currentNoteOn - lastBusNoteOn_[track.id]);
        int busNewNoteOffs = static_cast<int>(currentNoteOff - lastBusNoteOff_[track.id]);
        lastBusNoteOn_[track.id] = currentNoteOn;
        lastBusNoteOff_[track.id] = currentNoteOff;
        if (busNewNoteOns > 0)
            busNoteOnsThisTick[track.id] = busNewNoteOns;
        if (busNewNoteOffs > 0)
            busNoteOffsThisTick[track.id] = busNewNoteOffs;
    }

    // Compute per-track MIDI trigger signals for LFOs.
    // Both external MIDI (pendingMidiNoteOns_) and internal MIDI (SidechainTriggerBus)
    // feed into note-on retriggering. For sidechain MIDI, note-off is intentionally
    // ignored: external sidechain LFOs are note-on-only retriggers, not gated notes.
    // Held-note tracking remains only for direct external MIDI on the destination track.
    std::set<TrackId> midiNoteOnTracks;
    std::set<TrackId> midiAllNotesOffTracks;
    {
        // External MIDI trigger signals
        for (const auto& [id, count] : noteOnsThisTick) {
            if (count > 0)
                midiNoteOnTracks.insert(id);
        }

        // Internal (bus) MIDI trigger signals
        for (const auto& [id, count] : busNoteOnsThisTick) {
            if (count > 0)
                midiNoteOnTracks.insert(id);
        }

        // Track held-note state for gate-close detection (external MIDI only,
        // because bus note-off counts can be imprecise and would corrupt the
        // held count, preventing gate-close from ever firing)
        std::set<TrackId> activeTracks;
        for (const auto& [id, _] : noteOnsThisTick)
            activeTracks.insert(id);
        for (const auto& [id, _] : noteOffsThisTick)
            activeTracks.insert(id);

        for (auto trackId : activeTracks) {
            int prevHeld = midiHeldNotes_[trackId];
            int ons = noteOnsThisTick.count(trackId) ? noteOnsThisTick[trackId] : 0;
            int offs = noteOffsThisTick.count(trackId) ? noteOffsThisTick[trackId] : 0;
            int newHeld = std::max(0, prevHeld + ons - offs);
            midiHeldNotes_[trackId] = newHeld;

            if (prevHeld > 0 && newHeld == 0)
                midiAllNotesOffTracks.insert(trackId);
        }

        // Intentionally ignore bus note-offs. Cross-track MIDI sidechain is
        // note-on-only retriggering, so stopping on sidechain note-off creates
        // ambiguous edge cases when off/on land in the same mod-timer tick.

        // The engine's notes ending, clip and Step Sequencer ones included (#3305).
        midiAllNotesOffTracks.insert(notesEndedThisTick.begin(), notesEndedThisTick.end());
    }

    // Whether a source's track started a note the source passes.
    const auto sourceTriggered = [&](const SidechainConfig& source) {
        if (!source.filtersNotes())
            return midiNoteOnTracks.contains(source.sourceTrackId);
        const auto notes = notesThisTick.find(source.sourceTrackId);
        if (notes == notesThisTick.end())
            return false;
        for (int note = 0; note < 128; ++note)
            if (notes->second.test(static_cast<std::size_t>(note)) && source.passesNote(note))
                return true;
        return false;
    };

    // Lambda to update a single mod's phase and value.
    // Returns true if 'running' state changed (needs assignment sync).
    // scopeMacros / scopeMods are the SAME-scope macros / mods that may
    // target this mod's rate via a ModParam-kind link — used to compute the
    // effective rate so the UI animation matches what the audio LFO does.
    auto updateMod = [deltaTime, bpm, transportJustStarted, transportJustLooped,
                      transportJustStopped,
                      transportPlaying](ModInfo& mod, bool midiTriggered, bool midiNoteOff,
                                        const std::vector<MacroInfo>& scopeMacros,
                                        const std::vector<ModInfo>& scopeMods) -> bool {
        bool wasRunning = mod.running;
        ModTickInputs inputs{midiTriggered,       midiNoteOff,          bpm,
                             transportPlaying,    transportJustStarted, transportJustLooped,
                             transportJustStopped};
        // Skip disabled mods - set value to 0 so they don't affect modulation
        if (!mod.enabled) {
            mod.value = 0.0f;
            mod.triggered = false;
            return false;
        }

        // Only the engine hears an audio trigger (setModLiveValue).
        if (mod.triggerMode == LFOTriggerMode::Audio) {
            mod.triggered = false;
            mod.running = false;
            return wasRunning;
        }

        if (mod.type == ModType::Envelope) {
            // Only `running` is kept here. The value and stage are the engine's
            // (setModLiveValue).
            if (mod.triggerMode == LFOTriggerMode::Free) {
                mod.running = true;
            } else {
                bool triggerRequested = computeTriggerRequest(mod, inputs);
                if (shouldApplyTrigger(mod, triggerRequested)) {
                    mod.triggered = true;
                    mod.triggerCount++;
                    mod.running = true;
                } else {
                    mod.triggered = false;
                }
                if (shouldStopRunning(mod, inputs))
                    mod.running = false;
                if (mod.triggerMode == LFOTriggerMode::Transport && inputs.transportPlaying &&
                    !inputs.transportJustStopped)
                    mod.running = true;
            }
            return mod.running != wasRunning;
        }

        if (mod.type == ModType::LFO) {
            bool triggerRequested = computeTriggerRequest(mod, inputs);
            rearmOneShotIfNeeded(mod, triggerRequested);
            bool shouldTrigger = shouldApplyTrigger(mod, triggerRequested);

            if (shouldTrigger) {
                mod.phase = 0.0f;
                mod.triggered = true;
                mod.triggerCount++;
                mod.running = true;
            } else {
                mod.triggered = false;
            }

            if (shouldStopRunning(mod, inputs))
                mod.running = false;

            if (mod.triggerMode == LFOTriggerMode::Transport && inputs.transportPlaying &&
                !inputs.transportJustStopped && !mod.running) {
                mod.running = true;
            }

            if (mod.triggerMode == LFOTriggerMode::Transport && transportJustStopped &&
                !mod.running) {
                mod.running = false;
                mod.phase = 0.0f;
            }

            // Gate: only advance phase for Free mode, or when running for triggered modes
            bool shouldAdvance = (mod.triggerMode == LFOTriggerMode::Free) || mod.running;

            if (shouldAdvance) {
                // Calculate effective rate (Hz or tempo-synced)
                float effectiveRate = mod.rate;
                if (mod.tempoSync) {
                    effectiveRate = ModulatorEngine::calculateSyncRateHz(mod.syncDivision, bpm);
                }

                // Apply incoming ModParam-kind modulation from same-scope
                // macros / mods so the UI animation matches what the audio
                // LFO actually does. The visual sim mirrors it
                // by summing each link's offset * amount and
                // applying it as a multiplicative shift on the rate (the
                // rate slider is logarithmic 0.05..20 Hz, so a normalized
                // unit covers ~8.6 octaves — multiplying by 20/0.05 to the
                // power of total matches the slider's perceptual mapping
                // and what the user hears).
                float modTotal = 0.0f;
                for (const auto& m : scopeMacros) {
                    for (const auto& l : m.links) {
                        if (l.target.kind != ControlTarget::Kind::ModParam ||
                            l.target.modId != mod.id || l.target.modParamIndex != 0)
                            continue;
                        float offset = l.bipolar ? (m.value * 2.0f - 1.0f) : m.value;
                        modTotal += offset * l.amount;
                    }
                }
                for (const auto& m : scopeMods) {
                    if (m.id == mod.id)
                        continue;
                    for (const auto& l : m.links) {
                        if (!l.enabled || l.target.kind != ControlTarget::Kind::ModParam ||
                            l.target.modId != mod.id || l.target.modParamIndex != 0)
                            continue;
                        float offset = l.bipolar ? (m.value * 2.0f - 1.0f) : m.value;
                        modTotal += offset * l.amount;
                    }
                }
                if (modTotal != 0.0f) {
                    // 20 / 0.05 = 400 = ~8.64 octaves over normalized [-1, 1]
                    constexpr float kRateRangeRatio = 20.0f / 0.05f;
                    effectiveRate *= std::pow(kRateRangeRatio, modTotal);
                    effectiveRate = juce::jlimit(0.05f, 20.0f, effectiveRate);
                }

                // Update phase
                mod.phase += static_cast<float>(effectiveRate * deltaTime);
                if (mod.oneShot) {
                    // One-shot: clamp at end of cycle, hold final value
                    if (mod.phase >= 1.0f) {
                        mod.phase = 1.0f;
                        mod.running = false;
                        mod.oneShotComplete = true;
                    }
                } else {
                    // Loop: wrap at 1.0
                    while (mod.phase >= 1.0f)
                        mod.phase -= 1.0f;
                }
                // Apply phase offset when generating waveform
                if (mod.oneShot && mod.phase >= 1.0f) {
                    // One-shot end: return last point value directly to avoid
                    // wrap-around interpolation back toward the first point
                    mod.value = ModulatorEngine::generateOneShotEndValue(mod);
                } else {
                    float effectivePhase = std::fmod(mod.phase + mod.phaseOffset, 1.0f);
                    mod.value = ModulatorEngine::generateWaveformForMod(mod, effectivePhase);
                }
            } else {
                // Not running: one-shot holds end value, otherwise no output
                if (mod.oneShot)
                    mod.value = ModulatorEngine::generateOneShotEndValue(mod);
                else
                    mod.value = 0.0f;
            }
        }

        if (mod.type == ModType::Random) {
            // A preview of the engine's walk rather than a reading of it: a phase ramp at
            // `rate`, a fresh random target each time the phase wraps, and a shape-driven
            // hold->ramp between targets.
            bool triggerRequested = computeTriggerRequest(mod, inputs);
            if (shouldApplyTrigger(mod, triggerRequested)) {
                mod.phase = 0.0f;
                mod.triggered = true;
                mod.triggerCount++;
                mod.running = true;
            } else {
                mod.triggered = false;
            }
            if (shouldStopRunning(mod, inputs))
                mod.running = false;
            if (mod.triggerMode == LFOTriggerMode::Transport && inputs.transportPlaying &&
                !inputs.transportJustStopped)
                mod.running = true;

            bool shouldAdvance = (mod.triggerMode == LFOTriggerMode::Free) || mod.running;
            if (shouldAdvance) {
                float effectiveRate =
                    mod.tempoSync ? ModulatorEngine::calculateSyncRateHz(mod.syncDivision, bpm)
                                  : mod.rate;
                const float prevPhase = mod.phase;
                mod.phase += static_cast<float>(effectiveRate * deltaTime);
                bool stepped = false;
                while (mod.phase >= 1.0f) {
                    mod.phase -= 1.0f;
                    stepped = true;
                }
                if (stepped || mod.phase < prevPhase) {
                    // New step: pick a target within stepDepth of the current
                    // value, clamped to the unipolar [0,1] visual range (per-link
                    // amount/bipolar carry the actual modulation depth).
                    mod.randomPrev = mod.randomCurrent;
                    const float sd = mod.randomStepDepth * 0.5f;
                    const float lo = juce::jmax(0.0f, mod.randomCurrent - sd);
                    const float hi = juce::jmin(1.0f, mod.randomCurrent + sd);
                    static juce::Random rng;  // visual-only, message thread
                    mod.randomCurrent = lo + rng.nextFloat() * (hi - lo);
                    mod.randomDiff = mod.randomCurrent - mod.randomPrev;
                }
                // Smooth the phase (S-curve blend) then apply the shape ramp.
                const float s = mod.randomSmooth;
                const float sc = mod.phase * mod.phase * (3.0f - 2.0f * mod.phase);
                const float ph = (1.0f - s) * mod.phase + s * sc;
                const float shapeVal = mod.randomShape;
                if (shapeVal <= 0.0f || ph < (1.0f - shapeVal)) {
                    mod.value = mod.randomPrev;
                } else {
                    const float skewed = ((ph - 1.0f) / shapeVal) + 1.0f;
                    mod.value = mod.randomDiff * skewed + mod.randomPrev;
                }
                mod.value = juce::jlimit(0.0f, 1.0f, mod.value);
            } else {
                mod.value = 0.0f;
            }
        }
        return mod.running != wasRunning;
    };

    // Recursive lambda to update mods in chain elements
    // Returns true if any mod's running state changed
    std::function<bool(ChainElement&, bool, bool, TrackId)> updateElementMods =
        [&](ChainElement& element, bool midiTriggered, bool midiNoteOff,
            TrackId ownerTrackId) -> bool {
        bool changed = false;
        if (isDevice(element)) {
            DeviceInfo& device = magda::getDevice(element);
            bool deviceMidiTriggered = midiTriggered;
            bool deviceMidiNoteOff = midiNoteOff;

            // Cross-track sidechain: replace self triggers with source track's
            if (device.sidechain.isActive()) {
                // Replace self triggers with source track's MIDI triggers
                deviceMidiTriggered = sourceTriggered(device.sidechain);
                // Another track's releases stop nothing (PlanExecutor::feedNoteTriggers).
                deviceMidiNoteOff = false;
            }

            for (auto& mod : device.mods) {
                changed |= updateMod(mod, deviceMidiTriggered, deviceMidiNoteOff, device.macros,
                                     device.mods);
            }
            if (device.pads) {
                for (auto& pad : device.pads->chains) {
                    for (auto& padElement : pad.elements) {
                        // The grid's own sidechain is not its pads'.
                        changed |=
                            updateElementMods(padElement, midiTriggered, midiNoteOff, ownerTrackId);
                    }
                }
            }
        } else if (isRack(element)) {
            RackInfo& rack = magda::getRack(element);
            bool rackMidiTriggered = midiTriggered;
            bool rackMidiNoteOff = midiNoteOff;

            // A source belongs to its own scope: the rack takes none from its
            // contents, and its contents take none from it (ModSources.cpp).
            if (rack.sidechain.isActive()) {
                rackMidiTriggered = sourceTriggered(rack.sidechain);
                rackMidiNoteOff = false;
            }

            for (auto& mod : rack.mods) {
                changed |=
                    updateMod(mod, rackMidiTriggered, rackMidiNoteOff, rack.macros, rack.mods);
            }
            for (auto& chain : rack.chains) {
                for (auto& chainElement : chain.elements) {
                    changed |=
                        updateElementMods(chainElement, midiTriggered, midiNoteOff, ownerTrackId);
                }
            }
        }
        return changed;
    };

    // Update mods in all tracks, collect those needing assignment sync.
    // The master is not in tracks_, but its device mods can be driven by a
    // regular source track, so it needs the same message-thread mirror.
    std::vector<TrackId> tracksNeedingSync;
    auto updateTrackMods = [&](TrackInfo& track, bool hasBusEntry) {
        if (track.id < 0 || track.id >= kMaxBusTracks)
            hasBusEntry = false;
        bool trackMidiTriggered = hasBusEntry && midiNoteOnTracks.count(track.id) > 0;
        bool trackMidiNoteOff = hasBusEntry && midiAllNotesOffTracks.count(track.id) > 0;
        bool trackChanged = false;

        // Track-level mods (global scope)
        for (auto& mod : track.mods) {
            trackChanged |=
                updateMod(mod, trackMidiTriggered, trackMidiNoteOff, track.macros, track.mods);
        }

        // Device/rack-level mods
        for (auto& element : track.chain.fxChainElements) {
            trackChanged |=
                updateElementMods(element, trackMidiTriggered, trackMidiNoteOff, track.id);
        }
        if (trackChanged)
            tracksNeedingSync.push_back(track.id);
    };

    for (auto& track : tracks_)
        updateTrackMods(track, true);
    updateTrackMods(masterTrack_, false);

    // Notify to sync assignment values for tracks where running state changed
    for (auto trackId : tracksNeedingSync) {
        notifyDeviceModifiersChanged(trackId);
    }
}

}  // namespace magda
