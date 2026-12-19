// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <utility>
#include <vector>

#include "AutomationInfo.hpp"
#include "AutomationManager.hpp"
#include "AutomationStateCapture.hpp"
#include "ChainNodePath.hpp"

namespace magda {

/**
 * @brief Durable automation-lane state before a modulation bake prepares it.
 *
 * Lane creation, retyping and visibility changes happen while the bake range
 * is being prepared. Keeping that state with the bake command makes the whole
 * modulation -> automation transition one undoable operation.
 */
struct BakeAutomationLaneState {
    bool captured = false;
    bool laneExisted = false;
    AutomationLaneInfo lane;
    std::vector<AutomationClipInfo> clips;
};

/** Capture the target lane before bake preparation mutates or creates it. */
BakeAutomationLaneState captureBakeAutomationLaneState(const AutomationTarget& target);

/** Roll back lane preparation when a bake cannot be completed. */
void restoreBakeAutomationLaneState(AutomationLaneId preparedLaneId,
                                    const BakeAutomationLaneState& state);

/** @brief Add an automation point to a lane or a clip. */
class AddAutomationPointCommand : public AutomationEditCommand {
  public:
    AddAutomationPointCommand(AutomationLaneId laneId, AutomationClipId clipId, double beatPosition,
                              double value,
                              AutomationCurveType curveType = AutomationCurveType::Linear)
        : laneId_(laneId),
          clipId_(clipId),
          beatPosition_(beatPosition),
          value_(value),
          curveType_(curveType),
          isClip_(clipId != INVALID_AUTOMATION_CLIP_ID) {}

    juce::String getDescription() const override {
        return "Add Automation Point";
    }

    /// Valid after execute() has run. INVALID_AUTOMATION_POINT_ID otherwise.
    AutomationPointId getAddedPointId() const {
        return addedPointId_;
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;

    AutomationLaneId laneId_;
    AutomationClipId clipId_;
    double beatPosition_;
    double value_;
    AutomationCurveType curveType_;
    bool isClip_;
    AutomationPointId addedPointId_ = INVALID_AUTOMATION_POINT_ID;
};

/** @brief The point of a lane or a clip that a point command edits. */
class AutomationPointCommand : public AutomationEditCommand {
  protected:
    AutomationPointCommand(AutomationLaneId laneId, AutomationClipId clipId,
                           AutomationPointId pointId)
        : laneId_(laneId),
          clipId_(clipId),
          pointId_(pointId),
          isClip_(clipId != INVALID_AUTOMATION_CLIP_ID) {}

    void watch(AutomationStateCapture& states) override;
    /// A drag of the same point merges into one step.
    bool samePoint(const AutomationPointCommand& other) const {
        return other.pointId_ == pointId_ && other.laneId_ == laneId_ && other.clipId_ == clipId_;
    }

    AutomationLaneId laneId_;
    AutomationClipId clipId_;
    AutomationPointId pointId_;
    bool isClip_;
};

/** @brief Delete an automation point from a lane or a clip. */
class DeleteAutomationPointCommand : public AutomationPointCommand {
  public:
    DeleteAutomationPointCommand(AutomationLaneId laneId, AutomationClipId clipId,
                                 AutomationPointId pointId)
        : AutomationPointCommand(laneId, clipId, pointId) {}

    juce::String getDescription() const override {
        return "Delete Automation Point";
    }

  private:
    void apply() override;
};

/** @brief Move an automation point; a drag merges into one step. */
class MoveAutomationPointCommand : public AutomationPointCommand {
  public:
    MoveAutomationPointCommand(AutomationLaneId laneId, AutomationClipId clipId,
                               AutomationPointId pointId, double newBeatPosition, double newValue)
        : AutomationPointCommand(laneId, clipId, pointId),
          newBeatPosition_(newBeatPosition),
          newValue_(newValue) {}

    juce::String getDescription() const override {
        return "Move Automation Point";
    }
    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* o = dynamic_cast<const MoveAutomationPointCommand*>(other);
        return o != nullptr && samePoint(*o);
    }

  private:
    void apply() override;

