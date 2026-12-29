// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_events/juce_events.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "../core/ControlTarget.hpp"

namespace magda {

namespace remote {
class RemoteApiService;
}

class MagdaApi;
class UndoableCommand;

/**
 * @brief Turns each run of fader values from a surface into one undo step (#3826).
 *
 * The values themselves are written as they arrive, with no command per message. A surface never
 * says a finger has lifted, so a control quiet for `kQuietMs` counts as let go. Each control has
 * its own gesture: a merging command per value would leave a step per value when two faders move
 * at once.
 *
 * Message thread only.
 */
class OscFaderGestures {
  public:
    OscFaderGestures(MagdaApi& api, const remote::RemoteApiService& service);
    ~OscFaderGestures();

    OscFaderGestures(const OscFaderGestures&) = delete;
    OscFaderGestures& operator=(const OscFaderGestures&) = delete;

    static constexpr juce::uint32 kQuietMs = 400;

    /// Call before writing a value to @p target: track or master level, send level, or tempo.
    void aboutToWrite(const ControlTarget& target);

    /// Record the gestures quiet at @p nowMs. Driven by a timer; public for hosts without one.
    void finishQuiet(juce::uint32 nowMs);

  private:
    class Ticker;

    struct Gesture {
        ControlTarget target;
        float startValue = 0.0f;
        /// Built before the first write, so it holds the value to undo to.
        std::unique_ptr<UndoableCommand> step;
        juce::uint32 lastWriteMs = 0;
    };

    /// Drop gestures begun in an earlier project, whose track ids this one can reuse.
    void dropStale();
    std::optional<float> currentValue(const ControlTarget& target) const;
    std::unique_ptr<UndoableCommand> commandTo(const ControlTarget& target, float value) const;
    void record(Gesture& gesture);

    MagdaApi& api_;
    const remote::RemoteApiService& service_;
    std::uint64_t projectGeneration_ = 0;
    std::vector<Gesture> gestures_;
    std::unique_ptr<Ticker> ticker_;
};

}  // namespace magda
