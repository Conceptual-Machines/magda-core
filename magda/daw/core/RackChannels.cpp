// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RackChannels.hpp"

#include <algorithm>
#include <set>

#include "ClipInfo.hpp"
#include "DefaultColourPalette.hpp"
#include "TrackInfo.hpp"

namespace magda {

namespace {

int nextChannel(const RackInfo& rack, const std::set<int>& taken) {
    if (rack.lastChannel < kMaxRackChannelNumber)
        return rack.lastChannel + 1;
    int free = 1;
    while (taken.contains(free))
        ++free;
    return free;
}

}  // namespace

void numberChannels(RackInfo& rack) {
    if (!rack.multichannel)
        return;
    for (const auto& chain : rack.chains)
        rack.lastChannel = std::max(rack.lastChannel, chain.channel);

    std::set<int> taken;
    std::vector<ChainInfo*> unnumbered;
    for (auto& chain : rack.chains)
        if (chain.channel < 1 || chain.channel > kMaxRackChannelNumber ||
            !taken.insert(chain.channel).second)
            unnumbered.push_back(&chain);
    for (auto* chain : unnumbered) {
        chain->channel = nextChannel(rack, taken);
        taken.insert(chain->channel);
        rack.lastChannel = std::max(rack.lastChannel, chain->channel);
    }
}

const RackInfo* multichannelRackOf(const TrackInfo& track) {
    for (const auto& element : track.chain.fxChainElements)
        if (isRack(element) && getRack(element).multichannel)
            return &getRack(element);
    return nullptr;
}

std::vector<int> rackChannelsOf(const TrackInfo& track) {
    std::vector<int> channels;
    if (const auto* rack = multichannelRackOf(track); rack != nullptr)
        for (const auto& chain : rack->chains)
            if (chain.outputIndex == 0)
                channels.push_back(chain.channel);
    return channels;
}

bool canBeMultichannel(const TrackInfo& track, RackId rackId) {
    if (const auto* current = multichannelRackOf(track); current != nullptr)
        return current->id == rackId;
    return std::ranges::any_of(track.chain.fxChainElements, [rackId](const ChainElement& element) {
        return isRack(element) && getRack(element).id == rackId && !getRack(element).multiband &&
               getRack(element).chains.size() <= static_cast<std::size_t>(kMaxRackChannels);
    });
}

bool hasRoomForChannel(const RackInfo& rack) {
    return !rack.multichannel || rack.chains.size() < static_cast<std::size_t>(kMaxRackChannels);
}

const ChainInfo* findChannel(const RackInfo& rack, int channel) {
    const auto found = std::ranges::find(rack.chains, channel, &ChainInfo::channel);
    return channel > 0 && found != rack.chains.end() ? &*found : nullptr;
}

int playedChannel(const RackInfo& rack, int channel) {
    const auto sounds = [](const ChainInfo& chain) { return chain.outputIndex == 0; };
    if (const auto* chain = findChannel(rack, channel); chain != nullptr && sounds(*chain))
        return channel;
    const auto first = std::ranges::find_if(rack.chains, sounds);
    return first == rack.chains.end() ? 0 : first->channel;
}

int playedLiveChannel(const RackInfo& rack, int midiChannel) {
    return playedChannel(rack, rack.liveByMidiChannel ? midiChannel : rack.liveChannel);
}

void resolveChannels(const TrackInfo& track, std::vector<MidiNote>& notes) {
    if (const auto* rack = multichannelRackOf(track); rack != nullptr)
        for (auto& note : notes)
            note.rackChannel = playedChannel(*rack, note.rackChannel);
}

void playedRackChannels(const TrackInfo& track, std::vector<MidiNote>& notes) {
    if (multichannelRackOf(track) != nullptr) {
        resolveChannels(track, notes);
        return;
    }
    for (auto& note : notes)
        note.rackChannel = 0;
}

int channelForNewNotes(const TrackInfo& track) {
    const auto* rack = multichannelRackOf(track);
    return rack != nullptr ? playedChannel(*rack, rack->liveChannel) : 0;
}

void pasteIntoLiveChannel(const TrackInfo& track, std::vector<MidiNote>& notes) {
    const auto live = channelForNewNotes(track);
    if (live == 0 || notes.empty())
        return;
    const auto isOfOneChannel = [&notes](const MidiNote& note) {
        return note.rackChannel == notes.front().rackChannel;
    };
    if (std::ranges::all_of(notes, isOfOneChannel))
        for (auto& note : notes)
            note.rackChannel = live;
}

juce::String channelName(const ChainInfo& chain) {
    return chain.name.isNotEmpty() ? chain.name : "Channel " + juce::String(chain.channel);
}

std::uint32_t channelColour(const ChainInfo& chain) {
    if (chain.colour != 0)
        return chain.colour;
    const auto index = static_cast<std::size_t>(std::max(0, chain.channel - 1));
    return kDefaultColourPalette[index % std::size(kDefaultColourPalette)].colour;
}

}  // namespace magda
