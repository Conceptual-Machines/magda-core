// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_events/juce_events.h>

#include <array>
#include <magda/sdk/analysis/TrackMeasurer.hpp>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "../audio/analysis/MaskingDetector.hpp"
#include "../audio/analysis/PassBands.hpp"
#include "TypeIds.hpp"

namespace magda::daw::audio {
class TrackMeasurementTap;
}  // namespace magda::daw::audio

namespace magda {

/**
 * @brief Owns the per-track measurement layer's enablement and polling (#1388).
 *
 * The taps live in the rendering engine; this decides when they measure, polls them, and serves
 * snapshots to the Levels meter and the mixing agent. A track measures while a consumer enables
 * it and the global "Mix Analysis" switch is on, or while any lease is held: a lease measures
 * every track, masking capture included, per pass (#3502).
 *
 * Message-thread only.
 */
class TrackMeasurementListener {
  public:
    virtual ~TrackMeasurementListener() = default;
    /// Fired after each poll with the set of tracks that have fresh snapshots.
    virtual void trackMeasurementsUpdated() {}
};

class TrackMeasurementManager : private juce::Timer {
  public:
    static TrackMeasurementManager& getInstance();

    TrackMeasurementManager(const TrackMeasurementManager&) = delete;
    TrackMeasurementManager& operator=(const TrackMeasurementManager&) = delete;

    // --- Global kill switch ("Mix Analysis") --------------------------------
    void setGlobalEnabled(bool shouldEnable);
    bool isGlobalEnabled() const {
        return globalEnabled_;
    }

    // --- Per-track enablement (requested by consumers) ----------------------
    void setTrackEnabled(TrackId trackId, bool shouldEnable);
    bool isTrackEnabled(TrackId trackId) const {
        return enabledTracks_.count(trackId) > 0;
    }

    // --- Leases (#3502) -----------------------------------------------------
    /// While held, every track and the master measure, whatever the switch says. One per @p owner.
    void acquireLease(const juce::String& owner);
    void releaseLease(const juce::String& owner);
    bool isLeased() const {
        return !leases_.empty();
    }
    /// Every track and the master measure loudness, without the spectrum capture, until
    /// @p owner has not renewed for kLoudnessLeaseMs (#3627).
    void renewLoudnessLease(const juce::String& owner);
    static constexpr juce::uint32 kLoudnessLeaseMs = 60'000;
    /// Drop the loudness leases not renewed by @p nowMs, on the millisecond counter.
    void expireLoudnessLeases(juce::uint32 nowMs);

    /// @p trackId's reading for the pass that began at @p clock on the block clock, while kept.
    std::optional<sdk::LevelsSnapshot> getPassSnapshot(TrackId trackId, double clock) const;
    /// The pass's band energy, averaged over the captures taken while it played.
    std::optional<std::array<float, daw::audio::kNumMaskingBands>> getPassMaskingBands(
        TrackId trackId, double clock) const;

    // --- Snapshots ----------------------------------------------------------
    /// Latest measurement for a track. `valid == false` if none yet / not enabled.
    sdk::LevelsSnapshot getSnapshot(TrackId trackId) const;
    /// The reading of a measured track while the transport plays it; empty when stopped (#3492).
    std::optional<sdk::LevelsSnapshot> getLiveSnapshot(TrackId trackId) const;
    /// All currently-held snapshots (enabled tracks with data), for the agent.
    std::vector<std::pair<TrackId, sdk::LevelsSnapshot>> getAllSnapshots() const;

    // --- Masking analysis (#1390) -------------------------------------------
    /// Arm/disarm masking band capture on the enabled taps. Heavier than the
    /// scalar metering, so it is off unless a masking pass wants it.
    void setMaskingAnalysisEnabled(bool shouldEnable);
    bool isMaskingAnalysisEnabled() const {
        return maskingEnabled_;
    }
    /// Gather the enabled tracks' current band spectra and detect inter-track
    /// masking. Returns {} until capture has been armed and audio has flowed.
    std::vector<daw::audio::MaskingFinding> getMaskingFindings(
        const daw::audio::MaskingOptions& opts = {}) const;
    /// Copy the latest numSamples of a track's captured mono signal (the masking
    /// spectrum ring) into dest, for a full-resolution overlay FFT (#1400). The
    /// overlay runs the same pipeline as the device's own trace on these samples.
    /// Returns the ring's running sample count (0 if no live tap / no audio yet).
    static size_t readTrackSpectrumSamples(TrackId trackId, float* dest, int numSamples,
                                           double& sampleRateOut);

    void addListener(TrackMeasurementListener* l) {
        listeners_.add(l);
    }
    void removeListener(TrackMeasurementListener* l) {
        listeners_.remove(l);
    }

    /// Poll cadence. Momentary loudness + peaks update fast; this is plenty.
    static constexpr int kPollIntervalMs = 33;

  private:
    TrackMeasurementManager() = default;

    void timerCallback() override;

    /// Arm the taps the consumers and leases want, and drop the rest.
    void reconcile();
    bool measuresEveryTrack() const {
        return isLeased() || !loudnessLeases_.empty();
    }
    void updateTimer();
    void foldPassBands(TrackId trackId, const daw::audio::TrackMeasurementTap& tap);

    bool globalEnabled_ = false;
    bool maskingEnabled_ = false;      // masking band capture armed
    std::set<TrackId> enabledTracks_;  // desired per-track state
    std::set<juce::String> leases_;
    std::map<juce::String, juce::uint32> loudnessLeases_;  // owner -> last renewal, ms counter
    std::set<TrackId> armed_;                              // the taps this has armed
    std::map<TrackId, sdk::LevelsSnapshot> latest_;
    std::map<TrackId, daw::audio::PassBands> passBands_;
    std::map<TrackId, std::size_t> bandsFoldedAt_;  // spectrum samples written at the last fold
    juce::ListenerList<TrackMeasurementListener> listeners_;
};

}  // namespace magda
