// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PresetCategoryTree.hpp"

#include "../../components/common/TrackRoleIcon.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "core/TrackRole.hpp"

namespace magda::daw::ui {

class PresetCategoryTree::Item : public juce::TreeViewItem {
  public:
    Item(PresetCategoryTree& owner, juce::String name, std::optional<std::string> category,
         int count)
        : owner_(owner), name_(std::move(name)), category_(std::move(category)), count_(count) {
        if (category_ && !category_->empty())
            role_ = magda::trackRoleForCategory(name_.toStdString());
        refreshIcon();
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
        return category_ ? "c:" + juce::String::fromUTF8(category_->c_str()) : "all";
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

void addNodes(juce::TreeViewItem& parent, const std::vector<magda::media::CategoryNode>& nodes,
              const std::function<juce::TreeViewItem*(const magda::media::CategoryNode&)>& make) {
    for (const auto& node : nodes) {
        auto* item = make(node);
        parent.addSubItem(item);
        addNodes(*item, node.children, make);
    }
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

PresetCategoryTree::PresetCategoryTree() {
    tree_.setRootItemVisible(false);
    tree_.setDefaultOpenness(false);
    tree_.setIndentSize(14);
    addAndMakeVisible(tree_);
    applyThemeColours();
    setCategories({}, 0, 0);
}

PresetCategoryTree::~PresetCategoryTree() {
    tree_.setRootItem(nullptr);
}

void PresetCategoryTree::setCategories(const std::vector<magda::media::CategoryNode>& nodes,
                                       int total, int uncategorized) {
    const auto openness = root_ != nullptr ? tree_.getOpennessState(false) : nullptr;
    tree_.setRootItem(nullptr);

    root_ = std::make_unique<Item>(*this, juce::String(), std::nullopt, total);
    root_->addSubItem(new Item(*this, "All presets", std::nullopt, total));
    addNodes(*root_, nodes, [this](const magda::media::CategoryNode& node) {
        return new Item(*this, juce::String::fromUTF8(node.name.c_str()), node.path, node.count);
    });
    if (uncategorized > 0)
        root_->addSubItem(new Item(*this, "Uncategorized", std::string(), uncategorized));
    tree_.setRootItem(root_.get());
    if (openness != nullptr)
        tree_.restoreOpennessState(*openness, false);

    // A category the current filters leave empty is gone; the tree falls back to all presets.
    const auto wanted = selected_ ? "c:" + juce::String::fromUTF8(selected_->c_str()) : "all";
    auto* item = findCategory(*root_, wanted);
    if (item == nullptr) {
        selected_.reset();
        item = root_->getSubItem(0);
    }
    for (auto* parent = item->getParentItem(); parent != nullptr; parent = parent->getParentItem())
        parent->setOpen(true);
    item->setSelected(true, true, juce::dontSendNotification);
}

void PresetCategoryTree::select(const std::optional<std::string>& category) {
    if (selected_ == category)
        return;
    selected_ = category;
    // After the click returns: the search this starts rebuilds the tree, item included.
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
