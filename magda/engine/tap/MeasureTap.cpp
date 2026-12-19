// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tap/MeasureTap.hpp"

#include <cmath>

namespace magda::engine {

namespace {

// The capture ring's own test for a pass that runs on, so both split passes at the same block.
constexpr double kBeatTolerance = 1.0e-6;
// Two passes begin at least a block apart; clocks from two threads may round apart.
constexpr double kClockTolerance = 1.0e-4;

}  // namespace

MeasureTap::Slots::Slots(double rate) : sampleRate(rate) {
    for (auto& slot : passes)
        slot.measurer.prepare(rate, 0, false);
}

MeasureTap::MeasureTap() = default;
MeasureTap::~MeasureTap() = default;

void MeasureTap::arm(double sampleRate) {
    if (sampleRate <= 0.0)
        return;
    const auto* current = slots_.load(std::memory_order_acquire);
    if (current == nullptr || current->sampleRate != sampleRate) {
        owned_.push_back(std::make_unique<Slots>(sampleRate));
        slots_.store(owned_.back().get(), std::memory_order_release);
    }
    if (!armed_.exchange(true, std::memory_order_acq_rel))
        restart_.store(true, std::memory_order_release);
}

void MeasureTap::disarm() noexcept {
    armed_.store(false, std::memory_order_release);
}

bool MeasureTap::isArmed() const noexcept {
    return armed_.load(std::memory_order_acquire);
}

void MeasureTap::setSpectrumCaptureEnabled(bool shouldCapture) noexcept {
    captureSpectrum_.store(shouldCapture, std::memory_order_release);
}

void MeasureTap::write(ConstBufferView block, const BlockInfo& info) noexcept {
    if (!armed_.load(std::memory_order_acquire) || block.numFrames() <= 0)
        return;
    auto* slots = slots_.load(std::memory_order_acquire);
    if (slots == nullptr)
        return;
    const bool atRate = std::abs(info.rate() - slots->sampleRate) <= 0.5;
    if (atRate && captureSpectrum_.load(std::memory_order_acquire))
        slots->spectrum.writeDownmix(block);

    auto index = slots->current.load(std::memory_order_relaxed);
    if (!info.playing) {
        if (index >= 0)
            slots->passes[static_cast<std::size_t>(index)].open.store(false,
                                                                      std::memory_order_release);
        slots->lastPlaying = false;
        return;
    }
    if (!atRate)
        return;

    const bool restart = restart_.exchange(false, std::memory_order_acq_rel);
    if (restart || index < 0 || !slots->lastPlaying ||
        std::abs(slots->lastBeatEnd - info.beats.start) >= kBeatTolerance) {
        if (index >= 0)
            slots->passes[static_cast<std::size_t>(index)].open.store(false,
                                                                      std::memory_order_release);
        index = (index + 1) % kPasses;
        auto& next = slots->passes[static_cast<std::size_t>(index)];
        next.sequence.fetch_add(1, std::memory_order_acq_rel);
        next.measurer.reset();
        next.clockStart.store(info.monotonicSeconds.start, std::memory_order_relaxed);
        next.clockEnd.store(info.monotonicSeconds.start, std::memory_order_relaxed);
        next.open.store(true, std::memory_order_relaxed);
        next.sequence.fetch_add(1, std::memory_order_release);
        slots->current.store(index, std::memory_order_release);
    }

    auto& slot = slots->passes[static_cast<std::size_t>(index)];
    slot.measurer.process(block);
    slot.clockEnd.store(info.monotonicSeconds.end, std::memory_order_release);
    slots->lastPlaying = true;
    slots->lastBeatEnd = info.beats.end;
}

std::optional<MeasureTap::Pass> MeasureTap::readSlot(const Slot& slot, const double* clockStart) {
    const auto before = slot.sequence.load(std::memory_order_acquire);
    if (before == 0 || (before & 1u) != 0)
        return std::nullopt;
    Pass pass;
    pass.clockStart = slot.clockStart.load(std::memory_order_relaxed);
    if (clockStart != nullptr && std::abs(pass.clockStart - *clockStart) > kClockTolerance)
        return std::nullopt;
    pass.clockEnd = slot.clockEnd.load(std::memory_order_acquire);
    pass.open = slot.open.load(std::memory_order_acquire);
    pass.levels = slot.measurer.read();
    std::atomic_thread_fence(std::memory_order_acquire);
    // Reused while it was read: that pass has gone.
    if (slot.sequence.load(std::memory_order_relaxed) != before)
        return std::nullopt;
    return pass;
}

std::optional<MeasureTap::Pass> MeasureTap::latest() const {
    const auto* slots = slots_.load(std::memory_order_acquire);
    if (slots == nullptr)
        return std::nullopt;
    const auto index = slots->current.load(std::memory_order_acquire);
    if (index < 0)
        return std::nullopt;
    return readSlot(slots->passes[static_cast<std::size_t>(index)], nullptr);
}

std::optional<MeasureTap::Pass> MeasureTap::find(double clockStart) const {
    const auto* slots = slots_.load(std::memory_order_acquire);
    if (slots == nullptr)
        return std::nullopt;
    for (const auto& slot : slots->passes)
        if (auto pass = readSlot(slot, &clockStart))
            return pass;
    return std::nullopt;
}

std::size_t MeasureTap::readLatestSpectrumSamples(float* dest, int numSamples) const noexcept {
    const auto* ring = spectrumRing();
    return ring != nullptr ? ring->readLatest(dest, numSamples) : 0;
}

const SampleRing* MeasureTap::spectrumRing() const noexcept {
    const auto* slots = slots_.load(std::memory_order_acquire);
    return slots != nullptr ? &slots->spectrum : nullptr;
}

double MeasureTap::sampleRate() const noexcept {
    const auto* slots = slots_.load(std::memory_order_acquire);
    return slots != nullptr ? slots->sampleRate : 0.0;
}

}  // namespace magda::engine
