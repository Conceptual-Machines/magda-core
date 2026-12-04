// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <vector>

#include "AutomationInfo.hpp"
#include "EditOperation.hpp"
#include "UndoManager.hpp"

namespace magda {

/** @brief A lane as a step publishes it: with its points, its clips and its place. */
struct AutomationLaneState {
    AutomationLaneInfo lane;
    std::vector<AutomationClipInfo> clips;
    int index = 0;
};

/**
 * @brief The automation lanes a command can touch, as they were before it and after it.
 *
 * Its form is one automation.applyStates call each way: the lanes that changed or appeared at
 * their new state, and the ones that went away removed (#3526).
 */
class AutomationStateCapture {
  public:
    void watchLane(AutomationLaneId laneId);
    /// The lane @p clipId is on now.
    void watchClipLane(AutomationClipId clipId);
    /// Every lane, for edits across the timeline.
    void watchAll();

    /// The first call records the lanes; later ones, on redo, keep that record.
    void captureBefore();
    /// For a command that changed the lanes before it ran, such as a bake preparing its lane.
    void setBefore(std::vector<AutomationLaneState> before);
    void captureAfter();
    /// A merged command's after-state replaces this one's.
    void adoptAfter(const AutomationStateCapture& later);

    /// Empty until captureBefore() ran.
    std::optional<EditForm> form() const;

    bool hasAfter() const {
        return before_.has_value() && afterCaptured_;
    }
    /// Put the watched lanes back as captureBefore() or captureAfter() found them, ids included.
    void restoreBefore() const;
    void restoreAfter() const;

  private:
    std::vector<AutomationLaneState> read() const;

    std::vector<AutomationLaneId> laneIds_;
    bool all_ = false;
    std::optional<std::vector<AutomationLaneState>> before_;
    std::vector<AutomationLaneState> after_;
    bool afterCaptured_ = false;
};

/// The lane with @p laneId as it is now; empty when there is none.
std::optional<AutomationLaneState> readAutomationLane(AutomationLaneId laneId);

/// The automation.applyStates calls taking @p before to @p after and back.
EditForm automationStatesForm(const std::vector<AutomationLaneState>& before,
                              const std::vector<AutomationLaneState>& after);

/// Set each of @p lanes, creating the ones missing, and delete @p remove.
void applyAutomationStates(const std::vector<AutomationLaneState>& lanes,
                           const std::vector<AutomationLaneId>& remove);

/**
 * @brief An automation edit whose form is the state of its lanes before and after (#3526).
 *
 * Undo and redo restore the captured states, so the ids they leave are the ones the step
 * published. A subclass names its lanes in watch() and edits them in apply().
 */
class AutomationEditCommand : public UndoableCommand {
  public:
    void execute() final;
    void undo() final;
    /// A merged command's after-state replaces this one's.
    void mergeWith(const UndoableCommand* other) final;
    std::optional<EditForm> editForm() const override {
        return states_.form();
    }

  protected:
    /// Name the lanes apply() can change, before it runs.
    virtual void watch(AutomationStateCapture& states) = 0;
    virtual void apply() = 0;
    /// When apply() changes more than automation, undo runs revert() and redo runs apply().
    virtual bool changesOnlyAutomation() const {
        return true;
    }
    virtual void revert() {}
    /// For apply() to watch a lane it creates.
    AutomationStateCapture& states() {
        return states_;
    }

  private:
    AutomationStateCapture states_;
};

}  // namespace magda
