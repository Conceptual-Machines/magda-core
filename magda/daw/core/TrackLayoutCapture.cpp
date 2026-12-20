// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackLayoutCapture.hpp"

#include <algorithm>
#include <unordered_map>

#include "ClipManager.hpp"

namespace magda {

namespace {

bool contains(const std::vector<TrackLayoutEntry>& layout, TrackId id) {
    return std::ranges::contains(layout, id, &TrackLayoutEntry::trackId);
}

/// @p trackId alone, without its children, and what deleting it would clear.
TrackRestore copyTrack(TrackId trackId) {
    auto& tracks = TrackManager::getInstance();
    auto& clips = ClipManager::getInstance();
    TrackRestore restore;
    restore.rootId = trackId;
    if (const auto* track = tracks.getTrack(trackId)) {
        RestoredTrack record{*track, tracks.restorePositionOf(trackId), {}};
        for (const auto clipId : clips.getClipsOnTrack(trackId))
            if (const auto* clip = clips.getClip(clipId))
                record.clips.push_back(*clip);
        restore.tracks.push_back(std::move(record));
        restore.routing = tracks.externalRoutingInto({trackId});
    }
    return restore;
}

/// The steps from @p from to @p to: tracks to restore, the layout, then tracks to delete.
struct Transition {
    std::vector<const TrackRestore*> created;
    std::vector<TrackLayoutEntry> layout;
    std::vector<TrackId> removed;
};

Transition plan(const TrackLayoutState& from, const TrackLayoutState& to) {
    Transition step;
    for (const auto& extra : to.extras)
        if (!contains(from.layout, extra.rootId))
            step.created.push_back(&extra);
    step.layout = to.layout;
    // A track on its way out sits at the end with no place in the tree, and is deleted next.
    for (const auto& entry : from.layout)
        if (!contains(to.layout, entry.trackId)) {
            step.layout.push_back({entry.trackId, INVALID_TRACK_ID, {}, entry.audioOutput});
            step.removed.push_back(entry.trackId);
        }
    return step;
}

void run(const Transition& step) {
    auto& tracks = TrackManager::getInstance();
    auto& clips = ClipManager::getInstance();
    const TrackManager::BatchScope batch;
    for (const auto* extra : step.created)
        restoreTracks(*extra);
    tracks.applyLayout(step.layout);
    for (const auto id : step.removed) {
        for (const auto clipId : clips.getClipsOnTrack(id))
            clips.deleteClip(clipId);
        tracks.deleteTrack(id);
    }
}

std::vector<EditOperation> operations(const Transition& step, const TrackLayoutState& from) {
    std::vector<EditOperation> out;
    for (const auto* extra : step.created)
        out.push_back(tracksRestoreOperation(*extra));
    if (step.layout != from.layout)
        out.push_back({"tracks.setLayout", trackLayoutParam(step.layout)});
    for (const auto id : step.removed)
        out.push_back({"tracks.delete", editParams({{"trackId", id}})});
    return out;
}

}  // namespace

juce::String trackLayoutError(const std::vector<TrackLayoutEntry>& layout) {
    auto& tracks = TrackManager::getInstance();
    if (layout.size() != tracks.getTracks().size())
        return "the layout must name every track once";
    std::unordered_map<TrackId, const TrackLayoutEntry*> byId;
    for (const auto& entry : layout)
        if (tracks.getTrack(entry.trackId) == nullptr || entry.trackId == MASTER_TRACK_ID ||
            !byId.emplace(entry.trackId, &entry).second)
            return "the layout must name every track once";
    for (const auto& entry : layout) {
        const auto id = juce::String(entry.trackId);
        if (entry.parentId != INVALID_TRACK_ID) {
            const auto parent = byId.find(entry.parentId);
            if (parent == byId.end() || !tracks.getTrack(entry.parentId)->isGroup() ||
                std::ranges::count(parent->second->childIds, entry.trackId) != 1)
                return "track " + id + " is not a child of its parent group";
        }
        for (const auto child : entry.childIds)
            if (const auto found = byId.find(child);
                found == byId.end() || found->second->parentId != entry.trackId)
                return "track " + id + " lists a child that is not its own";
        auto ancestor = entry.parentId;
        for (size_t depth = 0; ancestor != INVALID_TRACK_ID; ++depth) {
            if (ancestor == entry.trackId || depth > layout.size())
                return "track " + id + " is its own ancestor";
            ancestor = byId.at(ancestor)->parentId;
        }
    }
    return {};
}

juce::var trackLayoutParam(const std::vector<TrackLayoutEntry>& layout) {
    juce::Array<juce::var> tracks;
    for (const auto& entry : layout) {
        juce::Array<juce::var> children;
        for (const auto child : entry.childIds)
            children.add(child);
        tracks.add(editParams({{"trackId", entry.trackId},
                               {"parentId", entry.parentId},
                               {"childIds", children},
                               {"audioOutput", entry.audioOutput}}));
    }
    return editParams({{"tracks", tracks}});
}

std::optional<std::vector<TrackLayoutEntry>> readTrackLayout(const juce::var& params,
                                                             juce::String& error) {
    std::vector<TrackLayoutEntry> layout;
    const auto* tracks = params["tracks"].getArray();
    if (tracks == nullptr) {
        error = "tracks must be an array";
        return std::nullopt;
    }
    for (const auto& item : *tracks) {
        auto& entry = layout.emplace_back();
        entry.trackId = static_cast<TrackId>(static_cast<int>(item["trackId"]));
        entry.parentId = static_cast<TrackId>(static_cast<int>(item["parentId"]));
        if (const auto* children = item["childIds"].getArray())
            for (const auto& child : *children)
                entry.childIds.push_back(static_cast<TrackId>(static_cast<int>(child)));
        entry.audioOutput = item["audioOutput"].toString();
    }
    return layout;
}

void TrackLayoutCommand::execute() {
    if (after_) {
        run(plan(*before_, *after_));
        return;
    }
    auto& tracks = TrackManager::getInstance();
    TrackLayoutState before{tracks.getLayout(), {}};
    for (const auto id : mayRemove())
        before.extras.push_back(copyTrack(id));
    apply();
    TrackLayoutState after{tracks.getLayout(), {}};
    for (const auto& entry : after.layout)
        if (!contains(before.layout, entry.trackId))
            after.extras.push_back(copyTrack(entry.trackId));
    std::erase_if(before.extras,
                  [&](const TrackRestore& extra) { return contains(after.layout, extra.rootId); });
    before_ = std::move(before);
    after_ = std::move(after);
}

void TrackLayoutCommand::undo() {
    if (after_)
        run(plan(*after_, *before_));
}

bool TrackLayoutCommand::didMutate() const {
    return !after_ || before_->layout != after_->layout || !after_->extras.empty();
}

std::optional<EditForm> TrackLayoutCommand::editForm() const {
    if (!after_)
        return std::nullopt;
    return EditForm{operations(plan(*before_, *after_), *before_),
                    operations(plan(*after_, *before_), *after_)};
}

}  // namespace magda
