// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "core/TrackRole.hpp"
#include "core/TypeIds.hpp"

namespace magda {

/** @brief The themed icon for a role; null for TrackRole::None (#3504). */
std::unique_ptr<juce::Drawable> createTrackRoleDrawable(TrackRole role);

/** @brief The role name in the current language. */
juce::String trackRoleDisplayName(TrackRole role);

/**
 * @brief A track's role icon; a click opens the role menu (#3504).
 *
 * With no role it paints a dashed ring, by default only while the pointer is over it.
 */
/**
 * @brief Hover entering or leaving a name field or its role icon (#3504).
 *
 * Owners re-check isMouseOver() asynchronously: on an exit, the component the mouse moved onto
 * is not under it yet.
 */
struct RoleSlotHoverListener : juce::MouseListener {
    std::function<void()> onChange;
    void mouseEnter(const juce::MouseEvent&) override {
        if (onChange)
            onChange();
    }
    void mouseExit(const juce::MouseEvent&) override {
        if (onChange)
            onChange();
    }
};

class TrackRoleIcon : public juce::Component, public juce::SettableTooltipClient {
  public:
    TrackRoleIcon();

    void setTrack(TrackId trackId, TrackRole role);
    bool hasRole() const {
        return role_ != TrackRole::None;
    }
    void setAlwaysShowsEmptySlot(bool shows) {
        if (alwaysShowsEmptySlot_ != shows) {
            alwaysShowsEmptySlot_ = shows;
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
    bool alwaysShowsEmptySlot_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackRoleIcon)
};

}  // namespace magda
