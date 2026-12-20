// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>

#include "ChainNodePath.hpp"
#include "TypeIds.hpp"

namespace magda {

/**
 * @brief Unified address for any parameter the system can write to.
 *
 * Replaces the three legacy addressing schemes (`MacroTarget`, `ModTarget`,
 * `AutomationTarget`, `StaticTarget`) with a single value type. Every consumer
 * — macro/mod links, automation lanes, MIDI bindings, alias resolvers —
 * speaks `ControlTarget`. Resolution to a writable parameter
 * happens once via `TargetResolver::resolveToParam`.
 *
 * Kind selects which secondary fields are meaningful:
 *
 *  - `PluginParam` — `devicePath` + `paramIndex` (param index into the
 *    plugin's automatable list).
 *  - `DeviceMacro` — `devicePath` + `paramIndex` (macro index on the macro
 *    array attached to the path's owner; Track/Rack/Device determines the
 *    array via `devicePath.getType()`).
 *  - `ModParam`    — `devicePath` (owning scope) + `modId` + `modParamIndex`
 *    (`modParamIndex == 0` is Rate, resolves to `rate` or `rateType` based on
 *    the modifier's tempo-sync flag).
 *  - `TrackVolume` — `devicePath` (track-level path).
 *  - `TrackPan`    — `devicePath` (track-level path).
 *  - `SendLevel`   — `devicePath` (track-level path) + `sendBusIndex`.
 *  - `Tempo`       — edit-scoped; no `devicePath`, no secondary fields. A
 *    global timeline value not bound to any track or device.
 *  - `RackChainSelector` — `devicePath` (rack path).
 *  - `RackChainNoteDelay` — `devicePath` (chain path).
 *  - `RackChainVolume`, `RackChainPan` — `devicePath` (chain path).
 */
struct ControlTarget {
    enum class Kind {
        PluginParam,  // default
        DeviceMacro,
        ModParam,
        TrackVolume,
        TrackPan,
        SendLevel,
        // Edit-scoped (no devicePath). Keep new edit-scoped kinds appended so
        // the serialized integer values of the device-bound kinds stay stable.
        Tempo,
        // A rack's chain selector, 0-127 (#1808). `devicePath` is the rack's.
        RackChainSelector,
        // A rack chain's note delay (#3578). `devicePath` is the chain's.
        RackChainNoteDelay,
        // A rack chain's fader (#3533), in dB and -1 to 1. `devicePath` is the chain's.
        RackChainVolume,
        RackChainPan,
    };

    Kind kind = Kind::PluginParam;
    ChainNodePath devicePath;

    int paramIndex = -1;           // PluginParam, DeviceMacro
    ModId modId = INVALID_MOD_ID;  // ModParam
    int modParamIndex = -1;        // ModParam (0 = Rate)
    int sendBusIndex = -1;         // SendLevel

    // Edit-scoped targets address a global/timeline value with no owning track
    // or device, so they carry no `devicePath`.
    bool isEditScoped() const {
        return kind == Kind::Tempo;
    }

    bool isValid() const {
        if (!isEditScoped() && !devicePath.isValid())
            return false;
        switch (kind) {
            case Kind::PluginParam:
            case Kind::DeviceMacro:
                return paramIndex >= 0;
            case Kind::ModParam:
                return modId != INVALID_MOD_ID && modParamIndex >= 0;
            case Kind::TrackVolume:
            case Kind::TrackPan:
                return true;
            case Kind::SendLevel:
                return sendBusIndex >= 0;
            case Kind::Tempo:
                return true;
            case Kind::RackChainSelector:
                return devicePath.getType() == ChainNodeType::Rack;
            case Kind::RackChainNoteDelay:
            case Kind::RackChainVolume:
            case Kind::RackChainPan:
                return devicePath.getType() == ChainNodeType::Chain;
        }
        return false;
    }

    bool operator==(const ControlTarget& other) const {
        if (kind != other.kind || devicePath != other.devicePath)
            return false;
        switch (kind) {
            case Kind::PluginParam:
            case Kind::DeviceMacro:
                return paramIndex == other.paramIndex;
            case Kind::ModParam:
                return modId == other.modId && modParamIndex == other.modParamIndex;
            case Kind::TrackVolume:
            case Kind::TrackPan:
                return true;
            case Kind::SendLevel:
                return sendBusIndex == other.sendBusIndex;
            case Kind::Tempo:
            case Kind::RackChainSelector:
            case Kind::RackChainNoteDelay:
            case Kind::RackChainVolume:
            case Kind::RackChainPan:
                return true;
        }
        return false;
    }

    bool operator!=(const ControlTarget& other) const {
        return !(*this == other);
    }

    // Factory helpers — concise construction at call sites.

