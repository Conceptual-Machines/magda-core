// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <BinaryData.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "ZoneBar.hpp"
#include "plugins/sampler/SamplerZones.hpp"
#include "ui/components/common/DraggableValueLabel.hpp"
#include "ui/components/common/SvgButton.hpp"

namespace magda::daw::ui {

/**
 * @brief A sampler zone in the faceplate's zone list (#3098), as a rack lists its chains.
 *
 * Mix shows the zone's gain and remove; Key and Velocity its range as a bar dragged at either
 * end, its fades at the shoulders; Variation its number and the column it plays in (#3916).
 */
class SamplerZoneRow : public juce::Component, public juce::TooltipClient {
  public:
    enum class View { Mix, Key, Velocity, Variation };
    using Zone = daw::audio::SamplerZoneSettings;

    SamplerZoneRow();
    ~SamplerZoneRow() override;

    void setZone(const Zone& zone, int index, bool selected);
    void setView(View view);
    /// How many columns the Variation view has, the same for every row of the list.
    void setVariationColumns(int columns);

    std::function<void(int index)> onSelect;
    /// Once per gesture, when it ends.
    std::function<void(int index, const Zone& zone)> onEdit;
    std::function<void(int index)> onRemove;

    static constexpr int kHeight = 28;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void lookAndFeelChanged() override;
    juce::String getTooltip() override {
        if (view_ == View::Variation && columnArea_.contains(getMouseXYRelative()))
            return "Variation: click a column to play the zone in that turn. Click it again to "
                   "play the zone on every note";
        return "Zone: click to select it. Drop a sample on it to replace its sample";
    }

  private:
    void styleControls();
    /// The variation number lit when the zone has one.
    void styleVariation();
    void edit(const Zone& zone);
    juce::Rectangle<float> columnBounds(int variation) const;
    void paintColumns(juce::Graphics& g) const;

    Zone zone_;
    View view_ = View::Mix;
    int index_ = 0;
    bool selected_ = false;
    bool hovered_ = false;
    bool dragging_ = false;
    int columns_ = 0;
    juce::Rectangle<int> columnArea_;

    magda::DraggableValueLabel gainLabel_{magda::DraggableValueLabel::Format::Decibels};
    magda::SvgButton removeButton_{"Close", BinaryData::close_svg, BinaryData::close_svgSize};
    magda::DraggableValueLabel variationLabel_{magda::DraggableValueLabel::Format::Integer};
    ZoneBar zoneBar_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SamplerZoneRow)
};

}  // namespace magda::daw::ui
