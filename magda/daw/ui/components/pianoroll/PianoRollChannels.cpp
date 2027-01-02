// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PianoRollChannels.hpp"

#include <algorithm>

#include "../../themes/ActiveTheme.hpp"
#include "core/RackChannels.hpp"
#include "core/TrackInfo.hpp"

namespace magda {

bool PianoRollChannels::hidesOthers_ = false;

PianoRollChannels::PianoRollChannels() {
    TrackManager::getInstance().addListener(this);
}

PianoRollChannels::~PianoRollChannels() {
    TrackManager::getInstance().removeListener(this);
}

void PianoRollChannels::setTrack(TrackId trackId) {
    if (trackId_ != trackId) {
        trackId_ = trackId;
        selected_.clear();
    }
    follow();
}

void PianoRollChannels::follow() {
    const auto* track = TrackManager::getInstance().getTrack(trackId_);
    const auto* rack = track != nullptr ? multichannelRackOf(*track) : nullptr;

    std::vector<Channel> channels;
    int active = 0;
    if (rack != nullptr) {
        rackPath_ = ChainNodePath::rack(trackId_, rack->id);
        active = playedChannel(*rack, rack->liveChannel);
        for (const auto& chain : rack->chains)
            channels.push_back(
                {chain.channel, channelName(chain), juce::Colour(channelColour(chain))});
    }

    auto selected = selected_;
    std::erase_if(selected, [&channels](int row) {
        return row != kNoChannel && !std::ranges::contains(channels, row, &Channel::number);
    });
    if (channels.empty())
        selected.clear();
    else if (!selected.contains(active))
        selected = {active};

    const bool sameNotes = channels == channels_ && selected == selected_;
    if (sameNotes && active == active_)
        return;
    channels_ = std::move(channels);
    selected_ = std::move(selected);
    active_ = active;
    if (sameNotes)
        activeChanged();
    else
        changed();
}

void PianoRollChannels::makeActive(int channel) {
    active_ = channel;
    TrackManager::getInstance().setRackLiveChannel(rackPath_, channel);
}

void PianoRollChannels::select(int channel) {
    if (channel == kNoChannel) {
        toggle(channel);
        return;
    }
    if (!std::ranges::contains(channels_, channel, &Channel::number))
        return;
    selected_ = {channel};
    makeActive(channel);
    changed();
}

void PianoRollChannels::toggle(int channel) {
    if (selected_.contains(channel)) {
        const auto other = std::ranges::find_if(channels_, [&](const Channel& candidate) {
            return candidate.number != channel && selected_.contains(candidate.number);
        });
        if (channel != kNoChannel && other == channels_.end())
            return;
        selected_.erase(channel);
        if (channel == active_)
            makeActive(other->number);
    } else {
        selected_.insert(channel);
        if (channel != kNoChannel)
            makeActive(channel);
    }
    changed();
}

void PianoRollChannels::selectTo(int channel) {
    auto from = std::ranges::find(channels_, active_, &Channel::number);
    auto to = std::ranges::find(channels_, channel, &Channel::number);
    if (from == channels_.end() || to == channels_.end())
        return;
    if (to < from)
        std::swap(from, to);
    selected_.clear();
    for (auto entry = from; entry <= to; ++entry)
        selected_.insert(entry->number);
    changed();
}

void PianoRollChannels::activate(int channel) {
    if (channel == active_ || channel == kNoChannel || !selected_.contains(channel))
        return;
    makeActive(channel);
    activeChanged();
}

void PianoRollChannels::setHidesOthers(bool hides) {
    if (hidesOthers_ == hides)
        return;
    hidesOthers_ = hides;
    changed();
}

int PianoRollChannels::rowOf(const MidiNote& note) const {
    if (note.rackChannel == 0)
        return channels_.empty() ? 0 : channels_.front().number;
    return std::ranges::contains(channels_, note.rackChannel, &Channel::number) ? note.rackChannel
                                                                                : kNoChannel;
}

int PianoRollChannels::playedBy(const MidiNote& note) const {
    if (!any())
        return 0;
    const int row = rowOf(note);
    return row == kNoChannel ? channels_.front().number : row;
}

PianoRollChannels::Shown PianoRollChannels::shown(const MidiNote& note) const {
    if (!any() || selected_.contains(rowOf(note)))
        return Shown::Editable;
    return hidesOthers_ ? Shown::Hidden : Shown::Faded;
}

std::optional<juce::Colour> PianoRollChannels::colourOf(const MidiNote& note) const {
    if (!any())
        return std::nullopt;
    const auto found = std::ranges::find(channels_, rowOf(note), &Channel::number);
    if (found == channels_.end())
        return ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withSaturation(0.0f);
    return deriveClipInk(found->colour);
}

}  // namespace magda
