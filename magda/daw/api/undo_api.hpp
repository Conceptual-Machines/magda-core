// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "../core/EditOperation.hpp"

namespace magda {

class UndoableCommand;

/** @brief An undo or redo step: its name, who made it, and the stamp of its last move. */
struct UndoStep {
    juce::String name;
    juce::String author;  ///< empty when the user made it
    std::uint64_t revision = 0;
};

/// Abstract view onto UndoManager — agent code only enqueues commands.
class UndoApi {
  public:
    virtual ~UndoApi() = default;

    /**
     * @brief Execute a command and take ownership of it.
     *
     * Implementations must keep the command alive rather than destroying it.
     * Callers throughout MAGDA hold a raw pointer across this call to read what
     * the command allocated — `getCreatedTrackId`, `getCreatedClipId` — which is
     * only valid because `UndoManager` retains it on the undo stack or in the
     * open compound. A stub that drops the command turns every one of those
     * call sites into a use-after-free.
     */
    virtual void executeCommand(std::unique_ptr<UndoableCommand> command) = 0;

    /// Group every command enqueued until endCompound() into one undo step.
    /// Nestable; the outermost begin/end pair forms the step.
    /// author names who made the step, empty for the user.
    virtual void beginCompound(const juce::String& description, const juce::String& author) = 0;
    virtual void endCompound() = 0;
    /// Undo everything the open compound holds; its endCompound() then records nothing.
    virtual void rollbackCompound() = 0;

    /// Apply every command enqueued until endUnrecorded() without recording it (#3559).
    virtual void beginUnrecorded() = 0;
    /// The operations that reverse what it applied, or nullopt when a command has no form.
    virtual std::optional<std::vector<EditOperation>> endUnrecorded() = 0;

    /// Undo stack oldest first; redo stack with the next redo first.
    virtual std::vector<UndoStep> undoSteps() const = 0;
    virtual std::vector<UndoStep> redoSteps() const = 0;
    virtual bool undo() = 0;
    virtual bool redo() = 0;
};

}  // namespace magda
