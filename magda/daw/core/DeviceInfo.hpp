// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "KitRow.hpp"
#include "MacroInfo.hpp"
#include "ModInfo.hpp"
#include "ParameterInfo.hpp"
#include "SidechainPort.hpp"
#include "TypeIds.hpp"

namespace magda {

struct RackInfo;

/**
 * @brief Value-semantic owner for a device's pad chains.
 *
 * RackInfo is incomplete here -- RackInfo.hpp includes this header, so it
 * cannot be included back -- and DeviceInfo is copied by value throughout the
 * app. A bare unique_ptr would make DeviceInfo non-copyable and a shared_ptr
 * would make two copies of a device share one set of pads. This owns the rack,
 * copies it deep, and keeps its own rule of five out of line so DeviceInfo
 * needs none of its own.
 */
class PadRack {
  public:
    PadRack();
    ~PadRack();
    PadRack(const PadRack& other);
    PadRack& operator=(const PadRack& other);
    PadRack(PadRack&& other) noexcept;
    PadRack& operator=(PadRack&& other) noexcept;

    explicit operator bool() const {
        return rack_ != nullptr;
    }
    RackInfo* get() const {
        return rack_.get();
    }
    RackInfo* operator->() const {
        return rack_.get();
    }
    void reset(std::unique_ptr<RackInfo> rack);

  private:
    std::unique_ptr<RackInfo> rack_;
};

/**
 * @brief Plugin format enumeration
 *
 * Values are serialized as raw ints by TrackSerializer, so they are fixed:
 * append new formats, never renumber the existing ones.
 *
 * Slot 2 previously held VST2, which MAGDA has never hosted
 * (JUCE_PLUGINHOST_VST is not set on any target), so nothing could be scanned
 * as one and no saved project can contain a working device with that value.
 * LV2 reuses it rather than leaving a permanent hole.
 */
enum class PluginFormat {
    VST3 = 0,
    AU = 1,
    LV2 = 2,
    Internal = 3,
};

inline std::optional<PluginFormat> maybePluginFormatFromName(const juce::String& pluginFormatName) {
    if (pluginFormatName.containsIgnoreCase("VST3"))
        return PluginFormat::VST3;
    if (pluginFormatName.containsIgnoreCase("AudioUnit") || pluginFormatName.equalsIgnoreCase("AU"))
        return PluginFormat::AU;
    if (pluginFormatName.containsIgnoreCase("LV2"))
        return PluginFormat::LV2;
    return std::nullopt;
}

/** True for ints that name a live PluginFormat. Guards the deserializer
 *  against values a newer build might write. */
inline bool isKnownPluginFormatValue(int value) {
    return value >= static_cast<int>(PluginFormat::VST3) &&
           value <= static_cast<int>(PluginFormat::Internal);
}

inline PluginFormat pluginFormatFromName(const juce::String& pluginFormatName) {
    if (auto format = maybePluginFormatFromName(pluginFormatName))
        return *format;
    return PluginFormat::VST3;
}

/**
 * @brief Device type classification
 *
 * Instruments generate audio/MIDI, effects process audio, MIDI devices process
 * or analyse MIDI without audio I/O, and Analysis devices are transparent
 * passthroughs (oscilloscope, spectrum) that visualise the signal and expose
 * no macros or mods.
 */
enum class DeviceType { Instrument, Effect, MIDI, Analysis };

/**
 * @brief Describes a single stereo output pair from a multi-output plugin
 *
 * Declarative content only. Whether a pair is routed anywhere, and to which
 * track, is NOT here: that is ownership of a generated child track, which
 * belongs to one placed instance of the device rather than to the device's
 * description of itself. A `DeviceInfo` is copied by duplication, preset import
 * and paste, and a copy that carried `active` and `trackId` claimed the child
 * track of the device it was copied from, leaving the copy silent while the
 * link still named the original (#2220).
 *
 * The child track's `TrackInfo::multiOutLink` is the one record. Ask
 * `TrackManager::multiOutChildTrack()` which track a pair drives, and
 * `TrackManager::multiOutPairIsActive()` whether it drives one at all.
 */
struct MultiOutOutputPair {
    int outputIndex = 0;  // 0-based pair index (0 = main 1,2)
    juce::String name;    // From plugin channel names, e.g. "St.3-4"
    int firstPin = 1;     // 1-based rack output pin for left channel
    int numChannels = 2;  // 1=mono, 2=stereo
};

/**
 * @brief Multi-output configuration for instruments with >2 output channels
 */
struct MultiOutConfig {
    bool isMultiOut = false;
    int totalOutputChannels = 0;
    std::vector<MultiOutOutputPair> outputPairs;
};

/**
 * @brief Where a device's sidechain key comes from, and what happens on the way.
 *
 * A source rather than a track id (#2329). The track is only half of where a
 * key is taken from: @ref tapPoint says which of the two points on that track
 * it is taken at, @ref gainDb trims it on the edge before the device sees it,
 * and @ref listen monitors it in place of the device's own output. Adding a
 * kind of source later -- a hardware input, a rack chain -- is a field here
 * rather than a rewrite of everything that carries one.
 *
 * RackInfo carries this struct too, for a rack's own trigger and follower
 * source. Only @ref type and @ref sourceTrackId mean anything there.
 */
struct SidechainConfig {
    enum class Type { None, Audio, MIDI };
    Type type = Type::None;
    TrackId sourceTrackId = INVALID_TRACK_ID;

