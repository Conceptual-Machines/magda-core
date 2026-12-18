// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackDecorations.hpp"

#include <algorithm>

namespace magda {

TrackDecorations& TrackDecorations::getInstance() {
    static TrackDecorations instance;
    return instance;
}

// TrackManager is made first, so it outlives this.
TrackDecorations::TrackDecorations() {
    TrackManager::getInstance().addListener(this);
}

TrackDecorations::~TrackDecorations() {
    TrackManager::getInstance().removeListener(this);
}

void TrackDecorations::set(const juce::String& source, TrackId track, TrackDecoration decoration) {
    decorations_[track][source] = std::move(decoration);
    sendChangeMessage();
}

void TrackDecorations::clear(const juce::String& source, TrackId track) {
    const auto it = decorations_.find(track);
    if (it == decorations_.end() || it->second.erase(source) == 0)
        return;
    if (it->second.empty())
        decorations_.erase(it);
    sendChangeMessage();
}

void TrackDecorations::clearSource(const juce::String& source) {
    bool changed = false;
    for (auto it = decorations_.begin(); it != decorations_.end();) {
        changed |= it->second.erase(source) > 0;
        it = it->second.empty() ? decorations_.erase(it) : std::next(it);
    }
    if (changed)
        sendChangeMessage();
}

std::vector<TrackDecoration> TrackDecorations::on(TrackId track) const {
    std::vector<TrackDecoration> result;
    if (const auto it = decorations_.find(track); it != decorations_.end())
        for (const auto& [source, decoration] : it->second)
            result.push_back(decoration);
    return result;
}

bool TrackDecorations::isLocked(TrackId track) const {
    return std::ranges::any_of(on(track), &TrackDecoration::locked);
}

juce::StringArray TrackDecorations::tooltipLines(TrackId track) const {
    juce::StringArray lines;
    for (const auto& decoration : on(track))
        lines.addArray(decoration.tooltipLines);
    return lines;
}

void TrackDecorations::highlight(TrackId track, juce::Colour colour, double nowMs) {
    highlights_[track] = {colour, nowMs};
    sendChangeMessage();
}

std::optional<juce::Colour> TrackDecorations::highlightAt(TrackId track, double nowMs) const {
    const auto it = highlights_.find(track);
    if (it == highlights_.end())
        return std::nullopt;
    const double elapsed = nowMs - it->second.startMs;
    if (elapsed < 0.0 || elapsed >= kHighlightMs)
        return std::nullopt;
    const auto& colour = it->second.colour;
    return colour.withMultipliedAlpha(static_cast<float>(1.0 - (elapsed / kHighlightMs)));
}

bool TrackDecorations::anyHighlightAt(double nowMs) const {
    return std::ranges::any_of(highlights_, [&](const auto& entry) {
        return highlightAt(entry.first, nowMs).has_value();
    });
}

void TrackDecorations::tracksChanged() {
    auto& tracks = TrackManager::getInstance();
    bool changed = false;
    for (auto it = decorations_.begin(); it != decorations_.end();) {
        const bool gone = tracks.getTrack(it->first) == nullptr;
        changed |= gone;
        it = gone ? decorations_.erase(it) : std::next(it);
    }
    std::erase_if(highlights_, [&](const auto& entry) { return !tracks.getTrack(entry.first); });
    if (changed)
        sendChangeMessage();
}

}  // namespace magda
