// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "exec/RenderContext.hpp"
#include "exec/SampleHistory.hpp"

namespace magda::engine {

/// Song time at the input of each processing stage. The render clock and its
/// monotonic counters still belong to the callback. Only the song position
/// travels with the audio. Never retain a previous callback's tempo map.
class InputTimeline {
  public:
    void prepare(int maxDelay, const InputTimeline* previous = nullptr) {
        if (maxDelay <= 0)
            previousEnd_.reset();
        else
            previousEnd_ = previous && previous->previousEnd_ ? previous->previousEnd_
                                                              : std::make_shared<Position>();
        history_.prepare(maxDelay > 0 ? static_cast<std::size_t>(maxDelay) + 1 : 0,
                         previous ? &previous->history_ : nullptr);
    }

    void begin(const BlockInfo& block) {
        if (!block.playing || block.started || (!block.continuous && !block.wrapped))
            history_.clear();
        offset_ = history_.past(1);
        if (block.wrapped && !history_.empty()) {
            // Unroll actual wraps, including fractional loop ends rounded by
            // the clock. Subtracting time alone would land before loop start.
            offset_.seconds += previousEnd_->seconds - block.seconds.start;
            offset_.beats += previousEnd_->beats - block.beats.start;
        }
    }

    BlockInfo at(const BlockInfo& block, int delay) const {
        if (!block.playing || delay == 0 || block.numSamples <= 0)
            return block;

        auto result = block;
        const auto n = static_cast<std::size_t>(delay);
        // A longer delay can reach before the retained history. Extend the
        // oldest cumulative offset across both reads so filling the ring
        // neither adds earlier loop passes nor invents a wrap at its edge.
        const auto then = history_.pastClamped(n);
        if (block.continuous || block.wrapped) {
            const auto previous = history_.pastClamped(n + 1);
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
        if (block.playing && previousEnd_) {
            *previousEnd_ = {block.seconds.end, block.beats.end};
            history_.push(offset_, block.numSamples);
        }
    }

  private:
    struct Position {
        double seconds = 0;
        double beats = 0;
    };
    Position offset_;
    std::shared_ptr<Position> previousEnd_;
    SampleHistory<Position> history_;
};

}  // namespace magda::engine
