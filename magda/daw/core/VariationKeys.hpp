// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace magda {

/**
 * @brief The keys that pick a variation while they are held (#3918).
 *
 * The first key picks variation 1 and each key above it the next, up to the highest variation the
 * caller has. Of several held keys the last pressed counts. Never allocates, so it runs on the
 * audio thread.
 */
class VariationKeys {
  public:
    static constexpr int kNoKey = -1;

    /** @brief The key of variation 1, or kNoKey. Keys already held are still released. */
    void setFirst(int key) {
        first_ = key;
    }

    /** @brief The variation @p note picks out of @p variations, or 0 when it is an ordinary note.
     */
    int variationOf(int note, int variations) const {
        if (first_ < 0 || note < first_ || note > 127)
            return 0;
        const int variation = note - first_ + 1;
        return variation <= variations ? variation : 0;
    }

    /** @brief Hold @p note if it picks a variation; true then, and the note is not to sound. */
    bool press(int note, int variations) {
        if (variationOf(note, variations) == 0)
            return false;
        release(note);
        held_[size_++] = static_cast<std::uint8_t>(note);
        return true;
    }

    /** @brief Let @p note go; true when it was held here, and so never sounded. */
    bool release(int note) {
        const auto end = held_.begin() + static_cast<std::ptrdiff_t>(size_);
        const auto kept = std::remove(held_.begin(), end, static_cast<std::uint8_t>(note));
        const bool was = kept != end;
        size_ = static_cast<std::size_t>(kept - held_.begin());
        return was;
    }

    /** @brief The variation of the last key pressed that is still held, or 0. */
    int held(int variations) const {
        return size_ == 0 ? 0 : variationOf(held_[size_ - 1], variations);
    }

    void clear() {
        size_ = 0;
    }

  private:
    int first_ = kNoKey;
    std::array<std::uint8_t, 128> held_{};  // the last pressed at the end
    std::size_t size_ = 0;
};

}  // namespace magda
