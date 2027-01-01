// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RackVariationRows.hpp"

#include <memory>
#include <optional>

#include "core/UndoManager.hpp"
#include "ui/themes/ActiveTheme.hpp"

namespace magda::daw::ui {

namespace {

constexpr int kInset = 8, kSwitchWidth = 34, kKeyBoxWidth = 40;

/// Deferred: the edit rebuilds the rack that holds the control being used.
template <typename T>
void commit(const magda::ChainNodePath& rackPath, std::optional<T> magda::RackPropertyPatch::*field,
            T value) {
    magda::RackPropertyPatch patch;
    patch.*field = value;
    juce::MessageManager::callAsync([rackPath, patch]() {
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetRackPropertiesByPathCommand>(rackPath, patch));
    });
}

}  // namespace

RackVariationKeysRow::RackVariationKeysRow(const magda::ChainNodePath& rackPath)
    : rackPath_(rackPath), firstKey_(magda::DraggableValueLabel::Format::MidiNote) {
    switch_.setToggle("Keys");
    switch_.setHelp("Keys: notes that pick the variation to play, and do not sound");
    switch_.onChange = [this](int index) {
        commit(rackPath_, &magda::RackPropertyPatch::variationKeys, index != 0);
    };
    addAndMakeVisible(switch_);

    firstKey_.setRange(0.0, 127.0, 0.0);
    firstKey_.setSnapToInteger(true);
    firstKey_.setTooltip("First key: picks variation 1. "
                         "The keys above it pick the next ones");
    firstKey_.onValueChange = [this]() {
        if (!firstKey_.isDragging())
            commitFirstKey();
    };
    firstKey_.onDragEnd = [this](double) { commitFirstKey(); };
    addAndMakeVisible(firstKey_);
}

void RackVariationKeysRow::commitFirstKey() {
    if (const int key = juce::roundToInt(firstKey_.getValue()); key != first_)
        commit(rackPath_, &magda::RackPropertyPatch::variationKey, key);
}

void RackVariationKeysRow::update(const magda::RackInfo& rack, const VariationCells& cells) {
    cells_ = cells;
    on_ = rack.variationKeys;
    first_ = rack.variationKey;
    switch_.setSelectedIndex(on_ ? 1 : 0);
    firstKey_.setEnabled(on_);
    firstKey_.setAlpha(on_ ? 1.0f : 0.4f);
    if (!firstKey_.isDragging())
        firstKey_.setValue(first_, juce::dontSendNotification);
    repaint();
}

void RackVariationKeysRow::setPicked(int variation) {
    if (picked_ == variation)
        return;
    picked_ = variation;
    repaint();
}

void RackVariationKeysRow::paint(juce::Graphics& g) {
    cells_.paintKeys(g, getLocalBounds().withSizeKeepingCentre(getWidth(), 18), on_ ? first_ : -1,
                     picked_);
}

void RackVariationKeysRow::resized() {
    auto area = getLocalBounds().withSizeKeepingCentre(getWidth(), 18);
    area.removeFromLeft(kInset);
    switch_.setBounds(area.removeFromLeft(kSwitchWidth));
    area.removeFromLeft(4);
    firstKey_.setBounds(area.removeFromLeft(kKeyBoxWidth));
}

RackVariationRulesRow::RackVariationRulesRow(const magda::ChainNodePath& rackPath)
    : rackPath_(rackPath) {
    order_.onChange = [this](int index) {
        if (!keyed_)
            commit(rackPath_, &magda::RackPropertyPatch::variationOrder,
                   static_cast<magda::VariationOrder>(index));
    };
    cut_.setToggle("Cut Repeats");
    cut_.setHelp("Cut repeats: a repeated note fades out the chains it played before, in 3 ms");
    cut_.onChange = [this](int index) {
        commit(rackPath_, &magda::RackPropertyPatch::cutRepeats, index != 0);
    };
    addAndMakeVisible(order_);
    addAndMakeVisible(cut_);
}

void RackVariationRulesRow::update(const magda::RackInfo& rack) {
    keyed_ = rack.variationKeys;
    if (keyed_) {
        order_.setOptions({"As Played"});
        order_.setHelp("Variation order: the keys pick the variation. "
                       "The last one played stays until the next");
    } else {
        // magda::VariationOrder's values.
        order_.setOptions({"Forward", "Backward", "Random"});
        order_.setHelp("Variation order: which variation the next note plays",
                       {"Forward: plays the variations from the lowest number up",
                        "Backward: plays the variations from the highest number down",
                        "Random: plays any variation but the last one"});
    }
    order_.setSelectedIndex(keyed_ ? 0 : static_cast<int>(rack.variationOrder));
    resized();
    cut_.setSelectedIndex(rack.cutRepeats ? 1 : 0);
}

void RackVariationRulesRow::paint(juce::Graphics& g) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
    g.fillRect(getLocalBounds().withHeight(1));
}

void RackVariationRulesRow::resized() {
    auto area = getLocalBounds().withTrimmedTop(5);
    cut_.setBounds(area.removeFromRight(juce::jmin(cut_.getPreferredWidth(), 80)));
    area.removeFromRight(6);
    order_.setBounds(area.withWidth(juce::jmin(order_.getPreferredWidth(), area.getWidth())));
}

}  // namespace magda::daw::ui
