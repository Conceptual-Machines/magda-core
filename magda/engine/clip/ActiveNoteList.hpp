// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

#include "core/ClipTypes.hpp"

/**
 * @file ActiveNoteList.hpp
 * @brief What is sounding, who started it, and what is owed.
 *
 * The invariant the MIDI slice is judged on: a source never emits a note-off
 * for a note it did not start, and never fails to emit one for a note it did.
 * This is what makes that structural rather than careful. It outlives every
 * clip, block and plan that passes through the source, because a note does too.
 *
 * Owned per track rather than per clip, because a MIDI port is per track and two
 * clips sounding the same pitch on the same channel are indistinguishable to
 * whatever receives them. Which clip started a note is carried so that a clip
 * ending, or vanishing from the snapshot, can end its own notes without ending
 * its neighbour's.
 *
 * The note-on's timeline beat is carried so a note-off can be clamped after it. A
 * time-bent note carries where it ends too, since a bend can strike one written
 * note several times and its offs are scheduled, not read (#3044).
 */

namespace magda::engine {

/** @brief What a sounding note is told apart by. */
struct NoteKey {
    /// 1 to 16.
    int channel = 1;
    int note = 0;
    /// The channel of the track's multichannel rack, or -1 on a track without one (#3938). Two
    /// rack channels can hold one key of one MIDI channel at once.
    int rackChannel = -1;

    bool operator==(const NoteKey&) const = default;
};

class ActiveNoteList {
  public:
    static constexpr int kChannels = 16;
    static constexpr int kNotes = 128;
    /// The most notes that sound at once on a multichannel rack's track, which are kept in a list.
    static constexpr std::size_t kMaxRackNotes = 1024;

    ActiveNoteList() {
        rackNotes_.reserve(kMaxRackNotes);
    }

    /// Whether @p key can start: false only where a rack's notes fill their list.
    bool hasRoomFor(const NoteKey& key) const {
        return key.rackChannel < 0 || find(key) != nullptr || rackNotes_.size() < kMaxRackNotes;
    }

    void start(const NoteKey& key, ClipId clipId, double timelineBeat, double endBeat = INFINITY,
               bool generated = false) {
        const Entry entry{clipId, timelineBeat, endBeat, generated};
        if (key.rackChannel < 0) {
            entries_[index(key)] = entry;
            mark(key, clipId != INVALID_CLIP_ID);
        } else if (auto* held = find(key); held != nullptr) {
            *held = entry;
        } else if (rackNotes_.size() < kMaxRackNotes) {
            rackNotes_.push_back({key, entry});
        }
    }

    void clear(const NoteKey& key) {
        if (key.rackChannel < 0) {
            entries_[index(key)].clipId = INVALID_CLIP_ID;
            mark(key, false);
            return;
        }
        std::erase_if(rackNotes_, [&key](const RackNote& held) { return held.key == key; });
    }

    bool active(const NoteKey& key) const {
        return owner(key) != INVALID_CLIP_ID;
    }

    ClipId owner(const NoteKey& key) const {
        return at(key).clipId;
    }

    /// Whether @p clipId sounds @p note of @p channel, on any rack channel.
    bool owns(ClipId clipId, int channel, int note) const {
        return owner({channel, note}) == clipId ||
               std::ranges::any_of(rackNotes_, [&](const RackNote& held) {
                   return held.entry.clipId == clipId && held.key.channel == channel &&
                          held.key.note == note;
               });
    }

    /// Where the note-on actually sounded, which is not where the model put it
    /// when a time bend moved it.
    double startBeat(const NoteKey& key) const {
        return at(key).startBeat;
    }

    /// Where a time-bent note ends, or infinity for a note whose off is in the clip.
    double endBeat(const NoteKey& key) const {
        return at(key).endBeat;
    }

    /// Whether the sounding note came from the clip's generated events rather than its notes.
    bool generated(const NoteKey& key) const {
        return at(key).generated;
    }

    bool any() const {
        return !rackNotes_.empty() ||
               std::ranges::any_of(sounding_, [](std::uint64_t word) { return word != 0; });
    }

    /// Every sounding note, as `f(NoteKey)`, by channel then pitch; a rack's in starting order.
    /// Walks the sounding bits rather than every entry: a stopped slot asks every block.
    template <typename Fn> void forEach(Fn&& fn) const {
        for (auto word = 0; word < kWords; ++word)
            for (auto bits = sounding_[static_cast<std::size_t>(word)]; bits != 0;
                 bits &= bits - 1) {
                const auto bit = word * 64 + std::countr_zero(bits);
                fn(NoteKey{bit / kNotes + 1, bit % kNotes});
            }
        for (const auto& held : rackNotes_)
            fn(held.key);
    }

  private:
    struct Entry {
        ClipId clipId = INVALID_CLIP_ID;
        double startBeat = 0.0;
        double endBeat = INFINITY;
        bool generated = false;
    };
    struct RackNote {
        NoteKey key;
        Entry entry;
    };

    static std::size_t index(const NoteKey& key) {
        return static_cast<std::size_t>((key.channel - 1) * kNotes + key.note);
    }

    const Entry* find(const NoteKey& key) const {
        const auto held = std::ranges::find(rackNotes_, key, &RackNote::key);
        return held != rackNotes_.end() ? &held->entry : nullptr;
    }
    Entry* find(const NoteKey& key) {
        return const_cast<Entry*>(std::as_const(*this).find(key));
    }

    const Entry& at(const NoteKey& key) const {
        static constexpr Entry kSilent{};
        if (key.rackChannel < 0)
            return entries_[index(key)];
        const auto* held = find(key);
        return held != nullptr ? *held : kSilent;
    }

    void mark(const NoteKey& key, bool sounding) {
        const auto bit = index(key);
        const auto mask = std::uint64_t{1} << (bit % 64);
        auto& word = sounding_[bit / 64];
        word = sounding ? (word | mask) : (word & ~mask);
    }

    static constexpr int kWords = kChannels * kNotes / 64;

    std::array<Entry, static_cast<std::size_t>(kChannels* kNotes)> entries_{};
    /// One bit per entry, set while its note sounds.
    std::array<std::uint64_t, static_cast<std::size_t>(kWords)> sounding_{};
    /// What sounds on a multichannel rack's track. Reserved at construction, never grown.
    std::vector<RackNote> rackNotes_;
};

}  // namespace magda::engine
