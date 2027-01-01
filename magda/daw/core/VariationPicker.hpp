// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>

namespace magda {

/// The order the variations of a sound take turns in.
enum class VariationOrder { Forward, Backward, Random };

/**
 * @brief Picks which variation of a sound a hit plays (#3915).
 *
 * Per hit: begin(), offer() everything the hit could play, then pick(). What was played is
 * remembered only as the stamp() the caller keeps on it, and the turn goes on from the newest
 * stamp offered, so sounds never offered together take turns independently. Audio thread; no
 * allocation.
 */
class VariationPicker {
  public:
    /// Variations are numbered 1 to this.
    static constexpr int kMaxVariations = 128;

    /** @brief Forget every turn taken, and start Random's sequence again. */
    void restart() {
        restartedAt_ = clock_;
        random_ = kSeed;
    }

    /** @brief Start a hit, with nothing offered yet. */
    void begin() {
        offered_.reset();
        last_ = 0;
        newest_ = 0;
    }

    /** @brief The hit could play @p variation, last played at @p stamp, or 0 for never. */
    void offer(int variation, std::uint32_t stamp) {
        variation = std::clamp(variation, 1, kMaxVariations);
        offered_.set(indexOf(variation));
        if (const auto age = stamp - restartedAt_;
            stamp != 0 && age <= clock_ - restartedAt_ && age > newest_) {
            newest_ = age;
            last_ = variation;
        }
    }

    /**
     * @brief The variation the hit plays, or 0 when none was offered.
     *
     * Everything offered under that number takes stamp().
     */
    int pick(VariationOrder order) {
        if (offered_.none())
            return 0;
        tick();
        switch (order) {
            case VariationOrder::Backward:
                return next(-1);
            case VariationOrder::Random:
                return nextRandom();
            case VariationOrder::Forward:
                break;
        }
        return next(1);
    }

    /** @brief Play @p variation out of turn, if the hit offered it; the turns go on from it. */
    bool take(int variation) {
        if (variation < 1 || variation > kMaxVariations || !offered_[indexOf(variation)])
            return false;
        tick();
        return true;
    }

    /// What the last pick() or take() leaves on the things it plays.
    std::uint32_t stamp() const {
        return clock_;
    }

  private:
    static constexpr std::uint32_t kSeed = 0x9E3779B9u;

    void tick() {
        // 0 is a stamp for never played.
        if (++clock_ == 0)
            ++clock_;
    }

    static std::size_t indexOf(int variation) {
        return static_cast<std::size_t>(variation - 1);
    }

    /// The nearest offered variation past the last one in direction @p step, wrapping round.
    int next(int step) const {
        int at = last_ != 0 ? last_ : (step > 0 ? kMaxVariations : 1);
        do {
            at += step;
            if (at > kMaxVariations)
                at = 1;
            else if (at < 1)
                at = kMaxVariations;
        } while (!offered_[indexOf(at)]);
        return at;
    }

    int nextRandom() {
        auto choices = offered_;
        if (last_ != 0 && choices.count() > 1)
            choices.reset(indexOf(last_));
        // xorshift32
        random_ ^= random_ << 13;
        random_ ^= random_ >> 17;
        random_ ^= random_ << 5;
        auto skip = static_cast<std::size_t>(
            (static_cast<std::uint64_t>(random_) * static_cast<std::uint64_t>(choices.count())) >>
            32);
        for (int variation = 1; variation <= kMaxVariations; ++variation)
            if (choices[indexOf(variation)] && skip-- == 0)
                return variation;
        return 0;
    }

    std::bitset<kMaxVariations> offered_;
    int last_ = 0;
    /// The newest stamp offered, counted from the restart.
    std::uint32_t newest_ = 0;
    std::uint32_t clock_ = 0;
    std::uint32_t restartedAt_ = 0;
    std::uint32_t random_ = kSeed;
};

}  // namespace magda
