// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <magda/sdk/curve/CurveTypes.hpp>
#include <magda/sdk/mod/ModTypes.hpp>
#include <vector>

#include "ChainNoteDelay.hpp"
#include "ControlTarget.hpp"
#include "TypeIds.hpp"

namespace magda {

constexpr int MODS_PER_PAGE = 8;
constexpr int DEFAULT_MOD_PAGES = 2;
constexpr int NUM_MODS = MODS_PER_PAGE * DEFAULT_MOD_PAGES;

/**
 * @brief Type of modulator
 */
// Ordinals are written into projects (test_persisted_enum_pins.cpp): append only.
enum class ModType { LFO, Envelope, Random, Follower, Extension };

using LFOWaveform = sdk::LFOWaveform;

/**
 * @brief Tempo sync divisions for LFO rate
 */
enum class SyncDivision {
    Whole = 1,                  // 1 bar (4 beats)
    Half = 2,                   // 1/2 note
    Quarter = 4,                // 1/4 note (1 beat)
    Eighth = 8,                 // 1/8 note
    Sixteenth = 16,             // 1/16 note
    ThirtySecond = 32,          // 1/32 note
    DottedHalf = 3,             // 1/2 + 1/4
    DottedQuarter = 6,          // 1/4 + 1/8
    DottedEighth = 12,          // 1/8 + 1/16
    DottedSixteenth = 24,       // 1/16 + 1/32
    DottedThirtySecond = 48,    // 1/32 + 1/64
    TripletHalf = 33,           // 1/2 triplet
    TripletQuarter = 66,        // 1/4 triplet
    TripletEighth = 132,        // 1/8 triplet
    TripletSixteenth = 264,     // 1/16 triplet
    TripletThirtySecond = 528,  // 1/32 triplet
    TwoBars = 200,              // 2 bars (8 beats)
    FourBars = 400,             // 4 bars (16 beats)
    EightBars = 800,            // 8 bars (32 beats)
    SixteenBars = 1600          // 16 bars (64 beats)
};

using ModRateType = sdk::ModRateType;

/**
 * @brief Map MAGDA SyncDivision to the persisted ModRateType ordinal.
 *
 * Mirror of audio/ModifierHelpers.hpp::mapSyncDivision but kept in core/ so
 * TrackManager and the automation lane code can convert without dragging
 * in the engine's namespace.
 */
inline int syncDivisionToTeRateOrdinal(SyncDivision div) {
    switch (div) {
        case SyncDivision::SixteenBars:
            return static_cast<int>(ModRateType::SixteenBars);
        case SyncDivision::EightBars:
            return static_cast<int>(ModRateType::EightBars);
        case SyncDivision::FourBars:
            return static_cast<int>(ModRateType::FourBars);
        case SyncDivision::TwoBars:
            return static_cast<int>(ModRateType::TwoBars);
        case SyncDivision::Whole:
            return static_cast<int>(ModRateType::Bar);
        case SyncDivision::DottedHalf:
            return static_cast<int>(ModRateType::DottedHalf);
        case SyncDivision::Half:
            return static_cast<int>(ModRateType::Half);
        case SyncDivision::TripletHalf:
            return static_cast<int>(ModRateType::TripletHalf);
        case SyncDivision::DottedQuarter:
            return static_cast<int>(ModRateType::DottedQuarter);
        case SyncDivision::Quarter:
            return static_cast<int>(ModRateType::Quarter);
        case SyncDivision::TripletQuarter:
            return static_cast<int>(ModRateType::TripletQuarter);
        case SyncDivision::DottedEighth:
            return static_cast<int>(ModRateType::DottedEighth);
        case SyncDivision::Eighth:
            return static_cast<int>(ModRateType::Eighth);
        case SyncDivision::TripletEighth:
            return static_cast<int>(ModRateType::TripletEighth);
        case SyncDivision::DottedSixteenth:
            return static_cast<int>(ModRateType::DottedSixteenth);
        case SyncDivision::Sixteenth:
            return static_cast<int>(ModRateType::Sixteenth);
        case SyncDivision::TripletSixteenth:
            return static_cast<int>(ModRateType::TripletSixteenth);
        case SyncDivision::DottedThirtySecond:
            return static_cast<int>(ModRateType::DottedThirtySecond);
        case SyncDivision::ThirtySecond:
            return static_cast<int>(ModRateType::ThirtySecond);
        case SyncDivision::TripletThirtySecond:
            return static_cast<int>(ModRateType::TripletThirtySecond);
    }
    return static_cast<int>(ModRateType::Quarter);
}

/**
 * @brief Inverse: ModRateType ordinal → MAGDA SyncDivision (closest match).
 *
 * MAGDA's slider doesn't expose every division (no 1/16 D/T, no 1/64s) so
 * unsupported ordinals snap to the closest MAGDA-known division. Used by
 * automation playback when a discrete rateType value is written back into
 * MAGDA state.
 */
inline SyncDivision teRateOrdinalToSyncDivision(int ordinal) {
    switch (ordinal) {
        case 1:
            return SyncDivision::SixteenBars;
        case 2:
            return SyncDivision::EightBars;
        case 3:
            return SyncDivision::FourBars;
        case 4:
            return SyncDivision::TwoBars;
        case 5:
            return SyncDivision::Whole;
        case 6:
            return SyncDivision::DottedHalf;
        case 7:
            return SyncDivision::Half;
        case 8:
            return SyncDivision::TripletHalf;
        case 9:
            return SyncDivision::DottedQuarter;
        case 10:
            return SyncDivision::Quarter;
        case 11:
            return SyncDivision::TripletQuarter;
        case 12:
            return SyncDivision::DottedEighth;
        case 13:
            return SyncDivision::Eighth;
        case 14:
            return SyncDivision::TripletEighth;
        case 15:
            return SyncDivision::DottedSixteenth;
        case 16:
            return SyncDivision::Sixteenth;
        case 17:
            return SyncDivision::TripletSixteenth;
        case 18:
            return SyncDivision::DottedThirtySecond;
        case 19:
            return SyncDivision::ThirtySecond;
        case 20:
            return SyncDivision::TripletThirtySecond;
        case 21:
        case 22:
        case 23:
            return SyncDivision::TripletThirtySecond;
        default:
            return SyncDivision::Quarter;
    }
}

using CurvePreset = sdk::CurvePreset;
using CurvePointData = sdk::CurvePointData;

using LFOTriggerMode = sdk::LFOTriggerMode;

/**
 * @brief Where in a source track's chain a modifier listens.
 *
 * The two points the engine actually has, named for what they are rather than
 * for a fader they sit either side of. A third point between them (post-FX,
 * pre-fader) is not tapped today, so it is deliberately not offered.
 *
 * Per modifier rather than per sidechain, because a modifier listening to its
 * own track has no sidechain to carry the setting, and because two listeners on
 * one source can reasonably want different points, which is the same reason the
 * follower's band limits are per modifier.
 */
enum class ModTapPoint : int {
    /// After whatever makes the track's sound and before its effects: the chain
    /// head on a track with no instrument, and immediately past the instrument
    /// on one that has it. What an audio trigger keys off, so a hit is detected
    /// on what the track played rather than on what survived its chain.
    ///
    /// Ordinals are pinned: this is written into a project as its integer
    /// (AutomationModSerializer), so an insert here would move an existing
    /// project's modifiers to the other point (test_persisted_enum_pins.cpp).
    PreFx = 0,

