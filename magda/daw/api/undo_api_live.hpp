// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "undo_api.hpp"

namespace magda {

/// Forwards every UndoApi call to UndoManager::getInstance().
class UndoApiLive : public UndoApi {
  public:
    void executeCommand(std::unique_ptr<UndoableCommand> command) override;
    void beginCompound(const juce::String& description, const juce::String& author) override;
    void endCompound() override;
    void rollbackCompound() override;
    void beginUnrecorded() override;
    std::optional<std::vector<EditOperation>> endUnrecorded() override;
    std::vector<UndoStep> undoSteps() const override;
    std::vector<UndoStep> redoSteps() const override;
    bool undo() override;
    bool redo() override;
};

}  // namespace magda
