// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/TrackMeasurementManager.hpp"

#include "../engine/AudioEngine.hpp"
#include "audio/analysis/TrackMeasurementTap.hpp"
#include "core/TrackManager.hpp"

namespace magda {

namespace {

// The taps live in whichever engine renders. Null before one exists (early startup, headless).
AudioEngine* renderingEngine() {
    return TrackManager::getInstance().getAudioEngine();
}

// A fold a hop of capture after the last, so the 2048-point frames overlap by half.
constexpr std::size_t kBandHop = 1024;

}  // namespace

TrackMeasurementManager& TrackMeasurementManager::getInstance() {
    static TrackMeasurementManager instance;
    return instance;
}

void TrackMeasurementManager::setGlobalEnabled(bool shouldEnable) {
    if (globalEnabled_ == shouldEnable)
        return;
    globalEnabled_ = shouldEnable;
    reconcile();
}

void TrackMeasurementManager::setTrackEnabled(TrackId trackId, bool shouldEnable) {
    const bool already = enabledTracks_.count(trackId) > 0;
    if (shouldEnable == already)
        return;
    if (shouldEnable)
        enabledTracks_.insert(trackId);
    else
        enabledTracks_.erase(trackId);
    reconcile();
}

void TrackMeasurementManager::acquireLease(const juce::String& owner) {
    if (leases_.insert(owner).second)
        reconcile();
}

void TrackMeasurementManager::releaseLease(const juce::String& owner) {
    const auto held = leases_.erase(owner) + loudnessLeases_.erase(owner);
    if (held > 0)
        reconcile();
}

void TrackMeasurementManager::expireLoudnessLeases(juce::uint32 nowMs) {
    const auto expired = std::erase_if(loudnessLeases_, [nowMs](const auto& lease) {
        return nowMs - lease.second > kLoudnessLeaseMs;
    });
    if (expired > 0)
        reconcile();
}

void TrackMeasurementManager::renewLoudnessLease(const juce::String& owner) {
    const bool taken = !loudnessLeases_.contains(owner);
    loudnessLeases_[owner] = juce::Time::getMillisecondCounter();
    if (taken)
        reconcile();
}

void TrackMeasurementManager::reconcile() {
    std::set<TrackId> wanted;
    if (globalEnabled_)
        wanted = enabledTracks_;
    if (measuresEveryTrack()) {
        for (const auto& track : TrackManager::getInstance().getTracks())
            if (track.id != INVALID_TRACK_ID && traitsOf(track.type).isRendered)
                wanted.insert(track.id);
        wanted.insert(MASTER_TRACK_ID);
    }

    auto* engine = renderingEngine();
    for (TrackId trackId : armed_) {
        if (wanted.count(trackId) > 0)
            continue;
        if (engine != nullptr)
            engine->removeTrackMeasurementTap(trackId);
        latest_.erase(trackId);
        passBands_.erase(trackId);
        bandsFoldedAt_.erase(trackId);
    }
    armed_.clear();
    if (engine != nullptr) {
        const bool capture = maskingEnabled_ || isLeased();
        for (TrackId trackId : wanted)
            if (auto* tap = engine->ensureTrackMeasurementTap(trackId)) {
                tap->setMeasurementEnabled(true);
                tap->setSpectrumCaptureEnabled(capture && trackId != MASTER_TRACK_ID);
                armed_.insert(trackId);
            }
    }
    updateTimer();
}

void TrackMeasurementManager::updateTimer() {
    const bool shouldRun = !armed_.empty() || measuresEveryTrack();
    if (shouldRun && !isTimerRunning())
        startTimer(kPollIntervalMs);
    else if (!shouldRun && isTimerRunning())
        stopTimer();
}

void TrackMeasurementManager::timerCallback() {
    expireLoudnessLeases(juce::Time::getMillisecondCounter());
    // A lease follows tracks added since it was taken.
    if (measuresEveryTrack())
        reconcile();
    auto* engine = renderingEngine();
    if (engine == nullptr)
        return;
    const bool folding = maskingEnabled_ || isLeased();
    for (TrackId trackId : armed_) {
        auto* tap = engine->trackMeasurementTap(trackId);
        if (tap == nullptr)
            continue;
        latest_[trackId] = tap->getSnapshot();
        if (folding)
            foldPassBands(trackId, *tap);
    }
    listeners_.call([](TrackMeasurementListener& l) { l.trackMeasurementsUpdated(); });
}

void TrackMeasurementManager::setMaskingAnalysisEnabled(bool shouldEnable) {
    if (maskingEnabled_ == shouldEnable)
        return;
    maskingEnabled_ = shouldEnable;
    reconcile();
}

void TrackMeasurementManager::foldPassBands(TrackId trackId,
                                            const daw::audio::TrackMeasurementTap& tap) {
    const auto written = tap.spectrumSamplesWritten();
    auto& foldedAt = bandsFoldedAt_[trackId];
    if (written < foldedAt)
        foldedAt = 0;  // a new capture ring
    if (written < foldedAt + kBandHop)
        return;
    foldedAt = written;
    const auto clock = tap.currentPassClock();
    if (!clock)
        return;

    daw::audio::PassBands::Bands bandsDb{};
    tap.getMaskingBandsDb(bandsDb);
    passBands_[trackId].fold(*clock, bandsDb);
}

std::optional<sdk::LevelsSnapshot> TrackMeasurementManager::getPassSnapshot(TrackId trackId,
                                                                            double clock) const {
    auto* engine = renderingEngine();
    const auto* tap = engine != nullptr ? engine->trackMeasurementTap(trackId) : nullptr;
    return tap != nullptr ? tap->getPassSnapshot(clock) : std::nullopt;
}

std::optional<sdk::LevelsSnapshot> TrackMeasurementManager::getLiveSnapshot(TrackId trackId) const {
    auto* engine = renderingEngine();
    const auto* tap = engine != nullptr && armed_.count(trackId) > 0
                          ? engine->trackMeasurementTap(trackId)
                          : nullptr;
    if (tap == nullptr || !tap->currentPassClock())
        return std::nullopt;
    const auto levels = tap->getSnapshot();
    return levels.valid ? std::optional{levels} : std::nullopt;
}

std::optional<std::array<float, daw::audio::kNumMaskingBands>>
TrackMeasurementManager::getPassMaskingBands(TrackId trackId, double clock) const {
    const auto found = passBands_.find(trackId);
    return found != passBands_.end() ? found->second.find(clock) : std::nullopt;
}

std::vector<daw::audio::MaskingFinding> TrackMeasurementManager::getMaskingFindings(
    const daw::audio::MaskingOptions& opts) const {
    auto* engine = renderingEngine();
    if (engine == nullptr)
        return {};
    auto& tm = TrackManager::getInstance();
    std::vector<daw::audio::TrackBandEnergies> tracks;
    tracks.reserve(enabledTracks_.size());
    for (TrackId trackId : enabledTracks_) {
        auto* tap = engine->trackMeasurementTap(trackId);
        if (tap == nullptr)
            continue;
        daw::audio::TrackBandEnergies tbe;
        tbe.trackId = trackId;
        if (const auto* info = tm.getTrack(trackId))
            tbe.name = info->name;
        tap->getMaskingBandsDb(tbe.bandDb);
        tracks.push_back(std::move(tbe));
    }
    return daw::audio::detectMasking(tracks, opts);
}

size_t TrackMeasurementManager::readTrackSpectrumSamples(TrackId trackId, float* dest,
                                                         int numSamples, double& sampleRateOut) {
    auto* engine = renderingEngine();
    if (engine == nullptr)
        return 0;
    auto* tap = engine->trackMeasurementTap(trackId);
    if (tap == nullptr)
        return 0;
    sampleRateOut = tap->getSampleRate();
    return tap->readLatestSpectrumSamples(dest, numSamples);
}

sdk::LevelsSnapshot TrackMeasurementManager::getSnapshot(TrackId trackId) const {
    auto it = latest_.find(trackId);
    if (it == latest_.end())
        return {};
    return it->second;
}

std::vector<std::pair<TrackId, sdk::LevelsSnapshot>> TrackMeasurementManager::getAllSnapshots()
    const {
    std::vector<std::pair<TrackId, sdk::LevelsSnapshot>> out;
    out.reserve(latest_.size());
    for (const auto& [trackId, snapshot] : latest_)
        if (globalEnabled_ && enabledTracks_.count(trackId) > 0)
            out.emplace_back(trackId, snapshot);
    return out;
}

}  // namespace magda
