// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/SamplerZoneList.hpp"

#include <algorithm>

#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

SamplerZoneList::SamplerZoneList() {
    addButton_.setTooltip("Add an empty zone; drop a sample on it to fill it");
    addButton_.onClick = [this] {
        if (onAdd)
            onAdd();
    };
    content_.addAndMakeVisible(addButton_);
    viewport_.setViewedComponent(&content_, false);
    viewport_.setScrollBarsShown(true, false);
    viewport_.setScrollBarThickness(6);
    addAndMakeVisible(viewport_);
    cellBar_.onScroll = [this](int first) {
        for (auto& row : rows_) {
            row->variationCells().setFirst(first);
            row->repaint();
        }
        repaint(keyRow_);
    };
    addChildComponent(cellBar_);

    keysChoice_.setToggle("Keys");
    keysChoice_.setHelp("Keys: play a key to choose the variation, until you play another. Those "
                        "keys make no sound, and notes stop taking turns");
    addChildComponent(keysChoice_);
    keySlider_.setRange(0.0, 127.0, 1.0);
    keySlider_.setValue(0.0, juce::dontSendNotification);
    keySlider_.setValueFormatter([](double value) {
        return juce::MidiMessage::getMidiNoteName(juce::roundToInt(value), true, true, 3);
    });
    keySlider_.setValueParser([](const juce::String& text) {
        return static_cast<double>(daw::audio::noteFromFileName(text.trim()).value_or(0));
    });
    keySlider_.setTooltip("First key: the key that picks variation 1. The keys above it pick the "
                          "next ones");
    setKeysOn(false);
    addChildComponent(keySlider_);
}

void SamplerZoneList::setZones(const std::vector<Zone>& zones, int selected) {
    // Rows are kept while the count holds, so a drag on one survives a refresh.
    if (rows_.size() != zones.size()) {
        rows_.clear();
        for (size_t i = 0; i < zones.size(); ++i) {
            auto row = std::make_unique<SamplerZoneRow>();
            row->onSelect = [this](int index) {
                if (onSelect)
                    onSelect(index);
            };
            row->onEdit = [this](int index, const Zone& zone) {
                if (onEdit)
                    onEdit(index, zone);
            };
            row->onRemove = [this](int index) {
                if (onRemove)
                    onRemove(index);
            };
            row->onScrollCells = [this](const auto& event, const auto& wheel) {
                return cellBar_.isVisible() && cellBar_.scrollBy(event, wheel);
            };
            content_.addAndMakeVisible(*row);
            rows_.push_back(std::move(row));
        }
    }
    for (size_t i = 0; i < zones.size(); ++i)
        rows_[i]->setZone(zones[i], static_cast<int>(i), static_cast<int>(i) == selected);

    const int before = variations_;
    int highest = 0;
    for (const auto& zone : zones)
        highest = std::max(highest, zone.variation);
    variations_ = VariationCells::countFor(highest);
    resized();

    const bool added = before > 0 && variations_ == before + 1;
    if (selected != selected_ && juce::isPositiveAndBelow(selected, static_cast<int>(zones.size())))
        cellBar_.reveal(zones[static_cast<size_t>(selected)].variation);
    else if (added)
        cellBar_.reveal(variations_ + 1);
    selected_ = selected;
}

int SamplerZoneList::rowAt(juce::Point<int> position) const {
    for (size_t i = 0; i < rows_.size(); ++i)
        if (rows_[i]->getScreenBounds().contains(localPointToGlobal(position)))
            return static_cast<int>(i);
    return -1;
}

juce::Rectangle<int> SamplerZoneList::tabBounds(SamplerZoneRow::View view) const {
    const int width = getWidth() / 4;
    return juce::Rectangle<int>(width * static_cast<int>(view), 0, width, kTabsHeight);
}

