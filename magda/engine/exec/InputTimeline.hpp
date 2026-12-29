// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <vector>

#include "exec/RenderContext.hpp"

namespace magda::engine {

/// Song time at the input of each processing stage. The render clock and its
/// monotonic counters still belong to the callback. Only the song position
/// travels with the audio. Never retain a previous callback's tempo map.
class InputTimeline {
  public:
    void prepare(int maxDelay) {
        history_.resize(maxDelay > 0 ? static_cast<std::size_t>(maxDelay) + 1 : 0);
        cursor_ = available_ = 0;
        previousEnd_ = {};
        offset_ = {};
    }

    void begin(const BlockInfo& block) {
        if (!block.playing || block.started || (!block.continuous && !block.wrapped)) {
            available_ = 0;
            offset_ = {};
        } else if (block.wrapped && available_ != 0) {
            // Unroll actual wraps, including fractional loop ends rounded by
            // the clock. Subtracting time alone would land before loop start.
            offset_.seconds += previousEnd_.seconds - block.seconds.start;
            offset_.beats += previousEnd_.beats - block.beats.start;
        }
    }

    BlockInfo at(const BlockInfo& block, int delay) const {
        if (!block.playing || delay == 0 || block.numSamples <= 0)
            return block;

        auto result = block;
        const auto n = static_cast<std::size_t>(delay);
        const auto past = [&](std::size_t samples) {
            return samples <= available_
                       ? history_[(cursor_ + history_.size() - samples) % history_.size()]
                       : Position{};
        };
        const auto then = past(n);
        if (block.continuous || block.wrapped) {
            const auto previous = past(n + 1);
            result.wrapped = then.seconds != previous.seconds || then.beats != previous.beats;
            result.continuous = !result.wrapped;
        }
        if (block.rate() > 0) {
            const double shift = offset_.seconds - then.seconds - delay / block.rate();
            result.seconds = {block.seconds.start + shift, block.seconds.end + shift};
            if (block.tempo != nullptr) {
                result.beats = {block.beatAtTime(result.seconds.start),
                                block.beatAtTime(result.seconds.end)};
                return result;
            }
        }
        // A hand-built block can carry only beats.
        const double shift =
            offset_.beats - then.beats - delay * block.beats.length() / block.numSamples;
        result.beats = {block.beats.start + shift, block.beats.end + shift};
        return result;
    }

    void end(const BlockInfo& block) {
        if (!block.playing || block.numSamples <= 0 || history_.empty())
            return;
        previousEnd_ = {block.seconds.end, block.beats.end};
        const auto count = std::min(history_.size(), static_cast<std::size_t>(block.numSamples));
        const auto first = std::min(count, history_.size() - cursor_);
        std::fill_n(history_.begin() + cursor_, first, offset_);
        std::fill_n(history_.begin(), count - first, offset_);
        cursor_ = (cursor_ + count) % history_.size();
        available_ = std::min(history_.size(), available_ + count);
    }

  private:
    struct Position {
        double seconds = 0;
        double beats = 0;
    };
    Position previousEnd_, offset_;
    std::vector<Position> history_;
    std::size_t cursor_ = 0, available_ = 0;
};

}  // namespace magda::engine
