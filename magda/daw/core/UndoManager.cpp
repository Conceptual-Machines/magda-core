// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "UndoManager.hpp"

#include <ranges>
#include <utility>

#include "../project/ProjectManager.hpp"

namespace magda {

// ============================================================================
// UndoManager Implementation
// ============================================================================

UndoManager& UndoManager::getInstance() {
    static UndoManager instance;
    return instance;
}

UndoManager::UndoManager() = default;

bool UndoManager::executeCommand(std::unique_ptr<UndoableCommand> command) {
    if (!command) {
        DBG("UNDO: executeCommand called with null command!");
        return false;
    }

    const auto beforeStateId = currentStateId_;
    {
        ProjectManager::UndoableMutationScope mutationScope;
        command->execute();
    }
    if (!command->didMutate())
        return false;
    currentStateId_ = nextStateId_++;

    // If in compound operation, collect commands instead of pushing to stack
    if (compoundDepth_ > 0) {
        compoundCommands_.push_back(std::move(command));
        updateProjectDirtyState();
        return true;
    }

    // Check if we can merge with the previous command
    // Do not merge across the saved checkpoint: doing so would make the exact
    // on-disk state unreachable by undo.
    if (!undoStack_.empty() && !mergeBarrier_ && beforeStateId != savedStateId_ &&
        undoStack_.back().command->canMergeWith(command.get())) {
        undoStack_.back().command->mergeWith(command.get());
        undoStack_.back().afterStateId = currentStateId_;
        const auto previousStamp = std::exchange(undoStack_.back().stamp, nextStamp());
        report(HistoryEvent::Kind::Merge, undoStack_.back(), previousStamp);
    } else {
        // Add to undo stack
        undoStack_.push_back({std::move(command), beforeStateId, currentStateId_, {}, nextStamp()});
        report(HistoryEvent::Kind::Commit, undoStack_.back());
        trimUndoStack();
    }

    mergeBarrier_ = false;

    // Clear redo stack (new action invalidates redo history)
    redoStack_.clear();

    updateProjectDirtyState();
    notifyListeners();
    return true;
}

bool UndoManager::undo() {
    if (undoStack_.empty()) {
        return false;
    }

    // Pop from undo stack
    auto entry = std::move(undoStack_.back());
    undoStack_.pop_back();

    DBG("UNDO: Undoing '" << entry.command->getDescription() << "'");

    {
        ProjectManager::UndoableMutationScope mutationScope;
        entry.command->undo();
    }
    currentStateId_ = entry.beforeStateId;
    const auto previousStamp = std::exchange(entry.stamp, nextStamp());

    // Push to redo stack
    redoStack_.push_back(std::move(entry));
    report(HistoryEvent::Kind::Undo, redoStack_.back(), previousStamp);

    updateProjectDirtyState();
    notifyListeners();

    return true;
}

bool UndoManager::redo() {
    if (redoStack_.empty()) {
        return false;
    }

    // Pop from redo stack
    auto entry = std::move(redoStack_.back());
    redoStack_.pop_back();

    DBG("UNDO: Redoing '" << entry.command->getDescription() << "'");

    {
        ProjectManager::UndoableMutationScope mutationScope;
        entry.command->execute();
    }
    currentStateId_ = entry.afterStateId;
    const auto previousStamp = std::exchange(entry.stamp, nextStamp());

    // Push to undo stack
    undoStack_.push_back(std::move(entry));
    report(HistoryEvent::Kind::Redo, undoStack_.back(), previousStamp);

    updateProjectDirtyState();
    notifyListeners();

    return true;
}

namespace {
juce::String labelled(const juce::String& author, const juce::String& description) {
    return author.isEmpty() ? description : author + ": " + description;
}
}  // namespace

juce::String UndoManager::getUndoDescription() const {
    if (undoStack_.empty()) {
        return {};
    }
    const auto& entry = undoStack_.back();
    return labelled(entry.author, entry.command->getDescription());
}

juce::String UndoManager::getRedoDescription() const {
    if (redoStack_.empty()) {
        return {};
    }
    const auto& entry = redoStack_.back();
    return labelled(entry.author, entry.command->getDescription());
}

UndoManager::StepView UndoManager::viewOf(const HistoryEntry& entry) {
    return {entry.command->getDescription(), entry.author, entry.stamp};
}

std::vector<UndoManager::StepView> UndoManager::undoSteps() const {
    std::vector<StepView> steps;
    steps.reserve(undoStack_.size());
    for (const auto& entry : undoStack_)
        steps.push_back(viewOf(entry));
    return steps;
}

std::vector<UndoManager::StepView> UndoManager::redoSteps() const {
    std::vector<StepView> steps;
    steps.reserve(redoStack_.size());
    for (const auto& entry : std::views::reverse(redoStack_))
        steps.push_back(viewOf(entry));
    return steps;
}

void UndoManager::setStampSource(std::function<std::uint64_t()> source) {
    stampSource_ = std::move(source);
}

std::uint64_t UndoManager::nextStamp() const {
    return stampSource_ ? stampSource_() : 0;
}

void UndoManager::setHistoryObserver(std::function<void(const HistoryEvent&)> observer) {
    historyObserver_ = std::move(observer);
}

void UndoManager::report(HistoryEvent::Kind kind, const HistoryEntry& entry,
                         std::uint64_t previousStamp) const {
    if (historyObserver_)
        historyObserver_({kind, entry.command->getDescription(), entry.author, entry.stamp,
                          previousStamp, entry.command.get(),
                          entry.command->canMergeWith(entry.command.get())});
}

void UndoManager::clearHistory() {
    // The state ids deliberately survive this. Dropping the stacks removes the
    // route back to the saved state but not the fact that current state differs
    // from it, so undoHistoryDirty_ stays correct and a later save still clears
    // it through markCurrentStateSaved().
    // Reported first: an open step still reads its command's form.
    if (historyObserver_)
        historyObserver_({HistoryEvent::Kind::Clear, {}, {}, 0, 0, nullptr, false});
    undoStack_.clear();
    redoStack_.clear();
    compoundCommands_.clear();
    compoundDepth_ = 0;
    compoundUnrecorded_ = false;
    mergeBarrier_ = false;
    notifyListeners();
}

void UndoManager::markCurrentStateSaved() {
    markStateSaved(currentStateId_);
}

void UndoManager::markStateSaved(std::uint64_t stateId) {
    savedStateId_ = stateId;
    updateProjectDirtyState();
}

void UndoManager::beginCompoundOperation(const juce::String& description) {
    beginCompoundOperation(description, {});
}

void UndoManager::beginCompoundOperation(const juce::String& description,
                                         const juce::String& author) {
    if (compoundDepth_ == 0) {
        compoundDescription_ = description;
        compoundAuthor_ = author;
        compoundCommands_.clear();
        compoundBeforeStateId_ = currentStateId_;
    }
    compoundDepth_++;
}

void UndoManager::endCompoundOperation() {
    if (compoundDepth_ <= 0) {
        return;
    }

    compoundDepth_--;

    if (compoundDepth_ == 0 && compoundUnrecorded_) {
        finishUnrecorded();
        return;
    }

    if (compoundDepth_ == 0 && !compoundCommands_.empty()) {
        // Create compound command and add to undo stack
        auto compound =
            std::make_unique<CompoundCommand>(compoundDescription_, std::move(compoundCommands_));
        undoStack_.push_back({std::move(compound), compoundBeforeStateId_, currentStateId_,
                              compoundAuthor_, nextStamp()});
        report(HistoryEvent::Kind::Commit, undoStack_.back());
        trimUndoStack();

        mergeBarrier_ = false;

        // Clear redo stack
        redoStack_.clear();

        compoundCommands_.clear();
        notifyListeners();

        DBG("UNDO: Completed compound operation '" << compoundDescription_ << "'");
    }
}

void UndoManager::rollbackCompoundOperation() {
    if (compoundDepth_ <= 0)
        return;
    {
        ProjectManager::UndoableMutationScope mutationScope;
        for (auto& command : std::views::reverse(compoundCommands_))
            command->undo();
    }
    compoundCommands_.clear();
    currentStateId_ = compoundBeforeStateId_;
    updateProjectDirtyState();
    notifyListeners();
}

void UndoManager::beginUnrecordedOperation() {
    jassert(compoundDepth_ == 0);
    const bool outermost = compoundDepth_ == 0;
    beginCompoundOperation({}, {});
    compoundUnrecorded_ = outermost;
}

std::optional<std::vector<EditOperation>> UndoManager::endUnrecordedOperation() {
    if (compoundDepth_ != 1 || !compoundUnrecorded_) {
        jassertfalse;
        endCompoundOperation();
        return std::nullopt;
    }
    compoundDepth_ = 0;
    return finishUnrecorded();
}

std::optional<std::vector<EditOperation>> UndoManager::finishUnrecorded() {
    compoundUnrecorded_ = false;
    if (compoundCommands_.empty())
        return std::vector<EditOperation>{};

    const CompoundCommand applied({}, std::move(compoundCommands_));
    compoundCommands_.clear();
    auto form = applied.editForm();
    savedStateId_ = kSavedStateGone;
    mergeBarrier_ = true;
    updateProjectDirtyState();
    if (!form)
        return std::nullopt;
    return std::move(form->inverse);
}

void UndoManager::addListener(UndoManagerListener* listener) {
    if (listener && std::find(listeners_.begin(), listeners_.end(), listener) == listeners_.end()) {
        listeners_.push_back(listener);
    }
}

void UndoManager::removeListener(UndoManagerListener* listener) {
    listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), listener), listeners_.end());
}

