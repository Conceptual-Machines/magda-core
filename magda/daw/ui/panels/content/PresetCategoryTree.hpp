// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../../../media_db/PresetCategory.hpp"

namespace magda::daw::ui {

/** @brief The Presets view's category tree, each node with its count and role icon (#3598). */
class PresetCategoryTree : public juce::Component {
  public:
    PresetCategoryTree();
    ~PresetCategoryTree() override;

    /** @brief Shows @p nodes between "All presets" and "Uncategorized", keeping what is open and
     * selected. */
    void setCategories(const std::vector<magda::media::CategoryNode>& nodes, int total,
                       int uncategorized);

    /// nullopt for all presets, empty for uncategorized ones, else a category path.
    const std::optional<std::string>& getSelectedCategory() const {
        return selected_;
    }

    std::function<void()> onSelectionChanged;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;

  private:
    class Item;
    struct Row;
    static std::vector<Row> rowsFor(const std::vector<magda::media::CategoryNode>& nodes);
    void select(const std::optional<std::string>& category);
    void syncItems(juce::TreeViewItem& parent, const std::vector<Row>& rows);
    void applyThemeColours();

    juce::TreeView tree_;
    std::unique_ptr<Item> root_;
    std::vector<std::unique_ptr<juce::TreeViewItem>> retired_;
    std::optional<std::string> selected_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PresetCategoryTree)
};

}  // namespace magda::daw::ui
