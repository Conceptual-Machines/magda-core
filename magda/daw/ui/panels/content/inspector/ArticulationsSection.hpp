// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <vector>

#include "core/ClipArticulations.hpp"
#include "core/TypeIds.hpp"
#include "ui/components/common/CollapsibleSectionHeader.hpp"

namespace magda::daw::ui {

/**
 * @brief A track's articulations in the inspector: where they come from and what selects each.
 *
 * The host calls refresh() when the track changes and gives the section getPreferredHeight().
 */
class ArticulationsSection : public juce::Component, private juce::ChangeListener {
  public:
    ArticulationsSection();
    ~ArticulationsSection() override;

    void setTrack(magda::TrackId trackId);
    void refresh();
    int getPreferredHeight() const;

    /// Fires when folding or a device's states change getPreferredHeight().
    std::function<void()> onPreferredHeightChanged;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;

  private:
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void sourceChosen();

    magda::TrackId trackId_ = magda::INVALID_TRACK_ID;
    std::vector<magda::articulations::Choice> choices_;
    /// The devices in the source menu, from its second item on.
    std::vector<magda::articulations::StateSource> sources_;

    CollapsibleSectionHeader header_;
    juce::Label sourceLabel_;
    juce::ComboBox source_;
    juce::TextButton edit_;
    juce::Rectangle<int> rows_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ArticulationsSection)
};

}  // namespace magda::daw::ui
