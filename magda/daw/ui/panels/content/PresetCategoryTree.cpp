// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PresetCategoryTree.hpp"

#include "../../components/common/TrackRoleIcon.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "core/TrackRole.hpp"

namespace magda::daw::ui {

namespace {
juce::String uniqueNameFor(const std::optional<std::string>& category);
}  // namespace

class PresetCategoryTree::Item : public juce::TreeViewItem {
  public:
    Item(PresetCategoryTree& owner, std::optional<std::string> category)
        : owner_(owner), category_(std::move(category)) {}

    void update(const juce::String& name, int count) {
        if (name != name_) {
            name_ = name;
            role_ = category_ && !category_->empty()
                        ? magda::trackRoleForCategory(name_.toStdString())
                        : std::nullopt;
            refreshIcon();
        }
        count_ = count;
    }

    void refreshIcon() {
        icon_ = role_ ? magda::createTrackRoleDrawable(*role_) : nullptr;
        for (int i = 0; i < getNumSubItems(); ++i)
            static_cast<Item*>(getSubItem(i))->refreshIcon();
    }

    const std::optional<std::string>& category() const {
        return category_;
    }

    bool mightContainSubItems() override {
        return getNumSubItems() > 0;
    }

    juce::String getUniqueName() const override {
        return uniqueNameFor(category_);
    }

    int getItemHeight() const override {
        return 22;
    }

    void paintItem(juce::Graphics& g, int width, int height) override {
        auto bounds = juce::Rectangle<int>(0, 0, width, height);
        if (isSelected()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE_HOVER));
            g.fillRect(bounds);
            g.setColour(ActiveTheme::getAccentColour());
            g.fillRect(bounds.withWidth(2));
        }
        bounds.removeFromLeft(4);
        if (icon_ != nullptr) {
            auto box = bounds.removeFromLeft(14).withSizeKeepingCentre(14, 14).toFloat();
            icon_->drawWithin(g, box, juce::RectanglePlacement::centred, 1.0F);
            bounds.removeFromLeft(6);
        }
        const auto countText = juce::String(count_);
        g.setFont(FontManager::getInstance().getUIFont(11.0F));
        g.setColour(ActiveTheme::getSecondaryTextColour());
        g.drawText(countText, bounds.removeFromRight(40).withTrimmedRight(6),
                   juce::Justification::centredRight);
        g.setFont(FontManager::getInstance().getUIFont(12.0F));
        g.setColour(ActiveTheme::getTextColour());
        g.drawText(name_, bounds, juce::Justification::centredLeft, true);
    }

    void itemSelectionChanged(bool isNowSelected) override {
        if (isNowSelected)
            owner_.select(category_);
    }

  private:
    PresetCategoryTree& owner_;
    juce::String name_;
    std::optional<std::string> category_;
    int count_ = 0;
    std::optional<magda::TrackRole> role_;
    std::unique_ptr<juce::Drawable> icon_;
};

namespace {

juce::String uniqueNameFor(const std::optional<std::string>& category) {
    return category ? "c:" + juce::String::fromUTF8(category->c_str()) : "all";
}

juce::TreeViewItem* findCategory(juce::TreeViewItem& parent, const juce::String& uniqueName) {
    for (int i = 0; i < parent.getNumSubItems(); ++i) {
        auto* item = parent.getSubItem(i);
        if (item->getUniqueName() == uniqueName)
            return item;
        if (auto* found = findCategory(*item, uniqueName))
            return found;
    }
    return nullptr;
}

}  // namespace

struct PresetCategoryTree::Row {
    juce::String name;
    std::optional<std::string> category;
    int count = 0;
    std::vector<Row> children;
};

std::vector<PresetCategoryTree::Row> PresetCategoryTree::rowsFor(
    const std::vector<magda::media::CategoryNode>& nodes) {
    std::vector<Row> rows;
    for (const auto& node : nodes)
        rows.push_back({juce::String::fromUTF8(node.name.c_str()), node.path, node.count,
                        rowsFor(node.children)});
    return rows;
}

