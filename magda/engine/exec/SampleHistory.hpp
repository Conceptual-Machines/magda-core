// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <memory>
#include <vector>

namespace magda::engine {

/// A block-held value indexed by samples ago. Like audio delay lines, only
/// the rendering epoch accesses the ring. Prepare can share its handle but
/// cannot even inspect the cursor while the previous epoch is rendering.
template <typename T> class SampleHistory {
  public:
    void prepare(std::size_t capacity, const SampleHistory* previous = nullptr) {
        if (capacity == 0) {
            ring_.reset();
            return;
        }
        if (previous && previous->ring_) {
            ring_ = previous->ring_;
            if (capacity > ring_->initialCapacity)
                spare_.resize(capacity);
        } else {
            ring_ = std::make_shared<Ring>(capacity);
        }
    }

    bool empty() const {
        return !ring_ || ring_->available == 0;
    }

    void clear() {
        if (ring_)
            ring_->available = 0;
    }

    T past(std::size_t samples, T fallback = {}) const {
        if (!ring_ || samples == 0 || samples > ring_->available)
            return fallback;
        const auto size = ring_->data.size();
        return ring_->data[(ring_->cursor + size - samples) % size];
    }

    /// Extend the oldest known value backwards. Empty histories still return T{}.
    T pastClamped(std::size_t samples) const {
        return ring_ ? past(std::min(samples, ring_->available)) : T{};
    }

    void push(T value, int numSamples) {
        if (!ring_ || numSamples <= 0)
            return;
        auto& ring = *ring_;
        // Only the first writer can know what arrived between prepare and
        // adoption. Keep the old allocation in spare_ for off-thread disposal.
        if (spare_.size() > ring.data.size()) {
            const auto start = (ring.cursor + ring.data.size() - ring.available) % ring.data.size();
            const auto first = std::min(ring.available, ring.data.size() - start);
            std::copy_n(ring.data.begin() + start, first, spare_.begin());
            std::copy_n(ring.data.begin(), ring.available - first, spare_.begin() + first);
            ring.cursor = ring.available;
            ring.data.swap(spare_);
        }
        const auto size = ring.data.size();
        const auto count = std::min(size, static_cast<std::size_t>(numSamples));
        const auto first = std::min(count, size - ring.cursor);
        std::fill_n(ring.data.begin() + ring.cursor, first, value);
        std::fill_n(ring.data.begin(), count - first, value);
        ring.cursor = (ring.cursor + count) % size;
        ring.available = std::min(size, ring.available + count);
    }

  private:
    struct Ring {
        explicit Ring(std::size_t size) : initialCapacity(size), data(size) {}
        const std::size_t initialCapacity;
        std::vector<T> data;
        std::size_t cursor = 0, available = 0;
    };
    std::shared_ptr<Ring> ring_;
    std::vector<T> spare_;
};

}  // namespace magda::engine
