// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TempoAutomationCommands.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "AutomationManager.hpp"

namespace magda {
namespace {
void replacePoints(AutomationLaneId laneId, const std::vector<AutomationPoint>& points) {
    AutomationManager::getInstance().replacePointsInRange(
        laneId, 0.0, std::numeric_limits<double>::max(), points);
}
}  // namespace

namespace {
const AutomationLaneInfo* tempoLane() {
    for (const auto& lane : AutomationManager::getInstance().getLanes())
        if (lane.target.kind == ControlTarget::Kind::Tempo && lane.isAbsolute())
            return &lane;
    return nullptr;
}
}  // namespace

void RippleTempoAutomationCommand::watch(AutomationStateCapture& states) {
    if (const auto* lane = tempoLane())
        states.watchLane(lane->id);
}

void RippleTempoAutomationCommand::apply() {
    const double duration = endBeat_ - startBeat_;
    if (!std::isfinite(startBeat_) || !std::isfinite(endBeat_) || startBeat_ < 0.0 ||
        duration <= 0.0)
        return;
    const auto* lane = tempoLane();
    if (lane == nullptr)
        return;
    const auto laneId = lane->id;
    const auto before = lane->absolutePoints;
    std::vector<AutomationPoint> after;

    constexpr double epsilon = 1.0e-9;
    for (auto point : before) {
        const auto beat = point.beatPosition;
        const bool anchor = std::abs(beat) <= epsilon;
        const bool inRange = beat >= startBeat_ - epsilon && beat < endBeat_ - epsilon;
        if (mode_ == Mode::Duplicate && inRange) {
            auto copy = point;
            copy.id = INVALID_AUTOMATION_POINT_ID;
            copy.beatPosition += duration;
            after.push_back(copy);
        }
        if (!anchor) {
            if (mode_ == Mode::Delete && inRange)
                continue;
            if (mode_ == Mode::Insert && beat >= startBeat_ - epsilon)
                point.beatPosition += duration;
            else if (mode_ == Mode::Delete && beat >= endBeat_ - epsilon)
                point.beatPosition -= duration;
            else if (mode_ == Mode::Duplicate && beat >= endBeat_ - epsilon)
                point.beatPosition += duration;
        }
        after.push_back(point);
    }
    std::stable_sort(after.begin(), after.end(),
                     [](const auto& a, const auto& b) { return a.beatPosition < b.beatPosition; });
    // A delete from zero can bring its end point onto the initial anchor.
    std::vector<AutomationPoint> unique;
    for (const auto& point : after) {
        if (!unique.empty() && std::abs(unique.back().beatPosition - point.beatPosition) <= epsilon)
            unique.back() = point;
        else
            unique.push_back(point);
    }
    replacePoints(laneId, unique);
}
}  // namespace magda
