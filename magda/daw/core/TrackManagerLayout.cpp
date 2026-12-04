// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <unordered_map>

#include "TrackManager.hpp"

namespace magda {

std::vector<TrackLayoutEntry> TrackManager::getLayout() const {
    std::vector<TrackLayoutEntry> layout;
    layout.reserve(tracks_.size());
    for (const auto& track : tracks_)
        layout.push_back({track.id, track.parentId, track.childIds, track.audioOutputDevice});
    return layout;
}

bool TrackManager::applyLayout(const std::vector<TrackLayoutEntry>& layout) {
    if (layout.size() != tracks_.size())
        return false;
    std::unordered_map<TrackId, size_t> at;
    for (size_t i = 0; i < tracks_.size(); ++i)
        at.emplace(tracks_[i].id, i);
    std::vector<bool> taken(tracks_.size(), false);
    for (const auto& entry : layout) {
        const auto found = at.find(entry.trackId);
        if (found == at.end() || taken[found->second])
            return false;
        taken[found->second] = true;
    }

    const BatchScope batch;
    std::vector<TrackInfo> ordered;
    ordered.reserve(tracks_.size());
    std::vector<TrackId> changed;
    for (const auto& entry : layout) {
        auto& track = ordered.emplace_back(std::move(tracks_[at.at(entry.trackId)]));
        if (track.parentId == entry.parentId && track.childIds == entry.childIds &&
            track.audioOutputDevice == entry.audioOutput)
            continue;
        track.parentId = entry.parentId;
        track.childIds = entry.childIds;
        track.audioOutputDevice = entry.audioOutput;
        changed.push_back(track.id);
    }
    tracks_ = std::move(ordered);
    for (const auto id : changed)
        notifyTrackPropertyChanged(id);
    notifyTracksChanged();
    return true;
}

}  // namespace magda
