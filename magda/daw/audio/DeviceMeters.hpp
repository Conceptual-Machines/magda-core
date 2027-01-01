// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <bitset>
#include <cstdint>
#include <magda/sdk/lockfree/MeteringBuffer.hpp>
#include <map>

#include "../core/ChainNodePath.hpp"
#include "../core/TypeIds.hpp"

/**
 * @file DeviceMeters.hpp
 * @brief What a device slot's meter and a rack's meter read, whichever engine
 *        renders (#2570).
 */

namespace magda {

/**
 * @brief The level each device slot and each rack last reported.
 *
 * The same split TrackMeters is on the track side of: one measurement, held
 * where the chain UI can read it. Per-device levels come off the LevelTap
 * behind each slot's Meter op.
 *
 * Message thread on both sides: an engine's metering timer writes and the
 * chain UI's timers read, both at frame rate. Nothing here is safe from the
 * audio thread, and nothing needs to be -- a tap is what stands between the
 * two.
 */
class DeviceMeters {
  public:
    using Levels = MeterData;

    void setDevicePeak(const ChainNodePath& devicePath, Levels levels) {
        devices_[devicePath] = levels;
    }

    void setRackPeak(RackId rackId, Levels levels) {
        racks_[rackId] = levels;
    }

    /// False for a slot nothing has reported, which is what a meter with no
    /// engine behind it looks like: the caller leaves its meter alone rather
    /// than drawing a zero over the last level it drew.
    bool devicePeak(const ChainNodePath& devicePath, Levels& out) const {
        const auto found = devices_.find(devicePath);
        if (found == devices_.end())
            return false;

        out = found->second;
        return true;
    }

    bool rackPeak(RackId rackId, Levels& out) const {
        const auto found = racks_.find(rackId);
        if (found == racks_.end())
            return false;

        out = found->second;
        return true;
    }

    /// A note started on the pads of the device at @p gridPath (#2669).
    void startPadNote(const ChainNodePath& gridPath, int note) {
        if (note >= 0 && note < 128)
            padNotes_[gridPath].set(static_cast<std::size_t>(note));
    }

    /// Whether @p note started on @p gridPath's pads since the last take.
    bool takePadNote(const ChainNodePath& gridPath, int note) {
        const auto found = padNotes_.find(gridPath);
        if (found == padNotes_.end() || note < 0 || note >= 128)
            return false;

        const auto started = found->second.test(static_cast<std::size_t>(note));
        found->second.reset(static_cast<std::size_t>(note));
        return started;
    }

    /// The variation the keys of a rack have picked, or 0 (#3918).
    void setRackVariation(RackId rackId, int variation) {
        rackVariations_[rackId] = variation;
    }
    int rackVariation(RackId rackId) const {
        const auto found = rackVariations_.find(rackId);
        return found != rackVariations_.end() ? found->second : 0;
    }

    /// MIDI left the device or rack since the last tick (#3798).
    void countDeviceMidiOut(const ChainNodePath& devicePath) {
        ++deviceMidiOut_[devicePath];
    }
    void countRackMidiOut(RackId rackId) {
        ++rackMidiOut_[rackId];
    }

    /// Counts up while MIDI leaves the device or rack; compare with the last one read.
    std::uint32_t deviceMidiOut(const ChainNodePath& devicePath) const {
        const auto found = deviceMidiOut_.find(devicePath);
        return found != deviceMidiOut_.end() ? found->second : 0;
    }
    std::uint32_t rackMidiOut(RackId rackId) const {
        const auto found = rackMidiOut_.find(rackId);
        return found != rackMidiOut_.end() ? found->second : 0;
    }

    /// Called at a project boundary by whichever engine feeds this
    /// (EngineHost::projectTeardown, AudioBridge::projectTeardown): the next
    /// project's devices reuse these ids, and a slot that has not rendered yet
    /// should read nothing rather than whatever the last one left under its
    /// address.
    void clear() {
        devices_.clear();
        racks_.clear();
        padNotes_.clear();
        rackVariations_.clear();
        deviceMidiOut_.clear();
        rackMidiOut_.clear();
    }

  private:
    std::map<ChainNodePath, Levels> devices_;
    std::map<RackId, Levels> racks_;
    std::map<ChainNodePath, std::bitset<128>> padNotes_;
    std::map<RackId, int> rackVariations_;
    std::map<ChainNodePath, std::uint32_t> deviceMidiOut_;
    std::map<RackId, std::uint32_t> rackMidiOut_;
};

}  // namespace magda