    /// The far end: post-FX, post-fader, before the muting node. What a
    /// follower tracks, so riding the source fader moves the modulation, and
    /// before the mute so a muted source still ducks what it is ducking.
    PostFader = 1,

    /// After the whole chain and before the fader, so the key is the processed
    /// track whatever its fader does.
    PostFx = 2,
};

/// The point's name on the Remote API.
inline const char* modTapPointName(ModTapPoint point) {
    switch (point) {
        case ModTapPoint::PreFx:
            return "preFx";
        case ModTapPoint::PostFx:
            return "postFx";
        case ModTapPoint::PostFader:
            break;
    }
    return "postFader";
}

/// A name the Remote API does not know reads as post-fader, the field's default.
inline ModTapPoint modTapPointFromName(const juce::String& name) {
    if (name == "preFx")
        return ModTapPoint::PreFx;
    if (name == "postFx")
        return ModTapPoint::PostFx;
    return ModTapPoint::PostFader;
}

/**
 * @brief Where a modifier of this type listens unless it says otherwise.
 *
 * A follower taps post-fader and a trigger monitor taps pre-FX, which is what
 * projects saved before the setting existed were rendered against.
 */
inline ModTapPoint defaultModTapPoint(ModType type) {
    return type == ModType::Follower ? ModTapPoint::PostFader : ModTapPoint::PreFx;
}

/**
 * @brief A single mod-to-parameter link with its own amount.
 *
 * The target is a ControlTarget which addresses any parameter the system can
 * write to. Modifiers driving another modifier's parameter use Kind::ModParam.
 */
struct ModLink {
    ControlTarget target;
    float amount = 0.0f;   // -1.0 to 1.0, modulation depth for this link
    bool bipolar = false;  // true: LFO 0-1 maps to -1..+1; false: stays 0..+1
    bool enabled = true;   // false: keep the link/amount stored but do not apply it

