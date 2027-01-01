// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_events/juce_events.h>

#include <algorithm>
#include <vector>

#include "magda/sdk/meter/MeterModel.hpp"

/// The frame clock the SDK meter model is advanced by.
namespace magda::level_meter_clock {

inline double restart() {
    return juce::Time::getMillisecondCounterHiRes();
}

/// Time since the last call; one nominal frame on the first.
inline float elapsedMs(double& lastUpdateMs) {
    const auto now = juce::Time::getMillisecondCounterHiRes();
    const auto elapsed = lastUpdateMs > 0.0 ? static_cast<float>(now - lastUpdateMs)
                                            : sdk::MeterBallistics::kNominalFrameMs;
    lastUpdateMs = now;
    return std::max(0.0f, elapsed);
}

/// What the shared clock advances.
class FrameFollower {
  public:
    virtual ~FrameFollower() = default;
    /// One frame. @return false when there is nothing left to move, which takes it off the clock.
    virtual bool advanceFrame() = 0;
};

/**
 * @brief The one 60 Hz timer every level meter moves on (#3909).
 *
 * Runs only while a follower is on it. Message thread; held through a
 * juce::SharedResourcePointer, so it goes with the last meter.
 */
class FrameClock final : private juce::Timer {
  public:
    ~FrameClock() override {
        stopTimer();
    }

    void add(FrameFollower& follower) {
        if (!contains(follower))
            followers_.push_back(&follower);
        if (!isTimerRunning())
            startTimerHz(60);
    }

    void remove(FrameFollower& follower) {
        std::erase(followers_, &follower);
        if (followers_.empty())
            stopTimer();
    }

    bool contains(const FrameFollower& follower) const {
        return std::ranges::find(followers_, &follower) != followers_.end();
    }

    void tick() {
        std::erase_if(followers_, [](auto* follower) { return !follower->advanceFrame(); });
        if (followers_.empty())
            stopTimer();
    }

  private:
    void timerCallback() override {
        tick();
    }

    std::vector<FrameFollower*> followers_;
};

}  // namespace magda::level_meter_clock
