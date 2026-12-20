// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <magda/sdk/device/Midi.hpp>
#include <span>

namespace magda::daw::audio::midi_rules {

/// What the Key device does with a note outside its scale.
enum class OutOfScale { Off = 0, Nearest, Up, Down, Drop };

struct KeySettings {
    int root = 0;  ///< Pitch class, 0 = C.
    OutOfScale outOfScale = OutOfScale::Off;
    int steps = 0;  ///< Scale degrees.
    int semitones = 0;
    int octaves = 0;
    bool operator==(const KeySettings&) const = default;
};

namespace detail {
constexpr int floorDiv(int a, int b) noexcept {
    return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0);
}
constexpr int floorMod(int a, int b) noexcept {
    return a - floorDiv(a, b) * b;
}
constexpr bool contains(std::span<const int> scale, int pitchClass) noexcept {
    return std::ranges::find(scale, pitchClass) != scale.end();
}
}  // namespace detail

/**
 * @brief The note @p note becomes under @p key in @p scale, or -1 when it is dropped.
 *
 * The note is fitted to the scale first, then moved by scale steps, then by semitones and
 * octaves. A step from a note outside the scale keeps its distance from the scale note below it.
 * @p scale holds pitch classes from the root, ascending, starting at 0.
 */
constexpr int keyNote(int note, const KeySettings& key, std::span<const int> scale) noexcept {
    using namespace detail;
    if (scale.empty())
        return -1;
    const int degrees = static_cast<int>(scale.size());
    int pitchClass = floorMod(note - key.root, 12);
    if (!contains(scale, pitchClass)) {
        int up = 1;
        while (!contains(scale, floorMod(pitchClass + up, 12)))
            ++up;
        int down = 1;
        while (!contains(scale, floorMod(pitchClass - down, 12)))
            ++down;
        switch (key.outOfScale) {
            case OutOfScale::Off:
                break;
            case OutOfScale::Drop:
                return -1;
            case OutOfScale::Up:
                note += up;
                break;
            case OutOfScale::Down:
                note -= down;
                break;
            case OutOfScale::Nearest:
                note += up < down ? up : -down;
                break;
        }
        pitchClass = floorMod(note - key.root, 12);
    }

    if (key.steps != 0) {
        int degree = 0;
        for (int i = 0; i < degrees; ++i)
            if (scale[static_cast<std::size_t>(i)] <= pitchClass)
                degree = i;
        const int offset = pitchClass - scale[static_cast<std::size_t>(degree)];
        const int octave = floorDiv(note - key.root, 12);
        const int target = octave * degrees + degree + key.steps;
        note = key.root + floorDiv(target, degrees) * 12 +
               scale[static_cast<std::size_t>(floorMod(target, degrees))] + offset;
    }

    note += key.semitones + 12 * key.octaves;
    return note >= 0 && note <= 127 ? note : -1;
}

/// A note-on (velocity above 0) or note-off at @p sample of the block.
inline sdk::MidiEvent noteEvent(bool on, int channel, int note, int velocity,
                                std::uint32_t sourceId, std::int32_t sample = 0) {
    const std::array<std::uint8_t, 3> bytes{
        static_cast<std::uint8_t>((on ? 0x90 : 0x80) | (channel & 0x0F)),
        static_cast<std::uint8_t>(note & 0x7F), static_cast<std::uint8_t>(on ? velocity : 0)};
    return sdk::MidiEvent::fromBytes(bytes.data(), 3, sample, 0.0f, sourceId);
}

/// The message kinds the Filter switches on and off.
enum class MessageKind { Note, Controller, PitchBend, Pressure, Program, Other };

/// The kind of the message whose status byte is @p status.
constexpr MessageKind messageKind(std::uint8_t status) noexcept {
    switch (status & 0xF0) {
        case 0x80:
        case 0x90:
            return MessageKind::Note;
        case 0xA0:
        case 0xD0:
            return MessageKind::Pressure;
        case 0xB0:
            return MessageKind::Controller;
        case 0xC0:
            return MessageKind::Program;
        case 0xE0:
            return MessageKind::PitchBend;
        default:
            return MessageKind::Other;
    }
}

struct FilterSettings {
    int noteLow = 0;
    int noteHigh = 127;
    int velocityLow = 1;
    int velocityHigh = 127;
    int channel = 0;                                                ///< 1-16; 0 is every channel.
    std::array<bool, 6> kinds{true, true, true, true, true, true};  ///< By MessageKind.
    bool operator==(const FilterSettings&) const = default;
};

/**
 * @brief Whether the Filter passes a message on its own merits.
 *
 * A note-off is not judged here: it follows its note-on. Velocity applies to note-ons, the note
 * range to notes and poly pressure, the channel to every channel message.
 */
constexpr bool filterPasses(std::span<const std::uint8_t> bytes,
                            const FilterSettings& filter) noexcept {
    if (bytes.empty())
        return false;
    const auto status = bytes[0];
    const auto kind = messageKind(status);
    if (!filter.kinds[static_cast<std::size_t>(kind)])
        return false;
    if (kind == MessageKind::Other)
        return true;
    if (filter.channel != 0 && (status & 0x0F) + 1 != filter.channel)
        return false;
    const bool hasNote =
        (status & 0xF0) == 0x80 || (status & 0xF0) == 0x90 || (status & 0xF0) == 0xA0;
    if (hasNote && bytes.size() > 1 && (bytes[1] < filter.noteLow || bytes[1] > filter.noteHigh))
        return false;
    const bool noteOn = (status & 0xF0) == 0x90 && bytes.size() > 2 && bytes[2] > 0;
    return !noteOn || (bytes[2] >= filter.velocityLow && bytes[2] <= filter.velocityHigh);
}

