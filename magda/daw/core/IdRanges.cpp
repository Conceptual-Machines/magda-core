// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "IdRanges.hpp"

#include <array>
#include <utility>

#include "AutomationManager.hpp"
#include "ClipManager.hpp"
#include "SourcePool.hpp"
#include "TrackManager.hpp"

namespace magda::id_ranges {

namespace {

constexpr std::array kNames{
    std::pair{IdKind::Track, "track"},
    std::pair{IdKind::Device, "device"},
    std::pair{IdKind::PostFxDevice, "postFxDevice"},
    std::pair{IdKind::MixerAnalysisDevice, "mixerAnalysisDevice"},
    std::pair{IdKind::Rack, "rack"},
    std::pair{IdKind::Chain, "chain"},
    std::pair{IdKind::Clip, "clip"},
    std::pair{IdKind::LinkGroup, "linkGroup"},
    std::pair{IdKind::AutomationLane, "automationLane"},
    std::pair{IdKind::AutomationClip, "automationClip"},
    std::pair{IdKind::AutomationPoint, "automationPoint"},
    std::pair{IdKind::Source, "source"},
};

void noteIdsInUse(IdKind kind) {
    switch (kind) {
        case IdKind::Clip:
        case IdKind::LinkGroup:
            ClipManager::getInstance().noteIdsInUse();
            return;
        case IdKind::AutomationLane:
        case IdKind::AutomationClip:
        case IdKind::AutomationPoint:
            AutomationManager::getInstance().noteIdsInUse();
            return;
        case IdKind::Source:
            SourcePool::getInstance().noteIdsInUse();
            return;
        default:
            TrackManager::getInstance().noteIdsInUse();
            return;
    }
}

}  // namespace

IdAllocator& allocator(IdKind kind) {
    if (kind == IdKind::Source)
        return SourcePool::getInstance().idAllocator();
    if (auto* ids = TrackManager::getInstance().idAllocator(kind))
        return *ids;
    if (auto* ids = ClipManager::getInstance().idAllocator(kind))
        return *ids;
    auto* ids = AutomationManager::getInstance().idAllocator(kind);
    jassert(ids != nullptr);
    return *ids;
}

juce::String add(IdKind kind, int first, int last) {
    if (first < 1 || last < first)
        return "range " + juce::String(first) + ".." + juce::String(last) + " is empty or below 1";
    if (kind == IdKind::Track && last >= TrackManager::kMaxBusTracks)
        return "track ids must stay below " + juce::String(TrackManager::kMaxBusTracks);
    auto& ids = allocator(kind);
    if (ids.overlaps(first, last))
        return "range overlaps one already given for " + name(kind) + " ids";
    ids.addRange(first, last);
    noteIdsInUse(kind);
    return {};
}

void clear(IdKind kind) {
    allocator(kind).clearRanges();
}

juce::String spentReason(IdKind kind) {
    if (!allocator(kind).spent())
        return {};
    return "no " + name(kind) + " ids left in the ranges given";
}

juce::String name(IdKind kind) {
    for (const auto& [k, spelled] : kNames)
        if (k == kind)
            return spelled;
    return {};
}

}  // namespace magda::id_ranges
