// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/SamplerZoneRow.hpp"

#include "core/VariationPicker.hpp"
#include "layout/DeviceShellPainter.hpp"
#include "layout/NodeHeaderStyles.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr double kMinGainDb = -48.0;
constexpr int kButtonWidth = 20;
constexpr float kButtonHeight = 20.0f;
constexpr int kNameWidth = 80;
}  // namespace

SamplerZoneRow::SamplerZoneRow() {
    gainLabel_.setRange(kMinGainDb, 12.0, 0.0);
    gainLabel_.onDragStart = [this]() { dragging_ = true; };
    gainLabel_.onDragEnd = [this](double) {
        dragging_ = false;
        edit(zone_);
    };
    gainLabel_.onValueChange = [this]() {
        zone_.gainDb = static_cast<float>(gainLabel_.getValue());
        if (!dragging_)
            edit(zone_);
        repaint();
    };
    gainLabel_.setTooltip("Gain: the level of the zone");
    addAndMakeVisible(gainLabel_);

    removeButton_.setTooltip("Remove zone");
    removeButton_.onClick = [this]() {
        if (onRemove)
            onRemove(index_);
    };
    addAndMakeVisible(removeButton_);

    variationLabel_.setRange(0.0, magda::VariationPicker::kMaxVariations, 0.0);
    variationLabel_.setMinimumText(juce::String::fromUTF8("\xe2\x80\x93"));
    variationLabel_.setSnapToInteger(true);
    variationLabel_.onDragStart = [this]() { dragging_ = true; };
    variationLabel_.onDragEnd = [this](double) {
        dragging_ = false;
        edit(zone_);
    };
    variationLabel_.onValueChange = [this]() {
        zone_.variation = juce::roundToInt(variationLabel_.getValue());
        styleVariation();
        if (!dragging_)
            edit(zone_);
        repaint();
    };
    variationLabel_.setTooltip("Variation: a note plays one variation, then the next note the "
                               "next. Zones with no number always play");
    addChildComponent(variationLabel_);

    zoneBar_.setShoulderFades(true);
    zoneBar_.onCommit = [this](const magda::ChainZones& zones) {
        auto zone = zone_;
        zone.zones = zones;
        edit(zone);
    };
    addChildComponent(zoneBar_);

    styleControls();
    setView(View::Mix);
    addMouseListener(this, true);
}

SamplerZoneRow::~SamplerZoneRow() {
    removeMouseListener(this);
}

void SamplerZoneRow::styleControls() {
    gainLabel_.setDrawBackground(false);
    gainLabel_.setDrawBorder(false);
    gainLabel_.setShowFillIndicator(false);
    gainLabel_.setShowText(false);
    node_header::applyDeviceIconStyle(removeButton_, node_header::DeviceIcon::Close,
                                      juce::Colour(0xFFB3B3B3), ActiveTheme::DEVICE_BLUE,
                                      kButtonHeight);
    removeButton_.setIconPadding((kButtonHeight - 10.0f) / 2.0f);
    variationLabel_.setDrawBackground(false);
    variationLabel_.setShowFillIndicator(false);
    variationLabel_.setFontSize(11.0f);
    styleVariation();
}

void SamplerZoneRow::styleVariation() {
    variationLabel_.setTextColour(ActiveTheme::getColour(
        zone_.variation > 0 ? ActiveTheme::DEVICE_BLUE : ActiveTheme::DEVICE_DIM2));
}

void SamplerZoneRow::lookAndFeelChanged() {
    styleControls();
    repaint();
}

void SamplerZoneRow::edit(const Zone& zone) {
    zone_ = zone;
    if (onEdit)
        onEdit(index_, zone);
}

void SamplerZoneRow::setView(View view) {
    view_ = view;
    const bool mix = view == View::Mix;
    gainLabel_.setVisible(mix);
    removeButton_.setVisible(mix);
    zoneBar_.setVisible(view == View::Key || view == View::Velocity);
    zoneBar_.setAxis(view == View::Key ? ZoneBar::Axis::Key : ZoneBar::Axis::Velocity);
    variationLabel_.setVisible(view == View::Variation);
    resized();
    repaint();
}

void SamplerZoneRow::setZone(const Zone& zone, int index, bool selected) {
    zone_ = zone;
    index_ = index;
    selected_ = selected;
    if (!dragging_) {
        gainLabel_.setValue(zone.gainDb, juce::dontSendNotification);
        variationLabel_.setValue(zone.variation, juce::dontSendNotification);
    }
    styleVariation();
    zoneBar_.setZones(zone.zones);
    repaint();
}

