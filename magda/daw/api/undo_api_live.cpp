// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "undo_api_live.hpp"

#include "../core/UndoManager.hpp"

namespace magda {

void UndoApiLive::executeCommand(std::unique_ptr<UndoableCommand> command) {
    UndoManager::getInstance().executeCommand(std::move(command));
}

void UndoApiLive::beginCompound(const juce::String& description, const juce::String& author) {
    UndoManager::getInstance().beginCompoundOperation(description, author);
}

void UndoApiLive::endCompound() {
    UndoManager::getInstance().endCompoundOperation();
}

void UndoApiLive::rollbackCompound() {
    UndoManager::getInstance().rollbackCompoundOperation();
}

void UndoApiLive::beginUnrecorded() {
    UndoManager::getInstance().beginUnrecordedOperation();
}

std::optional<std::vector<EditOperation>> UndoApiLive::endUnrecorded() {
    return UndoManager::getInstance().endUnrecordedOperation();
}

namespace {
std::vector<UndoStep> toSteps(const std::vector<UndoManager::StepView>& views) {
    std::vector<UndoStep> steps;
    steps.reserve(views.size());
    for (const auto& view : views)
        steps.push_back({view.description, view.author, view.stamp});
    return steps;
}
}  // namespace

std::vector<UndoStep> UndoApiLive::undoSteps() const {
    return toSteps(UndoManager::getInstance().undoSteps());
}

std::vector<UndoStep> UndoApiLive::redoSteps() const {
    return toSteps(UndoManager::getInstance().redoSteps());
}

bool UndoApiLive::undo() {
    return UndoManager::getInstance().undo();
}

bool UndoApiLive::redo() {
    return UndoManager::getInstance().redo();
}

}  // namespace magda