    /// A configured source may be temporarily disabled without forgetting it.
    /// Older projects have no such field and therefore load enabled, preserving
    /// their historical behaviour.
    bool enabled = true;

    /// Which point on the source track the key is taken at, the points a
    /// modifier chooses between. PostFader is what a project that predates the
    /// field was rendered against; a new source starts at PostFx.
    ModTapPoint tapPoint = ModTapPoint::PostFader;

    /// Trim on the key, applied on the edge feeding the device rather than
    /// inside it.
    float gainDb = 0.0f;

    /// 12 dB/oct filters on the key after its trim. A cutoff is a value;
    /// switching a filter in or out recompiles.
    bool highPassEnabled = false;
    float highPassHz = 100.0f;
    bool lowPassEnabled = false;
    float lowPassHz = 5000.0f;

    /// The notes a MIDI source passes, inclusive.
    int noteLow = 0;
    int noteHigh = 127;

    /// Monitor the key instead of what the device made of its input. A value
    /// the plan reads per block, so turning it on rebuilds nothing.
    bool listen = false;

    bool isActive() const {
        return enabled && isConfigured();
    }

    bool isConfigured() const {
        return type != Type::None && sourceTrackId != INVALID_TRACK_ID;
    }

    /// Whether the slot actually monitors its key. Only an audio key can be
    /// monitored: a MIDI source feeds the device's MIDI slot and leaves the
    /// sidechain slot empty, so a device "listening" to one would put out the
    /// silence that slot carries. Asked here rather than at each reader,
    /// because @ref listen survives a change of source type and the model can
    /// therefore hold the pair legitimately.
    bool listensToKey() const {
        return listen && isActive() && type == Type::Audio;
    }

    bool filtersKey() const {
        return type == Type::Audio && (highPassEnabled || lowPassEnabled);
    }

    bool filtersNotes() const {
        return type == Type::MIDI && (noteLow > 0 || noteHigh < 127);
    }

    bool passesNote(int note) const {
        return !filtersNotes() || (note >= noteLow && note <= noteHigh);
    }

    bool operator==(const SidechainConfig&) const = default;
};

/// The Remote API's name for a sidechain type.
inline const char* sidechainTypeName(SidechainConfig::Type type) {
    switch (type) {
        case SidechainConfig::Type::Audio:
            return "audio";
        case SidechainConfig::Type::MIDI:
            return "midi";
        case SidechainConfig::Type::None:
            break;
    }
    return "none";
}

/**
 * @brief A hardware insert: what leaves the machine and what comes back (#2245).
 *
 * Model values rather than a plugin's state blob, and that is the point of it.
 * The native engine compiles an insert into a send op and a return op with the
 * outside world between them, and it compiles from the model like everything
 * else.
 *
 * Send and return are declared separately because they are separate. An
 * external effect sends audio and gets audio back; an external instrument sends
 * MIDI and gets audio back; a device that only listens has no send at all.
 *
 * @ref manualAdjustMs is the user's correction on top of the measured round
 * trip, in milliseconds, and it may be negative: an interface reports its own
 * buffering and knows nothing about the converter and the cable past it, so the
 * measured figure is a lower bound that somebody with a loopback puts right.
 */
struct InsertConfig {
    enum class Endpoint { None, Audio, MIDI };