    double newBeatPosition_, newValue_;
};

/** @brief Set a point's tension; a drag merges into one step. */
class SetAutomationPointTensionCommand : public AutomationPointCommand {
  public:
    SetAutomationPointTensionCommand(AutomationLaneId laneId, AutomationClipId clipId,
                                     AutomationPointId pointId, double newTension)
        : AutomationPointCommand(laneId, clipId, pointId), newTension_(newTension) {}

    juce::String getDescription() const override {
        return "Set Automation Tension";
    }
    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* o = dynamic_cast<const SetAutomationPointTensionCommand*>(other);
        return o != nullptr && samePoint(*o);
    }

  private:
    void apply() override;

    double newTension_;
};

/** @brief Set a point's bezier handles; a drag merges into one step. */
class SetAutomationPointHandlesCommand : public AutomationPointCommand {
  public:
    SetAutomationPointHandlesCommand(AutomationLaneId laneId, AutomationClipId clipId,
                                     AutomationPointId pointId, const BezierHandle& newInHandle,
                                     const BezierHandle& newOutHandle)
        : AutomationPointCommand(laneId, clipId, pointId),
          newInHandle_(newInHandle),
          newOutHandle_(newOutHandle) {}

    juce::String getDescription() const override {
        return "Set Automation Handles";
    }
    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* o = dynamic_cast<const SetAutomationPointHandlesCommand*>(other);
        return o != nullptr && samePoint(*o);
    }

  private:
    void apply() override;

    BezierHandle newInHandle_, newOutHandle_;
};

/** @brief Set a point's curve type. */
class SetAutomationPointCurveTypeCommand : public AutomationPointCommand {
  public:
    SetAutomationPointCurveTypeCommand(AutomationLaneId laneId, AutomationClipId clipId,
                                       AutomationPointId pointId, AutomationCurveType newCurveType)
        : AutomationPointCommand(laneId, clipId, pointId), newCurveType_(newCurveType) {}

    juce::String getDescription() const override {
        return "Set Automation Curve Type";
    }

  private:
    void apply() override;

    AutomationCurveType newCurveType_;
};

/** @brief Create the automation lane of a target (#3526). */
class CreateAutomationLaneCommand : public AutomationEditCommand {
  public:
    CreateAutomationLaneCommand(AutomationTarget target, AutomationLaneType type)
        : target_(std::move(target)), type_(type) {}

    juce::String getDescription() const override {
        return "Create Automation Lane";
    }
    AutomationLaneId getCreatedLaneId() const {
        return createdLaneId_;
    }

  private:
    void watch(AutomationStateCapture& /*states*/) override {}
    void apply() override;

    AutomationTarget target_;
    AutomationLaneType type_;
    AutomationLaneId createdLaneId_ = INVALID_AUTOMATION_LANE_ID;
};

/** @brief Delete an automation lane with its clips. */
class DeleteAutomationLaneCommand : public AutomationEditCommand {
  public:
    explicit DeleteAutomationLaneCommand(AutomationLaneId laneId) : laneId_(laneId) {}

    juce::String getDescription() const override {
        return "Delete Automation Lane";
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;

    AutomationLaneId laneId_;
};

/** @brief Turn a curve lane into a clip lane, or back. */
class ConvertAutomationLaneTypeCommand : public AutomationEditCommand {
  public:
    explicit ConvertAutomationLaneTypeCommand(AutomationLaneId laneId,
                                              double clipMinLengthBeats = 4.0);

    juce::String getDescription() const override {
        return toClips_ ? "Convert Lane to Clips" : "Convert Lane to Curve";
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;

    AutomationLaneId laneId_;
    double clipMinLengthBeats_ = 4.0;
    bool exists_ = false;
    bool toClips_ = false;
};

/** @brief Create an automation clip, seeded at the target's current value. */
class CreateAutomationClipCommand : public AutomationEditCommand {
  public:
    CreateAutomationClipCommand(AutomationLaneId laneId, double startBeats, double lengthBeats)
        : laneId_(laneId), startBeats_(startBeats), lengthBeats_(lengthBeats) {}

    juce::String getDescription() const override {
        return "Create Automation Clip";
    }

    AutomationClipId getCreatedClipId() const {
        return createdClipId_;
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;

    AutomationLaneId laneId_;
    double startBeats_, lengthBeats_;
    AutomationClipId createdClipId_ = INVALID_AUTOMATION_CLIP_ID;
};

/** @brief An edit of one automation clip, which watches the lane it is on. */
class AutomationClipCommand : public AutomationEditCommand {
  protected:
    explicit AutomationClipCommand(AutomationClipId clipId) : clipId_(clipId) {}

