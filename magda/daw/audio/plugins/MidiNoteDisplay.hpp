// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <magda/sdk/device/Midi.hpp>

#include "plugins/MidiNoteRules.hpp"

namespace magda::daw::audio {

/**
 * @brief The notes a device sends out, for the note meter on its slot (#3798).
 *
 * The audio thread writes and one UI reader polls. A note that starts and ends between two polls
 * is still reported once.
 */
class MidiNoteDisplay {
  public:
    /// Audio thread, first thing in every block: a device nobody renders shows no notes.
    void beginBlock() noexcept {
        blocks_.fetch_add(1, std::memory_order_relaxed);
        if (stale_.exchange(false, std::memory_order_acquire))
            clear();
    }

    /// Audio thread: follows one message the device sent.
    void track(const sdk::MidiEvent& event) noexcept {
        if (event.numBytes < 2)
            return;
        const int type = event.bytes[0] & 0xF0;
        const auto channel = static_cast<std::uint16_t>(1u << (event.bytes[0] & 0x0F));
        const auto note = static_cast<std::size_t>(event.bytes[1] & 0x7F);
        if (type == 0x90 && event.numBytes > 2 && event.bytes[2] > 0) {
            channels_[note] |= channel;
            velocity_[note].store(event.bytes[2], std::memory_order_relaxed);
            started_[note / 64].fetch_or(bit(note), std::memory_order_release);
            sounding_[note / 64].fetch_or(bit(note), std::memory_order_release);
        } else if (type == 0x80 || type == 0x90) {
            end(note, channel);
        } else if (midi_rules::endsChannelNotes({event.bytes.data(), event.numBytes})) {
            for (std::size_t n = 0; n < channels_.size(); ++n)
                end(n, channel);
        }
    }

    /// Audio thread: every note has ended.
    void clear() noexcept {
        channels_.fill(0);
        for (auto& word : sounding_)
            word.store(0, std::memory_order_release);
    }

    /// UI thread: each note's velocity, 0 for one that hasn't sounded since the last poll.
    std::array<std::uint8_t, 128> poll() noexcept {
        std::array<std::uint8_t, 128> velocities{};
        // Bypassed or in a muted chain: the note-offs of what it held never reach it.
        const auto blocks = blocks_.load(std::memory_order_relaxed);
        idlePolls_ = blocks == lastBlocks_ ? std::min(idlePolls_ + 1, kIdlePolls) : 0;
        lastBlocks_ = blocks;
        if (idlePolls_ == kIdlePolls) {
            stale_.store(true, std::memory_order_release);
            return velocities;
        }
        for (std::size_t word = 0; word < sounding_.size(); ++word) {
            const auto lit = started_[word].exchange(0, std::memory_order_acquire) |
                             sounding_[word].load(std::memory_order_acquire);
            for (std::size_t n = word * 64; n < (word + 1) * 64; ++n)
                if ((lit & bit(n)) != 0)
                    velocities[n] = velocity_[n].load(std::memory_order_relaxed);
        }
        return velocities;
    }

  private:
    /// About a quarter of a second at the slot's 30 Hz, past the longest audio block.
    static constexpr int kIdlePolls = 8;

    static constexpr std::uint64_t bit(std::size_t note) noexcept {
        return std::uint64_t{1} << (note % 64);
    }
    /// Ends @p note on @p channel; it stays lit while another channel holds it.
    void end(std::size_t note, std::uint16_t channel) noexcept {
        channels_[note] &= static_cast<std::uint16_t>(~channel);
        if (channels_[note] == 0)
            sounding_[note / 64].fetch_and(~bit(note), std::memory_order_release);
    }

    std::array<std::uint16_t, 128> channels_{};  ///< Audio thread: the channels holding each note.
    std::array<std::atomic<std::uint8_t>, 128> velocity_{};
    std::array<std::atomic<std::uint64_t>, 2> started_{};  ///< Since the last poll.
    std::array<std::atomic<std::uint64_t>, 2> sounding_{};
    std::atomic<std::uint32_t> blocks_{0};
    std::atomic<bool> stale_{false};  ///< The reader gave up on the notes held.
    std::uint32_t lastBlocks_ = 0;    ///< The reader's alone, as is idlePolls_.
    int idlePolls_ = 0;
};

}  // namespace magda::daw::audio