    Endpoint sendType = Endpoint::None;
    Endpoint returnType = Endpoint::None;

    /// The hardware device each end names, as the audio settings name it. Empty
    /// is an end that was never pointed anywhere, which is not the same as an
    /// end that is not used: a send of type Audio with no device is an insert
    /// somebody half configured, and it is reported rather than passed through.
    juce::String sendDevice;
    juce::String returnDevice;

    double manualAdjustMs = 0.0;

    /// The MIDI channel the insert sends on, 1 to 16: an instrument's notes are moved onto it,
    /// and the CC knobs go out on it (#3164).
    int midiChannel = 1;

    /// The MIDI port an effect's CC knobs go to, since its send is audio. An instrument's go
    /// to its MIDI send.
    juce::String ccDevice;

    /// One CC knob: the device parameter that holds its value, 0 to 127, and the CC it sends.
    struct CcSlot {
        int paramIndex = 0;
        int ccNumber = 0;

        bool operator==(const CcSlot&) const = default;
    };
    std::vector<CcSlot> ccSlots;
    /// The parameter index the next knob takes. Never handed out twice, so a lane or link left
    /// on a removed knob cannot reach a later one.
    int nextCcParamIndex = 0;

    bool operator==(const InsertConfig&) const = default;

    /// Whether this device is an insert at all. False for every ordinary
    /// device, which is what keeps the compiler from having to know a plugin id
    /// to recognise one.
    bool isActive() const {
        return sendType != Endpoint::None || returnType != Endpoint::None;
    }
};

/**
 * @brief Loading state for a device's underlying plugin
 *
 * Unavailable is a MAGDA device this build does not register (#3101). Its slot
 * marks its own copy; the model never holds it.
 */
enum class DeviceLoadState { Loaded, Loading, Failed, Unavailable };

/**
 * @brief How a read-only meter asks to be drawn in a grid cell.
 */
enum class MeterStyle {
    Bar,        // filled bar across the cell
    Numerical,  // value as text, no bar
    Led,        // lamp whose brightness tracks the value
};

/**
 * @brief A read-only value a device reports back to the host.
 *
 * Deliberately not a ParameterInfo. A meter is written by the device and read
 * by the UI, so it can never be automated, modulated, macro-linked or MIDI
 * learned, and keeping it out of `DeviceInfo::parameters` is what guarantees
 * that, since every binding surface walks that list. This struct describes the
 * meter; the live reading is polled by the cell, not carried here.
 *
 * Runtime Faust devices populate this from `hbargraph` / `vbargraph`.
 */
struct MeterInfo {
    /// Index into the device's own output pool, passed back to the device
    /// when the cell polls for a reading.
    int meterIndex = -1;
    juce::String name;
    juce::String unit;
    juce::String group;    // page/tab name, same rule as ParameterInfo::group
    juce::String tooltip;  // hover help
    float minValue = 0.0f;
    float maxValue = 1.0f;
    int widthCells = 1;
    MeterStyle style = MeterStyle::Bar;
    /// Declared as a vertical bargraph. A run of these in one group can be
    /// banked side by side rather than each taking a cell of its own.
    bool vertical = false;
};

/**
 * @brief Device/plugin information stored on a track
 */
struct DeviceInfo {
    DeviceId id = INVALID_DEVICE_ID;

    // No runtime lifetime identity lives here. Which live assignment a slot
    // holds is owned by the runtime that runs the plugins, and is a handle
    // rather than a value (PluginAssignments.hpp): a value type cannot tell a
    // snapshot from an undo record from a browser template from a duplicate
    // from a new live placement, because every one of those is the same copy
    // (#2261).

    juce::String name;  // Display name (e.g., "Pro-Q 3")

    // MAGDA's loader/model id for this device. For internal devices this is
    // the canonical id ("4osc", "drumgrid"). For external plugins it is
    // usually initialised from the scanned plugin identifier, but call sites
    // that need a user-global plugin key should use
    // PluginPreferences::identifierForDevice() rather than choosing between
    // pluginId and uniqueId themselves.
    juce::String pluginId;

