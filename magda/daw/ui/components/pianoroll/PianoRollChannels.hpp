// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_graphics/juce_graphics.h>

#include <functional>
#include <optional>
#include <set>
#include <vector>

#include "core/ClipInfo.hpp"
#include "core/TrackManager.hpp"

namespace magda {

/**
 * @brief The channels of the edited track's multichannel rack as the piano roll shows them (#3938).
 *
 * The active channel is the rack's live channel, so what is played, recorded and drawn lands in
 * the same place. The active channel is always selected; the others can be added to it.
 */
class PianoRollChannels : private TrackManagerListener {
  public:
    /// The row of notes whose channel no chain has any more.
    static constexpr int kNoChannel = -1;

    struct Channel {
        int number = 0;
        juce::String name;
        juce::Colour colour;
        bool operator==(const Channel&) const = default;
    };

    /// How a note of a channel is drawn.
    enum class Shown { Editable, Faded, Hidden };

    PianoRollChannels();
    ~PianoRollChannels() override;

    /// Shows the channels of @p trackId, which is INVALID_TRACK_ID for none.
    void setTrack(TrackId trackId);

    /// Whether the track has a multichannel rack. Without one every note is editable.
    bool any() const {
        return !channels_.empty();
    }
    const std::vector<Channel>& channels() const {
        return channels_;
    }
    int active() const {
        return active_;
    }
    bool isSelected(int channel) const {
        return selected_.contains(channel);
    }

    /// Edits @p channel alone. kNoChannel is toggled instead: new notes need a channel.
    void select(int channel);
    /// Adds @p channel to the edited ones or takes it away; the last one stays.
    void toggle(int channel);
    /// Edits the channels from the active one to @p channel.
    void selectTo(int channel);
    /// Makes an edited channel the active one and keeps the others.
    void activate(int channel);

    /// Whether the other channels are left out instead of drawn faded. Shared by every editor.
    static bool hidesOthers() {
        return hidesOthers_;
    }
    void setHidesOthers(bool hides);

    /// The row @p note belongs to: the channel it plays on, or kNoChannel.
    int rowOf(const MidiNote& note) const;
    Shown shown(const MidiNote& note) const;
    bool isEditable(const MidiNote& note) const {
        return shown(note) == Shown::Editable;
    }
    /// Nullopt without a multichannel rack, where notes take the clip's colour.
    std::optional<juce::Colour> colourOf(const MidiNote& note) const;

    /// What a new note's rackChannel is; 0 without a multichannel rack.
    int forNewNotes() const {
        return any() ? active_ : 0;
    }

    /// The channel @p note is auditioned on; 0 without a multichannel rack.
    int playedBy(const MidiNote& note) const;

    /// Called when a channel, its name or colour, the selection or the fading changed.
    std::function<void()> onChanged;
    /// Called when only the active channel changed: every note is drawn as before.
    std::function<void()> onActiveChanged;

  private:
    void tracksChanged() override {
        follow();
    }
    void trackPropertyChanged(int trackId) override {
        if (trackId == trackId_)
            follow();
    }
    void trackDevicesChanged(TrackId trackId) override {
        if (trackId == trackId_)
            follow();
    }

    /// Reads the rack again and keeps what is still there of the selection.
    void follow();
    void makeActive(int channel);
    void changed() const {
        if (onChanged)
            onChanged();
    }
    void activeChanged() const {
        if (onActiveChanged)
            onActiveChanged();
    }

    TrackId trackId_ = INVALID_TRACK_ID;
    ChainNodePath rackPath_;
    std::vector<Channel> channels_;
    std::set<int> selected_;
    int active_ = 0;
    static bool hidesOthers_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PianoRollChannels)
};

}  // namespace magda
