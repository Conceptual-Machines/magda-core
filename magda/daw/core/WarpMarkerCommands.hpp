// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <vector>

#include "ClipInfo.hpp"
#include "ClipStateCapture.hpp"

namespace magda {

// Marker reads include identity boundaries when the event has no authored map.
// Both coordinates are seconds, including for clips trimmed into their source.
std::vector<WarpMarker> getClipWarpMarkers(ClipId clipId);

/// Seed a newly warped clip with identity markers at the transients it shows, if detected.
void seedWarpMarkersFromTransients(ClipId clipId, double bpm);

/// Drop the clip's authored marker map, leaving the identity boundaries.
void clearWarpMarkers(ClipId clipId);

/**
 * @brief Command for adding a warp marker
 */
class AddWarpMarkerCommand : public ClipEditCommand {
  public:
    AddWarpMarkerCommand(ClipId clipId, double sourceTime, double warpTime);

    juce::String getDescription() const override {
        return "Add Warp Marker";
    }

    void undo() override;
    bool didMutate() const override {
        return changedClips();
    }

    int getAddedMarkerIndex() const {
        return addedIndex_;
    }

  private:
    void apply() override;
    std::optional<std::vector<WarpMarker>> oldMarkers_;
    ClipId clipId_;
    double sourceTime_;
    double warpTime_;
    int addedIndex_ = -1;
};

/**
 * @brief Command for moving a warp marker
 */
class MoveWarpMarkerCommand : public ClipEditCommand {
  public:
    MoveWarpMarkerCommand(ClipId clipId, int index, double newWarpTime);

    juce::String getDescription() const override {
        return "Move Warp Marker";
    }

    void undo() override;
    bool didMutate() const override {
        return changedClips();
    }

    bool canMergeWith(const UndoableCommand* other) const override;

  private:
    void apply() override;
    void mergeFrom(const UndoableCommand* other) override;
    std::optional<std::vector<WarpMarker>> oldMarkers_;
    ClipId clipId_;
    int index_;
    double newWarpTime_;
};

/**
 * @brief Command for removing a warp marker
 */
class RemoveWarpMarkerCommand : public ClipEditCommand {
  public:
    RemoveWarpMarkerCommand(ClipId clipId, int index);

    juce::String getDescription() const override {
        return "Remove Warp Marker";
    }

    void undo() override;
    bool didMutate() const override {
        return changedClips();
    }

  private:
    void apply() override;
    std::optional<std::vector<WarpMarker>> oldMarkers_;
    ClipId clipId_;
    int index_;
};

}  // namespace magda
