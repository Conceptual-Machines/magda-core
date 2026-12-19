// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

namespace magda::daw::ui {

/**
 * @brief The proposal an agent is waiting on (#3488): what it is, Apply and Decline.
 *
 * Shown in the footer's Remote API popover and in the AI console. Follows ProposalBoard.
 */
class ProposalControls : public juce::Component, private juce::ChangeListener {
  public:
    ProposalControls();
    ~ProposalControls() override;

    bool hasProposal() const;
    int getIdealHeight() const;

    /// Called when a proposal appears or goes, so a host can lay itself out again.
    std::function<void()> onPresenceChanged;

    void resized() override;

  private:
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void refresh();

    juce::Label title_, detail_;
    juce::TextButton apply_, decline_;
    bool present_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProposalControls)
};

}  // namespace magda::daw::ui
