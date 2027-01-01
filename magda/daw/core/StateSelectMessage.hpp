// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "TypeIds.hpp"

namespace magda {

/**
 * @brief "Device @ref device, go to your state @ref state", as it travels among a track's MIDI
 * (#3885).
 *
 * A SysEx under the non-commercial id 0x7D: F0 7D, the device id in four 7-bit bytes, the state,
 * F7. Eight bytes, because juce::MidiMessage allocates for anything longer. It never leaves the
 * app: hosted plug-ins and hardware outputs are not sent it. A rack is addressed by rackTarget(),
 * and its state is the variation its hits play, less one (#3921). The Articulations modulators of
 * a rack or of the track are addressed by rackModulators() and trackModulators() (#3922).
 */
struct StateSelectMessage {
    static constexpr int kSize = 8;
    static constexpr int kMaxState = 127;
    /// Set in the address of a rack, whose ids a device may share.
    static constexpr DeviceId kRackBit = 1 << 27;
    static constexpr DeviceId kRackModulatorsBit = 1 << 26;
    static constexpr DeviceId kTrackModulatorsBit = 1 << 25;
    static constexpr DeviceId kMaxDevice = kTrackModulatorsBit - 1;

    DeviceId device = INVALID_DEVICE_ID;
    int state = 0;

    /** @brief What @ref device holds for the rack @p rack. */
    static constexpr DeviceId rackTarget(RackId rack) {
        return kRackBit | rack;
    }
    static constexpr DeviceId rackModulators(RackId rack) {
        return kRackModulatorsBit | rack;
    }
    static constexpr DeviceId trackModulators(TrackId track) {
        return kTrackModulatorsBit | track;
    }

    static constexpr bool canAddress(DeviceId device, int state) {
        return device >= 0 && device <= kMaxDevice && state >= 0 && state <= kMaxState;
    }

    std::array<std::uint8_t, kSize> bytes() const {
        const auto part = [this](int shift) {
            return static_cast<std::uint8_t>((device >> shift) & 0x7f);
        };
        return {0xf0, 0x7d, part(21), part(14), part(7), part(0), static_cast<std::uint8_t>(state),
                0xf7};
    }

    static std::optional<StateSelectMessage> parse(const std::uint8_t* data, int size) {
        if (size != kSize || data[0] != 0xf0 || data[1] != 0x7d || data[7] != 0xf7)
            return std::nullopt;
        StateSelectMessage message;
        message.device = (data[2] << 21) | (data[3] << 14) | (data[4] << 7) | data[5];
        message.state = data[6];
        return message;
    }
};

}  // namespace magda