    juce::String manufacturer;  // Plugin vendor
    PluginFormat format = PluginFormat::VST3;
    bool isInstrument = false;  // true for instruments (synths, samplers), false for effects
    DeviceType deviceType = DeviceType::Effect;  // Instrument, Effect, or MIDI

    // User/browser categorization override (e.g. "MIDI FX"). This is UX
    // metadata only; it must not rewrite JUCE scan facts or routing
    // capabilities such as isInstrument, canReceiveMidi, or producesMidi.
    juce::String browserCategoryOverride;

    // External plugin identity from JUCE. Populated for scanned VST/AU/etc.
    // plugins using PluginDescription::createIdentifierString(); it is not
    // guaranteed for internal MAGDA devices.
    juce::String uniqueId;
    juce::String fileOrIdentifier;  // Path to plugin file or AU identifier

    bool bypassed = false;   // Device bypass state
    bool deltaSolo = false;  // Hear the processed signal minus its latency-aligned dry input
    bool expanded = true;    // UI expanded state

    // UI panel visibility states
    bool modPanelOpen = false;    // Modulator panel visible
    bool gainPanelOpen = false;   // Gain panel visible
    bool paramPanelOpen = false;  // Parameter panel visible
    bool aiPanelOpen = false;     // AI sound-design panel visible
    /// The preset last loaded or saved here, by its path; the device's preset box shows it.
    juce::String presetName;
    // Which of a faceplate device's two views show; at least one always does.
    bool faceplateShown = true;
    bool paramsShown = true;
    /// Whether a sequencer's faceplate shows its time bend beside the controls.
    bool timeBendShown = true;
    /// Whether a sampler's faceplate shows its zone list (#3098).
    bool zonesShown = true;
    /// Whether a synth's faceplate shows its first panel (FM's OPS, Poly Synth's OSC) and FM's
    /// modulation matrix (#3201).
    bool oscPanelShown = true;
    bool matrixShown = true;
    /// Whether a faceplate shows its filter panel (Poly Synth, FM, Convolution) and Poly Synth its
    /// envelopes (#3827).
    bool filterPanelShown = true;
    bool envelopePanelShown = true;
    /// Whether a faceplate shows its visualisation panel: Halo's spectrum, Nimbus's grain cloud
    /// (#3201), the Sampler's waveform and envelopes (#3894).
    bool vizShown = true;
    /// Whether the Convolution faceplate shows its OUTPUT panel (#3201).
    bool outputShown = true;
    /// Whether a Drum Grid shows its pad mix panel and its pad chain (#3144).
    bool padPanelShown = true;
    bool padChainShown = true;

    // AI panel output text — transient runtime state, NOT serialized to disk.
    // Lives on DeviceInfo so the streamed prompt/result history survives slot
    // rebuilds (TrackChainContent::rebuildNodeComponents tears down the
    // owning DeviceSlotComponent on any notifyTrackDevicesChanged).
    juce::String aiPanelOutput;

    // Serialized llm::Conversation (JSON) for the device's AI panel, so multi-
    // turn refinement ("make it brighter") survives slot rebuilds. Like
    // aiPanelOutput this is transient runtime state, owned by the agent: read
    // before a generation and written back after, on the message thread.
    juce::String aiConversation;

    // Device parameters (populated by DeviceProcessor) — the plugin's own
    // automatable parameters. Wrapper-injected slot params (e.g. the
    // dry/wet pair) belong in `wrapperParameters` and
    // must not be mixed in here.
    std::vector<ParameterInfo> parameters;

    // Wrapper-owned slot parameters. These come from the host wrapper, not
    // the plugin itself - the slot-level dry/wet on external plugins, and
    // anywhere else a wrapper synthesises parameters that the plugin author
    // never declared. Rendered by device-header chrome, never by the
    // parameter grid. `paramIndex` still addresses the underlying slot so
    // host writes, automation and aliases work the same as for plugin params.
    std::vector<ParameterInfo> wrapperParameters;

    // Read-only values the device reports back (Faust bargraphs). Kept out of
    // `parameters` on purpose; see MeterInfo. The grid gives each one a cell
    // and polls the device for its reading.
    std::vector<MeterInfo> meters;

    /// The parameter slots shown as knobs, in order. Empty shows every parameter on an
    /// internal device and none on a hosted plugin (#3218); see showsEveryParameter().
    std::vector<int> visibleParameters;

