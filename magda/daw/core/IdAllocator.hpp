// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <iterator>
#include <set>
#include <vector>

namespace magda {

/** @brief The object kinds whose ids a caller can confine to ranges. */
enum class IdKind {
    Track,
    Device,
    PostFxDevice,
    MixerAnalysisDevice,
    Rack,
    Chain,
    Clip,
    LinkGroup,
    AutomationLane,
    AutomationClip,
    AutomationPoint,
    Source,
};

/**
 * @brief Hands out the ids of one object kind, from a free counter or from given ranges.
 *
 * Without ranges it is the plain counter: the next id is one past the highest in use.
 * Once a range is added, new ids come only from the ranges, in the order they were
 * added, so two copies of a project given disjoint ranges never pick the same id (#3556).
 */
class IdAllocator {
  public:
    static constexpr int kNone = -1;

    explicit IdAllocator(int first = 1) : free_(first) {}

    /** @brief The next id, or kNone when every range is spent. */
    int take() {
        if (!ranged_) {
            noteFree(free_);
            return free_ - 1;
        }
        for (auto& range : ranges_) {
            while (range.next <= range.last && ahead_.erase(range.next) > 0)
                ++range.next;
            if (range.next > range.last)
                continue;
            const int id = range.next++;
            noteFree(id);
            return id;
        }
        ++misses_;
        return kNone;
    }

    /** @brief Whether count more ids can be taken. */
    bool canTake(int count) const {
        if (!ranged_)
            return true;
        long long left = 0;
        for (const auto& range : ranges_) {
            if (range.next > range.last)
                continue;
            const auto used =
                std::distance(ahead_.lower_bound(range.next), ahead_.upper_bound(range.last));
            left += range.last - range.next + 1 - used;
        }
        return left >= count;
    }

    /** @brief Records an id now in use; one inside a range is never handed out after. */
    void note(int id) {
        noteFree(id);
        for (const auto& range : ranges_)
            if (id >= range.next && id <= range.last)
                ahead_.insert(id);
    }

    /** @brief Restarts the free counter, as a new or loaded project does. Ranges stay. */
    void restart(int first = 1) {
        free_ = first;
    }

    /** @brief Adds ids first..last (inclusive), taken after the ranges already added. */
    void addRange(int first, int last) {
        ranged_ = true;
        ranges_.push_back({first, first, last});
    }

    /** @brief Whether first..last shares an id with a range already added. */
    bool overlaps(int first, int last) const {
        return std::ranges::any_of(ranges_, [&](const Range& range) {
            return first <= range.last && last >= range.first;
        });
    }

    /** @brief Back to the free counter. */
    void clearRanges() {
        ranged_ = false;
        ranges_.clear();
        ahead_.clear();
    }

    bool ranged() const {
        return ranged_;
    }

    /** @brief Whether ranges are set and none has an id left. */
    bool spent() const {
        return ranged_ && !canTake(1);
    }

    /** @brief How many takes have failed; a rise across an operation means it ran out. */
    int misses() const {
        return misses_;
    }

    /** @brief The id take() would return next, without taking it. */
    int peek() const {
        if (!ranged_)
            return free_;
        for (const auto& range : ranges_)
            for (int id = range.next; id <= range.last; ++id)
                if (!ahead_.contains(id))
                    return id;
        return kNone;
    }

  private:
    struct Range {
        int first;
        int next;
        int last;
    };

    void noteFree(int id) {
        free_ = std::max(free_, id + 1);
    }

    int free_;
    bool ranged_ = false;
    std::vector<Range> ranges_;
    std::set<int> ahead_;  // noted ids inside a range, past its cursor
    int misses_ = 0;
};

}  // namespace magda
