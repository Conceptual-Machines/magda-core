// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <magda/sdk/analysis/TrackMeasurer.hpp>
#include <magda/sdk/audio/BufferView.hpp>
#include <magda/sdk/tap/SampleRing.hpp>
#include <memory>
#include <optional>
#include <vector>

#include "exec/RenderContext.hpp"

namespace magda::engine {

/**
 * @brief A track's post-fader loudness, kept for each pass the transport plays (#3502).
 *
 * The TrackMeter op feeds it, so a track rendered ahead is measured ahead. A pass is named by
 * where it began on the block clock (BlockInfo::monotonicSeconds), which is the same for a block
 * whichever thread renders it, so a reader can find the pass the capture ring holds.
 *
 * Dormant until armed. Message thread, except write().
 */
class MeasureTap {
  public:
    /// The passes it keeps: the ring's two, and one more for a track rendered ahead of it.
    static constexpr int kPasses = 3;

    struct Pass {
        double clockStart = 0.0;
        double clockEnd = 0.0;
        bool open = false;  ///< the transport is still playing it
        sdk::LevelsSnapshot levels;
    };

    MeasureTap();
    ~MeasureTap();
    MeasureTap(const MeasureTap&) = delete;
    MeasureTap& operator=(const MeasureTap&) = delete;

    /// Measure at @p sampleRate from the next pass on; allocates on the first call and on a rate
    /// change.
    void arm(double sampleRate);
    void disarm() noexcept;
    bool isArmed() const noexcept;

    /// Mono capture for the spectrum overlay and masking, continuous across passes.
    void setSpectrumCaptureEnabled(bool shouldCapture) noexcept;

    /** @brief Audio thread. Measure one post-fader block; a stopped block measures nothing. */
    void write(ConstBufferView block, const BlockInfo& info) noexcept;

    std::optional<Pass> latest() const;
    /// The pass that began at @p clockStart, if it is still kept.
    std::optional<Pass> find(double clockStart) const;

    /// The latest @p numSamples of the capture; the ring's running count, 0 while empty.
    std::size_t readLatestSpectrumSamples(float* dest, int numSamples) const noexcept;
    const SampleRing* spectrumRing() const noexcept;
    double sampleRate() const noexcept;

  private:
    struct Slot {
        sdk::TrackMeasurer measurer;
        std::atomic<std::uint32_t> sequence{0};  ///< odd while reset; 0 until first used
        std::atomic<double> clockStart{0.0};
        std::atomic<double> clockEnd{0.0};
        std::atomic<bool> open{false};
    };

    struct Slots {
        explicit Slots(double rate);
        double sampleRate;
        std::array<Slot, kPasses> passes;
        SampleRing spectrum{16384};
        std::atomic<int> current{-1};
        // Audio thread only.
        bool lastPlaying = false;
        double lastBeatEnd = 0.0;
    };

    static std::optional<Pass> readSlot(const Slot& slot, const double* clockStart);

    std::atomic<Slots*> slots_{nullptr};
    std::atomic<bool> armed_{false};
    std::atomic<bool> restart_{false};
    std::atomic<bool> captureSpectrum_{false};
    // Never freed before the tap: the audio thread may still hold one it loaded.
    std::vector<std::unique_ptr<Slots>> owned_;
};

}  // namespace magda::engine