    /// An Articulations link's value per state, 0 to 1; amount mirrors the picked state's
    /// (#3922). Empty until the parameter's value is known, and the link then does nothing.
    std::vector<float> stateTargets = {};

    bool isValid() const {
        return target.isValid();
    }
};

/** @brief Where the engine has a modulator, for its display (TrackManager::setModLiveValue). */
struct ModLiveValue {
    float value = 0.0f;              ///< On the shape as drawn, 0 to 1.
    int envStage = 0;                ///< An envelope's AdsrStage ordinal.
    float phase = 0.0f;              ///< An LFO's place in its cycle, 0 to 1.
    std::uint32_t triggerCount = 0;  ///< Triggers an LFO has taken.
    float reading = 0.0f;            ///< A registered type's ModulatorVoice::reading.
};

/**
 * @brief A modulator that can be linked to device parameters
 *
 * Mods provide dynamic modulation of parameters.
 * Each rack and chain has 16 mods by default.
 * A single mod can link to multiple parameters, each with its own amount.
 */
struct ModInfo {
    ModId id = INVALID_MOD_ID;
    juce::String name;  // e.g., "LFO 1" or user-defined
    ModType type = ModType::LFO;
    bool enabled = true;                       // Whether the mod is active
    float rate = 1.0f;                         // Rate/speed of modulation (Hz)
    LFOWaveform waveform = LFOWaveform::Sine;  // LFO waveform shape
    float phase = 0.0f;                        // 0.0 to 1.0, current position in cycle
    float phaseOffset = 0.0f;                  // 0.0 to 1.0, phase offset (adds to phase)
    float value = 0.5f;                        // 0.0 to 1.0, current LFO output

    // Tempo sync settings
    bool tempoSync = false;                             // Use tempo-synced rate instead of Hz
    SyncDivision syncDivision = SyncDivision::Quarter;  // Musical division when synced

    // Trigger mode settings
    LFOTriggerMode triggerMode = LFOTriggerMode::Free;  // When to reset phase
    bool triggered = false;                             // Set true when trigger fires (for UI dot)
    uint32_t triggerCount = 0;  // Monotonic counter incremented on each trigger
    bool running = false;       // Whether LFO is actively running (for triggered modes)

    /// How long after its note a note-triggered modifier starts (#3531). A note-off before then
    /// cancels the start.
    ChainNoteDelay startDelay;

    /// How far a note's velocity scales a note-triggered modifier's output, 0 to 1 (#3532).
    float velocityDepth = 0.0f;
    /// Bends the velocity response, -0.5 to 0.5, as the envelope's segment curves do.
    float velocityCurve = 0.0f;

    // Loop/One-shot mode
    bool oneShot = false;          // If true, play once and hold at end value
    bool oneShotComplete = false;  // Runtime: true after one-shot finishes, cleared on gate reset

    // The drawn curve is a level envelope (1 = full level) and the applied
    // modulator output is (1 - curve). The engine treats output 0 as "modifier
    // inactive" (gated / not yet triggered), so a level curve must be flipped
    // on the way out for inactive to mean "no attenuation". Used by the
    // Sidechain device: the user draws the audible gain shape, the engine
    // receives duck amount. Display (curve editor, phase dot) stays on the
    // drawn curve.
    bool invertOutput = false;

    /// A one-shot started by a note runs to its end when the note is released early.
    bool playsThrough = false;
    /// Whether a trigger restarts a one-shot that has not ended.
    bool retrigger = true;
    /// Triggers reach this modifier's own device at their sample, and audio ones are detected on
    /// the device's own key, by the two settings below.
    bool sampleAccurate = false;
    float audioThresholdDb = -20.0f;
    /// How long the key has to stay under the threshold before it can trigger again.
    float audioHoldMs = 50.0f;