    /// Read from a project saved while an empty selection showed a hosted plugin's every
    /// parameter: its load fills visibleParameters with them. Not saved (#3218).
    bool showEveryParameterOnLoad = false;

    // User-selected parameters surfaced in the mixer mini-chain row (indices into
    // the plugin parameter list). If empty, the mini row falls back to the first
    // non-hidden parameters in device order.
    std::vector<int> miniMixerParameters;

    // User-selected parameters exposed to the generic AI sound designer
    // (indices into the plugin parameter list). External plugins require an
    // explicit non-empty selection; internal generic sound generators ignore
    // this filter and expose their full automatable parameter set.
    std::vector<int> aiSoundDesignerParameters;

    // Optional user-authored, plugin-specific instructions appended to the
    // generic AI sound designer's system prompt for external plugins.
    juce::String aiSoundDesignerPrompt;

    // Device volume (gain knob on each device slot)
    float gainValue = 1.0f;  // Current gain value (linear)
    float gainDb = 0.0f;     // Current gain in dB for UI

    // Macro controls for device-level parameter mapping
    MacroArray macros = createDefaultMacros();

    // Modulators for device-level modulation
    ModArray mods = createDefaultMods(0);

    // Drum kit (note number -> label + role) for this specific instance.
    // Authoritative source for the drum grid editor's row metadata on any
    // clip routed through this device. Editing rows in the drum grid writes
    // here; PluginPreferences keeps a user-global mirror that's stamped onto
    // new instances when they're created. See KitRow.hpp.
    std::vector<KitRow> kitRows;

    /**
     * A pad-per-chain device's pads, as chains keyed by note range (#2207).
     *
     * Null for every device that is not one. This is the device's pads: the
     * project file saves them, every pad edit writes them, the plan compiler
     * expands them, and `DrumGridPlugin` is filled from them. Nothing reads
     * them back out of the plugin, so nothing can drift.
     *
     * They are chains because that is what they are. ChainInfo already carries
     * a pad's level, pan, mute, solo, bypass and output; the note range it
     * gained alongside this is the only thing a pad has that a rack chain does
     * not.
     */
    PadRack pads;

    // Sidechain configuration (e.g., compressor key input)
    SidechainConfig sidechain;

    /// Set only on an external insert, where it is the whole device: the plan
    /// compiles a send op and a return op from it rather than a Device op
    /// (#2245).
    InsertConfig insert;
    /// What the live device declared it takes on its sidechain slot, projected
    /// here by its processor (#2329). What the routing menu offers, what the
    /// plan wires and what the API reports all read this one declaration.
    SidechainPort sidechainPort;

    bool canReceiveMidi = false;  // true if the plugin accepts MIDI input (for cross-track MIDI)
    bool producesMidi = false;    // true if the live plugin can output MIDI
    /// A MAGDA device's DeviceProperties::forwardsMidiInput, copied from its
    /// declaration whenever it enters the model. Such a device has no MIDI thru:
    /// thru would bring back the notes it consumed (#2417).
    bool forwardsMidiInput = false;

    /// Runs at the very end of the master's output, behind what captures and meters read, and
    /// takes its own bypass (#3831). From the catalog's "master-output" tag; never saved.
    bool masterOutputStage = false;

    // Audio channels the plugin reported (1 = mono, 2 = stereo), read from the
    // live plugin via getChannelNames. Stereo until it is asked. The chain
    // model wires from these: no audio input means the device is not connected
    // to the bus, no audio output means nothing reaches what follows, and a
    // mono device is given and read as mono. An instrument's input count is
    // unused, since an instrument is never fed chain audio.
    int audioInputChannels = 2;
    int audioOutputChannels = 2;

    // "MIDI in thru": pass the chain's raw MIDI input past a MIDI-producing
    // plugin so downstream devices can receive both the original input and the
    // plugin's generated MIDI. Off means plugin MIDI output only; on means merge
    // raw input plus plugin output. Defaults on to preserve historic passthrough.
    // Ignored on a device that forwardsMidiInput.
    bool midiInThru = true;

    // Multi-output configuration (for instruments with >2 output channels)
    MultiOutConfig multiOut;

