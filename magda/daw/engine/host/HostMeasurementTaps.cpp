// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "HostMeasurementTaps.hpp"

#include "../../audio/analysis/BandSpectrum.hpp"
#include "tap/MeasureTap.hpp"

namespace magda::daw::engine_host {

class HostMeasurementTaps::Tap final : public audio::TrackMeasurementTap {
  public:
    Tap(const HostMeasurementTaps& owner, TrackId trackId) : owner_(owner), trackId_(trackId) {}

    ~Tap() override {
        if (auto* tap = owner_.lookup_(trackId_))
            tap->disarm();
    }

    void setMeasurementEnabled(bool shouldMeasure) override {
        measure_ = shouldMeasure;
        resolve();
    }

    sdk::LevelsSnapshot getSnapshot() const override {
        const auto* tap = resolve();
        const auto pass = tap != nullptr ? tap->latest() : std::nullopt;
        return pass ? pass->levels : sdk::LevelsSnapshot{};
    }

    std::optional<sdk::LevelsSnapshot> getPassSnapshot(double clock) const override {
        const auto* tap = resolve();
        const auto pass = tap != nullptr ? tap->find(clock) : std::nullopt;
        return pass ? std::optional{pass->levels} : std::nullopt;
    }

    std::optional<double> currentPassClock() const override {
        const auto* tap = resolve();
        const auto pass = tap != nullptr ? tap->latest() : std::nullopt;
        return pass && pass->open ? std::optional{pass->clockStart} : std::nullopt;
    }

    void setSpectrumCaptureEnabled(bool shouldCapture) noexcept override {
        capture_ = shouldCapture;
        if (auto* tap = owner_.lookup_(trackId_))
            tap->setSpectrumCaptureEnabled(capture_);
    }

    void getMaskingBandsDb(std::array<float, audio::kNumMaskingBands>& out) const override {
        const auto* tap = resolve();
        const auto* ring = tap != nullptr ? tap->spectrumRing() : nullptr;
        if (ring == nullptr) {
            out.fill(-100.0f);
            return;
        }
        audio::computeMaskingBandsDb(*ring, tap->sampleRate(), out);
    }

    std::size_t readLatestSpectrumSamples(float* dest, int numSamples) const noexcept override {
        const auto* tap = owner_.lookup_(trackId_);
        return tap != nullptr ? tap->readLatestSpectrumSamples(dest, numSamples) : 0;
    }

    std::size_t spectrumSamplesWritten() const noexcept override {
        const auto* tap = owner_.lookup_(trackId_);
        const auto* ring = tap != nullptr ? tap->spectrumRing() : nullptr;
        return ring != nullptr ? ring->writePosition() : 0;
    }

    double getSampleRate() const noexcept override {
        const auto* tap = owner_.lookup_(trackId_);
        return tap != nullptr ? tap->sampleRate() : 0.0;
    }

  private:
    /// The engine's tap, armed as asked: a publish may have replaced it, or the rate moved.
    engine::MeasureTap* resolve() const {
        auto* tap = owner_.lookup_(trackId_);
        if (tap == nullptr)
            return nullptr;
        const auto rate = owner_.rate_();
        if (!measure_)
            tap->disarm();
        else if (rate > 0.0 && (!tap->isArmed() || tap->sampleRate() != rate))
            tap->arm(rate);
        tap->setSpectrumCaptureEnabled(capture_);
        return tap;
    }

    const HostMeasurementTaps& owner_;
    TrackId trackId_;
    bool measure_ = false;
    bool capture_ = false;
};

HostMeasurementTaps::HostMeasurementTaps(Lookup lookup, RunningRate rate)
    : lookup_(std::move(lookup)), rate_(std::move(rate)) {}

HostMeasurementTaps::~HostMeasurementTaps() = default;

audio::TrackMeasurementTap* HostMeasurementTaps::ensure(TrackId trackId) {
    auto& tap = taps_[trackId];
    if (tap == nullptr)
        tap = std::make_unique<Tap>(*this, trackId);
    return tap.get();
}

audio::TrackMeasurementTap* HostMeasurementTaps::find(TrackId trackId) const {
    const auto found = taps_.find(trackId);
    return found != taps_.end() ? found->second.get() : nullptr;
}

void HostMeasurementTaps::remove(TrackId trackId) {
    taps_.erase(trackId);
}

}  // namespace magda::daw::engine_host
