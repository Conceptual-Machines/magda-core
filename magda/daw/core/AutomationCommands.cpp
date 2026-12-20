// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AutomationCommands.hpp"

#include <algorithm>
#include <ranges>

#include "../project/serialization/ProjectSerializer.hpp"
#include "LinkModeManager.hpp"
#include "RestoreCommands.hpp"
#include "TrackManager.hpp"

namespace magda {
namespace {

bool pointIsInDuplicateRange(double beatPosition, double startBeat, double endBeat) {
    constexpr double epsilon = 1.0e-9;
    return beatPosition >= startBeat - epsilon && beatPosition <= endBeat + epsilon;
}

}  // namespace

void AddAutomationPointCommand::watch(AutomationStateCapture& states) {
    states.watchLane(laneId_);
    if (isClip_)
        states.watchClipLane(clipId_);
}

void AddAutomationPointCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    if (isClip_)
        addedPointId_ = mgr.addPointToClip(clipId_, beatPosition_, value_, curveType_);
    else
        addedPointId_ = mgr.addPoint(laneId_, beatPosition_, value_, curveType_);
}

void AutomationPointCommand::watch(AutomationStateCapture& states) {
    states.watchLane(laneId_);
    if (isClip_)
        states.watchClipLane(clipId_);
}

void DeleteAutomationPointCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    if (isClip_)
        mgr.deletePointFromClip(clipId_, pointId_);
    else
        mgr.deletePoint(laneId_, pointId_);
}

void MoveAutomationPointCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    if (isClip_)
        mgr.movePointInClip(clipId_, pointId_, newBeatPosition_, newValue_);
    else
        mgr.movePoint(laneId_, pointId_, newBeatPosition_, newValue_);
}

void SetAutomationPointTensionCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    if (isClip_)
        mgr.setPointTensionInClip(clipId_, pointId_, newTension_);
    else
        mgr.setPointTension(laneId_, pointId_, newTension_);
}

void SetAutomationPointHandlesCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    if (isClip_)
        mgr.setPointHandlesInClip(clipId_, pointId_, newInHandle_, newOutHandle_);
    else
        mgr.setPointHandles(laneId_, pointId_, newInHandle_, newOutHandle_);
}

void SetAutomationPointCurveTypeCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    if (isClip_)
        mgr.setPointCurveTypeInClip(clipId_, pointId_, newCurveType_);
    else
        mgr.setPointCurveType(laneId_, pointId_, newCurveType_);
}

void CreateAutomationLaneCommand::apply() {
    createdLaneId_ = AutomationManager::getInstance().createLane(target_, type_);
    states().watchLane(createdLaneId_);
}

void DeleteAutomationLaneCommand::watch(AutomationStateCapture& states) {
    states.watchLane(laneId_);
}

void DeleteAutomationLaneCommand::apply() {
    AutomationManager::getInstance().deleteLane(laneId_);
}

ConvertAutomationLaneTypeCommand::ConvertAutomationLaneTypeCommand(AutomationLaneId laneId,
                                                                   double clipMinLengthBeats)
    : laneId_(laneId), clipMinLengthBeats_(clipMinLengthBeats) {
    if (const auto* lane = AutomationManager::getInstance().getLane(laneId_)) {
        exists_ = true;
        toClips_ = lane->isAbsolute();
    }
}

void ConvertAutomationLaneTypeCommand::watch(AutomationStateCapture& states) {
    states.watchLane(laneId_);
}

void ConvertAutomationLaneTypeCommand::apply() {
    if (!exists_)
        return;
    auto& mgr = AutomationManager::getInstance();
    if (toClips_)
        mgr.convertLaneToClipBased(laneId_, clipMinLengthBeats_);
    else
        mgr.convertLaneToAbsolute(laneId_);
}

void CreateAutomationClipCommand::watch(AutomationStateCapture& states) {
    states.watchLane(laneId_);
}

void CreateAutomationClipCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    createdClipId_ = mgr.createClip(laneId_, startBeats_, lengthBeats_);
    if (createdClipId_ == INVALID_AUTOMATION_CLIP_ID)
        return;

    // Seed a straight line across the clip at the target's current value, so
    // a freshly drawn clip starts as "hold what the parameter is now"
    // instead of empty. Model-level createClip stays a bare primitive.
    double seedValue = 0.5;
    if (const auto* lane = mgr.getLane(laneId_)) {
        if (auto current = mgr.getCurrentTargetValue(lane->target))
            seedValue = juce::jlimit(0.0, 1.0, *current);
    }
    mgr.addPointToClip(createdClipId_, 0.0, seedValue);
    mgr.addPointToClip(createdClipId_, lengthBeats_, seedValue);
}

void DeleteAutomationClipCommand::apply() {
    AutomationManager::getInstance().deleteClip(clipId_);
}

void MoveAutomationClipCommand::apply() {
    AutomationManager::getInstance().moveClip(clipId_, newStartBeats_);
}

void RenameAutomationClipCommand::apply() {
    AutomationManager::getInstance().setClipName(clipId_, newName_);
}

void SetAutomationClipColourCommand::apply() {
    AutomationManager::getInstance().setClipColour(clipId_, newColour_);
}

void ResizeAutomationClipCommand::apply() {
    AutomationManager::getInstance().resizeClip(clipId_, newLengthBeats_, fromStart_);
}

void DuplicateAutomationClipCommand::apply() {
    createdClipId_ = AutomationManager::getInstance().duplicateClip(clipId_);
}

void UpdateAutomationClipCommand::apply() {
    auto& manager = AutomationManager::getInstance();
    if (manager.getClip(clipId_) == nullptr)
        return;
    AutomationManager::BatchScope batch;
    manager.setClipName(clipId_, desired_.name);
    manager.setClipColour(clipId_, desired_.colour);
    manager.setClipLooping(clipId_, desired_.looping);
    manager.setClipLoopLength(clipId_, desired_.loopLengthBeats);
    if (replacePoints_)
        manager.setClipPoints(clipId_, desired_.points);
    applied_ = true;
}

bool DuplicateAutomationTimeSelectionCommand::shouldDuplicateLane(
    const AutomationLaneInfo& lane) const {
    if (!lane.visible || !lane.isAbsolute())
        return false;
    // Global tempo ripple is handled separately from track-scoped automation.
    if (lane.target.kind == ControlTarget::Kind::Tempo && laneIds_.empty())
        return false;
    if (!laneIds_.empty()) {
        return std::ranges::find(laneIds_, lane.id) != laneIds_.end();
    }
    if (trackIds_.empty())
        return true;
    return std::ranges::find(trackIds_, lane.target.devicePath.trackId) != trackIds_.end();
}

// ============================================================================
// BakeModulationCommand
// ============================================================================