/**
 * @brief The notes pressed into a device, by input channel and note, and what each sounds as.
 *
 * A pressed note may be silent (dropped or blocked) and start later, when the device's settings
 * change; a sounding one ends at the pitch it went out at. Two input notes on one output note are
 * counted, so the output note ends with the last of them. Fixed size: it lives on the audio thread.
 */
/// Whether @p bytes is a channel mode message that ends the channel's notes (CC 120, 123-127).
constexpr bool endsChannelNotes(std::span<const std::uint8_t> bytes) {
    return bytes.size() >= 2 && (bytes[0] & 0xF0) == 0xB0 && (bytes[1] == 120 || bytes[1] >= 123);
}

class HeldNotes {
  public:
    static constexpr int kNoNote = -1;

    /// Records input @p note on @p channel (0-15) as pressed, silent until sound().
    void press(int channel, int note, int velocity, std::uint32_t sourceId) noexcept {
        const auto i = index(channel, note);
        velocity_[i] = static_cast<std::uint8_t>(velocity);
        source_[i] = sourceId;
    }

    /**
     * @brief Records that pressed input @p note on @p channel now sounds as @p sent: true when
     *        @p sent starts, false when another input note already holds it.
     */
    bool sound(int channel, int note, int sent) noexcept {
        auto& slot = sent_[index(channel, note)];
        if (slot != kNoNote)
            release(channel, slot);
        slot = static_cast<std::int8_t>(sent);
        return ++counts_[index(channel, sent)] == 1;
    }

    /**
     * @brief Stops input @p note on @p channel sounding, keeping it pressed: the output note to
     *        end, or kNoNote when it was silent or another input note still holds that note.
     */
    int silence(int channel, int note) noexcept {
        auto& slot = sent_[index(channel, note)];
        const int sent = slot;
        slot = kNoNote;
        if (sent == kNoNote)
            return kNoNote;
        return release(channel, sent) ? sent : kNoNote;
    }

    /// Releases input @p note on @p channel: as silence(), and it is no longer pressed.
    int noteOff(int channel, int note) noexcept {
        velocity_[index(channel, note)] = 0;
        return silence(channel, note);
    }

    bool isPressed(int channel, int note) const noexcept {
        return velocity_[index(channel, note)] != 0;
    }

    /// Whether input @p note on @p channel is sounding.
    bool isHeld(int channel, int note) const noexcept {
        return sent_[index(channel, note)] != kNoNote;
    }

    /// The note input @p note on @p channel is sounding as, or kNoNote.
    int sentNote(int channel, int note) const noexcept {
        return sent_[index(channel, note)];
    }

    /// Calls @p visit(channel, note, sent, velocity, sourceId) for every pressed note.
    template <typename Visit> void forEachPressed(Visit&& visit) const {
        for (int channel = 0; channel < 16; ++channel)
            for (int note = 0; note < 128; ++note) {
                const auto i = index(channel, note);
                if (velocity_[i] != 0)
                    visit(channel, note, static_cast<int>(sent_[i]), static_cast<int>(velocity_[i]),
                          source_[i]);
            }
    }

    /// The pitch classes sounding, as bits 0 (C) to 11 (B).
    std::uint16_t soundingPitchClasses() const noexcept {
        std::uint16_t classes = 0;
        for (int channel = 0; channel < 16; ++channel)
            for (int note = 0; note < 128; ++note)
                if (counts_[index(channel, note)] > 0)
                    classes |= static_cast<std::uint16_t>(1u << (note % 12));
        return classes;
    }

    /// Forgets every note on @p channel, as after an All Notes Off there.
    void clearChannel(int channel) noexcept {
        const auto first = index(channel, 0);
        std::fill_n(sent_.begin() + first, 128, static_cast<std::int8_t>(kNoNote));
        std::fill_n(counts_.begin() + first, 128, std::uint8_t{0});
        std::fill_n(velocity_.begin() + first, 128, std::uint8_t{0});
    }

    void clear() noexcept {
        sent_.fill(kNoNote);
        counts_.fill(0);
        velocity_.fill(0);
    }

    HeldNotes() noexcept {
        clear();
    }

  private:
    static constexpr std::size_t index(int channel, int note) noexcept {
        return static_cast<std::size_t>((channel & 0x0F) * 128 + (note & 0x7F));
    }
    /// True when this was the last input note holding @p sent.
    bool release(int channel, int sent) noexcept {
        auto& count = counts_[index(channel, sent)];
        if (count > 0)
            --count;
        return count == 0;
    }

    std::array<std::int8_t, 16 * 128> sent_{};
    std::array<std::uint8_t, 16 * 128> counts_{};
    std::array<std::uint8_t, 16 * 128> velocity_{};  ///< 0 when not pressed.
    std::array<std::uint32_t, 16 * 128> source_{};
};

}  // namespace magda::daw::audio::midi_rules