    void watch(AutomationStateCapture& states) override {
        states.watchClipLane(clipId_);
    }

    AutomationClipId clipId_;
};

/** @brief Delete an automation clip. */
class DeleteAutomationClipCommand : public AutomationClipCommand {
  public:
    explicit DeleteAutomationClipCommand(AutomationClipId clipId) : AutomationClipCommand(clipId) {}

    juce::String getDescription() const override {
        return "Delete Automation Clip";
    }

  private:
    void apply() override;
};

/** @brief Move an automation clip; a drag merges into one step. */
class MoveAutomationClipCommand : public AutomationClipCommand {
  public:
    MoveAutomationClipCommand(AutomationClipId clipId, double newStartBeats)
        : AutomationClipCommand(clipId), newStartBeats_(newStartBeats) {}

    juce::String getDescription() const override {
        return "Move Automation Clip";
    }
    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* o = dynamic_cast<const MoveAutomationClipCommand*>(other);
        return o != nullptr && o->clipId_ == clipId_;
    }

  private:
    void apply() override;

    double newStartBeats_;
};

/** @brief Rename an automation clip. */
class RenameAutomationClipCommand : public AutomationClipCommand {
  public:
    RenameAutomationClipCommand(AutomationClipId clipId, juce::String newName)
        : AutomationClipCommand(clipId), newName_(std::move(newName)) {}

    juce::String getDescription() const override {
        return "Rename Automation Clip";
    }

  private:
    void apply() override;

    juce::String newName_;
};

/** @brief Set an automation clip's colour. */
class SetAutomationClipColourCommand : public AutomationClipCommand {
  public:
    SetAutomationClipColourCommand(AutomationClipId clipId, juce::Colour newColour)
        : AutomationClipCommand(clipId), newColour_(newColour) {}

    juce::String getDescription() const override {
        return "Set Automation Clip Colour";
    }

  private:
    void apply() override;

    juce::Colour newColour_;
};

/** @brief Resize an automation clip from either edge; a drag merges into one step. */
class ResizeAutomationClipCommand : public AutomationClipCommand {
  public:
    ResizeAutomationClipCommand(AutomationClipId clipId, double newLengthBeats, bool fromStart)
        : AutomationClipCommand(clipId), newLengthBeats_(newLengthBeats), fromStart_(fromStart) {}

    juce::String getDescription() const override {
        return "Resize Automation Clip";
    }
    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* o = dynamic_cast<const ResizeAutomationClipCommand*>(other);
        return o != nullptr && o->clipId_ == clipId_ && o->fromStart_ == fromStart_;
    }

  private:
    void apply() override;

    double newLengthBeats_;
    bool fromStart_;
};

/** @brief Duplicate an automation clip on its lane. */
class DuplicateAutomationClipCommand : public AutomationClipCommand {
  public:
    explicit DuplicateAutomationClipCommand(AutomationClipId sourceClipId)
        : AutomationClipCommand(sourceClipId) {}

    juce::String getDescription() const override {
        return "Duplicate Automation Clip";
    }

    AutomationClipId getCreatedClipId() const {
        return createdClipId_;
    }

  private:
    void apply() override;

    AutomationClipId createdClipId_ = INVALID_AUTOMATION_CLIP_ID;
};

/** @brief Set an automation clip's name, colour, loop and, optionally, its points. */
class UpdateAutomationClipCommand : public AutomationClipCommand {
  public:
    UpdateAutomationClipCommand(AutomationClipId clipId, AutomationClipInfo desired,
                                bool replacePoints)
        : AutomationClipCommand(clipId),
          desired_(std::move(desired)),
          replacePoints_(replacePoints) {}

    juce::String getDescription() const override {
        return "Update Automation Clip";
    }
    bool didApply() const {
        return applied_;
    }

  private:
    void apply() override;