void SamplerZoneList::resized() {
    auto area = getLocalBounds().withTrimmedTop(kTabsHeight + 4);
    if (area.isEmpty())
        return;
    constexpr int kGap = 4;
    constexpr int kAddHeight = 22;
    const int content =
        static_cast<int>(rows_.size()) * (SamplerZoneRow::kHeight + kGap) + kAddHeight;
    for (auto& row : rows_)
        row->variationCells().setCount(variations_);
    constexpr int kToggleWidth = 40, kKeyWidth = 40;
    const bool keys = view_ == SamplerZoneRow::View::Variation;
    keyRow_ = keys ? area.removeFromTop(18) : juce::Rectangle<int>();
    keySlider_.setVisible(keys);
    keysChoice_.setVisible(keys);
    if (keys) {
        keysChoice_.setBounds(keyRow_.withWidth(kToggleWidth));
        keySlider_.setBounds(keyRow_.withTrimmedLeft(kToggleWidth + 4).withWidth(kKeyWidth));
        area.removeFromTop(4);
    }
    const auto full = area;
    const auto needsBar = [&] {
        if (view_ != SamplerZoneRow::View::Variation || rows_.empty())
            return false;
        auto& row = *rows_.front();
        row.setSize(full.getWidth() - 8, SamplerZoneRow::kHeight);
        return row.variationCells().visible() < row.variationCells().total();
    }();
    if (needsBar)
        area.removeFromBottom(VariationCellBar::kHeight + 2);
    viewport_.setBounds(area);
    const int width = area.getWidth() - (content > area.getHeight() ? 8 : 0);
    content_.setSize(width, content);
    auto list = content_.getLocalBounds();
    for (auto& row : rows_) {
        row->setView(view_);
        row->setBounds(list.removeFromTop(SamplerZoneRow::kHeight));
        list.removeFromTop(kGap);
    }
    addButton_.setBounds(list.removeFromTop(kAddHeight));

    cellBar_.setVisible(needsBar);
    if (!rows_.empty()) {
        cellBar_.fit(rows_.front()->variationCells());
        const auto cells = rows_.front()->variationCells().numbersArea();
        cellBar_.setBounds(full.withTop(full.getBottom() - VariationCellBar::kHeight)
                               .withX(cells.getX())
                               .withWidth(cells.getWidth()));
    }
}

void SamplerZoneList::mouseDown(const juce::MouseEvent& e) {
    for (const auto view : {SamplerZoneRow::View::Mix, SamplerZoneRow::View::Key,
                            SamplerZoneRow::View::Velocity, SamplerZoneRow::View::Variation})
        if (tabBounds(view).contains(e.getPosition())) {
            view_ = view;
            resized();
            repaint();
            return;
        }
}

juce::String SamplerZoneList::getTooltip() {
    const auto mouse = getMouseXYRelative();
    if (tabBounds(SamplerZoneRow::View::Mix).contains(mouse))
        return "Mix: show the level of each zone";
    if (tabBounds(SamplerZoneRow::View::Key).contains(mouse))
        return "Key: show the range of notes that plays each zone";
    if (tabBounds(SamplerZoneRow::View::Velocity).contains(mouse))
        return "Velocity: show the range of velocities that plays each zone";
    if (tabBounds(SamplerZoneRow::View::Variation).contains(mouse))
        return "Variation: show the variation each zone plays in. Click a number to choose it";
    return "Zones: drop samples here to add them";
}

void SamplerZoneList::paint(juce::Graphics& g) {
    // The views, tabbed as a rack's chain list is.
    g.setFont(FontManager::getInstance().getMonoFont(10.0f).withExtraKerningFactor(0.08f));
    for (const auto& [view, name] :
         {std::pair{SamplerZoneRow::View::Mix, "MIX"}, std::pair{SamplerZoneRow::View::Key, "KEY"},
          std::pair{SamplerZoneRow::View::Velocity, "VEL"},
          std::pair{SamplerZoneRow::View::Variation, "VAR"}}) {
        const auto tab = tabBounds(view);
        const bool active = view == view_;
        g.setColour(ActiveTheme::getColour(active ? ActiveTheme::DEVICE_VALUE_TEXT
                                                  : ActiveTheme::DEVICE_DIM2));
        g.drawText(name, tab, juce::Justification::centred, false);
        if (active) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE));
            g.fillRect(tab.withTop(tab.getBottom() - 2));
        }
    }
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
    g.fillRect(getLocalBounds().withHeight(kTabsHeight).withTop(kTabsHeight - 1));

    if (keyRow_.isEmpty())
        return;
    if (keysOn_ && !rows_.empty())
        rows_.front()->variationCells().paintKeys(
            g, keyRow_, juce::roundToInt(keySlider_.getValue()), keyedVariation_);
}

void SamplerZoneList::setKeysOn(bool on) {
    keysOn_ = on;
    keysChoice_.setSelectedIndex(on ? 1 : 0);
    keySlider_.setEnabled(on);
    keySlider_.setAlpha(on ? 1.0f : 0.4f);
    repaint(keyRow_);
}

void SamplerZoneList::setKeyedVariation(int variation) {
    if (variation == keyedVariation_)
        return;
    keyedVariation_ = variation;
    repaint(keyRow_);
}

}  // namespace magda::daw::ui
