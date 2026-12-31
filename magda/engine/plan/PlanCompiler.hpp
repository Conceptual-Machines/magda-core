// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/ControlTarget.hpp"
#include "plan/RenderPlan.hpp"

namespace magda {
struct TrackInfo;
}

namespace magda::engine {

/** Compile-time switches that change which ops the plan contains. */
struct CompileOptions {
    /// Emit a level tap after each device slot, feeding the chain UI's meters.
    /// Off in golden tests that are not about metering.
    bool deviceMeters = true;

    /**
     * @brief Compile the tracks that exist to be monitored rather than kept
     *        (#2446).
     *
     * The chord track is the only one today. It carries a Chord Engine and an
     * instrument, it is routed to master, and its mute is the audition toggle
     * the user reaches for, so it sounds during playback: a plan for playback
     * has to carry it or audition does nothing.
     *
     * It must never reach a file. The app's own export says so and already
     * excludes it by id (`MainWindowExport.cpp`), and printing a chord track
     * into somebody's master is the kind of wrong nobody notices until the
     * bounce is already sent.
     *
     * Default off, and that is the whole reason this is a compile option rather
     * than a filter every caller applies. A bounce that forgets to ask gets a
     * plan without the chord track, which is right; a playback path that
     * forgets to ask loses audition, which is visible the moment somebody
     * tries it. The two ways of being wrong are not worth the same.
     */
    bool monitorTracks = false;

    /**
     * @brief Give every track that reads MIDI a live input op (#2579).
     *
     * Otherwise one is compiled only for a track that is armed or monitoring
     * in, and a piano-roll preview on an idle track has nothing to reach. Set
     * by the app; off for a bounce and for the corpus.
     */
    bool auditionMidi = false;

    /// Exact persisted hardware route string to packed callback channels.
    std::map<std::string, HardwareOutputRoute> hardwareOutputs;

    /// Tracks holding session clips, whose clips render at the callback whenever anything is
    /// rendered ahead (#1898): a launch has to be heard when it fires, not a look-ahead later.
    std::set<TrackId> sessionTracks;

    /// Set while anything renders ahead (#1898): the instruments being played, which keep their
    /// live input and render at the callback. Every other instrument gets no live input and
    /// renders ahead; a track sending MIDI to hardware always renders at the callback.
    std::optional<std::set<TrackId>> playedInstruments;

    /// Tracks holding a device this build does not register (#3101), which render as a disabled
    /// one does. The host names them: the device catalogs are not the compiler's to read.
    std::set<TrackId> tracksMissingDevices;

    /// Tracks played beside the master path rather than into it (#3081), in the order the
    /// output select numbers them from 1. Each skips the master chain and fader; at most
    /// kMaxAuditionSources.
    std::vector<TrackId> auditionTracks;

    /// What the project's automation lanes play over. A rack chain a lane or a link reaches
    /// gets its note delay op even at no delay (#3578), so the lane has something to move.
    std::vector<magda::ControlTarget> laneTargets;
};

/**
 * @brief Compile the MAGDA track model into a render plan.
 *
 * Deterministic: the same model always compiles to the same plan, op for op and
 * index for index, so plans are golden-testable and the differ sees churn only
 * where the model actually changed.
 *
 * The compiler reads structure only: chain layout, routing, sends, bypass and
 * chain power. Values (fader positions, gains, send levels, clip contents) stay
 * out of the plan and reach ops through snapshots.
 *
 * Anything the compiler cannot express lands in RenderPlan::diagnostics rather
 * than being silently dropped.
 *
 * @param tracks  every non-master track, in project order
 * @param master  the master track (id MASTER_TRACK_ID)
 */
RenderPlan compileRenderPlan(const std::vector<TrackInfo>& tracks, const TrackInfo& master,
                             const CompileOptions& options = {});

/**
 * @brief The channels the master's chosen output is on, or null when it names none that is open
 *        and plays to the first ones.
 */
std::optional<HardwareOutputRoute> openMasterOutput(
    const TrackInfo& master, const std::map<std::string, HardwareOutputRoute>& hardwareOutputs);

/**
 * @brief Whether anything the compiler will emit for @p track consumes MIDI.
 *
 * The rule behind "no consumer, no source": a track whose live chain reads no
 * MIDI gets no ClipMidi op, because nothing downstream would read it. Bypass and
 * chain power are part of the answer, so a bypassed instrument does not keep a
 * MIDI source alive with nothing to feed.
 *
 * Exposed because the null-diff harness has to put its capture device on exactly
 * the tracks this returns true for. Deciding that separately would be a second
 * opinion about what consumes MIDI, and the two would drift the first time a
 * device type was added.
 */
bool chainConsumesMidi(const TrackInfo& track);

/// Whether @p track's MIDI Out names a hardware port (#3048). MIDI to another
/// track is stored on that track's input instead.
bool sendsMidiOut(const TrackInfo& track);

}  // namespace magda::engine