void SamplerZoneRow::paint(juce::Graphics& g) {
    const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
    const auto fill = selected_  ? ActiveTheme::DEVICE_ROW_SELECTED
                      : hovered_ ? ActiveTheme::DEVICE_ROW_HOVER
                                 : ActiveTheme::DEVICE_FIELD;
    const auto border = selected_  ? ActiveTheme::DEVICE_ROW_SELECTED_BORDER
                        : hovered_ ? ActiveTheme::DEVICE_LINE
                                   : ActiveTheme::DEVICE_FIELD_BORDER;
    g.setColour(ActiveTheme::getColour(fill));
    g.fillRoundedRectangle(bounds, 5.0f);
    g.setColour(ActiveTheme::getColour(border));
    g.drawRoundedRectangle(bounds, 5.0f, 1.0f);
    if (selected_) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE));
        g.fillRect(juce::Rectangle<float>(0.0f, 4.0f, 2.0f, bounds.getHeight() - 7.0f));
    }

    auto name = getLocalBounds().reduced(8, 0).removeFromLeft(kNameWidth);
    g.setColour(device_shell::chainColour(index_));
    g.fillEllipse(name.removeFromLeft(8).withSizeKeepingCentre(8, 8).toFloat());
    name.removeFromLeft(6);
    const auto file = juce::File::isAbsolutePath(zone_.source)
                          ? juce::File(zone_.source).getFileNameWithoutExtension()
                          : juce::String();
    const bool named = file.isNotEmpty();
    g.setColour(
        ActiveTheme::getColour(named ? ActiveTheme::DEVICE_VALUE_TEXT : ActiveTheme::DEVICE_DIM2));
    g.setFont(named ? FontManager::getInstance().getUIFontMedium(11.5f)
                    : FontManager::getInstance().getUIFont(11.5f).italicised());
    g.drawText(named ? file : "Zone " + juce::String(index_ + 1), name,
               juce::Justification::centredLeft, true);

    if (view_ == View::Mix)
        device_shell::paintGainSlider(g, gainLabel_.getBounds(), gainLabel_.getValue(), kMinGainDb);
    else if (view_ == View::Variation)
        paintColumns(g);
}

void SamplerZoneRow::setVariationColumns(int columns) {
    columns_ = columns;
    repaint();
}

juce::Rectangle<float> SamplerZoneRow::columnBounds(int variation) const {
    const auto area = columnArea_.toFloat();
    const float width = area.getWidth() / static_cast<float>(columns_);
    return {area.getX() + width * static_cast<float>(variation - 1), area.getY(), width - 2.0f,
            area.getHeight()};
}

// The variation the zone plays in is lit; one without a number plays in all of them.
void SamplerZoneRow::paintColumns(juce::Graphics& g) const {
    for (int variation = 1; variation <= columns_; ++variation) {
        const bool lit = variation == zone_.variation;
        const auto colour = ActiveTheme::getColour(
            lit || zone_.variation == 0 ? ActiveTheme::DEVICE_BLUE : ActiveTheme::DEVICE_GRAPH_BG);
        g.setColour(zone_.variation == 0 ? colour.withAlpha(0.35f) : colour);
        g.fillRoundedRectangle(columnBounds(variation), 2.0f);
    }
}

void SamplerZoneRow::resized() {
    auto area = getLocalBounds().reduced(8, 0);
    area.removeFromLeft(kNameWidth + 4);

    if (view_ == View::Mix) {
        removeButton_.setBounds(
            area.removeFromRight(kButtonWidth)
                .withSizeKeepingCentre(kButtonWidth, static_cast<int>(kButtonHeight)));
        area.removeFromRight(4);
        gainLabel_.setBounds(area.withSizeKeepingCentre(area.getWidth(), 16));
        return;
    }

    if (view_ == View::Variation) {
        variationLabel_.setBounds(area.removeFromRight(28).withSizeKeepingCentre(28, 20));
        area.removeFromRight(4);
        columnArea_ = area.withSizeKeepingCentre(area.getWidth(), 20);
        return;
    }
    zoneBar_.setBounds(area);
}

void SamplerZoneRow::mouseEnter(const juce::MouseEvent&) {
    if (!hovered_) {
        hovered_ = true;
        repaint();
    }
}

void SamplerZoneRow::mouseExit(const juce::MouseEvent&) {
    const bool over = isMouseOver(true);
    if (hovered_ != over) {
        hovered_ = over;
        repaint();
    }
}

void SamplerZoneRow::mouseUp(const juce::MouseEvent& event) {
    if (event.eventComponent != this || !contains(event.getPosition()))
        return;
    if (view_ == View::Variation)
        for (int variation = 1; variation <= columns_; ++variation)
            if (columnBounds(variation).contains(event.position)) {
                auto zone = zone_;
                zone.variation = variation == zone.variation ? 0 : variation;
                edit(zone);
                return;
            }
    if (onSelect)
        onSelect(index_);
}

}  // namespace magda::daw::ui
