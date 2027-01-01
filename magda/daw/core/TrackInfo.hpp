// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <optional>

#include "ArticulationSet.hpp"
#include "ClipTypes.hpp"
#include "RackInfo.hpp"
#include "TrackChain.hpp"
#include "TrackRole.hpp"
#include "TrackTypes.hpp"
#include "TrackViewSettings.hpp"

namespace magda {

/**
 * @brief Links a MultiOut track back to its source instrument
 */
struct MultiOutTrackLink {
    TrackId sourceTrackId = INVALID_TRACK_ID;     // Parent track hosting the instrument
    DeviceId sourceDeviceId = INVALID_DEVICE_ID;  // The multi-out instrument device
    int outputPairIndex = 0;                      // Which stereo pair (0 = main, 1 = 3-4, etc.)
};

/**
 * @brief Links a Pad track to the Drum Grid pad whose channel it is (#3010).
 *
 * The grid's track is the Pad track's parent, so the link names only the pad.
 */
struct PadChannelLink {
    DeviceId gridId = INVALID_DEVICE_ID;
    ChainId padId = INVALID_CHAIN_ID;

    bool operator==(const PadChannelLink&) const = default;
};

/**
 * @brief Describes a send from this track to an aux track
 */
struct SendInfo {
    int busIndex = 0;                        // aux bus index
    float level = 1.0f;                      // Send level (0.0 - 1.0)
    bool preFader = false;                   // Pre/post fader
    TrackId destTrackId = INVALID_TRACK_ID;  // Target aux track (for display)
    bool enabled = true;
    juce::String id;  // Stable public identity; older projects may leave this empty

    bool operator==(const SendInfo&) const = default;
};

/** The routing selectors owned by one track, and its MIDI channels (#2209). */
struct TrackRoutingState {
    TrackId trackId = INVALID_TRACK_ID;
    juce::String audioInput;
    juce::String midiInput;
    juce::String audioOutput;
    juce::String midiOutput;
    int midiInputChannel = 0;
    int midiOutputChannel = 0;

    bool operator==(const TrackRoutingState&) const = default;
};

enum class InputMonitorMode { Off, In, Auto };

/**
 * @brief Track data structure containing all track properties
 */
struct TrackInfo {
    TrackId id = INVALID_TRACK_ID;      // Unique identifier
    TrackType type = TrackType::Media;  // Track type
    juce::String name;                  // Track name
    juce::Colour colour;                // Track color
    /// What the track holds (#3497, #3504); the user or an agent sets it, never a guess.
    TrackRole role = TrackRole::None;

    // Hierarchy
    TrackId parentId = INVALID_TRACK_ID;  // Parent track (for grouped tracks)
    std::vector<TrackId> childIds;        // Child tracks (for groups)

    // Mixer state
    float volume = 1.0f;  // Volume level (0-1), default is unity gain (0dB)
    float pan = 0.0f;     // Pan position (-1 to 1)
    // User-set fader positions — updated only by explicit user gestures, never by
    // automation playback writes. Used as the recording seed so that
    // seedBaselines() captures the intended position even when automation has
    // been driving track->volume during a prior playback session.
    float manualVolume = 1.0f;
    float manualPan = 0.0f;
    bool muted = false;
    bool soloed = false;
    /// Heard whatever else is soloed. The host's own tracks (master input, audition sources) are;
    /// not saved (#3081).
    bool soloSafe = false;
    bool recordArmed = false;
    InputMonitorMode inputMonitor = InputMonitorMode::Off;
    bool frozen = false;  // Track is frozen (rendered to audio, plugins disabled)
    /// Off renders nothing: no devices, no clips, no output or sends. A track also counts as off
    /// while it holds a device this build does not register, without this being written (#3101).
    bool enabled = true;
    TrackPlaybackMode playbackMode = TrackPlaybackMode::Arrangement;

    // Mixer UI layout. Zero/negative channel width means "use default"; fader
    // inset is the empty space above the fader and therefore controls fader height.
    int mixerChannelWidth = 0;
    int mixerFaderTopInset = 0;

    // The session clip currently active on this track. Set on launch, cleared on
    // explicit stop.  Transport stop/start does not touch this — it is the
    // single source of truth for which clip to re-launch on transport resume.
    ClipId activeSessionClipId = INVALID_CLIP_ID;

