// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <BinaryData.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "ZoneBar.hpp"
#include "layout/VariationCells.hpp"
#include "plugins/sampler/SamplerZones.hpp"
#include "ui/components/common/DraggableValueLabel.hpp"
#include "ui/components/common/SvgButton.hpp"

namespace magda::daw::ui {

/**
 * @brief A sampler zone in the faceplate's zone list (#3098), as a rack lists its chains.
 *
 * Mix shows the zone's gain and remove; Key and Velocity its range as a bar dragged at either
 * end, its fades at the shoulders; Variation a cell per variation, lit at the zone's (#3916).
 */
class SamplerZoneRow : public juce::Component, public juce::TooltipClient {
  public:
    enum class View { Mix, Key, Velocity, Variation };
    using Zone = daw::audio::SamplerZoneSettings;

    SamplerZoneRow();
    ~SamplerZoneRow() override;

    void setZone(const Zone& zone, int index, bool selected);
    void setView(View view);
    /// The Variation view's cells, which the list keeps alike in every row.
    VariationCells& variationCells() {
        return cells_;
    }

    std::function<void(int index)> onSelect;
    /// Once per gesture, when it ends.
    std::function<void(int index, const Zone& zone)> onEdit;
    std::function<void(int index)> onRemove;
    /// The wheel moved in the Variation view; true when that scrolled the cells.
    std::function<bool(const juce::MouseEvent&, const juce::MouseWheelDetails&)> onScrollCells;

    static constexpr int kHeight = 28;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;
    void lookAndFeelChanged() override;
    juce::String getTooltip() override;

  private:
    void styleControls();
    void edit(const Zone& zone);
    /// The zone's file, or its number in the list.
    juce::String fileName() const;

    Zone zone_;
    View view_ = View::Mix;
    int index_ = 0;
    bool selected_ = false;
    bool hovered_ = false;
    bool dragging_ = false;
    VariationCells cells_;

    magda::DraggableValueLabel gainLabel_{magda::DraggableValueLabel::Format::Decibels};
    magda::SvgButton removeButton_{"Close", BinaryData::close_svg, BinaryData::close_svgSize};
    ZoneBar zoneBar_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SamplerZoneRow)
};

}  // namespace magda::daw::ui
