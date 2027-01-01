// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <memory>

namespace magda::remote {
struct ChangePreview;
struct ProposalOutcome;
}  // namespace magda::remote

namespace magda::daw::ui {

/**
 * @brief The card for a waiting proposal: each change it makes, Apply and Discard (#3488, #3927).
 *
 * Shown in the AI console and in the footer's Remote API popover. Follows ProposalBoard, and
 * reads the project again while it shows, so its old values stay true.
 */
class ProposalControls : public juce::Component, private juce::ChangeListener, private juce::Timer {
  public:
    ProposalControls();
    ~ProposalControls() override;

    bool hasProposal() const;
    /** @brief The height the card needs at @p width; a long list scrolls instead of growing. */
    int getIdealHeight(int width) const;

    /// Called when a proposal appears or goes, or the card's height changes.
    std::function<void()> onLayoutChanged;
    /// Called once for each proposal that ends.
    std::function<void(const remote::ProposalOutcome&)> onSettled;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;

  private:
    class Rows;

    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void timerCallback() override;
    void refresh();
    bool updatePreview();
    void applyColours();
    int titleHeight(int width) const;
    int headerHeight(int width) const;
    int problemHeight(int width) const;

    std::unique_ptr<Rows> rows_;
    juce::Viewport viewport_;
    juce::TextButton apply_, discard_;
    juce::String title_, detail_, problem_;
    bool present_ = false;
    std::uint64_t settledId_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProposalControls)
};

}  // namespace magda::daw::ui
