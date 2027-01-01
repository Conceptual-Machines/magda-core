// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <bitset>
#include <cstddef>

namespace magda {

/**
 * @brief The keys that pick a variation (#3918), which stays until another of them is pressed.
 *
 * The first key picks variation 1 and each key above it the next, up to the highest variation the
 * caller has. Variation 1 is picked until a key is pressed. Never allocates, so it runs on the
 * audio thread.
 */
class VariationKeys {
  public:
    static constexpr int kNoKey = -1;

    /** @brief The key of variation 1; kNoKey turns the keys off and forgets the one picked. */
    void setFirst(int key) {
        first_ = key;
        if (key == kNoKey)
            picked_ = 1;
    }

    /** @brief The variation @p note picks out of @p variations, or 0 when it is an ordinary note.
     */
    int variationOf(int note, int variations) const {
        if (first_ < 0 || note < first_ || note > 127)
            return 0;
        const int variation = note - first_ + 1;
        return variation <= variations ? variation : 0;
    }

    /** @brief Pick the variation of @p note if it has one; true then, and it is not to sound. */
    bool press(int note, int variations) {
        const int variation = variationOf(note, variations);
        if (variation == 0)
            return false;
        picked_ = variation;
        down_.set(static_cast<std::size_t>(note));
        return true;
    }

    /** @brief Let @p note go; true when it was pressed here, and so never sounded. */
    bool release(int note) {
        if (note < 0 || note > 127 || !down_[static_cast<std::size_t>(note)])
            return false;
        down_.reset(static_cast<std::size_t>(note));
        return true;
    }

    /** @brief The variation picked out of @p variations, or 0 with the keys off. */
    int picked(int variations) const {
        if (first_ < 0 || variations < 1)
            return 0;
        return picked_ <= variations ? picked_ : 1;
    }

    /** @brief Every key is up; the variation picked stays. */
    void releaseAll() {
        down_.reset();
    }

  private:
    int first_ = kNoKey;
    int picked_ = 1;
    std::bitset<128> down_;
};

}  // namespace magda