    static ControlTarget pluginParam(const ChainNodePath& path, int paramIndex) {
        ControlTarget t;
        t.kind = Kind::PluginParam;
        t.devicePath = path;
        t.paramIndex = paramIndex;
        return t;
    }

    static ControlTarget deviceMacro(const ChainNodePath& path, int macroIndex) {
        ControlTarget t;
        t.kind = Kind::DeviceMacro;
        t.devicePath = path;
        t.paramIndex = macroIndex;
        return t;
    }

    static ControlTarget modParam(const ChainNodePath& scopePath, ModId modId, int modParamIndex) {
        ControlTarget t;
        t.kind = Kind::ModParam;
        t.devicePath = scopePath;
        t.modId = modId;
        t.modParamIndex = modParamIndex;
        return t;
    }

    static ControlTarget trackVolume(TrackId track) {
        ControlTarget t;
        t.kind = Kind::TrackVolume;
        t.devicePath = ChainNodePath::trackLevel(track);
        return t;
    }

    static ControlTarget trackPan(TrackId track) {
        ControlTarget t;
        t.kind = Kind::TrackPan;
        t.devicePath = ChainNodePath::trackLevel(track);
        return t;
    }

    static ControlTarget sendLevel(TrackId track, int sendBusIndex) {
        ControlTarget t;
        t.kind = Kind::SendLevel;
        t.devicePath = ChainNodePath::trackLevel(track);
        t.sendBusIndex = sendBusIndex;
        return t;
    }

    static ControlTarget rackChainSelector(const ChainNodePath& rackPath) {
        ControlTarget t;
        t.kind = Kind::RackChainSelector;
        t.devicePath = rackPath;
        return t;
    }

    static ControlTarget rackChainNoteDelay(const ChainNodePath& chainPath) {
        ControlTarget t;
        t.kind = Kind::RackChainNoteDelay;
        t.devicePath = chainPath;
        return t;
    }

    static ControlTarget rackChainVolume(const ChainNodePath& chainPath) {
        ControlTarget t;
        t.kind = Kind::RackChainVolume;
        t.devicePath = chainPath;
        return t;
    }

    static ControlTarget rackChainPan(const ChainNodePath& chainPath) {
        ControlTarget t;
        t.kind = Kind::RackChainPan;
        t.devicePath = chainPath;
        return t;
    }

    // Edit-scoped global tempo. No devicePath.
    static ControlTarget tempo() {
        ControlTarget t;
        t.kind = Kind::Tempo;
        return t;
    }

    // Legacy convenience — extract the leaf device id from devicePath.
    DeviceId deviceId() const {
        return devicePath.getDeviceId();
    }
};

// ============================================================================
// Canonical serialization
// ============================================================================

/**
 * @brief Serialize a target to its canonical persisted JSON form.
 *
 * Shape: `{kind, devicePath?, paramIndex, modId, modParamIndex, sendBusIndex}`.
 * `kind` is the stable string from `toString`, not an enum ordinal.
 * `devicePath` is omitted for edit-scoped kinds (see `isEditScoped`).
 *
 * Every consumer that persists a target — macro/mod links, automation lanes,
 * MIDI/OSC bindings, alias resolvers — should route through this rather than
 * hand-rolling a copy.
 */
juce::var toVar(const ControlTarget& target);

/**
 * @brief Parse a target from its canonical persisted JSON form.
 *
 * Returns false if `v` is not an object or carries an unrecognised `kind`.
 * A parsed target is not guaranteed meaningful — check `isValid()`.
 */
bool fromVar(const juce::var& v, ControlTarget& out);

/** @brief Parse a `toString` kind back to its enum value. */
std::optional<ControlTarget::Kind> parseControlTargetKind(juce::StringRef kind);

inline const char* toString(ControlTarget::Kind kind) {
    switch (kind) {
        case ControlTarget::Kind::PluginParam:
            return "plugin_param";
        case ControlTarget::Kind::DeviceMacro:
            return "device_macro";
        case ControlTarget::Kind::ModParam:
            return "mod_param";
        case ControlTarget::Kind::TrackVolume:
            return "track_volume";
        case ControlTarget::Kind::TrackPan:
            return "track_pan";
        case ControlTarget::Kind::SendLevel:
            return "send_level";
        case ControlTarget::Kind::Tempo:
            return "tempo";
        case ControlTarget::Kind::RackChainSelector:
            return "rack_chain_selector";
        case ControlTarget::Kind::RackChainNoteDelay:
            return "rack_chain_note_delay";
        case ControlTarget::Kind::RackChainVolume:
            return "rack_chain_volume";
        case ControlTarget::Kind::RackChainPan:
            return "rack_chain_pan";
    }
    return "unknown";
}

}  // namespace magda
