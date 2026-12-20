// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <magda/sdk/analysis/TrackMeasurer.hpp>
#include <optional>

#include "MaskingDetector.hpp"

namespace magda::daw::audio {

/**
 * @brief A track's post-fader measurement point, in whichever engine renders it (#1388, #2760).
 *
 * Dormant until enabled. Message thread, except where the renderer feeds it.
 */
class TrackMeasurementTap {
  public:
    virtual ~TrackMeasurementTap() = default;

    virtual void setMeasurementEnabled(bool shouldMeasure) = 0;
    /// The pass being measured, or the last one since the transport stopped (#3502).
    virtual sdk::LevelsSnapshot getSnapshot() const = 0;
    /// The pass that began at @p clock on the block clock, while it is kept.
    virtual std::optional<sdk::LevelsSnapshot> getPassSnapshot(double clock) const = 0;
    /// Where the pass the transport is playing began on the block clock; nullopt while stopped.
    virtual std::optional<double> currentPassClock() const = 0;

    /// Mono capture for masking analysis: heavier, so on only during a masking pass.
    virtual void setSpectrumCaptureEnabled(bool shouldCapture) noexcept = 0;
    virtual void getMaskingBandsDb(std::array<float, kNumMaskingBands>& out) const = 0;

    /// The latest @p numSamples of that capture; the ring's running count, 0 while empty.
    virtual std::size_t readLatestSpectrumSamples(float* dest, int numSamples) const noexcept = 0;
    /// Samples the capture has taken since it was made.
    virtual std::size_t spectrumSamplesWritten() const noexcept = 0;
    virtual double getSampleRate() const noexcept = 0;
};

}  // namespace magda::daw::audio