    // MSEG loop region (for Custom waveform)
    bool useLoopRegion = false;  // Enable loop between loopStart and loopEnd
    float loopStart = 0.0f;      // Loop region start phase (0-1)
    float loopEnd = 1.0f;        // Loop region end phase (0-1)

    // Advanced receiver settings (for future MIDI/Audio trigger modes)
    int midiChannel = 0;  // 0 = any, 1-16 = specific
    int midiNote = -1;    // -1 = any, 0-127 = specific

    // Audio trigger envelope settings (serialized)
    float audioAttackMs = 1.0f;     // Envelope follower attack time (ms)
    float audioReleaseMs = 100.0f;  // Envelope follower release time (ms)

    // ADSR envelope generator settings (type == Envelope; serialized).
    float envAttackMs = 10.0f;    // Attack time (ms when !tempoSync)
    float envDecayMs = 200.0f;    // Decay time (ms when !tempoSync)
    float envSustain = 0.7f;      // Sustain level held while gated (0-1)
    float envReleaseMs = 300.0f;  // Release time (ms when !tempoSync)
    float envAttackCurve = 0.0f;  // -0.5 to 0.5, segment curvature (log..exp)
    float envDecayCurve = 0.0f;
    float envReleaseCurve = 0.0f;

    // ADSR runtime state (not serialized)
    // The engine's AdsrStage ordinal, for the UI (TrackManager::setModLiveValue)
    int envStage = 0;

    // Random modulator settings (type == Random; serialized).
    // Timing reuses
    // the shared rate / tempoSync / syncDivision / triggerMode fields above,
    // and modulation depth/bipolarity come from the per-link amount/bipolar
    // (like the LFO path), so only the distribution shape lives here.
    int randomType = 0;            // 0 = random (stepped), 1 = noise
    float randomShape = 0.0f;      // 0..1, hold (0) -> ramp (1) within each step
    float randomSmooth = 0.0f;     // 0..1, S-curve smoothing of the phase ramp
    float randomStepDepth = 1.0f;  // 0..1, range of variation per step

    // Random modulator runtime state (not serialized). Drives the MAGDA-side
    // visual simulation in TrackManager::updateAllMods.
    float randomCurrent = 0.5f;
    float randomPrev = 0.5f;
    float randomDiff = 0.0f;

    // Envelope follower settings (type == Follower; serialized). The follower
    // tracks the amplitude of its host scope's (post-FX) audio; modulation
    // depth comes from the per-link amount (like the other modulators).
    float followerGainDb = 0.0f;       // Input gain before detection (dB)
    float followerAttackMs = 100.0f;   // Envelope attack time (ms)
    float followerHoldMs = 0.0f;       // Envelope hold time (ms)
    float followerReleaseMs = 500.0f;  // Envelope release time (ms)

    // Where in the source track's chain this modifier listens. Only means
    // anything for a modifier that listens to audio at all: a follower, or one
    // triggered by level. Defaulted per type on creation, on a type change and
    // on loading a project that predates the field (defaultModTapPoint).
    ModTapPoint tapPoint = ModTapPoint::PreFx;

    // Band-limit detection: filter the raw source audio BEFORE peak detection so
    // the follower can track just part of the spectrum (e.g. only the bass).
    // Applied by the post-FX FollowerSourceTapPlugin, not post-rectify
    // filters (which can't see frequency content of a detected level).
    bool followerHpEnabled = false;  // High-pass the source before detection
    float followerHpFreq = 200.0f;   // High-pass cutoff (Hz)
    bool followerLpEnabled = false;  // Low-pass the source before detection
    float followerLpFreq = 2000.0f;  // Low-pass cutoff (Hz)

    // Custom curve settings (when waveform == Custom)
    CurvePreset curvePreset = CurvePreset::Triangle;
    std::vector<CurvePointData> curvePoints;  // User-defined curve points

    /// An Extension modulator's registered type (ModulatorType.hpp) and its state, kept as the
    /// extension wrote it. A type no extension provides keeps both and leaves its links inert.
    juce::String extensionType;
    juce::var extensionState;

    /// The Articulations state picked now and how many times the panel has picked one, so the
    /// engine's answer to an older pick is told apart. Not saved.
    int pickedState = 0;
    std::uint32_t statePicks = 0;

    std::vector<ModLink> links;  // All parameter links for this mod

