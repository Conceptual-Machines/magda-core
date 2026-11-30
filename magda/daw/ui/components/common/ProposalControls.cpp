// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ProposalControls.hpp"

#include "../../../api/remote_api_host.hpp"
#include "../../../api/remote_proposals.hpp"
#include "../../../api/remote_service.hpp"
#include "../../../core/StringTable.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/DialogLookAndFeel.hpp"
#include "../../themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kRowHeight = 20;
constexpr int kButtonHeight = 24;
constexpr int kGap = 6;
constexpr int kButtonWidth = 72;
}  // namespace

ProposalControls::ProposalControls() {
    setLookAndFeel(&DialogLookAndFeel::getInstance());

    title_.setFont(FontManager::getInstance().getUIFontMedium(12.0f));
    title_.setMinimumHorizontalScale(0.8f);
    addAndMakeVisible(title_);

    detail_.setFont(FontManager::getInstance().getUIFont(11.0f));
    detail_.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
    detail_.setMinimumHorizontalScale(0.8f);
    addAndMakeVisible(detail_);

    apply_.setButtonText(tr("proposal.apply"));
    apply_.setTooltip(tr("proposal.tooltip.apply"));
    apply_.onClick = [] {
        if (auto* host = remote::activeHost())
            host->service().applyProposal();
    };
    addAndMakeVisible(apply_);

    decline_.setButtonText(tr("proposal.decline"));
    decline_.setTooltip(tr("proposal.tooltip.decline"));
    decline_.onClick = [] {
        if (auto* host = remote::activeHost())
            host->service().declineProposal();
    };
    addAndMakeVisible(decline_);

    remote::ProposalBoard::getInstance().addChangeListener(this);
    refresh();
}

ProposalControls::~ProposalControls() {
    remote::ProposalBoard::getInstance().removeChangeListener(this);
    setLookAndFeel(nullptr);
}

bool ProposalControls::hasProposal() const {
    return present_;
}

int ProposalControls::getIdealHeight() const {
    return kGap + kRowHeight * 2 + (present_ ? kGap + kButtonHeight : 0) + kGap;
}

void ProposalControls::changeListenerCallback(juce::ChangeBroadcaster*) {
    refresh();
}

void ProposalControls::refresh() {
    const auto& board = remote::ProposalBoard::getInstance();
    const auto& pending = board.pending();
    const bool present = pending.has_value();
    if (pending) {
        title_.setText(pending->name, juce::dontSendNotification);
        const auto steps = static_cast<int>(pending->steps.size());
        detail_.setText((steps == 1 ? tr("proposal.from_one")
                                    : tr("proposal.from_many").replace("{1}", juce::String(steps)))
                            .replace("{0}", remote::undoAuthor(pending->client)),
                        juce::dontSendNotification);
    } else if (const auto& last = board.lastOutcome(); last && last->status == "failed") {
        title_.setText(tr("proposal.failed").replace("{0}", last->name),
                       juce::dontSendNotification);
        detail_.setText(last->message, juce::dontSendNotification);
    } else {
        title_.setText(tr("proposal.none"), juce::dontSendNotification);
        detail_.setText({}, juce::dontSendNotification);
    }
    title_.setColour(juce::Label::textColourId,
                     present ? ActiveTheme::getTextColour()
                             : ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    apply_.setVisible(present);
    decline_.setVisible(present);
    if (present != present_) {
        present_ = present;
        resized();
        if (onPresenceChanged)
            onPresenceChanged();
    }
}

void ProposalControls::resized() {
    auto area = getLocalBounds().reduced(0, kGap);
    title_.setBounds(area.removeFromTop(kRowHeight));
    detail_.setBounds(area.removeFromTop(kRowHeight));
    if (!present_)
        return;
    area.removeFromTop(kGap);
    auto row = area.removeFromTop(kButtonHeight);
    decline_.setBounds(row.removeFromRight(kButtonWidth));
    row.removeFromRight(kGap);
    apply_.setBounds(row.removeFromRight(kButtonWidth));
}

}  // namespace magda::daw::ui
