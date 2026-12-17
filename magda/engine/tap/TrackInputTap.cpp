// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tap/TrackInputTap.hpp"

#include <algorithm>
#include <cmath>

namespace magda::engine {

namespace {

/// A power of two of at least a second: render-ahead stays under 100 ms
/// (Config::kMaxRenderAheadMs).
std::int64_t ringFrames(double sampleRate) {
    std::int64_t frames = 1;
    while (frames < static_cast<std::int64_t>(std::ceil(sampleRate)))
        frames <<= 1;
    return frames;
}

}  // namespace

TrackInputTap::Ring::Ring(int channels, std::int64_t length, double rate)
    : numChannels(channels),
      frames(length),
      sampleRate(rate),
      samples(std::make_unique<std::atomic<float>[]>(static_cast<std::size_t>(channels * length))) {
    for (std::int64_t i = 0; i < channels * length; ++i)
        samples[static_cast<std::size_t>(i)].store(0.0f, std::memory_order_relaxed);
}

TrackInputTap::TrackInputTap() = default;
TrackInputTap::~TrackInputTap() = default;

void TrackInputTap::prepare(int numChannels, double sampleRate) {
    numChannels = std::max(1, numChannels);
    sampleRate = std::max(1.0, sampleRate);
    const auto* ring = ring_.load(std::memory_order_acquire);
    if (ring != nullptr && ring->numChannels == numChannels && ring->sampleRate == sampleRate)
        return;
    rings_.push_back(std::make_unique<Ring>(numChannels, ringFrames(sampleRate), sampleRate));
    ring_.store(rings_.back().get(), std::memory_order_release);
}

void TrackInputTap::hold() noexcept {
    holders_.fetch_add(1, std::memory_order_acq_rel);
}

void TrackInputTap::release() noexcept {
    auto held = holders_.load(std::memory_order_acquire);
    while (held > 0 && !holders_.compare_exchange_weak(held, held - 1, std::memory_order_acq_rel))
        ;
}

bool TrackInputTap::held() const noexcept {
    return holders_.load(std::memory_order_acquire) > 0;
}

int TrackInputTap::numChannels() const noexcept {
    const auto* ring = ring_.load(std::memory_order_acquire);
    return ring != nullptr ? ring->numChannels : 0;
}

void TrackInputTap::write(ConstBufferView block, const BlockInfo& info) noexcept {
    auto* ring = ring_.load(std::memory_order_acquire);
    if (ring == nullptr)
        return;

    const auto mask = ring->frames - 1;
    const auto count = std::min<std::int64_t>(block.numFrames(), ring->frames);
    const auto first = info.monotonicSamples.start.sample;
    for (int channel = 0; channel < ring->numChannels; ++channel) {
        auto* dest = ring->samples.get() + (static_cast<std::int64_t>(channel) * ring->frames);
        const float* source = channel < block.numChannels() ? block.channel(channel) : nullptr;
        for (std::int64_t i = 0; i < count; ++i)
            dest[(first + i) & mask].store(source != nullptr ? source[i] : 0.0f,
                                           std::memory_order_relaxed);
    }

    // One writer at a time: the op renders on one thread per block, handed over in order. Stored
    // even when it does not move, so a block written again is released too.
    const auto end = std::max(first + count, ring->writtenEnd.load(std::memory_order_relaxed));
    ring->writtenEnd.store(end, std::memory_order_release);
}

void TrackInputTap::read(SamplePosition start, juce::dsp::AudioBlock<float> out) const noexcept {
    out.clear();
    const auto* ring = ring_.load(std::memory_order_acquire);
    if (ring == nullptr)
        return;

    const auto end = ring->writtenEnd.load(std::memory_order_acquire);
    const auto oldest = end - ring->frames;
    const auto mask = ring->frames - 1;
    const auto count = static_cast<std::int64_t>(out.getNumSamples());
    const auto channels = std::min(static_cast<int>(out.getNumChannels()), ring->numChannels);
    for (int channel = 0; channel < channels; ++channel) {
        const auto* source =
            ring->samples.get() + (static_cast<std::int64_t>(channel) * ring->frames);
        auto* dest = out.getChannelPointer(static_cast<std::size_t>(channel));
        for (std::int64_t i = 0; i < count; ++i) {
            const auto at = start.sample + i;
            if (at >= oldest && at < end)
                dest[i] = source[at & mask].load(std::memory_order_relaxed);
        }
    }
}

}  // namespace magda::engine
