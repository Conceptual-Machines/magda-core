// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "InspectorSectionMenu.hpp"

#include <algorithm>
#include <utility>

#include "core/StringTable.hpp"
#include "ui/components/common/CollapsibleSectionHeader.hpp"

namespace magda::daw::ui {

namespace sections = magda::inspector_sections;

namespace {

void explainMenuOnHeaders(juce::Component& parent) {
    for (auto* child : parent.getChildren()) {
        if (auto* header = dynamic_cast<CollapsibleSectionHeader*>(child))
            header->setTooltip(tr("inspector.section.menu.tooltip"));
        else
            explainMenuOnHeaders(*child);
    }
}

}  // namespace

InspectorSectionMenu::InspectorSectionMenu(juce::Component& owner, Inspector inspector,
                                           std::vector<const juce::Component*> backgrounds)
    : owner_(owner),
      inspector_(inspector),
      backgrounds_(std::move(backgrounds)),
      hidden_(sections::hiddenIn(inspector)) {
    owner_.addMouseListener(this, true);
    explainMenuOnHeaders(owner_);
    magda::Config::getInstance().addListener(this);
}

InspectorSectionMenu::~InspectorSectionMenu() {
    magda::Config::getInstance().removeListener(this);
    owner_.removeMouseListener(this);
}

void InspectorSectionMenu::setInspector(Inspector inspector) {
    inspector_ = inspector;
    hidden_ = sections::hiddenIn(inspector);
}

juce::PopupMenu InspectorSectionMenu::build() const {
    juce::PopupMenu menu;
    for (const auto section : sections::sectionsOf(inspector_)) {
        const bool shown = sections::isShown(section);
        menu.addItem(sections::title(section), true, shown,
                     [section, shown] { sections::setShown(section, !shown); });
    }
    menu.addSeparator();
    menu.addItem(tr("inspector.section.show_all"), !hidden_.empty(), false,
                 [inspector = inspector_] { sections::showAll(inspector); });
    return menu;
}

bool InspectorSectionMenu::opensOn(const juce::Component& target) const {
    return &target == &owner_ ||
           dynamic_cast<const CollapsibleSectionHeader*>(&target) != nullptr ||
           std::ranges::contains(backgrounds_, &target);
}

void InspectorSectionMenu::mouseDown(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu() && opensOn(*e.eventComponent))
        build().showMenuAsync(juce::PopupMenu::Options());
}

void InspectorSectionMenu::configChanged() {
    auto hidden = sections::hiddenIn(inspector_);
    if (hidden == hidden_)
        return;
    hidden_ = std::move(hidden);
    if (onSectionsChanged)
        onSectionsChanged();
}

}  // namespace magda::daw::ui
