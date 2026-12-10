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

bool ModeInspectorSlot::update(ViewMode mode) {
    const auto& registry = ModeContentRegistry::getInstance();
    const auto* content = registry.find(mode);
    const bool wanted = content != nullptr && content->createInspector;
    bool changed = false;
    if (section_ && (!wanted || mode_ != mode || serial_ != registry.serial(mode))) {
        section_.reset();
        changed = true;
    }
    if (!wanted || section_)
        return changed;
    section_ = content->createInspector();
    mode_ = mode;
    serial_ = registry.serial(mode);
    replacesSelection_ = content->inspectorReplacesSelection;
    return changed || section_ != nullptr;
}

void ModeContentSlot::setRowHeight(int height) {
    if (content_)
        content_->setRowHeight(height);
}

}  // namespace magda
