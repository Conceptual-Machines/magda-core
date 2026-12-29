// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "clip/ClipSnapshotCompiler.hpp"
#include "core/TrackInfo.hpp"
#include "project/ProjectInfo.hpp"
#include "transport/TempoMap.hpp"

/**
 * @file EngineProject.hpp
 * @brief The project as magda::engine wants it, read off the app's model.
 *
 * The engine compiles from plain values and reaches no singleton, which is what
 * makes a compile deterministic (ClipSnapshotCompiler.hpp). Somebody still has
 * to go to ClipManager and SourcePool for those values, and this is that
 * somebody, so the host reads as a publish rather than as a tour of the model.
 *
 * Tracks are not here: TrackManager already holds them in the shape the
 * compiler takes, so the host passes them straight through.
 */

namespace magda::daw::engine_host {

/// What each of @p tracks plays, arrangement and session apart. The split is
/// the caller's to make: a session clip is a slot positioned by scene, and the
/// compiler's guard exists to catch a caller who confused the two.
std::vector<engine::ClipLane> clipLanesFor(const std::vector<TrackInfo>& tracks);

/// Every pooled source, as facts. The engine never probes a file: a snapshot
/// compiled during playback would open one on the publishing thread.
std::vector<engine::ClipSourceInfo> clipSources();

/// A flat map at @p bpm.
engine::TempoMap tempoMapAt(double bpm, int numerator, int denominator);

/// The tempo lane's points as tempo changes, the first anchored at beat 0; empty when
/// the lane has fewer than two points, which leaves the project tempo in charge.
std::vector<engine::TempoChange> tempoLaneChanges();

/// The project's signature and the changes after it, each at the beat its bar starts on.
std::vector<engine::TimeSignatureChange> timeSignaturesFor(
    int numerator, int denominator, const std::vector<ProjectTimeSignatureChange>& changes);

/// A map through @p changes, or flat at @p bpm when there are none.
engine::TempoMap tempoMapFor(const std::vector<engine::TempoChange>& changes, double bpm,
                             std::vector<engine::TimeSignatureChange> signatures);

/// Where the last arrangement clip ends, in beats, or zero when there are none.
/// What the length of a project is with no Edit to ask (#2579).
double projectEndBeat();

}  // namespace magda::daw::engine_host