    AutomationClipInfo desired_;
    bool replacePoints_ = false;
    bool applied_ = false;
};

/**
 * @brief Bake modulation into an absolute lane (issue #162).
 *
 * Replaces the lane's points inside [startBeat, endBeat] with the baked
 * points (sampled from the parameter's LFO links by ModulationBaker) and
 * disables the baked mod links so the modulation isn't applied twice on top
 * of its own bake. Undo restores the original points (ids preserved) and
 * re-enables exactly the links this command disabled.
 */
class BakeModulationCommand : public AutomationEditCommand {
  public:
    /** Identifies one mod link to disable after the bake. */
    struct ModLinkRef {
        ChainNodePath path;  // Scope that owns the mod (device / rack / track)
        int modIndex = -1;
        ControlTarget target;  // The baked parameter
    };

    BakeModulationCommand(AutomationLaneId laneId, double startBeat, double endBeat,
                          std::vector<AutomationPoint> bakedPoints,
                          std::vector<ModLinkRef> linksToDisable,
                          BakeAutomationLaneState previousLaneState = {})
        : laneId_(laneId),
          startBeat_(startBeat),
          endBeat_(endBeat),
          bakedPoints_(std::move(bakedPoints)),
          linksToDisable_(std::move(linksToDisable)),
          previousLaneState_(std::move(previousLaneState)) {}

    juce::String getDescription() const override {
        return "Bake Modulation to Automation";
    }
    /// The lane's states, then the links the bake turned off (#3526).
    std::optional<EditForm> editForm() const override;

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;
    void revert() override;
    bool changesOnlyAutomation() const override {
        return false;
    }

    AutomationLaneId laneId_;
    double startBeat_, endBeat_;
    std::vector<AutomationPoint> bakedPoints_;    // id-less template points
    std::vector<AutomationPoint> removedPoints_;  // originals in range, ids preserved
    std::vector<ModLinkRef> linksToDisable_;
    std::vector<ModLinkRef> disabledLinks_;  // links actually flipped off by execute()
    std::vector<ModLinkRef> bakedLinks_;     // the links the first run turned off
    bool previousLaneDisabled_ = false;
    bool capturedLaneAuthority_ = false;
    BakeAutomationLaneState previousLaneState_;
    BakeAutomationLaneState preparedLaneState_;
};

/**
 * @brief Bake modulation into a new automation clip (clip-based lanes).
 *
 * The clip spans [startBeat, endBeat) with the baked points converted to
 * clip-local beats, and is moved to the FRONT of the lane's clipIds so it
 * wins playback over any overlapping clip (first-in-clipIds rule). With
 * loopLengthBeats > 0 the points cover only the first cycle and the clip
 * loops that cycle across its length (an LFO is cycle-periodic, so one
 * baked cycle looped IS the signal). Undo deletes the clip and re-enables
 * the baked links.
 */
class BakeModulationToClipCommand : public AutomationEditCommand {
  public:
    using ModLinkRef = BakeModulationCommand::ModLinkRef;

    BakeModulationToClipCommand(AutomationLaneId laneId, double startBeat, double endBeat,
                                std::vector<AutomationPoint> bakedPoints,
                                std::vector<ModLinkRef> linksToDisable,
                                double loopLengthBeats = 0.0,
                                BakeAutomationLaneState previousLaneState = {})
        : laneId_(laneId),
          startBeat_(startBeat),
          endBeat_(endBeat),
          loopLengthBeats_(loopLengthBeats),
          bakedPoints_(std::move(bakedPoints)),
          linksToDisable_(std::move(linksToDisable)),
          previousLaneState_(std::move(previousLaneState)) {}

    juce::String getDescription() const override {
        return "Bake Modulation to Automation Clip";
    }
    std::optional<EditForm> editForm() const override;

