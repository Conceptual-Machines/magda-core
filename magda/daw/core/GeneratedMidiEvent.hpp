// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>

#include "TypeIds.hpp"

namespace magda {

/**
 * @brief One message an extension adds to a MIDI clip's playback without storing it (#3640).
 *
 * At a beat in the clip's own content, like a note's startBeat; a loop plays it each pass.
 */
struct GeneratedMidiEvent {
    /// The status that sends @ref stateDevice to its state @ref data1 (#3885).
    static constexpr std::uint8_t kStateSelect = 0xf0;

    double beat = 0.0;
    /// Channel included, as it goes out.
    std::uint8_t status = 0;
    std::uint8_t data1 = 0;
    std::uint8_t data2 = 0;
    /// Note-ons only: how long the note sounds. Playback adds its note-off.
    double lengthBeats = 0.0;
    /// kStateSelect only: the device in the track's FX chain it is for, or a rack as
    /// StateSelectMessage::rackTarget() gives it, or a rack's or the track's modulators.
    DeviceId stateDevice = INVALID_DEVICE_ID;
};

}  // namespace magda
