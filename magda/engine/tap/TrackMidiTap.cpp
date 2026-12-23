// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tap/TrackMidiTap.hpp"

#include <algorithm>

#include "exec/EngineDevice.hpp"

namespace magda::engine {

namespace {

constexpr int kMaxMessageBytes = 3;

/// What juce::MidiBuffer stores ahead of each event's bytes: its sample and its size.
constexpr int kEventHeaderBytes =
    static_cast<int>(sizeof(std::int32_t)) + static_cast<int>(sizeof(std::uint16_t));

/// Set in a slot's top byte when its note-on or note-off changed what was down.
constexpr std::uint32_t kMovedNote = 1U << 28U;

std::size_t noteIndex(std::uint8_t status, std::uint8_t note) {
    return (static_cast<std::size_t>(status & 0x0f) * 128) + (note & 0x7f);
}

std::uint8_t byteOf(std::uint32_t message, unsigned index) {
    return static_cast<std::uint8_t>((message >> (8U * index)) & 0xffU);
}

int sizeOf(std::uint32_t message) {
    return static_cast<int>((message >> 24U) & 0x0fU);
}

}  // namespace

void TrackMidiTap::hold() noexcept {
    holders_.fetch_add(1, std::memory_order_acq_rel);
}

void TrackMidiTap::release() noexcept {
    holders_.fetch_sub(1, std::memory_order_acq_rel);
}

bool TrackMidiTap::held() const noexcept {
    return holders_.load(std::memory_order_acquire) > 0;
}

TrackMidiTap::Slot& TrackMidiTap::slotAt(std::int64_t index) noexcept {
    return slots_[static_cast<std::size_t>(index & (kCapacity - 1))];
}

const TrackMidiTap::Slot& TrackMidiTap::slotAt(std::int64_t index) const noexcept {
    return slots_[static_cast<std::size_t>(index & (kCapacity - 1))];
}

void TrackMidiTap::push(std::int64_t sample, const std::uint8_t* bytes, int numBytes) noexcept {
    std::uint32_t message = static_cast<std::uint32_t>(numBytes) << 24U;
    for (int i = 0; i < numBytes; ++i)
        message |= static_cast<std::uint32_t>(bytes[i]) << (8U * static_cast<unsigned>(i));

    const auto kind = bytes[0] & 0xf0;
    if (kind == 0x80 || kind == 0x90) {
        const auto index = noteIndex(bytes[0], bytes[1]);
        const bool down = kind == 0x90 && bytes[2] != 0;
        if (down_.test(index) != down) {
            down_.set(index, down);
            message |= kMovedNote;
        }
    }

    auto& slot = slotAt(writing_++);
    slot.sample.store(sample, std::memory_order_relaxed);
    slot.message.store(message, std::memory_order_relaxed);
}

void TrackMidiTap::rewind(std::int64_t sample) noexcept {
    const auto oldest = std::max<std::int64_t>(0, writing_ - kCapacity);
    while (writing_ > oldest) {
        const auto& slot = slotAt(writing_ - 1);
        if (slot.sample.load(std::memory_order_relaxed) < sample)
            return;

        const auto message = slot.message.load(std::memory_order_relaxed);
        if ((message & kMovedNote) != 0)
            down_.flip(noteIndex(byteOf(message, 0), byteOf(message, 1)));
        --writing_;
    }
}

void TrackMidiTap::endHeldNotes(std::int64_t sample) noexcept {
    if (down_.none())
        return;

    for (std::size_t index = 0; index < down_.size(); ++index)
        if (down_.test(index)) {
            const std::array<std::uint8_t, 3> off{static_cast<std::uint8_t>(0x80U | (index / 128)),
                                                  static_cast<std::uint8_t>(index % 128), 0};
            push(sample, off.data(), static_cast<int>(off.size()));
        }
}

void TrackMidiTap::write(const juce::MidiBuffer& midi, int channel, bool panic,
                         const BlockInfo& block) noexcept {
    const auto first = block.monotonicSamples.start.sample;
    rewind(first);
    if (panic)
        endHeldNotes(first);

    for (const auto metadata : midi) {
        // System messages have no field in a clip.
        if (metadata.numBytes < 1 || metadata.numBytes > kMaxMessageBytes ||
            metadata.data[0] >= 0xf0)
            continue;

        std::array<std::uint8_t, kMaxMessageBytes> bytes{};
        std::copy_n(metadata.data, metadata.numBytes, bytes.begin());
        if (channel != 0)
            bytes[0] = static_cast<std::uint8_t>((bytes[0] & 0xf0) | (channel - 1));

        push(first + metadata.samplePosition, bytes.data(), metadata.numBytes);
    }

    end_.store(writing_, std::memory_order_release);
}

void TrackMidiTap::read(SamplePosition start, int numSamples, juce::MidiBuffer& out,
                        std::int64_t notBefore) const {
    const auto first = std::max(start.sample, notBefore);
    const auto end = end_.load(std::memory_order_acquire);
    const auto oldest = std::max<std::int64_t>(0, end - kCapacity);

    auto from = end;
    while (from > oldest && slotAt(from - 1).sample.load(std::memory_order_relaxed) >= first)
        --from;

    for (auto index = from; index < end; ++index) {
        const auto& slot = slotAt(index);
        const auto offset = slot.sample.load(std::memory_order_relaxed) - start.sample;
        if (offset >= numSamples)
            break;

        const auto message = slot.message.load(std::memory_order_relaxed);
        const auto numBytes = sizeOf(message);
        if (out.data.size() + kEventHeaderBytes + numBytes > kMaxMidiBytesPerPort)
            break;

        const std::array<std::uint8_t, kMaxMessageBytes> bytes{
            byteOf(message, 0), byteOf(message, 1), byteOf(message, 2)};
        out.addEvent(bytes.data(), numBytes, static_cast<int>(offset));
    }
}

}  // namespace magda::engine
