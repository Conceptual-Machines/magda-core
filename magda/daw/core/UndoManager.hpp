// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "EditOperation.hpp"

namespace magda {

/**
 * @brief Base class for all undoable commands
 *
 * Implement this interface for each operation that should support undo/redo.
 * Commands should capture all state needed to both execute and undo the operation.
 */
class UndoableCommand {
  public:
    virtual ~UndoableCommand() = default;

    /**
     * Execute the command (do the operation).
     * Called when the command is first performed and on redo.
     */
    virtual void execute() = 0;

    /**
     * Undo the command (reverse the operation).
     * Called when the user triggers undo.
     */
    virtual void undo() = 0;

    /**
     * Get a human-readable description of this command.
     * Used for UI display (e.g., "Undo Split Clip").
     */
    virtual juce::String getDescription() const = 0;

    /** False when execute() validated or staged nothing and the command must not enter history. */
    virtual bool didMutate() const {
        return true;
    }

    /**
     * Check if this command can be merged with another command.
     * Used for coalescing rapid repeated operations (e.g., multiple small moves).
     * Default: no merging.
     */
    virtual bool canMergeWith(const UndoableCommand* /*other*/) const {
        return false;
    }

    /**
     * Merge another command into this one.
     * Only called if canMergeWith returned true.
     */
    virtual void mergeWith(const UndoableCommand* /*other*/) {}

    /// The command as Remote API calls, read after execute() or a merge; empty when it has none.
    virtual std::optional<EditForm> editForm() const {
        return std::nullopt;
    }
};

/**
 * @brief Listener interface for undo state changes
 */
class UndoManagerListener {
  public:
    virtual ~UndoManagerListener() = default;

    /**
     * Called when the undo/redo state changes.
     * UI can use this to update menu items, buttons, etc.
     */
    virtual void undoStateChanged() = 0;
};

/**
 * @brief Central manager for undo/redo operations
 *
 * All undoable operations should go through this manager.
 * Usage:
 *   auto cmd = std::make_unique<SplitClipCommand>(clipId, splitTime);
 *   UndoManager::getInstance().executeCommand(std::move(cmd));
 *
 * The command is executed immediately and added to the undo stack.
 */
class UndoManager {
  public:
    /** @brief One step on the undo or redo stack, as history readers see it. */
    struct StepView {
        juce::String description;
        juce::String author;  ///< empty when the user made the step
        std::uint64_t stamp =
            0;  ///< from the stamp source, at the step's last commit, undo or redo
    };

    /** @brief A change to the history, reported after it lands. */
    struct HistoryEvent {
        enum class Kind {
            Commit,  ///< a new step on the undo stack
            Merge,   ///< a command merged into the top step
            Undo,
            Redo,
            Clear,
        };
        Kind kind = Kind::Commit;
        juce::String description;
        juce::String author;
        std::uint64_t stamp = 0;
        std::uint64_t previousStamp = 0;  ///< the step's stamp before a merge, undo or redo
        /// The step's command, valid until the next event; its editForm() is the step's form.
        const UndoableCommand* command = nullptr;
        bool canMerge = false;  ///< a later command of the same kind could merge in
    };

    static UndoManager& getInstance();

    // Prevent copying
    UndoManager(const UndoManager&) = delete;
    UndoManager& operator=(const UndoManager&) = delete;

    /**
     * Execute a command and add it to the undo stack.
     * The command's execute() method is called immediately.
     */
    /** Execute and record a command; false means it reported no mutation. */
    bool executeCommand(std::unique_ptr<UndoableCommand> command);

    /**
     * Undo the last command.
     * @return true if undo was performed, false if nothing to undo
     */
    bool undo();

    /**
     * Redo the last undone command.
     * @return true if redo was performed, false if nothing to redo
     */
    bool redo();

    /**
     * Check if undo is available.
     */
    bool canUndo() const {
        return !undoStack_.empty();
    }

    /**
     * Check if redo is available.
     */
    bool canRedo() const {
        return !redoStack_.empty();
    }

    /**
     * Get description of the command that would be undone.
     * A step another author made reads "<author>: <description>".
     */
    juce::String getUndoDescription() const;

    /**
     * Get description of the command that would be redone.
     */
    juce::String getRedoDescription() const;

    /**
     * Clear all undo/redo history.
     */
    void clearHistory();

    /**
     * Record the current history state as matching the project on disk.
     */
    void markCurrentStateSaved();
    /// Keep the serialized step reachable while a background save writes it (#3854).
    std::uint64_t captureSaveState() {
        mergeBarrier_ = true;
        return currentStateId_;
    }
    void markStateSaved(std::uint64_t stateId);

    /**
     * Begin a compound operation (groups multiple commands as one undo step).
     * All commands executed until endCompoundOperation() are grouped.
     */
    void beginCompoundOperation(const juce::String& description);