namespace {

std::vector<AutomationClipInfo> clipsForLane(const AutomationManager& manager,
                                             const AutomationLaneInfo& lane) {
    std::vector<AutomationClipInfo> clips;
    clips.reserve(lane.clipIds.size());
    for (const auto clipId : lane.clipIds) {
        if (const auto* clip = manager.getClip(clipId))
            clips.push_back(*clip);
    }
    return clips;
}

void restoreBakeLaneState(const BakeAutomationLaneState& state) {
    if (!state.captured || !state.laneExisted)
        return;

    auto& manager = AutomationManager::getInstance();
    if (manager.getLane(state.lane.id) != nullptr) {
        manager.restoreLaneState(state.lane, state.clips);
        return;
    }

    auto lane = state.lane;
    manager.restoreLane(lane);
    for (auto clip : state.clips)
        manager.restoreClip(clip);
}

bool prepareBakeLaneForExecute(AutomationLaneId laneId, AutomationLaneType expectedType,
                               const BakeAutomationLaneState& previousState,
                               BakeAutomationLaneState& preparedState) {
    auto& manager = AutomationManager::getInstance();

    if (previousState.captured && preparedState.captured) {
        restoreBakeLaneState(preparedState);
    } else if (previousState.captured) {
        const auto* lane = manager.getLane(laneId);
        if (lane == nullptr || lane->type != expectedType)
            return false;
        preparedState.captured = true;
        preparedState.laneExisted = true;
        preparedState.lane = *lane;
        preparedState.lane.authorityState =
            automationAuthorityForPersistence(preparedState.lane.authorityState);
        preparedState.clips = clipsForLane(manager, *lane);
    }

    const auto* lane = manager.getLane(laneId);
    return lane != nullptr && lane->type == expectedType;
}

void activateBakedLane(AutomationLaneId laneId) {
    auto& manager = AutomationManager::getInstance();
    const auto* lane = manager.getLane(laneId);
    if (lane == nullptr)
        return;

    const auto target = lane->target;
    manager.setTargetUserTouched(target, false);
    manager.endTargetGesture(target);
    manager.clearTouchBaseline(target);
    manager.setLaneEnabled(laneId, true);
    // setLaneEnabled is intentionally a no-op when already Reading. Still
    // notify controls after clearing stale gesture bookkeeping.
    manager.invalidateLane(laneId);
}

/** Flip off the given links; returns the ones that were actually enabled. */
std::vector<BakeModulationCommand::ModLinkRef> disableModLinks(
    const std::vector<BakeModulationCommand::ModLinkRef>& refs) {
    auto& trackMgr = TrackManager::getInstance();
    const auto& constTrackMgr = trackMgr;
    std::vector<BakeModulationCommand::ModLinkRef> disabled;
    for (const auto& ref : refs) {
        const auto node = constTrackMgr.resolveChainNode(ref.path);
        if (!node.valid() || ref.modIndex < 0 ||
            ref.modIndex >= static_cast<int>(node.mods->size()))
            continue;
        const auto* link = (*node.mods)[static_cast<size_t>(ref.modIndex)].getLink(ref.target);
        if (link == nullptr || !link->enabled)
            continue;
        trackMgr.setModLinkEnabled(ref.path, ref.modIndex, ref.target, false);
        disabled.push_back(ref);
    }
    return disabled;
}

void enableModLinks(const std::vector<BakeModulationCommand::ModLinkRef>& refs) {
    auto& trackMgr = TrackManager::getInstance();
    for (const auto& ref : refs)
        trackMgr.setModLinkEnabled(ref.path, ref.modIndex, ref.target, true);
}

}  // namespace

BakeAutomationLaneState captureBakeAutomationLaneState(const AutomationTarget& target) {
    BakeAutomationLaneState state;
    state.captured = true;

    const auto& manager = AutomationManager::getInstance();
    const auto laneId = manager.getLaneForTarget(target);
    const auto* lane = manager.getLane(laneId);
    if (lane == nullptr)
        return state;

    state.laneExisted = true;
    state.lane = *lane;
    // A popup-menu command must never restore a half-finished mouse gesture.
    state.lane.authorityState = automationAuthorityForPersistence(state.lane.authorityState);
    state.clips = clipsForLane(manager, *lane);
    return state;
}

void restoreBakeAutomationLaneState(AutomationLaneId preparedLaneId,
                                    const BakeAutomationLaneState& state) {
    if (!state.captured)
        return;
    if (state.laneExisted)
        restoreBakeLaneState(state);
    else
        AutomationManager::getInstance().deleteLane(preparedLaneId);
}

namespace {

/// Set the links of @p links on or off, as one mods.setLinksEnabled call (#3526).
EditOperation linksOperation(const std::vector<BakeModulationCommand::ModLinkRef>& links,
                             bool enabled) {
    juce::Array<juce::var> items;
    for (const auto& link : links)
        items.add(
            editParams({{"ownerPath", devicePathParam(link.path)},
                        {"modIndex", link.modIndex},
                        {"target", ProjectSerializer::serializeAutomationTarget(link.target)}}));
    return {"mods.setLinksEnabled", editParams({{"links", items}, {"enabled", enabled}})};
}

/// A bake's lane before it ran, when the bake prepared or created the lane first.
void watchBakeLane(AutomationStateCapture& states, AutomationLaneId laneId,
                   const BakeAutomationLaneState& previous) {
    states.watchLane(laneId);
    if (!previous.captured)
        return;
    std::vector<AutomationLaneState> before;
    if (previous.laneExisted) {
        const auto now = readAutomationLane(laneId);
        before.push_back({previous.lane, previous.clips, now ? now->index : 0});
    }
    states.setBefore(std::move(before));
}

std::optional<EditForm> withLinks(std::optional<EditForm> form,
                                  const std::vector<BakeModulationCommand::ModLinkRef>& links) {
    if (form && !links.empty())
        form->append({{linksOperation(links, false)}, {linksOperation(links, true)}});
    return form;
}

}  // namespace

