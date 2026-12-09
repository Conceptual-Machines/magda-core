// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "controllers/ControllerParamWriter.hpp"

#include <algorithm>
#include <cmath>

#include "../../core/AutomationInfo.hpp"
#include "../../core/ModInfo.hpp"
#include "../../core/ParameterUtils.hpp"
#include "../../core/TrackManager.hpp"
#include "../DeviceParameterList.hpp"

namespace magda {

void DefaultControllerParamWriter::write(const ResolveResult& resolved, float value) {
    if (!resolved.ok())
        return;

    const float clamped = juce::jlimit(0.0f, 1.0f, value);

    switch (resolved.target.kind) {
        case ControlTarget::Kind::PluginParam:
            writePluginParam(resolved.target, clamped);
            break;
        case ControlTarget::Kind::DeviceMacro:
            writeMacro(resolved.target, clamped);
            break;
        case ControlTarget::Kind::ModParam:
            writeModParam(resolved.target, clamped);
            break;
        case ControlTarget::Kind::TrackVolume:
        case ControlTarget::Kind::TrackPan:
            writeTrackLevel(resolved.target, clamped);
            break;
        case ControlTarget::Kind::SendLevel:
            writeSendLevel(resolved.target, clamped);
            break;
        case ControlTarget::Kind::RackChainSelector:
            TrackManager::getInstance().setRackChainSelector(
                resolved.target.devicePath,
                ParameterUtils::normalizedToReal(clamped,
                                                 getParameterInfoForTarget(resolved.target)));
            break;
        case ControlTarget::Kind::RackChainNoteDelay: {
            auto& tracks = TrackManager::getInstance();
            const auto* chain = tracks.getChainByPath(resolved.target.devicePath);
            if (chain == nullptr)
                break;
            auto delay = chain->noteDelay;
            const auto real = ParameterUtils::normalizedToReal(
                clamped, getParameterInfoForTarget(resolved.target));
            if (delay.mode == ChainNoteDelay::Mode::Synced)
                delay.noteValue = juce::roundToInt(real);
            else
                delay.ms = real;
            tracks.setChainNoteDelay(resolved.target.devicePath, delay);
            break;
        }
        case ControlTarget::Kind::RackChainVolume:
        case ControlTarget::Kind::RackChainPan: {
            const auto real = ParameterUtils::normalizedToReal(
                clamped, getParameterInfoForTarget(resolved.target));
            auto& tracks = TrackManager::getInstance();
            if (resolved.target.kind == ControlTarget::Kind::RackChainVolume)
                tracks.setChainVolume(resolved.target.devicePath, real);
            else
                tracks.setChainPan(resolved.target.devicePath, real);
            break;
        }
        case ControlTarget::Kind::Tempo:
            // Not reachable from a control surface yet: OSC sets tempo through
            // ProjectApi, which is where the project's own limits live. Wire it
            // here alongside writeTrackLevel when something needs the target.
            break;
    }
}

// Track / master volume and pan. Deliberately routed through TrackManager
// rather than the engine parameter: the setters keep MAGDA's TrackInfo
// cache in sync and notify the inspector, mixer and headers, and
// setTrackVolume forwards MASTER_TRACK_ID to setMasterVolume, so
// @master.volume needs no special casing here.
void DefaultControllerParamWriter::writeTrackLevel(const ControlTarget& target, float clamped) {
    const auto trackId = target.devicePath.trackId;
    if (trackId == INVALID_TRACK_ID)
        return;

    // Same normalized -> real conversion the automation engine applies, so a
    // controller fader and an automation curve resolve to identical values.
    const ParameterInfo info = getParameterInfoForTarget(target);

    auto& trackMgr = TrackManager::getInstance();
    if (target.kind == ControlTarget::Kind::TrackVolume) {
        // The fader range is in dB; TrackManager expects linear gain. One home
        // for that pair, shared with the reader that inverts it.
        trackMgr.setTrackVolume(trackId, ParameterUtils::gainFromNormalized(clamped, info));
    } else {
        trackMgr.setTrackPan(trackId, ParameterUtils::normalizedToReal(clamped, info));
    }
}

// Send levels, through TrackManager for the same reason track levels are: the
// setter keeps TrackInfo in sync and notifies the mixer. The normalized -> dB
// -> linear-gain mapping is the one AutomationPlaybackEngine applies to the
// same target kind, so a send driven by a control surface and one driven by a
// curve land on the same value.
void DefaultControllerParamWriter::writeSendLevel(const ControlTarget& target, float clamped) {
    const auto trackId = target.devicePath.trackId;
    if (trackId == INVALID_TRACK_ID || target.sendBusIndex < 0)
        return;

    const ParameterInfo info = getParameterInfoForTarget(target);
    TrackManager::getInstance().setSendLevel(trackId, target.sendBusIndex,
                                             ParameterUtils::gainFromNormalized(clamped, info));
}

void DefaultControllerParamWriter::writePluginParam(const ControlTarget& target, float clamped) {
    auto& trackMgr = TrackManager::getInstance();
    const auto* device = trackMgr.getDeviceInChainByPath(target.devicePath);
    if (device == nullptr)
        return;

    // An addressed slot is mirrored in DeviceInfo. That is the fast path for
    // every subsequent controller event and, more importantly, names the
    // document base that automation and modulation offset. The live catalog is
    // only needed for a first/unmirrored edit. It can be sparse, so always find
    // by slot identity rather than list position.
    std::vector<ParameterInfo> described;
    const ParameterInfo* parameter = device->findParameterByIndex(target.paramIndex);
    if (parameter == nullptr) {
        described = deviceParameterList(*device, target.devicePath);
        const auto found =
            std::ranges::find(described, target.paramIndex, &ParameterInfo::paramIndex);
        if (found == described.end())
            return;
        parameter = &*found;
    }

    const auto modelValue = ParameterUtils::normalizedToModelValue(
        ParameterNormalizedValue::clamped(clamped), *parameter);
    trackMgr.setDeviceParameterValue(target.devicePath, *parameter, modelValue);
}

void DefaultControllerParamWriter::writeMacro(const ControlTarget& target, float clamped) {
    if (!target.devicePath.isValid())
        return;
    // setMacroValue takes the macro's owning ChainNodePath unchanged for every
    // valid scope (Track/Rack/Device). The previous per-getType() switch
    // dispatched to the same call in each arm.
    TrackManager::getInstance().setMacroValue(target.devicePath, target.paramIndex, clamped);
}

void DefaultControllerParamWriter::writeModParam(const ControlTarget& target, float clamped) {
    // Mirror the path used by AutomationPlaybackEngine::writeModRateFromCurve:
    // build an AutomationTarget for the rate, take its perceptual ParameterInfo
    // (logarithmic Hz or discrete sync division depending on the modifier's
    // tempoSync flag), map normalized → real through ParameterUtils, and write
    // via TrackManager so MAGDA state, the slider UI, and the live param
    // all stay in sync. A linear interp on the raw Hz range crammed every
    // audible rate change into the bottom 5% of the slider.
    ParameterInfo info = getParameterInfoForTarget(target);
    auto& trackMgr = TrackManager::getInstance();

    auto* track = trackMgr.getTrack(target.devicePath.trackId);
    const ModInfo* mod = nullptr;
    if (track) {
        if (target.devicePath.isValid()) {
            auto resolvedPath = trackMgr.resolvePath(target.devicePath);
            if (resolvedPath.valid && resolvedPath.rack) {
                for (const auto& m : resolvedPath.rack->mods)
                    if (m.id == target.modId) {
                        mod = &m;
                        break;
                    }
            } else if (resolvedPath.valid && resolvedPath.device) {
                for (const auto& m : resolvedPath.device->mods)
                    if (m.id == target.modId) {
                        mod = &m;
                        break;
                    }
            }
        }
        if (!mod) {
            for (const auto& m : track->mods)
                if (m.id == target.modId) {
                    mod = &m;
                    break;
                }
        }
    }
    const bool sync = mod && mod->tempoSync;

    // setModRate / setModSyncDivision accept the modifier's owning path
    // directly for Rack/TopLevelDevice/Device scopes; track-level modifiers
    // need the trackLevel path. Pick once instead of dispatching on getType().
    auto type = target.devicePath.getType();
    auto pathForWrite = (type == ChainNodeType::Rack || type == ChainNodeType::TopLevelDevice ||
                         type == ChainNodeType::Device)
                            ? target.devicePath
                            : ChainNodePath::trackLevel(target.devicePath.trackId);

    float real = ParameterUtils::normalizedToReal(clamped, info);
    if (sync) {
        int ordinal = juce::jlimit(1, 23, static_cast<int>(std::round(real)) + 1);
        SyncDivision division = teRateOrdinalToSyncDivision(ordinal);
        trackMgr.setModSyncDivision(pathForWrite, target.modId, division);
        return;
    }
    trackMgr.setModRate(pathForWrite, target.modId, real);
}

}  // namespace magda
