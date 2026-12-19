// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file TransportExtensions.hpp
 * @brief Buttons extensions add to the transport bar (#3673).
 *
 * Message thread only. A change broadcasts, and the transport remakes its buttons; with nothing
 * registered the bar is unchanged.
 */
#pragma once

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <vector>

#include "ui/themes/ActiveTheme.hpp"

namespace magda {

/** @brief Where in the transport's right-hand cluster a button sits (#3714). */
enum class TransportSlot {
    BeforeMemory,
    BeforeQwerty,
    BeforeCpu,
    AfterCpu,
};

/** @brief A button an extension adds to the transport bar. */
struct TransportButton {
    juce::String tooltip;
    /// A glyph drawn in black or currentColor; the transport tints it like its own buttons.
    juce::String iconSvg;
    /// The status dot's colour; none shows no dot.
    std::optional<ColourRole> status;
    /// Gets the button's screen bounds, or the overflow button's when picked from its menu.
    std::function<void(juce::Rectangle<int> screenBounds)> onClick;
    /// Buttons in one slot keep the order they were added in.
    TransportSlot slot = TransportSlot::BeforeMemory;
};

/** @brief The registered transport buttons, in the order they were first added. */
class TransportExtensions : public juce::ChangeBroadcaster {
  public:
    static TransportExtensions& getInstance();

    /** @brief Adds the button at the end, or replaces the one registered as @p id in its place. */
    void addButton(const juce::String& id, TransportButton button);
    /** @brief Changes only the status dot; an unknown id is ignored. */
    void setStatus(const juce::String& id, std::optional<ColourRole> status);
    void removeButton(const juce::String& id);

    struct Source {
        juce::String id;
        TransportButton button;
    };
    const std::vector<Source>& buttons() const {
        return buttons_;
    }
    const TransportButton* find(const juce::String& id) const;

  private:
    std::vector<Source> buttons_;
};

}  // namespace magda
