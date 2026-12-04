// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <vector>

#include "EditOperation.hpp"
#include "RestoreCommands.hpp"
#include "TrackManager.hpp"
#include "UndoManager.hpp"

namespace magda {

/** @brief The track tree at one moment, with whole copies of the tracks the other side lacks. */
struct TrackLayoutState {
    std::vector<TrackLayoutEntry> layout;
    std::vector<TrackRestore> extras;
};

/// Why @p layout cannot be the project's tree; empty when it can.
juce::String trackLayoutError(const std::vector<TrackLayoutEntry>& layout);

/// The tracks.setLayout params for @p layout.
juce::var trackLayoutParam(const std::vector<TrackLayoutEntry>& layout);
/// Reads tracks.setLayout params; nullopt with @p error set when an entry does not decode.
std::optional<std::vector<TrackLayoutEntry>> readTrackLayout(const juce::var& params,
                                                             juce::String& error);

/**
 * @brief An edit of the track tree whose form is the tree before and after it (#3540).
 *
 * The form restores the tracks it creates, sets the whole layout with tracks.setLayout and
 * deletes the tracks it removes. Undo and redo restore the captured states, so a group keeps
 * its id. A subclass edits the tree in apply().
 */
class TrackLayoutCommand : public UndoableCommand {
  public:
    void execute() final;
    void undo() final;
    std::optional<EditForm> editForm() const override;
    /// False once a run changed nothing, so the edit leaves no step.
    bool didMutate() const override;

  protected:
    virtual void apply() = 0;
    /// Tracks apply() can delete, copied whole before it runs.
    virtual std::vector<TrackId> mayRemove() const {
        return {};
    }

  private:
    std::optional<TrackLayoutState> before_;
    std::optional<TrackLayoutState> after_;
};

/** @brief Set the track tree to a layout, as tracks.setLayout does (#3540). */
class SetTrackLayoutCommand final : public TrackLayoutCommand {
  public:
    explicit SetTrackLayoutCommand(std::vector<TrackLayoutEntry> layout)
        : layout_(std::move(layout)) {}

    juce::String getDescription() const override {
        return "Set Track Layout";
    }

  private:
    void apply() override {
        TrackManager::getInstance().applyLayout(layout_);
    }

    std::vector<TrackLayoutEntry> layout_;
};

}  // namespace magda