void BakeModulationCommand::watch(AutomationStateCapture& states) {
    watchBakeLane(states, laneId_, previousLaneState_);
}

std::optional<EditForm> BakeModulationCommand::editForm() const {
    return withLinks(AutomationEditCommand::editForm(), bakedLinks_);
}

void BakeModulationCommand::apply() {
    auto& autoMgr = AutomationManager::getInstance();
    if (!prepareBakeLaneForExecute(laneId_, AutomationLaneType::Absolute, previousLaneState_,
                                   preparedLaneState_))
        return;

    const auto* lane = autoMgr.getLane(laneId_);

    if (!capturedLaneAuthority_) {
        previousLaneDisabled_ = isAutomationPersistentlyDisabled(lane->authorityState);
        capturedLaneAuthority_ = true;
    }
    // Baking is a terminal action for the current modulation-linking gesture.
    // Keeping the transient mode alive leaves its banner and overlays active
    // even though the source link is about to be disabled.
    LinkModeManager::getInstance().exitAllLinkModes();
    removedPoints_ = autoMgr.replacePointsInRange(laneId_, startBeat_, endBeat_, bakedPoints_);
    disabledLinks_ = disableModLinks(linksToDisable_);
    if (bakedLinks_.empty())
        bakedLinks_ = disabledLinks_;
    // A bake replaces the source modulation with automation, so the resulting
    // lane must enter Reading even if it was explicitly disabled beforehand.
    activateBakedLane(laneId_);
}

void BakeModulationCommand::revert() {
    if (previousLaneState_.captured) {
        restoreBakeAutomationLaneState(laneId_, previousLaneState_);
    } else {
        AutomationManager::getInstance().replacePointsInRange(laneId_, startBeat_, endBeat_,
                                                              removedPoints_);
        if (capturedLaneAuthority_)
            AutomationManager::getInstance().setLaneEnabled(laneId_, !previousLaneDisabled_);
    }
    enableModLinks(disabledLinks_);
    disabledLinks_.clear();
}

void BakeModulationToClipCommand::watch(AutomationStateCapture& states) {
    watchBakeLane(states, laneId_, previousLaneState_);
}

std::optional<EditForm> BakeModulationToClipCommand::editForm() const {
    return withLinks(AutomationEditCommand::editForm(), bakedLinks_);
}

void BakeModulationToClipCommand::apply() {
    auto& autoMgr = AutomationManager::getInstance();
    if (endBeat_ <= startBeat_ ||
        !prepareBakeLaneForExecute(laneId_, AutomationLaneType::ClipBased, previousLaneState_,
                                   preparedLaneState_))
        return;

    const auto* lane = autoMgr.getLane(laneId_);

    if (!capturedLaneAuthority_) {
        previousLaneDisabled_ = isAutomationPersistentlyDisabled(lane->authorityState);
        capturedLaneAuthority_ = true;
    }

    createdClipId_ = autoMgr.createClip(laneId_, startBeat_, endBeat_ - startBeat_);
    if (createdClipId_ == INVALID_AUTOMATION_CLIP_ID) {
        restoreBakeAutomationLaneState(laneId_, previousLaneState_);
        return;
    }

    LinkModeManager::getInstance().exitAllLinkModes();
    auto localPoints = bakedPoints_;
    for (auto& point : localPoints)
        point.beatPosition -= startBeat_;
    autoMgr.setClipPoints(createdClipId_, std::move(localPoints));
    if (loopLengthBeats_ > 0.0) {
        autoMgr.setClipLooping(createdClipId_, true);
        autoMgr.setClipLoopLength(createdClipId_, loopLengthBeats_);
    }
    autoMgr.moveClipToFront(createdClipId_);

    disabledLinks_ = disableModLinks(linksToDisable_);
    if (bakedLinks_.empty())
        bakedLinks_ = disabledLinks_;
    activateBakedLane(laneId_);
}

