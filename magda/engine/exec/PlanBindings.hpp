// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <magda/sdk/tap/LevelTap.hpp>
#include <magda/sdk/tap/ValueTap.hpp>
#include <map>
#include <unordered_map>

#include "core/TypeIds.hpp"
#include "exec/EngineDevice.hpp"
#include "param/ParamKey.hpp"
#include "plan/RenderPlan.hpp"
#include "tap/MeasureTap.hpp"
#include "tap/MidiTap.hpp"
#include "tap/TrackInputTap.hpp"
#include "tap/TrackMidiTap.hpp"

namespace magda::engine {

/**
 * @brief The runtime objects a plan's leaf ops resolve to.
 *
 * Keyed by model identity, exactly like the device-bearing part of OpKey, so a
 * binding survives a recompile. DeviceId alone is insufficient because the FX,
 * post-FX and mixer-analysis sections allocate from independent id spaces.
 * Nothing here is owned; the host keeps every object alive for as long as any
 * prepared plan can reference it.
 *
 * Lookups happen once, in PlanExecutor::prepare(), which resolves them into a
 * flat per-op table. The audio thread never touches these maps.
 */
struct PlanBindings {
    std::unordered_map<DeviceKey, EngineDevice*, DeviceKeyHash> devices;

    /**
     * @brief Which epoch owes this device an all-notes-off, or zero (#2418).
     *
     * The store's, beside the instance it is about, because that is what it is
     * about: an instrument holding notes whose off is not coming survives
     * every plan that replaces the one it was rerouted under. A plan epoch is
     * the wrong owner -- two of them render across a swap, and a debt copied
     * or handed between them is delivered twice or lost.
     *
     * An epoch rather than a flag, because the debt belongs to the plan that
     * created it: the one still rendering the old route must not spend it, or
     * a note played in the window between goes unreleased. Written when that
     * plan is published and taken by the first epoch at or after it to render
     * the device, which is exactly once however many publishes intervene.
     */
    std::unordered_map<DeviceKey, std::atomic<std::uint64_t>*, DeviceKeyHash> deviceMidiPanicEpoch;

    /// Arrangement and session playback for a track (ClipAudio / ClipMidi ops).
    std::unordered_map<TrackId, EngineAudioSource*> clipAudio;
    std::unordered_map<TrackId, EngineMidiSource*> clipMidi;

    /// The session's sources, one per track: the source consults the track's
    /// launch handles and renders whichever slot is playing (#2301).
    std::unordered_map<TrackId, EngineAudioSource*> sessionAudio;
    std::unordered_map<TrackId, EngineMidiSource*> sessionMidi;

    /// Live hardware input feeding a track (AudioInput / MidiInput ops).
    std::unordered_map<TrackId, EngineAudioSource*> audioInputs;
    std::unordered_map<TrackId, EngineMidiSource*> midiInputs;

    /**
     * @brief Whether anything was ever going to be listening to a microphone.
     *
     * An input op with nothing bound is a defect in a live session and the
     * correct answer in an offline render, which binds no hardware by
     * definition: a bounce, an export, the null-difference corpus. Said here
     * rather than inferred from an empty map, because an empty map is a guess
     * at what the host meant and this is the host saying it (#2628).
     *
     * Live by default, so a host that has not thought about it is the one that
     * gets told.
     */
    bool liveSession = true;

    /// The outside world behind each hardware insert (InsertSend / InsertReturn
    /// ops, #2245). Keyed by DeviceKey like the devices are, and for the same
    /// reason: an insert is a thing in the project at a place in a chain, and
    /// its send op and return op are two halves of one binding.
    std::unordered_map<DeviceKey, EngineInsert*, DeviceKeyHash> inserts;

    /// Each track's hardware MIDI Out (InsertSend ops of role TrackMidiOut, #3048).
    std::unordered_map<TrackId, EngineInsert*> trackMidiOuts;

    /**
     * @brief Where each Meter op publishes its level.
     *
     * Keyed by the whole OpKey rather than by model ID, because a device's
     * meter and the device itself share a DeviceId and differ only in their
     * role. It is the one binding whose key is the op's rather than the
     * model's, which is what a tap is: a place in the signal rather than a
     * thing in the project.
     *
     * Ordered rather than hashed because OpKey already compares and nothing
     * here is on the audio thread: prepare() resolves these into a flat per-op
     * table and the maps are never touched again.
     *
     * A Meter op with nothing bound is a meter nobody is reading, which is not
     * an error and is not reported as one. Offline render binds none of these,
     * and a plan compiled for a project whose mixer is not on screen binds only
     * what is.
     */
    std::map<OpKey, LevelTap*> meters;

    /// Each track's loudness per pass, beside its TrackMeter op's level (#3502). Optional like a
    /// meter, and dormant until armed.
    std::map<OpKey, MeasureTap*> measureTaps;

    /// A track's input as a take records it, beside its LiveInputMeter op (#3632). Dormant until
    /// armed.
    std::map<OpKey, TrackInputTap*> trackInputTaps;

    /// The MIDI one track hands another, beside the gate it passes (#3797).
    std::map<OpKey, TrackMidiTap*> trackMidiTaps;

    /**
     * @brief Where a merged-MIDI op publishes what reached it.
     *
     * Keyed by OpKey for the same reason the meters are: this names a place in
     * the signal, not a thing in the project. The place worth binding is a
     * track's TrackMidiInput op, which is everything feeding its chain before
     * any device sees it. A pad's MidiNoteGate is another, for its trigger
     * light (#2669), and a ModSource the third, for the notes its modifiers
     * were fed (#3305).
     *
     * Optional exactly like a meter. Nothing binds these in a render nobody is
     * observing, and an unbound op is not reported.
     */
    std::map<OpKey, MidiTap*> midiTaps;

    /**
     * @brief Where a value is published for whoever is drawing it (#2122).
     *
     * Keyed by ParamKey rather than by OpKey, which is the one difference from
     * the two above and follows from what is being read: a meter is a place in
     * the signal and this is a number in the parameter system. One map for both
     * of the numbers, because the key already says which: a key with a
     * parameter index is a parameter's resolved position, and a modifier key
     * with none is that modifier's output (ParamKey.hpp).
     *
     * Optional in the same way and for the same reason. A host binds what it is
     * drawing, which is a device editor's worth of parameters out of a
     * project's thousands, and a value nobody has asked about publishes nothing
     * and is not reported.
     *
     * Resolved against the table the plan is prepared with, so a key the table
     * does not carry binds nothing. That is not an error either, and it is not
     * rare: the table carries a mixer value, a macro or a modifier's rate only
     * while something reaches it, so an unautomated fader with nothing linked
     * to it has no publisher at all. The tap reads no writes, which is what
     * tells a host the engine does not move this value and the model's own is
     * the answer (ValueTap.hpp). A parameter that has since been deleted lands
     * in the same place by the same route.
     */
    std::map<ParamKey, ValueTap*> valueTaps;
};

}  // namespace magda::engine