    // Saved device state. An external plugin's own chunk, base64-encoded; for
    // an internal device, a device_state document (DeviceStateHydration.cpp).
    juce::String pluginState;

    // VST3 class id (32-char hex FUID) for hosted VST3 plugins, captured once
    // from the .vstpreset header. This is the portable identity other hosts match
    // on (DAWproject deviceID); unlike uniqueId it is not lossily hashed. Empty
    // for non-VST3 devices. Runtime/interchange only - not part of native state.
    juce::String vst3ClassId;

    // Base64 of the plugin's current .vstpreset (Steinberg preset format), captured
    // for hosted VST3 plugins. Used as the portable DAWproject <State> so other
    // hosts (and MAGDA on import) can restore the patch via setPreset(). Refreshed
    // on capture; interchange only - native state uses pluginState.
    juce::String vst3Preset;

    // Plugin loading state (Loading while async load is in-flight)
    DeviceLoadState loadState = DeviceLoadState::Loaded;

    // UI state
    int currentParameterPage = 0;    // Current parameter page (for multi-page param display)
    std::optional<int> padPage;      ///< Drum Grid page shown; unset opens on kDefaultPadPage
    std::optional<int> selectedPad;  ///< Drum Grid pad selected; unset is padPage's first pad

    // Resolve a paramIndex to the matching ParameterInfo in either bucket.
    // The argument is ALWAYS a slot index (ParameterInfo::paramIndex),
    // never an array position. Returns nullptr if no entry matches.
    ParameterInfo* findParameterByIndex(int paramIndex) {
        if (paramIndex < 0)
            return nullptr;
        for (auto& p : parameters)
            if (p.paramIndex == paramIndex)
                return &p;
        for (auto& p : wrapperParameters)
            if (p.paramIndex == paramIndex)
                return &p;
        return nullptr;
    }
    const ParameterInfo* findParameterByIndex(int paramIndex) const {
        return const_cast<DeviceInfo*>(this)->findParameterByIndex(paramIndex);
    }

    /// Whether the parameter panel shows every parameter rather than visibleParameters.
    bool showsEveryParameter() const {
        return format == PluginFormat::Internal && visibleParameters.empty();
    }

    // Parameter names positioned at their own paramIndex, so a link picker can
    // read a name back from the index a stored target carries. paramIndex is a
    // slot rather than an array position, so gaps stay empty.
    std::vector<juce::String> paramNamesByIndex() const {
        std::vector<juce::String> names;
        for (const auto& param : parameters) {
            if (param.paramIndex < 0)
                continue;
            if (param.paramIndex >= static_cast<int>(names.size()))
                names.resize(static_cast<size_t>(param.paramIndex) + 1);
            names[static_cast<size_t>(param.paramIndex)] = param.name;
        }
        return names;
    }

    juce::String getFormatString() const {
        switch (format) {
            case PluginFormat::VST3:
                return "VST3";
            case PluginFormat::AU:
                return "AU";
            case PluginFormat::LV2:
                return "LV2";
            case PluginFormat::Internal:
                return "Internal";
            default:
                return "Unknown";
        }
    }

    // Whether this device opens a separate floating editor window. External
    // plugins (VST/AU) carry their own editor; internal MAGDA devices render
    // their UI inline in the chain and have no floating window. The engine's
    // plugin->hasEditor() is the final guard when the window is actually opened.
    bool hasEditorWindow() const {
        return format != PluginFormat::Internal;
    }

    /// Whether pluginState holds anything.
    bool hasPluginState() const {
        return pluginState.isNotEmpty();
    }

    /// Anything upstream MIDI reaches: an instrument, a MIDI effect, or a plugin
    /// that declared a MIDI input.
    bool consumesMidi() const {
        return isInstrument || canReceiveMidi || deviceType == DeviceType::MIDI;
    }

    /// Its MIDI output port carries what it produced: a MIDI effect, or a plugin
    /// that declared a MIDI output.
    bool emitsMidi() const {
        return producesMidi || deviceType == DeviceType::MIDI;
    }

    /// Analysis devices are transparent passthroughs: no gain trim, no meter.
    bool isTransparentTap() const {
        return deviceType == DeviceType::Analysis;
    }

    /// Index of the parameter declared under @p stableId, or -1.
    int paramIndexFor(const std::string& stableId) const;
};

}  // namespace magda
