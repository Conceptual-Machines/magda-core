// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArticulationsSection.hpp"

#include <algorithm>

#include "clip/ClipInspectorStyle.hpp"
#include "core/NamedDeviceStates.hpp"
#include "core/StringTable.hpp"
#include "core/TrackManager.hpp"
#include "ui/dialogs/ArticulationSetDialog.hpp"

namespace magda::daw::ui {

namespace {

constexpr int kCaptionWidth = 66;
constexpr int kRowHeight = 20;
constexpr int kButtonHeight = 22;
constexpr int kButtonGap = 4;
constexpr int kTrackSetId = 1;
constexpr int kFirstSourceId = 2;

}  // namespace

ArticulationsSection::ArticulationsSection()
    : header_(tr("inspector.articulations"), "trackInspector.articulations",
              /*startCollapsed=*/true) {
    header_.onCollapsedChanged = [this] {
        refresh();
        if (onPreferredHeightChanged)
            onPreferredHeightChanged();
    };
    addAndMakeVisible(header_);

    source_.setTooltip(tr("inspector.articulations.source.tooltip"));
    source_.onChange = [this] { sourceChosen(); };
    addChildComponent(sourceLabel_);
    addChildComponent(source_);

    edit_.setButtonText(tr("inspector.articulations.edit"));
    edit_.setTooltip(tr("inspector.articulations.edit.tooltip"));
    edit_.onClick = [this] { magda::ArticulationSetDialog::showDialog(this, trackId_); };
    addChildComponent(edit_);

    lookAndFeelChanged();
    magda::NamedDeviceStates::getInstance().addChangeListener(this);
}

ArticulationsSection::~ArticulationsSection() {
    magda::NamedDeviceStates::getInstance().removeChangeListener(this);
    source_.setLookAndFeel(nullptr);
    edit_.setLookAndFeel(nullptr);
}

void ArticulationsSection::setTrack(magda::TrackId trackId) {
    trackId_ = trackId;
    refresh();
}

void ArticulationsSection::refresh() {
    choices_.clear();
    sources_.clear();
    source_.clear(juce::dontSendNotification);

    const auto* track = magda::TrackManager::getInstance().getTrack(trackId_);
    if (track != nullptr) {
        choices_ = magda::articulations::choicesFor(*track);
        source_.addItem(track->articulationSet.name.isNotEmpty()
                            ? track->articulationSet.name
                            : tr("inspector.articulations.track_set"),
                        kTrackSetId);
        const auto current = magda::articulations::sourceOf(*track);
        int selected = kTrackSetId;
        for (const auto& source : magda::articulations::stateSources(*track)) {
            const int id = kFirstSourceId + static_cast<int>(sources_.size());
            sources_.push_back(source);
            source_.addItem(source.name, id);
            if (current && current->sameAs(source))
                selected = id;
        }
        source_.setSelectedId(selected, juce::dontSendNotification);
    }
    const bool canEdit = track != nullptr && !track->frozen;
    source_.setEnabled(canEdit);
    edit_.setEnabled(canEdit);

    header_.setCaption(choices_.empty() ? juce::String()
                                        : juce::String(static_cast<int>(choices_.size())));
    const bool open = !header_.isCollapsed();
    for (juce::Component* child :
         std::initializer_list<juce::Component*>{&sourceLabel_, &source_, &edit_})
        child->setVisible(open);
    resized();
    repaint();
}

int ArticulationsSection::getPreferredHeight() const {
    if (header_.isCollapsed())
        return CollapsibleSectionHeader::kHeight;
    const int rows = std::max(1, static_cast<int>(choices_.size()));
    return CollapsibleSectionHeader::kHeight + clip_style::kFieldHeight + clip_style::kGap +
           rows * kRowHeight + kButtonGap + kButtonHeight;
}

void ArticulationsSection::paint(juce::Graphics& g) {
    if (header_.isCollapsed())
        return;
    auto area = rows_;
    const auto name = FontManager::getInstance().getUIFont(11.0f);
    const auto dim = ActiveTheme::getColour(ActiveTheme::TEXT_DIM);
    if (choices_.empty()) {
        g.setFont(name);
        g.setColour(dim);
        g.drawText(tr("inspector.articulations.none"), area, juce::Justification::centredLeft,
                   true);
        return;
    }
    const auto detail = FontManager::getInstance().getMonoFont(11.0f);
    for (const auto& choice : choices_) {
        auto row = area.removeFromTop(kRowHeight).reduced(7, 0);
        const int detailWidth =
            choice.detail.isEmpty()
                ? 0
                : juce::GlyphArrangement::getStringWidthInt(detail, choice.detail) + 2;
        g.setFont(detail);
        g.setColour(dim);
        g.drawText(choice.detail, row.removeFromRight(detailWidth),
                   juce::Justification::centredRight, false);
        g.setFont(name);
        g.setColour(ActiveTheme::getTextColour());
        g.drawText(choice.name, row.withTrimmedRight(6), juce::Justification::centredLeft, true);
    }
}

void ArticulationsSection::resized() {
    auto area = getLocalBounds();
    header_.setBounds(area.removeFromTop(CollapsibleSectionHeader::kHeight));
    auto row = area.removeFromTop(clip_style::kFieldHeight);
    sourceLabel_.setBounds(row.removeFromLeft(kCaptionWidth));
    source_.setBounds(row);
    area.removeFromTop(clip_style::kGap);
    edit_.setBounds(area.removeFromBottom(kButtonHeight));
    rows_ = area.withTrimmedBottom(kButtonGap);
}

void ArticulationsSection::lookAndFeelChanged() {
    clip_style::caption(sourceLabel_, tr("inspector.articulations.source"));
    clip_style::combo(source_);
    clip_style::action(edit_);
    repaint();
}

void ArticulationsSection::changeListenerCallback(juce::ChangeBroadcaster*) {
    refresh();
    if (onPreferredHeightChanged)
        onPreferredHeightChanged();
}

void ArticulationsSection::sourceChosen() {
    const int index = source_.getSelectedId() - kFirstSourceId;
    if (index >= static_cast<int>(sources_.size()))
        return;
    magda::articulations::setTrackSource(trackId_, index < 0
                                                       ? magda::articulations::StateSource{}
                                                       : sources_[static_cast<size_t>(index)]);
}

}  // namespace magda::daw::ui
