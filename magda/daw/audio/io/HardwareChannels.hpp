// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file HardwareChannels.hpp
 * @brief The hardware channels an engine renders through, as the routing menus read them (#2748).
 */

#include <juce_core/juce_core.h>

#include <map>
#include <utility>
#include <vector>

#include "../../core/ChannelNames.hpp"

namespace magda {

/**
 * @brief The stereo pairs @p open offers: neighbours in order, skipping channels in @p mono.
 *
 * The menus and the engine both pair through this, so an input offered is one that records.
 */
inline std::vector<std::pair<int, int>> stereoPairs(const juce::BigInteger& open,
                                                    const juce::BigInteger& mono) {
    std::vector<std::pair<int, int>> pairs;
    auto left = -1;
    for (auto channel = open.findNextSetBit(0); channel >= 0;
         channel = open.findNextSetBit(channel + 1)) {
        if (mono[channel])
            continue;
        if (left < 0) {
            left = channel;
        } else {
            pairs.emplace_back(left, channel);
            left = -1;
        }
    }
    return pairs;
}

/**
 * @brief What is open on the audio interface, and word when that changes.
 *
 * AudioIOService answers it, so the menus hold nothing engine-specific.
 */
class HardwareChannels {
  public:
    /** @brief One direction's open channels. */
    struct Direction {
        juce::BigInteger open;
        /// Every channel the interface has, by its own names (#2737).
        juce::StringArray channelNames;
        /// The name saved routes give each open channel (#2747).
        std::map<int, juce::String> routeNames;
        /// What the user calls this interface's channels (#2259).
        ChannelNames userNames;
        /// Open channels ticked singly in Audio Settings, which no stereo option takes.
        juce::BigInteger mono;
    };

    /** @brief Told when channels open or close, on the message thread. */
    class Listener {
      public:
        virtual ~Listener() = default;
        virtual void hardwareChannelsChanged() = 0;

        /** @brief The user renamed a channel; nothing opened or closed. */
        virtual void hardwareChannelNamesChanged() {
            hardwareChannelsChanged();
        }
    };

    virtual ~HardwareChannels() = default;

    /** @brief Whether an interface is open at all. */
    virtual bool isOpen() const = 0;
    virtual Direction inputs() const = 0;
    virtual Direction outputs() const = 0;

    void addListener(Listener* listener) {
        listeners_.add(listener);
    }
    void removeListener(Listener* listener) {
        listeners_.remove(listener);
    }

  protected:
    void notifyChanged() {
        listeners_.call([](Listener& listener) { listener.hardwareChannelsChanged(); });
    }
    void notifyNamesChanged() {
        listeners_.call([](Listener& listener) { listener.hardwareChannelNamesChanged(); });
    }

  private:
    juce::ListenerList<Listener> listeners_;
};

}  // namespace magda
