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
    sendChangeMessage();
}

void ModeContentRegistry::remove(ViewMode mode) {
    if (contents_.erase(mode) == 0)
        return;
    ViewModeController::getInstance().setExclusive(mode, false);
    sendChangeMessage();
}

const ModeContent* ModeContentRegistry::find(ViewMode mode) const {
    const auto it = contents_.find(mode);
    return it != contents_.end() && it->second.create ? &it->second : nullptr;
}

bool ModeContentSlot::update(ViewMode mode, ModeContentContext& context) {
    const auto* content = ModeContentRegistry::getInstance().find(mode);
    if (content_ && (content == nullptr || mode_ != mode))
        content_.reset();
    if (content == nullptr || content_)
        return false;
    content_ = content->create(context);
    mode_ = mode;
    return content_ != nullptr;
}

void ModeContentSlot::setRowHeight(int height) {
    if (content_)
        content_->setRowHeight(height);
}

}  // namespace magda
