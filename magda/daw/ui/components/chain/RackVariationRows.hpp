// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/ChainNodePath.hpp"
#include "core/RackInfo.hpp"
#include "core/TrackCommands.hpp"
#include "layout/VariationCells.hpp"
#include "ui/components/common/DraggableValueLabel.hpp"
#include "ui/components/common/SegmentedChoice.hpp"

namespace magda::daw::ui {

/**
 * @brief Over the VAR tab's rows: the switch for the keys, the key of variation 1, and above each
 * column of numbers the key that picks it, lit while it is the one picked (#3918).
 */
class RackVariationKeysRow : public juce::Component {
  public:
    static constexpr int kHeight = 24;

    explicit RackVariationKeysRow(const magda::ChainNodePath& rackPath);

    /** @brief Show @p rack's first key, over the columns of @p cells. */
    void update(const magda::RackInfo& rack, const VariationCells& cells);
    /// The variation the engine says the keys have picked, or 0.
    void setPicked(int variation);

    void paint(juce::Graphics& g) override;
    void resized() override;

  private:
    void commitFirstKey();

    magda::ChainNodePath rackPath_;
    magda::SegmentedChoice switch_;
    magda::DraggableValueLabel firstKey_;
    VariationCells cells_;
    int picked_ = 0;
    bool on_ = false;
    int first_ = 0;
};

/** @brief Under the VAR tab's rows: the order of the turns, and whether repeated notes are cut. */
class RackVariationRulesRow : public juce::Component {
  public:
    static constexpr int kHeight = 26;

    explicit RackVariationRulesRow(const magda::ChainNodePath& rackPath);

    void update(const magda::RackInfo& rack);

    void paint(juce::Graphics& g) override;
    void resized() override;

  private:
    magda::ChainNodePath rackPath_;
    magda::SegmentedChoice order_, cut_;
    /// The keys pick the variation, so there is no order to choose.
    bool keyed_ = false;
};

}  // namespace magda::daw::ui
