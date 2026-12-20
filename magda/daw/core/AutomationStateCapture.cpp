// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AutomationStateCapture.hpp"

#include <algorithm>
#include <map>

#include "../project/serialization/ProjectSerializer.hpp"
#include "AutomationManager.hpp"

namespace magda {

namespace {

struct Serialized {
    juce::var state;
    juce::String text;
};

juce::var laneStateParam(const AutomationLaneState& state) {
    juce::Array<juce::var> clips;
    for (const auto& clip : state.clips)
        clips.add(ProjectSerializer::serializeAutomationClipInfo(clip));
    return editParams({{"index", state.index},
                       {"lane", ProjectSerializer::serializeAutomationLaneInfo(state.lane)},
                       {"clips", clips}});
}

std::map<AutomationLaneId, Serialized> serialize(const std::vector<AutomationLaneState>& lanes) {
    std::map<AutomationLaneId, Serialized> out;
    for (const auto& lane : lanes) {
        auto state = laneStateParam(lane);
        auto text = juce::JSON::toString(state, true);
        out.emplace(lane.lane.id, Serialized{std::move(state), std::move(text)});
    }
    return out;
}

/// One automation.applyStates call taking @p from to @p to; empty when they match.
std::optional<EditOperation> transition(const std::map<AutomationLaneId, Serialized>& from,
                                        const std::map<AutomationLaneId, Serialized>& to) {
    juce::Array<juce::var> lanes;
    juce::Array<juce::var> remove;
    for (const auto& [id, lane] : to) {
        const auto found = from.find(id);
        if (found == from.end() || found->second.text != lane.text)
            lanes.add(lane.state);
    }
    for (const auto& [id, lane] : from)
        if (!to.contains(id))
            remove.add(id);
    if (lanes.isEmpty() && remove.isEmpty())
        return std::nullopt;
    return EditOperation{"automation.applyStates",
                         editParams({{"lanes", lanes}, {"remove", remove}})};
}

/// Set the lanes of @p to that differ from @p from, and delete the ones @p to lacks.
void restore(const std::vector<AutomationLaneState>& from,
             const std::vector<AutomationLaneState>& to) {
    const auto before = serialize(from);
    std::vector<AutomationLaneState> changed;
    for (const auto& lane : to)
        if (const auto found = before.find(lane.lane.id);
            found == before.end() ||
            found->second.text != juce::JSON::toString(laneStateParam(lane), true))
            changed.push_back(lane);
    std::vector<AutomationLaneId> remove;
    for (const auto& lane : from)
        if (!std::ranges::contains(to, lane.lane.id,
                                   [](const AutomationLaneState& s) { return s.lane.id; }))
            remove.push_back(lane.lane.id);
    applyAutomationStates(changed, remove);
}

}  // namespace

std::optional<AutomationLaneState> readAutomationLane(AutomationLaneId laneId) {
    const auto& manager = AutomationManager::getInstance();
    const auto& lanes = manager.getLanes();
    const auto found = std::ranges::find(lanes, laneId, &AutomationLaneInfo::id);
    if (found == lanes.end())
        return std::nullopt;
    AutomationLaneState state{*found, {}, static_cast<int>(found - lanes.begin())};
    state.lane.authorityState = automationAuthorityForPersistence(state.lane.authorityState);
    for (const auto clipId : found->clipIds)
        if (const auto* clip = manager.getClip(clipId))
            state.clips.push_back(*clip);
    return state;
}

void AutomationStateCapture::watchLane(AutomationLaneId laneId) {
    if (laneId != INVALID_AUTOMATION_LANE_ID && !std::ranges::contains(laneIds_, laneId))
        laneIds_.push_back(laneId);
}

void AutomationStateCapture::watchClipLane(AutomationClipId clipId) {
    if (const auto* clip = AutomationManager::getInstance().getClip(clipId))
        watchLane(clip->laneId);
}

void AutomationStateCapture::watchAll() {
    all_ = true;
}

std::vector<AutomationLaneState> AutomationStateCapture::read() const {
    std::vector<AutomationLaneId> ids = laneIds_;
    if (all_)
        for (const auto& lane : AutomationManager::getInstance().getLanes())
            ids.push_back(lane.id);
    std::vector<AutomationLaneState> states;
    for (const auto id : ids)
        if (auto state = readAutomationLane(id);
            state && !std::ranges::contains(states, id, [](const auto& s) { return s.lane.id; }))
            states.push_back(std::move(*state));
    return states;
}

void AutomationStateCapture::captureBefore() {
    if (!before_)
        before_ = read();
}

void AutomationStateCapture::setBefore(std::vector<AutomationLaneState> before) {
    if (!before_)
        before_ = std::move(before);
}

void AutomationStateCapture::captureAfter() {
    after_ = read();
    afterCaptured_ = true;
}

void AutomationStateCapture::adoptAfter(const AutomationStateCapture& later) {
    after_ = later.after_;
}

void AutomationStateCapture::restoreBefore() const {
    restore(after_, *before_);
}

void AutomationStateCapture::restoreAfter() const {
    restore(*before_, after_);
}

std::optional<EditForm> AutomationStateCapture::form() const {
    if (!before_)
        return std::nullopt;
    return automationStatesForm(*before_, after_);
}

EditForm automationStatesForm(const std::vector<AutomationLaneState>& beforeLanes,
                              const std::vector<AutomationLaneState>& afterLanes) {
    const auto before = serialize(beforeLanes);
    const auto after = serialize(afterLanes);
    EditForm form;
    if (auto forward = transition(before, after))
        form.forward.push_back(std::move(*forward));
    if (auto inverse = transition(after, before))
        form.inverse.push_back(std::move(*inverse));
    return form;
}

void applyAutomationStates(const std::vector<AutomationLaneState>& lanes,
                           const std::vector<AutomationLaneId>& remove) {
    auto& manager = AutomationManager::getInstance();
    const AutomationManager::BatchScope batch;
    for (const auto id : remove)
        manager.deleteLane(id);
    for (const auto& state : lanes)
        manager.setLaneState(state.lane, state.clips, static_cast<size_t>(state.index));
}

void AutomationEditCommand::execute() {
    if (states_.hasAfter() && changesOnlyAutomation()) {
        states_.restoreAfter();
        return;
    }
    watch(states_);
    states_.captureBefore();
    apply();
    states_.captureAfter();
}

void AutomationEditCommand::undo() {
    if (!states_.hasAfter())
        return;
    if (changesOnlyAutomation())
        states_.restoreBefore();
    else
        revert();
}

void AutomationEditCommand::mergeWith(const UndoableCommand* other) {
    states_.adoptAfter(static_cast<const AutomationEditCommand*>(other)->states_);
}

}  // namespace magda
