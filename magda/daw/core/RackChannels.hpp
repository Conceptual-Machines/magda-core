// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file RackChannels.hpp
 * @brief Multichannel racks: each chain is a channel with its own notes (#3938).
 */
#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <vector>

#include "RackInfo.hpp"

namespace magda {

struct TrackInfo;
struct MidiNote;

/// The most chains a multichannel rack has: the engine routes its notes by a 64-bit mask.
constexpr int kMaxRackChannels = 64;
/// The highest number a channel can have, which travels beside a note as one 7-bit byte.
constexpr int kMaxRackChannelNumber = 127;

/**
 * @brief Gives each chain of a multichannel rack without a number of its own one.
 *
 * Numbers go up and a deleted chain's is not given again, so the notes it leaves in the clips do
 * not land on a new one. Past the highest number the lowest free one is taken.
 */
void numberChannels(RackInfo& rack);

/**
 * @brief The rack the notes of @p track name their channels in, or nullptr.
 *
 * The first multichannel one at the top of the FX chain: a nested rack hears what its chain is
 * sent, so its chains cannot be channels of the track.
 */
const RackInfo* multichannelRackOf(const TrackInfo& track);

/// The channels of multichannelRackOf() in chain order; none without one. A chain sent to an aux
/// output is silent, so it is not one of them.
std::vector<int> rackChannelsOf(const TrackInfo& track);

/// Whether the rack @p rackId of @p track can become its multichannel rack.
bool canBeMultichannel(const TrackInfo& track, RackId rackId);

/// Whether @p rack takes another chain.
bool hasRoomForChannel(const RackInfo& rack);

/// The chain numbered @p channel, or nullptr where no chain has the number.
const ChainInfo* findChannel(const RackInfo& rack, int channel);

/// The number of the channel a note of @p channel plays on: its own, else the first chain's.
int playedChannel(const RackInfo& rack, int channel);

/// The channel a live note plays that arrives on @p midiChannel (1-16).
int playedLiveChannel(const RackInfo& rack, int midiChannel);

/// Names on each of @p notes the channel of multichannelRackOf() it plays on. Changes nothing where
/// @p track has no such rack.
void resolveChannels(const TrackInfo& track, std::vector<MidiNote>& notes);

/// resolveChannels() for playback: without a multichannel rack no note names a channel.
void playedRackChannels(const TrackInfo& track, std::vector<MidiNote>& notes);

/// The channel new notes of @p track go to, its live one; 0 where it has no multichannel rack.
int channelForNewNotes(const TrackInfo& track);

/// Puts pasted @p notes that are all of one channel on the live one, where new notes go. Notes of
/// several channels keep theirs, and so do all where @p track has no multichannel rack.
void pasteIntoLiveChannel(const TrackInfo& track, std::vector<MidiNote>& notes);

/// The chain's name, or "Channel 3" until it has one.
juce::String channelName(const ChainInfo& chain);

/// The chain's colour as ARGB: the one chosen for it, else one by its number.
std::uint32_t channelColour(const ChainInfo& chain);

}  // namespace magda
