// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "../core/EditOperation.hpp"
#include "../core/UndoManager.hpp"
#include "remote_api.hpp"
#include "remote_edit_scope.hpp"

namespace magda::remote {

/** @brief One committed, undone or redone step, as operations another copy can apply (#3511). */
struct EditStep {
    enum class Kind { Do, Undo, Redo };

    Revision revision = INITIAL_REVISION;
    Kind kind = Kind::Do;
    juce::String name;
    juce::String author;  ///< empty when the user made it
    /// False when a command in the step has no operation form; both lists are then empty.
    bool reproducible = false;
    std::vector<EditOperation> operations;
    std::vector<EditOperation> inverse;
    /// The tracks the step changes, read when it is made, so a deleted object's track is known.
    EditScope scope;
    /// A merge into a step already published: this one replaces the step at that revision.
    std::optional<Revision> amends;
    /// An undo or redo: the revision the moved step had before.
    std::optional<Revision> moves;
    /// Still taking merges, as a drag goes on; it is published again once it settles.
    bool open = false;
};

const char* toString(EditStep::Kind kind);
juce::var toJson(const std::vector<EditOperation>& operations);
juce::var toJson(const EditStep& step, const juce::String& caller);

/**
 * @brief Turns undo history events into published edit steps.
 *
 * A step that can take merges stays open until a different step, an undo or redo, or a quiet
 * period of settleMs ends it, so a fader drag publishes once. Message thread throughout; with no
 * MessageManager there is no pump and callers settle() themselves.
 */
class EditStream {
  public:
    using Listener = std::function<void(const EditStep&)>;

    EditStream();
    ~EditStream();

    EditStream(const EditStream&) = delete;
    EditStream& operator=(const EditStream&) = delete;

    void record(const UndoManager::HistoryEvent& event);

    /// Called once per published step, after it lands. A listener given an interval also gets
    /// the open step as it changes, at most once per interval.
    int addListener(Listener listener, int openIntervalMs = 0);
    void removeListener(int token);

    /// Close the open step and deliver every published step to the listeners now.
    void settle();

    /// Published steps after @p since, oldest first, from the last `capacity()` steps.
    std::vector<EditStep> stepsSince(Revision since) const;
    std::optional<EditStep> openStep() const;

    void setSettleMs(int settleMs);
    static constexpr std::size_t capacity() {
        return 1024;
    }

    /// Forget every step: the project they describe is gone.
    void reset();

  private:
    class Pump;
    struct Subscriber {
        int token = 0;
        Listener listener;
        int openIntervalMs = 0;
        double lastOpenMs = 0.0;
        Revision lastOpenRevision = INITIAL_REVISION;
    };

    void tick();
    void closeOpen();
    void publish(EditStep step);
    void deliver();
    void updatePump();

    std::optional<EditStep> open_;
    /// The open step's command, alive while it is the top of the undo stack.
    const UndoableCommand* openCommand_ = nullptr;
    double openChangedMs_ = 0.0;

    std::deque<EditStep> published_;
    std::vector<EditStep> undelivered_;
    std::vector<Subscriber> subscribers_;
    int nextToken_ = 1;
    int settleMs_ = 250;
    std::unique_ptr<Pump> pump_;
};

}  // namespace magda::remote
