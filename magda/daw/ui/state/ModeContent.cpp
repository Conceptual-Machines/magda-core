// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ModeContent.hpp"

#include "core/ViewModeController.hpp"

namespace magda {

ModeContentRegistry& ModeContentRegistry::getInstance() {
    static ModeContentRegistry instance;
    return instance;
}

void ModeContentRegistry::add(ViewMode mode, ModeContent content) {
    ViewModeController::getInstance().setExclusive(mode, content.exclusive);
    contents_[mode] = std::move(content);
    ++serials_[mode];
    sendChangeMessage();
}

void ModeContentRegistry::remove(ViewMode mode) {
    if (contents_.erase(mode) == 0)
        return;
    ++serials_[mode];
    ViewModeController::getInstance().setExclusive(mode, false);
    sendChangeMessage();
}

const ModeContent* ModeContentRegistry::find(ViewMode mode) const {
    const auto it = contents_.find(mode);
    return it != contents_.end() && it->second.create ? &it->second : nullptr;
}

int ModeContentRegistry::serial(ViewMode mode) const {
    const auto it = serials_.find(mode);
    return it != serials_.end() ? it->second : 0;
}

bool ModeContentSlot::update(ViewMode mode, ModeContentContext& context) {
    const auto& registry = ModeContentRegistry::getInstance();
    const auto* content = registry.find(mode);
    if (content_ && (content == nullptr || mode_ != mode || serial_ != registry.serial(mode)))
        content_.reset();
    if (content == nullptr || content_)
        return false;
    content_ = content->create(context);
    mode_ = mode;
    serial_ = registry.serial(mode);
    return content_ != nullptr;
}

bool ModePartSlot::update(ViewMode mode) {
    const auto& registry = ModeContentRegistry::getInstance();
    const auto* content = registry.find(mode);
    const bool wanted = content != nullptr && static_cast<bool>(content->*factory_);
    bool changed = false;
    if (part_ && (!wanted || mode_ != mode || serial_ != registry.serial(mode))) {
        part_.reset();
        changed = true;
    }
    if (!wanted || part_)
        return changed;
    part_ = (content->*factory_)();
    mode_ = mode;
    serial_ = registry.serial(mode);
    if (part_ == nullptr)
        return changed;
    made(*content);
    return true;
}

void ModeInspectorSlot::made(const ModeContent& content) {
    replacesSelection_ = content.inspectorReplacesSelection;
    placement_ = content.inspectorPlacement;
}

void ModeCornerSlot::made(const ModeContent& content) {
    juce::ignoreUnused(content);
    preferredWidth_ = get()->getWidth();
}

bool cornerButtonShown(ViewMode mode, CornerButton button) {
    const auto* content = ModeContentRegistry::getInstance().find(mode);
    return content == nullptr || content->hiddenCornerButtons.count(button) == 0;
}

bool cornerShortcutActive(ViewMode mode, CornerButton button) {
    const auto* content = ModeContentRegistry::getInstance().find(mode);
    return content == nullptr || !content->hideCornerShortcuts ||
           content->hiddenCornerButtons.count(button) == 0;
}

InspectorStack stackInspector(InspectorPlacement placement, bool hasInspector, int width,
                              int viewHeight, int sectionHeight, int inspectorHeight) {
    const int inspector = hasInspector ? inspectorHeight : 0;
    InspectorStack stack;
    stack.height = juce::jmax(viewHeight, sectionHeight + inspector);
    if (placement == InspectorPlacement::BelowSelection && hasInspector) {
        stack.inspector = {0, 0, width, inspector};
        stack.section = {0, inspector, width, sectionHeight};
        return stack;
    }
    stack.section = {0, 0, width, sectionHeight};
    if (hasInspector)
        stack.inspector = {0, sectionHeight, width, stack.height - sectionHeight};
    return stack;
}

void ModeContentSlot::setRowHeight(int height) {
    if (content_)
        content_->setRowHeight(height);
}

}  // namespace magda
