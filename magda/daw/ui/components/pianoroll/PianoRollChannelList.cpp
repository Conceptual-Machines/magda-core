// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PianoRollChannelList.hpp"

#include <BinaryData.h>

#include <optional>
#include <vector>

#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "../../utils/SelectionPolicy.hpp"
#include "../common/EditorRail.hpp"
#include "../common/SvgButton.hpp"
#include "PianoRollChannels.hpp"

namespace magda {

namespace {
constexpr int kHeaderHeight = 26;
constexpr int kRowHeight = 22;
constexpr int kScrollBar = 6;
}  // namespace

/** @brief One row per channel, then the one of the notes without a channel. */
class PianoRollChannelList::Rows : public juce::Component, public juce::SettableTooltipClient {
  public:
    explicit Rows(PianoRollChannels& channels) : channels_(channels) {}

    void read(bool hasOrphans) {
        rows_ = channels_.channels();
        if (hasOrphans)
            rows_.push_back({PianoRollChannels::kNoChannel, "No channel",
                             ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withSaturation(0.0f)});
        setSize(getWidth(), static_cast<int>(rows_.size()) * kRowHeight);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        for (std::size_t i = 0; i < rows_.size(); ++i)
            paintRow(g, rows_[i], {0, static_cast<int>(i) * kRowHeight, getWidth(), kRowHeight});
    }

    void mouseDown(const juce::MouseEvent& e) override {
        const auto row = rowAt(e.y);
        if (!row)
            return;
        if (isToggleSelectClick(e.mods))
            channels_.toggle(row->number);
        else if (isRangeSelectClick(e.mods))
            channels_.selectTo(row->number);
        else
            channels_.select(row->number);
    }

    void mouseMove(const juce::MouseEvent& e) override {
        const auto row = rowAt(e.y);
        if (!row)
            setTooltip({});
        else if (row->number == PianoRollChannels::kNoChannel)
            setTooltip("Notes whose channel was deleted. They play on the first channel.");
        else
            setTooltip(
                row->name + " (channel " + juce::String(row->number) + "). Click to edit it, " +
                juce::String(juce::ModifierKeys::commandModifier == juce::ModifierKeys::ctrlModifier
                                 ? "Ctrl"
                                 : "Cmd") +
                "-click to edit it with others.");
    }

  private:
    /// By value: a click can replace the rows.
    std::optional<PianoRollChannels::Channel> rowAt(int y) const {
        const auto index = static_cast<std::size_t>(juce::jmax(0, y) / kRowHeight);
        if (index >= rows_.size())
            return std::nullopt;
        return rows_[index];
    }

    void paintRow(juce::Graphics& g, const PianoRollChannels::Channel& row,
                  juce::Rectangle<int> area) const {
        const bool active = row.number == channels_.active();
        const bool selected = channels_.isSelected(row.number);
        const auto ink =
            row.number == PianoRollChannels::kNoChannel ? row.colour : deriveClipInk(row.colour);
        if (selected) {
            g.setColour(ink.withAlpha(active ? 0.30f : 0.15f));
            g.fillRect(area);
        }
        g.setColour(ink.withAlpha(selected ? 1.0f : 0.45f));
        g.fillRect(area.removeFromLeft(active ? 5 : 3));

        area.removeFromLeft(active ? 6 : 8);
        g.setColour(ActiveTheme::getColour(selected ? ActiveTheme::TEXT_PRIMARY
                                                    : ActiveTheme::TEXT_SECONDARY));
        g.setFont(active ? FontManager::getInstance().getUIFontBold(11.0f)
                         : FontManager::getInstance().getUIFont(11.0f));
        g.drawText(row.name, area.withTrimmedRight(4), juce::Justification::centredLeft, true);
    }

    PianoRollChannels& channels_;
    std::vector<PianoRollChannels::Channel> rows_;
};

PianoRollChannelList::PianoRollChannelList(PianoRollChannels& channels) : channels_(channels) {
    othersToggle_ = std::make_unique<SvgButton>("OtherChannels", BinaryData::stacks_svg,
                                                BinaryData::stacks_svgSize);
    EditorRail::styleButton(*othersToggle_);
    othersToggle_->setIconPadding(3.0f);
    othersToggle_->setCornerRadius(4.0f);
    othersToggle_->setTooltip("Show the notes of the other channels faded");
    othersToggle_->onClick = [this] {
        channels_.setHidesOthers(!PianoRollChannels::hidesOthers());
    };
    addAndMakeVisible(*othersToggle_);

    rows_ = std::make_unique<Rows>(channels);
    viewport_.setViewedComponent(rows_.get(), false);
    viewport_.setScrollBarsShown(true, false);
    viewport_.setScrollBarThickness(kScrollBar);
    addAndMakeVisible(viewport_);
}

PianoRollChannelList::~PianoRollChannelList() = default;

void PianoRollChannelList::refresh(bool hasOrphans) {
    othersToggle_->setActive(!PianoRollChannels::hidesOthers());
    rows_->read(hasOrphans);
    repaint();
}

void PianoRollChannelList::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::MIDI_LANE));
    auto header = getLocalBounds().removeFromTop(kHeaderHeight);
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    g.setFont(FontManager::getInstance().getUIFontBold(9.0f).withExtraKerningFactor(0.15f));
    g.drawText("CHANNELS", header.withTrimmedLeft(10), juce::Justification::centredLeft);
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.fillRect(0, kHeaderHeight - 1, getWidth(), 1);
    g.fillRect(getWidth() - 1, 0, 1, getHeight());
}

void PianoRollChannelList::resized() {
    auto area = getLocalBounds().withTrimmedRight(1);
    auto header = area.removeFromTop(kHeaderHeight);
    othersToggle_->setBounds(header.removeFromRight(24).withSizeKeepingCentre(18, 18));
    viewport_.setBounds(area);
    rows_->setSize(area.getWidth(), rows_->getHeight());
}

}  // namespace magda