    // Routing
    juce::String midiInputDevice;    // MIDI input device ID ("all", device ID, or empty for none)
    juce::String midiOutputDevice;   // MIDI output device ID, "track:<id>", or empty for none
    juce::String audioInputDevice;   // Audio input device/channel (device ID or empty for none)
    juce::String audioOutputDevice;  // Audio output routing (default: "master")
    int midiInputChannel = 0;        // Channel the MIDI input passes, 1-16, or 0 for any (#2209)
    int midiOutputChannel = 0;       // Channel the MIDI Out rewrites to, 1-16, or 0 to leave as is
    /// The MIDI input the audio input cleared, put back when the audio input goes back to none.
    juce::String midiInputBeforeAudio;

    TrackRoutingState routingState() const {
        return {id,
                audioInputDevice,
                midiInputDevice,
                audioOutputDevice,
                midiOutputDevice,
                midiInputChannel,
                midiOutputChannel};
    }

    // Sends (to aux tracks)
    std::vector<SendInfo> sends;

    // Aux bus index (assigned when type == Aux, used for AuxReturn/AuxSend bus matching)
    int auxBusIndex = -1;

    // Multi-output link (set when type == MultiOut)
    std::optional<MultiOutTrackLink> multiOutLink;

    // Pad link (set when type == Pad)
    std::optional<PadChannelLink> padLink;

    // Signal chain: main (pre-fader) FX tree + post-fader FX list. The track
    // fader (VolumeAndPan) sits structurally between the two segments.
    TrackChain chain;

    // View settings per view mode
    TrackViewSettingsMap viewSettings;

    // Track-level modulators and macros (global: can target any device in the chain)
    ModArray mods = createDefaultMods(0);
    MacroArray macros = createDefaultMacros();

    /// The articulations the track's MIDI clips choose from (#3885).
    ArticulationSet articulationSet;
    /// A device in the FX chain whose named states they choose from instead.
    DeviceId articulationDevice = INVALID_DEVICE_ID;
    /// A rack in the FX chain whose variations they choose from instead (#3921).
    RackId articulationRack = INVALID_RACK_ID;
    /// The states of an Articulations modulator instead: that rack's, or the track's without one
    /// (#3922). A device's are among its named states.
    bool articulationModulators = false;

    /// The chain preset last loaded or saved here; the chain header's preset box shows it.
    juce::String chainPresetName;

    // Track-level panel UI state
    bool globalModsPanelOpen = false;
    bool globalMacrosPanelOpen = false;
    int selectedGlobalModIndex = -1;
    int selectedGlobalMacroIndex = -1;

    // Default constructor
    TrackInfo() = default;

    // Move operations (default is fine)
    TrackInfo(TrackInfo&&) = default;
    TrackInfo& operator=(TrackInfo&&) = default;

    // Copy constructor. chain deep-copies via TrackChain's own copy constructor.
    TrackInfo(const TrackInfo& other) = default;

    // Copy assignment - deep copies chainElements
    TrackInfo& operator=(const TrackInfo& other) {
        if (this != &other) {
            id = other.id;
            type = other.type;
            name = other.name;
            colour = other.colour;
            role = other.role;
            parentId = other.parentId;
            childIds = other.childIds;
            volume = other.volume;
            pan = other.pan;
            manualVolume = other.manualVolume;
            manualPan = other.manualPan;
            muted = other.muted;
            soloed = other.soloed;
            soloSafe = other.soloSafe;
            recordArmed = other.recordArmed;
            inputMonitor = other.inputMonitor;
            frozen = other.frozen;
            enabled = other.enabled;
            playbackMode = other.playbackMode;
            mixerChannelWidth = other.mixerChannelWidth;
            mixerFaderTopInset = other.mixerFaderTopInset;
            activeSessionClipId = other.activeSessionClipId;
            midiInputDevice = other.midiInputDevice;
            midiInputBeforeAudio = other.midiInputBeforeAudio;
            midiOutputDevice = other.midiOutputDevice;
            audioInputDevice = other.audioInputDevice;
            audioOutputDevice = other.audioOutputDevice;
            midiInputChannel = other.midiInputChannel;
            midiOutputChannel = other.midiOutputChannel;
            sends = other.sends;
            auxBusIndex = other.auxBusIndex;
            multiOutLink = other.multiOutLink;
            padLink = other.padLink;
            viewSettings = other.viewSettings;
            mods = other.mods;
            macros = other.macros;
            articulationSet = other.articulationSet;
            articulationDevice = other.articulationDevice;
            articulationRack = other.articulationRack;
            articulationModulators = other.articulationModulators;
            chainPresetName = other.chainPresetName;
            globalModsPanelOpen = other.globalModsPanelOpen;
            globalMacrosPanelOpen = other.globalMacrosPanelOpen;
            selectedGlobalModIndex = other.selectedGlobalModIndex;
            selectedGlobalMacroIndex = other.selectedGlobalMacroIndex;
            chain = other.chain;
        }
        return *this;
    }