void BakeModulationToClipCommand::revert() {
    if (previousLaneState_.captured) {
        restoreBakeAutomationLaneState(laneId_, previousLaneState_);
        createdClipId_ = INVALID_AUTOMATION_CLIP_ID;
    } else if (createdClipId_ != INVALID_AUTOMATION_CLIP_ID) {
        AutomationManager::getInstance().deleteClip(createdClipId_);
        createdClipId_ = INVALID_AUTOMATION_CLIP_ID;
        if (capturedLaneAuthority_)
            AutomationManager::getInstance().setLaneEnabled(laneId_, !previousLaneDisabled_);
    }
    enableModLinks(disabledLinks_);
    disabledLinks_.clear();
}

bool DuplicateAutomationTimeSelectionCommand::canDuplicatePoints() const {
    if (endBeat_ <= startBeat_)
        return false;

    const auto& mgr = AutomationManager::getInstance();
    const auto laneHasPointInRange = [&](const AutomationLaneInfo& lane) {
        if (!shouldDuplicateLane(lane))
            return false;
        const auto inRange = [&](const AutomationPoint& point) {
            return pointIsInDuplicateRange(point.beatPosition, startBeat_, endBeat_);
        };
        return std::ranges::any_of(lane.absolutePoints, inRange);
    };
    return std::ranges::any_of(mgr.getLanes(), laneHasPointInRange);
}

void DuplicateAutomationTimeSelectionCommand::watch(AutomationStateCapture& states) {
    for (const auto& lane : AutomationManager::getInstance().getLanes())
        if (shouldDuplicateLane(lane))
            states.watchLane(lane.id);
}

void DuplicateAutomationTimeSelectionCommand::apply() {
    const double duration = endBeat_ - startBeat_;
    if (duration <= 0.0)
        return;

    auto& mgr = AutomationManager::getInstance();
    std::vector<std::pair<AutomationLaneId, AutomationPoint>> pointsToDuplicate;

    for (const auto& lane : mgr.getLanes()) {
        if (!shouldDuplicateLane(lane))
            continue;

        for (const auto& point : lane.absolutePoints) {
            if (pointIsInDuplicateRange(point.beatPosition, startBeat_, endBeat_)) {
                pointsToDuplicate.emplace_back(lane.id, point);
            }
        }
    }

    if (pointsToDuplicate.empty())
        return;

    AutomationManager::BatchScope batch;

    for (auto [laneId, point] : pointsToDuplicate) {
        const double newBeat = destinationStartBeat_ + (point.beatPosition - startBeat_);
        const auto newId = mgr.addPoint(laneId, newBeat, point.value, point.curveType);
        if (newId == INVALID_AUTOMATION_POINT_ID)
            continue;

        mgr.setPointTension(laneId, newId, point.tension);
        mgr.setPointHandles(laneId, newId, point.inHandle, point.outHandle);
        duplicated_ = true;
    }
}

// ============================================================================
// InsertTimeAutomationCommand
// ============================================================================

bool InsertTimeAutomationCommand::shouldShiftLane(const AutomationLaneInfo& lane) const {
    if (!lane.visible || !lane.isAbsolute())
        return false;
    // Global tempo ripple is handled separately from track-scoped automation.
    if (lane.target.kind == ControlTarget::Kind::Tempo && laneIds_.empty())
        return false;
    if (!laneIds_.empty()) {
        return std::ranges::find(laneIds_, lane.id) != laneIds_.end();
    }
    if (trackIds_.empty())
        return true;
    return std::ranges::find(trackIds_, lane.target.devicePath.trackId) != trackIds_.end();
}