PresetCategoryTree::PresetCategoryTree() : root_(std::make_unique<Item>(*this, std::nullopt)) {
    tree_.setRootItemVisible(false);
    tree_.setTooltip("Click a category to show its presets. Click the arrow to open or close it.");
    tree_.setDefaultOpenness(false);
    tree_.setIndentSize(14);
    tree_.setRootItem(root_.get());
    addAndMakeVisible(tree_);
    applyThemeColours();
    setCategories({}, 0, 0);
}

PresetCategoryTree::~PresetCategoryTree() {
    tree_.setRootItem(nullptr);
}

// Rows keep their items: the tree holds on to the item under a pressed mouse, so one deleted
// mid-click would be read after it is freed.
void PresetCategoryTree::syncItems(juce::TreeViewItem& parent, const std::vector<Row>& rows) {
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const int index = static_cast<int>(i);
        const auto key = uniqueNameFor(row.category);
        auto* item = static_cast<Item*>(parent.getSubItem(index));
        if (item == nullptr || item->getUniqueName() != key) {
            Item* existing = nullptr;
            for (int j = index + 1; j < parent.getNumSubItems() && existing == nullptr; ++j)
                if (parent.getSubItem(j)->getUniqueName() == key) {
                    existing = static_cast<Item*>(parent.getSubItem(j));
                    parent.removeSubItem(j, false);
                }
            item = existing != nullptr ? existing : new Item(*this, row.category);
            parent.addSubItem(item, index);
        }
        item->update(row.name, row.count);
        syncItems(*item, row.children);
    }
    while (parent.getNumSubItems() > static_cast<int>(rows.size())) {
        const int last = parent.getNumSubItems() - 1;
        retired_.emplace_back(parent.getSubItem(last));
        parent.removeSubItem(last, false);
    }
}

void PresetCategoryTree::setCategories(const std::vector<magda::media::CategoryNode>& nodes,
                                       int total, int uncategorized) {
    std::vector<Row> rows;
    rows.push_back({"All presets", std::nullopt, total, {}});
    for (auto& row : rowsFor(nodes))
        rows.push_back(std::move(row));
    if (uncategorized > 0)
        rows.push_back({"Uncategorized", std::string(), uncategorized, {}});

    // Removed rows wait for a release: the tree may still hold the one under the mouse.
    if (!tree_.isMouseButtonDown(true))
        retired_.clear();
    syncItems(*root_, rows);
    tree_.repaint();

    // A category the current filters leave empty is gone; the tree falls back to all presets.
    auto* item = findCategory(*root_, uniqueNameFor(selected_));
    if (item == nullptr) {
        selected_.reset();
        item = root_->getSubItem(0);
    }
    if (item->isSelected())
        return;
    for (auto* parent = item->getParentItem(); parent != nullptr; parent = parent->getParentItem())
        parent->setOpen(true);
    item->setSelected(true, true, juce::dontSendNotification);
}

void PresetCategoryTree::select(const std::optional<std::string>& category) {
    if (selected_ == category)
        return;
    selected_ = category;
    // After the click returns: the search this starts updates the rows under the mouse.
    juce::Component::SafePointer<PresetCategoryTree> self(this);
    juce::MessageManager::callAsync([self]() {
        if (self != nullptr && self->onSelectionChanged)
            self->onSelectionChanged();
    });
}

void PresetCategoryTree::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    g.setColour(ActiveTheme::getColour(ActiveTheme::SEPARATOR));
    g.drawVerticalLine(getWidth() - 1, 0.0F, static_cast<float>(getHeight()));
}

void PresetCategoryTree::resized() {
    tree_.setBounds(getLocalBounds().withTrimmedRight(1).withTrimmedTop(4));
}

void PresetCategoryTree::applyThemeColours() {
    tree_.setColour(juce::TreeView::backgroundColourId,
                    ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    tree_.setColour(juce::TreeView::linesColourId, juce::Colours::transparentBlack);
}

void PresetCategoryTree::lookAndFeelChanged() {
    applyThemeColours();
    if (root_ != nullptr)
        root_->refreshIcon();
    repaint();
}

}  // namespace magda::daw::ui