    /** As above, and the step is recorded as made by author (empty for the user). */
    void beginCompoundOperation(const juce::String& description, const juce::String& author);

    /**
     * End a compound operation.
     */
    void endCompoundOperation();

    /// Undo and discard every command the open compound has collected, newest
    /// first. The compound stays open, so its end records nothing.
    void rollbackCompoundOperation();

    /// Open a compound whose commands are applied but never recorded, as for another copy's
    /// step (#3559). Outermost only.
    void beginUnrecordedOperation();

    /**
     * Close it. The stacks stay as they were, the next command starts a new step, and the
     * project is unsaved until the next save. Returns the operations that reverse the commands,
     * or nullopt when one has no form.
     */
    std::optional<std::vector<EditOperation>> endUnrecordedOperation();

    /**
     * Check if currently in a compound operation.
     */
    bool isInCompoundOperation() const {
        return compoundDepth_ > 0;
    }

    /**
     * Set maximum number of undo steps to keep.
     */
    void setMaxUndoSteps(size_t maxSteps) {
        maxUndoSteps_ = maxSteps;
        trimUndoStack();
    }

    /**
     * Get maximum number of undo steps.
     */
    size_t getMaxUndoSteps() const {
        return maxUndoSteps_;
    }

    /// Undo stack, oldest first.
    std::vector<StepView> undoSteps() const;
    /// Redo stack, the next redo first.
    std::vector<StepView> redoSteps() const;

    /// Stamps a step each time it enters either stack; the Remote API stamps revisions.
    void setStampSource(std::function<std::uint64_t()> source);

    /// Told of every commit, merge, undo, redo and clear; one observer, on the message thread.
    void setHistoryObserver(std::function<void(const HistoryEvent&)> observer);

    // Listener management
    void addListener(UndoManagerListener* listener);
    void removeListener(UndoManagerListener* listener);

  private:
    struct HistoryEntry {
        std::unique_ptr<UndoableCommand> command;
        std::uint64_t beforeStateId = 0;
        std::uint64_t afterStateId = 0;
        juce::String author;
        std::uint64_t stamp = 0;
    };

    UndoManager();
    ~UndoManager() = default;

    void notifyListeners();
    void trimUndoStack();
    void updateProjectDirtyState();
    std::uint64_t nextStamp() const;
    static StepView viewOf(const HistoryEntry& entry);
    void report(HistoryEvent::Kind kind, const HistoryEntry& entry,
                std::uint64_t previousStamp = 0) const;
    std::optional<std::vector<EditOperation>> finishUnrecorded();

    std::deque<HistoryEntry> undoStack_;
    std::deque<HistoryEntry> redoStack_;

    // Compound operation support
    int compoundDepth_ = 0;
    juce::String compoundDescription_;
    juce::String compoundAuthor_;
    std::vector<std::unique_ptr<UndoableCommand>> compoundCommands_;
    std::uint64_t compoundBeforeStateId_ = 0;
    bool compoundUnrecorded_ = false;
    /// Set by an unrecorded operation; the next command must not merge into the top step.
    bool mergeBarrier_ = false;

    size_t maxUndoSteps_ = 100;

    // Stable state identities let undo/redo recognise the exact state that was
    // last saved, including after branching or command merging.
    std::uint64_t currentStateId_ = 0;
    std::uint64_t savedStateId_ = 0;
    std::uint64_t nextStateId_ = 1;
    /// No state reaches the saved one: an unrecorded change survives every undo.
    static constexpr std::uint64_t kSavedStateGone = UINT64_MAX;

    std::function<std::uint64_t()> stampSource_;
    std::function<void(const HistoryEvent&)> historyObserver_;
    std::vector<UndoManagerListener*> listeners_;
};

/**
 * @brief Compound command that groups multiple commands as one undo step
 */
class CompoundCommand : public UndoableCommand {
  public:
    explicit CompoundCommand(juce::String description,
                             std::vector<std::unique_ptr<UndoableCommand>> commands);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return description_;
    }
    /// Empty when any command in it has no form.
    std::optional<EditForm> editForm() const override;

  private:
    juce::String description_;
    std::vector<std::unique_ptr<UndoableCommand>> commands_;
};

/**
 * @brief RAII helper for compound operations
 *
 * Usage:
 *   {
 *       CompoundOperationScope scope("Move Multiple Clips");
 *       // Execute multiple commands here...
 *   } // Automatically ends compound operation
 */
class CompoundOperationScope {
  public:
    explicit CompoundOperationScope(const juce::String& description);
    ~CompoundOperationScope();

    // Prevent copying/moving
    CompoundOperationScope(const CompoundOperationScope&) = delete;
    CompoundOperationScope& operator=(const CompoundOperationScope&) = delete;
};

}  // namespace magda