bool InsertTimeAutomationCommand::canShiftPoints() const {
    if (durationBeats_ <= 0.0)
        return false;

    constexpr double epsilon = 1.0e-9;
    const auto& mgr = AutomationManager::getInstance();
    const auto laneHasPointToShift = [&](const AutomationLaneInfo& lane) {
        if (!shouldShiftLane(lane))
            return false;
        const auto afterInsertBeat = [&](const AutomationPoint& point) {
            return point.beatPosition >= insertBeat_ - epsilon;
        };
        return std::ranges::any_of(lane.absolutePoints, afterInsertBeat);
    };
    return std::ranges::any_of(mgr.getLanes(), laneHasPointToShift);
}

void InsertTimeAutomationCommand::watch(AutomationStateCapture& states) {
    for (const auto& lane : AutomationManager::getInstance().getLanes())
        if (shouldShiftLane(lane))
            states.watchLane(lane.id);
}

void InsertTimeAutomationCommand::apply() {
    if (durationBeats_ <= 0.0)
        return;

    constexpr double epsilon = 1.0e-9;
    auto& mgr = AutomationManager::getInstance();

    struct Shift {
        AutomationLaneId laneId;
        AutomationPointId pointId;
        double beat;
        double value;
    };
    std::vector<Shift> shifts;
    for (const auto& lane : mgr.getLanes()) {
        if (!shouldShiftLane(lane))
            continue;
        for (const auto& point : lane.absolutePoints) {
            if (point.beatPosition >= insertBeat_ - epsilon)
                shifts.push_back({lane.id, point.id, point.beatPosition, point.value});
        }
    }
    if (shifts.empty())
        return;

    // Rightmost first, so each destination beat is empty when its point arrives.
    std::ranges::sort(shifts, std::ranges::greater{}, &Shift::beat);
    AutomationManager::BatchScope batch;
    for (const auto& shift : shifts)
        mgr.movePoint(shift.laneId, shift.pointId, shift.beat + durationBeats_, shift.value);
}

void ApplyAutomationStatesCommand::watch(AutomationStateCapture& states) {
    for (const auto& lane : lanes_)
        states.watchLane(lane.lane.id);
    for (const auto id : remove_)
        states.watchLane(id);
}

void ApplyAutomationStatesCommand::apply() {
    applyAutomationStates(lanes_, remove_);
}

void SetModLinksEnabledCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    const auto& constTracks = tracks;
    if (changed_.empty())
        for (const auto& ref : links_)
            if (const auto node = constTracks.resolveChainNode(ref.path);
                node.valid() && ref.modIndex >= 0 &&
                ref.modIndex < static_cast<int>(node.mods->size()))
                if (const auto* link =
                        (*node.mods)[static_cast<size_t>(ref.modIndex)].getLink(ref.target);
                    link != nullptr && link->enabled != enabled_)
                    changed_.push_back(ref);
    for (const auto& ref : changed_)
        tracks.setModLinkEnabled(ref.path, ref.modIndex, ref.target, enabled_);
}

void SetModLinksEnabledCommand::undo() {
    for (const auto& ref : changed_)
        TrackManager::getInstance().setModLinkEnabled(ref.path, ref.modIndex, ref.target,
                                                      !enabled_);
}

std::optional<EditForm> SetModLinksEnabledCommand::editForm() const {
    if (changed_.empty())
        return EditForm{};
    return EditForm{{linksOperation(changed_, enabled_)}, {linksOperation(changed_, !enabled_)}};
}

// ============================================================================
// SetAutomationLanePointsCommand
// ============================================================================

void SetAutomationLanePointsCommand::apply() {
    auto& mgr = AutomationManager::getInstance();
    const auto* lane = mgr.getLane(laneId_);
    if (lane == nullptr || !lane->isAbsolute())
        return;

    // One replacement sorts the lane once; a point at a time sorted it per point (#3744).
    std::vector<AutomationPoint> points;
    points.reserve(points_.size());
    for (const auto& point : points_)
        points.push_back({.beatPosition = point.beatPosition,
                          .value = point.value,
                          .curveType = point.curveType});
    mgr.replaceLanePoints(laneId_, points);

    applied_ = true;
}

}  // namespace magda
