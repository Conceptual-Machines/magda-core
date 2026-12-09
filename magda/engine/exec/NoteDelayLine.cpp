// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "exec/NoteDelayLine.hpp"

#include <algorithm>

#include "exec/EngineDevice.hpp"

namespace magda::engine {

namespace {

std::size_t slotOf(const std::uint8_t* data) {
    return static_cast<std::size_t>((data[0] & 0x0F) * 128 + (data[1] & 0x7F));
}

bool endsEveryNote(const std::uint8_t* data, int size) {
    return size == 3 && (data[0] & 0xF0) == 0xB0 && (data[1] == 120 || data[1] == 123);
}

}  // namespace

void NoteDelayLine::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    ring_.assign(static_cast<std::size_t>(kCapacity), Event{});
    dropped_.store(0, std::memory_order_relaxed);
    lastDelay_ = 0;
    now_ = 0;
    clear();
}

void NoteDelayLine::clear() {
    head_ = 0;
    count_ = 0;
    held_.fill(0);
    droppedOns_.fill(0);
    owedOffs_ = 0;
    lastDue_ = now_;
}

void NoteDelayLine::push(const Event& event) {
    const auto tail = (head_ + count_) % kCapacity;
    ring_[static_cast<std::size_t>(tail)] = event;
    ++count_;
    lastDue_ = event.due;
}

void NoteDelayLine::countDrop() {
    dropped_.fetch_add(1, std::memory_order_relaxed);
}

void NoteDelayLine::process(const juce::MidiBuffer& in, const NoteFractions& inFractions,
                            bool panic, int delaySamples, juce::MidiBuffer& out,
                            NoteFractions& outFractions, int numSamples) {
    if (ring_.empty())
        return;
    if (panic)
        clear();

    delaySamples = std::max(0, delaySamples);
    lastDelay_ = delaySamples;

    for (const auto metadata : in) {
        const auto size = metadata.numBytes;
        if (size < 1 || size > 3) {
            countDrop();
            continue;
        }

        Event event;
        event.size = static_cast<std::uint8_t>(size);
        std::copy_n(metadata.data, size, event.data.begin());
        event.due = std::max(now_ + metadata.samplePosition + delaySamples, lastDue_);

        const auto status = event.data[0] & 0xF0;
        const bool noteOn = size == 3 && status == 0x90 && event.data[2] > 0;
        const bool noteOff =
            size == 3 && (status == 0x80 || (status == 0x90 && event.data[2] == 0));

        if (noteOn) {
            const auto slot = slotOf(event.data.data());
            if (count_ + owedOffs_ + 2 > kCapacity) {
                ++droppedOns_[slot];
                countDrop();
                continue;
            }
            event.fraction =
                inFractions.at(metadata.samplePosition, (event.data[0] & 0x0F) + 1, event.data[1]);
            ++held_[slot];
            ++owedOffs_;
            push(event);
            continue;
        }

        if (noteOff) {
            const auto slot = slotOf(event.data.data());
            if (held_[slot] > 0) {
                --held_[slot];
                --owedOffs_;
                push(event);
            } else if (droppedOns_[slot] > 0) {
                --droppedOns_[slot];
            } else if (count_ + owedOffs_ + 1 <= kCapacity) {
                push(event);
            } else {
                countDrop();
            }
            continue;
        }

        // A quarter of the room stays for notes, so a controller stream cannot crowd them out.
        if (count_ + owedOffs_ + 1 > kCapacity / 4 * 3) {
            countDrop();
            continue;
        }
        if (endsEveryNote(event.data.data(), size)) {
            held_.fill(0);
            droppedOns_.fill(0);
            owedOffs_ = 0;
        }
        push(event);
    }

    // What one port may carry per block; anything past it goes out at the start of the next.
    constexpr int budget = kMaxMidiBytesPerPort / kMidiShortMessageBytes;
    const auto blockEnd = now_ + numSamples;
    for (int emitted = 0; count_ > 0 && emitted < budget; ++emitted) {
        const auto& event = ring_[static_cast<std::size_t>(head_)];
        if (event.due >= blockEnd)
            break;
        const auto position = static_cast<int>(std::max<std::int64_t>(0, event.due - now_));
        out.addEvent(event.data.data(), event.size, position);
        if (event.fraction != 0.0f)
            outFractions.add(position, (event.data[0] & 0x0F) + 1, event.data[1], event.fraction);
        head_ = (head_ + 1) % kCapacity;
        --count_;
    }
    now_ = blockEnd;
}

}  // namespace magda::engine