    // Default constructor
    ModInfo() = default;

    // Constructor with index (for initialization)
    explicit ModInfo(int index)
        : id(index),
          name(getDefaultName(index, ModType::LFO)),
          tapPoint(defaultModTapPoint(ModType::LFO)) {}

    /// Become @p t, and take the tap point that goes with it. What
    /// TrackManager::setModType does, for the places that build a ModInfo
    /// directly: assigning the type on its own leaves the point at the one the
    /// old kind wanted, which for a follower is the wrong end of the chain.
    void setType(ModType t) {
        type = t;
        tapPoint = defaultModTapPoint(t);
    }

    /// Whether the engine sets what the display draws (TrackManager::setModLiveValue) rather
    /// than TrackManager::updateAllMods.
    bool followsEngine() const {
        switch (type) {
            case ModType::Envelope:
            case ModType::Follower:
                return true;
            case ModType::LFO:
            case ModType::Random:
                return triggerMode == LFOTriggerMode::Audio;
            case ModType::Extension:
                break;
        }
        return false;
    }

    /// Where `value` sits in the cycle. A one-shot that is not advancing holds its end value,
    /// so it sits at the cycle's end whatever `phase` was left at (#3758).
    float indicatorPhase() const {
        const bool advancing = triggerMode == LFOTriggerMode::Free || running || followsEngine();
        const bool holdsEnd = type == ModType::LFO && oneShot && (phase >= 1.0f || !advancing);
        return holdsEnd ? 1.0f : phase;
    }

    bool isLinked() const {
        return !links.empty();
    }

    // Add a link to a parameter
    void addLink(const ControlTarget& t, float amt = 0.0f) {
        // Check if already linked to this target
        for (auto& link : links) {
            if (link.target == t) {
                link.amount = amt;  // Update amount if already linked
                return;
            }
        }
        links.push_back({t, amt});
    }

    // Remove a link to a parameter
    void removeLink(const ControlTarget& t) {
        links.erase(std::remove_if(links.begin(), links.end(),
                                   [&t](const ModLink& link) { return link.target == t; }),
                    links.end());
    }

    // Get link for a specific target (or nullptr if not linked)
    ModLink* getLink(const ControlTarget& t) {
        for (auto& link : links) {
            if (link.target == t) {
                return &link;
            }
        }
        return nullptr;
    }

    const ModLink* getLink(const ControlTarget& t) const {
        for (const auto& link : links) {
            if (link.target == t) {
                return &link;
            }
        }
        return nullptr;
    }

    static juce::String getDefaultName(int index, ModType t) {
        juce::String prefix;
        switch (t) {
            case ModType::LFO:
                prefix = "LFO ";
                break;
            case ModType::Envelope:
                prefix = "Env ";
                break;
            case ModType::Random:
                prefix = "Rnd ";
                break;
            case ModType::Follower:
                prefix = "Fol ";
                break;
            case ModType::Extension:
                prefix = "Mod ";
                break;
        }
        return prefix + juce::String(index + 1);
    }
};

/**
 * @brief Vector of mods (used by RackInfo and ChainInfo)
 */
using ModArray = std::vector<ModInfo>;

/**
 * @brief Initialize a ModArray with default values
 *
 * By default, creates NUM_MODS (8) mods.
 * Pass numMods = 0 to start with empty array.
 */
inline ModArray createDefaultMods(int numMods = NUM_MODS) {
    ModArray mods;
    mods.reserve(numMods);
    for (int i = 0; i < numMods; ++i) {
        mods.emplace_back(i);
    }
    return mods;
}

/**
 * @brief Add a page of mods (8 mods) to an existing array
 */
inline void addModPage(ModArray& mods) {
    int startIndex = static_cast<int>(mods.size());
    for (int i = 0; i < MODS_PER_PAGE; ++i) {
        mods.emplace_back(startIndex + i);
    }
}

/**
 * @brief Remove a page of mods (8 mods) from an existing array
 * @return true if page was removed, false if at minimum size
 */
inline bool removeModPage(ModArray& mods, int minMods = 0) {
    if (static_cast<int>(mods.size()) <= minMods) {
        return false;  // At minimum size
    }

    int toRemove = juce::jmin(MODS_PER_PAGE, static_cast<int>(mods.size()) - minMods);
    for (int i = 0; i < toRemove; ++i) {
        mods.pop_back();
    }
    return true;
}

}  // namespace magda