void UndoManager::notifyListeners() {
    for (auto* listener : listeners_) {
        listener->undoStateChanged();
    }
}

void UndoManager::trimUndoStack() {
    while (undoStack_.size() > maxUndoSteps_) {
        undoStack_.pop_front();
    }
}

void UndoManager::updateProjectDirtyState() {
    ProjectManager::getInstance().setUndoHistoryDirty(currentStateId_ != savedStateId_);
}

// ============================================================================
// CompoundCommand Implementation
// ============================================================================

CompoundCommand::CompoundCommand(juce::String description,
                                 std::vector<std::unique_ptr<UndoableCommand>> commands)
    : description_(std::move(description)), commands_(std::move(commands)) {}

void CompoundCommand::execute() {
    // Execute all commands in order
    for (auto& cmd : commands_) {
        cmd->execute();
    }
}

std::optional<EditForm> CompoundCommand::editForm() const {
    EditForm form;
    for (const auto& command : commands_) {
        auto part = command->editForm();
        if (!part)
            return std::nullopt;
        form.append(std::move(*part));
    }
    return form;
}

void CompoundCommand::undo() {
    // Undo all commands in reverse order
    for (auto& command : std::views::reverse(commands_)) {
        command->undo();
    }
}

// ============================================================================
// CompoundOperationScope Implementation
// ============================================================================

CompoundOperationScope::CompoundOperationScope(const juce::String& description) {
    UndoManager::getInstance().beginCompoundOperation(description);
}

CompoundOperationScope::~CompoundOperationScope() {
    try {
        UndoManager::getInstance().endCompoundOperation();
    } catch (const std::exception& e) {
        juce::Logger::writeToLog(juce::String("[CompoundOperationScope] ") + e.what());
    } catch (...) {
        juce::Logger::writeToLog("[CompoundOperationScope] unknown exception");
    }
}

}  // namespace magda