    // Check if this track has an instrument device in its chain
    bool hasInstrument() const {
        for (const auto& element : chain.fxChainElements) {
            if (isDevice(element) && getDevice(element).isInstrument)
                return true;
            if (isRack(element)) {
                const auto& rack = getRack(element);
                for (const auto& chain : rack.chains) {
                    for (const auto& e : chain.elements) {
                        if (isDevice(e) && getDevice(e).isInstrument)
                            return true;
                    }
                }
            }
        }
        return false;
    }

    // Hierarchy helpers
    bool hasParent() const {
        return parentId != INVALID_TRACK_ID;
    }
    bool hasChildren() const {
        return !childIds.empty();
    }
    bool isGroup() const {
        return type == TrackType::Group;
    }
    bool isSeparator() const {
        return type == TrackType::Separator;
    }
    bool carriesSignal() const {
        return traitsOf(type).carriesSignal;
    }
    // The chord track stays where the views put it (#3228), and a separator has
    // no signal for a group to sum.
    bool canJoinGroup() const {
        return type != TrackType::Chord && carriesSignal();
    }
    bool isTopLevel() const {
        return parentId == INVALID_TRACK_ID;
    }

    // Both of these used to be their own list of types to exclude, and the two
    // lists differed by one member. They now read the same table every other
    // question reads (TrackTypes.hpp), which is what stops them drifting.
    bool takesExternalInput() const {
        return traitsOf(type).takesExternalInput;
    }

    bool canHostInstrument() const {
        return traitsOf(type).hostsInstrument;
    }

    // Whether a user may put a clip of this kind on the track: drop a file on
    // it, drag one in, nudge one over. See UserClipAcceptance for why this
    // takes the kind rather than answering yes or no for the whole track.
    //
    // A Progressions lane answers yes to MIDI, because a progression is a MIDI
    // clip. Whether the material really is a progression is a question about
    // content, so it is asked where the content is readable -- at the drop,
    // which has the file.
    bool acceptsUserClip(ClipType clipType) const {
        switch (traitsOf(type).userClips) {
            case UserClipAcceptance::None:
                return false;
            case UserClipAcceptance::Any:
                return true;
            case UserClipAcceptance::MidiOnly:
            case UserClipAcceptance::Progressions:
                return clipType == ClipType::MIDI;
        }
        return false;
    }

    // Whether anything at all may be placed here, for the callers that have no
    // clip in hand yet.
    bool acceptsAnyUserClip() const {
        return traitsOf(type).userClips != UserClipAcceptance::None;
    }

    // Enforce the track-type invariants on this struct's own fields. Input-less
    // tracks (Aux send buses, Group summing tracks) only pass signal from
    // elsewhere: they take no external audio/MIDI input and so cannot be
    // monitored or record-armed. This is the single normalization boundary for
    // those rules. Aggregate entry points that accept or mutate whole track
    // state (create, restore, deserialize) call it so persistence and importers
    // stay mechanical and cannot let stale on-disk input state become live.
    void normalizeForType() {
        if (!takesExternalInput()) {
            recordArmed = false;
            inputMonitor = InputMonitorMode::Off;
            midiInputDevice = "";
            midiInputBeforeAudio = "";
            midiInputChannel = 0;
            audioInputDevice = "";
        }
    }

    // MIDI input helpers
    //
    // Single source of truth for "does this track listen to live MIDI input".
    // Gated purely on the track's own monitor/arm state - NOT on selection - so
    // the MIDI routing (MidiInputRouter) and the UI activity light agree. A track
    // listens when input monitoring is enabled (In/Auto) or it is record-armed.
    bool receivesLiveMidiInput() const {
        return inputMonitor != InputMonitorMode::Off || recordArmed;
    }

    /// Live input reaches the chain: In always, Auto while armed, Off never.
    /// Recording is decided by recordArmed alone and ignores this.
    bool monitorsInput() const {
        return inputMonitor == InputMonitorMode::In ||
               (inputMonitor == InputMonitorMode::Auto && recordArmed);
    }

    // View settings helpers
    bool isVisibleIn(ViewMode mode) const {
        return viewSettings.isVisible(mode);
    }
    bool isLockedIn(ViewMode mode) const {
        return viewSettings.isLocked(mode);
    }
    bool isCollapsedIn(ViewMode mode) const {
        return viewSettings.isCollapsed(mode);
    }
};

}  // namespace magda
