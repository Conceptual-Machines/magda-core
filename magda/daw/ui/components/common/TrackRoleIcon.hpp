// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>

#include "core/TrackRole.hpp"
#include "core/TypeIds.hpp"

namespace magda {

/** @brief The themed icon for a role; null for TrackRole::None (#3504). */
std::unique_ptr<juce::Drawable> createTrackRoleDrawable(TrackRole role);

/** @brief The role name in the current language. */
juce::String trackRoleDisplayName(TrackRole role);

/**
 * @brief Follows the pointer over name fields and their role icons (#3504).
 *
 * It checks on a timer while the pointer is over one, since JUCE sends no mouseExit to a component
 * blocked by an open menu.
 */
class RoleSlotHoverListener : public juce::MouseListener, private juce::Timer {
  public:
    static constexpr int kCheckMs = 50;

    /// Shows or hides the empty slots. Returns whether the pointer is over any name or icon.
    std::function<bool()> onCheck;

    void mouseEnter(const juce::MouseEvent&) override {
        startTimer(kCheckMs);
    }

  private:
    void timerCallback() override {
        if (!onCheck || !onCheck())
            stopTimer();
    }
};

/**
 * @brief A track's role icon; a click opens the role menu (#3504).
 *
 * With no role it paints a dashed ring while the pointer is over it, or when its owner says.
 */
class TrackRoleIcon : public juce::Component, public juce::SettableTooltipClient {
  public:
    TrackRoleIcon();

    void setTrack(TrackId trackId, TrackRole role);
    /**
     * @brief Whether the pointer has rested at the icon's end of the name field.
     *
     * That end is as wide as an icon of @p iconWidth plus a small margin. Call it on every hover
     * check: the rest counts from the first one that finds the pointer there.
     */
    bool pointerRestsAtSlot(bool overName, int iconWidth) {
        constexpr int kMargin = 4;
        constexpr juce::uint32 kRestMs = 250;
        if (!overName || getMouseXYRelative().x >= iconWidth + kMargin) {
            atSlotSinceMs_.reset();
            return false;
        }
        const auto now = juce::Time::getMillisecondCounter();
        if (!atSlotSinceMs_)
            atSlotSinceMs_ = now;
        return now - *atSlotSinceMs_ >= kRestMs;
    }
    bool hasRole() const {
        return role_ != TrackRole::None;
    }
    void setShowsEmptySlot(bool shows) {
        if (showsEmptySlot_ != shows) {
            showsEmptySlot_ = shows;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override;
    void mouseEnter(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void lookAndFeelChanged() override;

  private:
    void showMenu();

    TrackId trackId_ = INVALID_TRACK_ID;
    TrackRole role_ = TrackRole::None;
    std::unique_ptr<juce::Drawable> drawable_;
    std::optional<juce::uint32> atSlotSinceMs_;
    std::optional<bool> showsEmptySlot_;  ///< Unset, the pointer over the icon decides.

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackRoleIcon)
};

}  // namespace magda
