// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "StateSelectMessage.hpp"

namespace magda {

/**
 * @brief Something a clip's note carries beside its MIDI, sent just ahead of its note-on or
 * note-off (#3938).
 *
 * A SysEx under the non-commercial id 0x7D: F0 7D, what it is, the note's MIDI channel and key,
 * the value, F7. Seven bytes, where a StateSelectMessage is eight. It never leaves the app.
 */
struct NoteTagMessage {
    static constexpr int kSize = 7;

    enum class Kind : std::uint8_t {
        RackChannel = 1,  ///< the channel of the track's multichannel rack the note plays on
    };

    Kind kind = Kind::RackChannel;
    int midiChannel = 1;
    int note = 0;
    int value = 0;

    bool isFor(int channel, int noteNumber) const {
        return midiChannel == channel && note == noteNumber;
    }

    std::array<std::uint8_t, kSize> bytes() const {
        return {0xf0,
                0x7d,
                static_cast<std::uint8_t>(kind),
                static_cast<std::uint8_t>(midiChannel - 1),
                static_cast<std::uint8_t>(note & 0x7f),
                static_cast<std::uint8_t>(value & 0x7f),
                0xf7};
    }

    static std::optional<NoteTagMessage> parse(const std::uint8_t* data, int size) {
        if (size != kSize || data[0] != 0xf0 || data[1] != 0x7d || data[6] != 0xf7 ||
            data[2] != static_cast<std::uint8_t>(Kind::RackChannel))
            return std::nullopt;
        return NoteTagMessage{static_cast<Kind>(data[2]), (data[3] & 0x0f) + 1, data[4], data[5]};
    }
};

/// Whether a message is one of MAGDA's own, which hosted plug-ins and hardware are not sent.
inline bool isAppOnlyMessage(const std::uint8_t* data, int size) {
    return StateSelectMessage::parse(data, size).has_value() ||
           NoteTagMessage::parse(data, size).has_value();
}

}  // namespace magda