    /// Valid after execute() has run.
    AutomationClipId getCreatedClipId() const {
        return createdClipId_;
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;
    void revert() override;
    bool changesOnlyAutomation() const override {
        return false;
    }

    AutomationLaneId laneId_;
    double startBeat_, endBeat_;
    double loopLengthBeats_ = 0.0;              // > 0: loop one baked cycle
    std::vector<AutomationPoint> bakedPoints_;  // id-less, timeline beats
    std::vector<ModLinkRef> linksToDisable_;
    std::vector<ModLinkRef> disabledLinks_;  // links actually flipped off by execute()
    std::vector<ModLinkRef> bakedLinks_;     // the links the first run turned off
    AutomationClipId createdClipId_ = INVALID_AUTOMATION_CLIP_ID;
    bool previousLaneDisabled_ = false;
    bool capturedLaneAuthority_ = false;
    BakeAutomationLaneState previousLaneState_;
    BakeAutomationLaneState preparedLaneState_;
};

/** @brief Copy the points of a time range to another place on the lanes it covers. */
class DuplicateAutomationTimeSelectionCommand : public AutomationEditCommand {
  public:
    DuplicateAutomationTimeSelectionCommand(double startBeat, double endBeat,
                                            std::vector<TrackId> trackIds = {},
                                            double destinationStartBeat = -1.0,
                                            std::vector<AutomationLaneId> laneIds = {})
        : startBeat_(startBeat),
          endBeat_(endBeat),
          destinationStartBeat_(destinationStartBeat >= 0.0 ? destinationStartBeat : endBeat),
          trackIds_(std::move(trackIds)),
          laneIds_(std::move(laneIds)) {}

    juce::String getDescription() const override {
        return "Duplicate Automation";
    }
    bool canDuplicatePoints() const;
    bool hasDuplicatedPoints() const {
        return duplicated_;
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;
    bool shouldDuplicateLane(const AutomationLaneInfo& lane) const;

    double startBeat_ = 0.0;
    double endBeat_ = 0.0;
    double destinationStartBeat_ = 0.0;
    std::vector<TrackId> trackIds_;
    std::vector<AutomationLaneId> laneIds_;
    bool duplicated_ = false;
};

/** @brief Shift the points after a beat right, on the lanes an insert-time covers. */
class InsertTimeAutomationCommand : public AutomationEditCommand {
  public:
    InsertTimeAutomationCommand(double insertBeat, double durationBeats,
                                std::vector<TrackId> trackIds = {},
                                std::vector<AutomationLaneId> laneIds = {})
        : insertBeat_(insertBeat),
          durationBeats_(durationBeats),
          trackIds_(std::move(trackIds)),
          laneIds_(std::move(laneIds)) {}

    juce::String getDescription() const override {
        return "Insert Time (Automation)";
    }
    bool canShiftPoints() const;

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;
    bool shouldShiftLane(const AutomationLaneInfo& lane) const;

    double insertBeat_ = 0.0;
    double durationBeats_ = 0.0;
    std::vector<TrackId> trackIds_;
    std::vector<AutomationLaneId> laneIds_;
};

/** @brief Replace every point of a curve lane. */
class SetAutomationLanePointsCommand : public AutomationEditCommand {
  public:
    SetAutomationLanePointsCommand(AutomationLaneId laneId, std::vector<AutomationPoint> points)
        : laneId_(laneId), points_(std::move(points)) {}

    juce::String getDescription() const override {
        return "Set Automation Points";
    }

    bool didApply() const {
        return applied_;
    }

  private:
    void watch(AutomationStateCapture& states) override {
        states.watchLane(laneId_);
    }
    void apply() override;

    AutomationLaneId laneId_;
    std::vector<AutomationPoint> points_;
    bool applied_ = false;
};

/** @brief Set automation lanes to given states and delete others, as one undo step (#3526). */
class ApplyAutomationStatesCommand : public AutomationEditCommand {
  public:
    ApplyAutomationStatesCommand(std::vector<AutomationLaneState> lanes,
                                 std::vector<AutomationLaneId> remove)
        : lanes_(std::move(lanes)), remove_(std::move(remove)) {}

    juce::String getDescription() const override {
        return "Apply Automation States";
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;

    std::vector<AutomationLaneState> lanes_;
    std::vector<AutomationLaneId> remove_;
};

/** @brief Turn modulator links on or off, as one undo step (#3526). */
class SetModLinksEnabledCommand : public UndoableCommand {
  public:
    using ModLinkRef = BakeModulationCommand::ModLinkRef;

    SetModLinksEnabledCommand(std::vector<ModLinkRef> links, bool enabled)
        : links_(std::move(links)), enabled_(enabled) {}

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return enabled_ ? "Enable Modulation Links" : "Disable Modulation Links";
    }
    std::optional<EditForm> editForm() const override;

  private:
    std::vector<ModLinkRef> links_;
    bool enabled_;
    std::vector<ModLinkRef> changed_;
};

}  // namespace magda
