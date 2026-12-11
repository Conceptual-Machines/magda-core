// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file TrackRole.hpp
 * @brief What a track holds, from a fixed set whose icon follows from it (#3504).
 */

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace magda {

/** @brief A track's role, in menu order; a project saves its id, so the order can change. */
enum class TrackRole : std::uint8_t {
    None,
    Kick,
    Snare,
    Clap,
    HiHat,
    Cymbal,
    Tom,
    Overheads,
    Room,
    Percussion,
    HandDrums,
    Timpani,
    Shaker,
    Break,
    Drums,
    ElectricBass,
    Sub,
    MidBass,
    Bass808,
    Reese,
    Acid,
    Growl,
    PluckBass,
    Contrabass,
    Piano,
    ElectricPiano,
    Keys,
    Organ,
    ElectricGuitar,
    AcousticGuitar,
    Bells,
    Mallets,
    Strings,
    Violin,
    Viola,
    Cello,
    Harp,
    Brass,
    Woodwinds,
    Synth,
    Modular,
    Granular,
    Lead,
    Pad,
    Pluck,
    Arp,
    Chords,
    LeadVocal,
    BackingVocals,
    Choir,
    VocalChop,
    Fx,
    Riser,
    Impact,
    Atmos,
    Texture,
    Noise,
    Sample,
};

inline constexpr int kTrackRoleCount = static_cast<int>(TrackRole::Sample) + 1;

namespace track_role_detail {
struct Entry {
    std::string_view id;
    std::string_view name;
};
inline constexpr std::array<Entry, kTrackRoleCount> kEntries{{
    {"none", "None"},
    {"kick", "Kick"},
    {"snare", "Snare"},
    {"clap", "Clap"},
    {"hi-hat", "Hi-Hat"},
    {"cymbal", "Cymbal"},
    {"tom", "Tom"},
    {"overheads", "Overheads"},
    {"room", "Room"},
    {"percussion", "Percussion"},
    {"hand-drums", "Hand Drums"},
    {"timpani", "Timpani"},
    {"shaker", "Shaker"},
    {"break", "Break"},
    {"drums", "Drums"},
    {"electric-bass", "Electric Bass"},
    {"sub", "Sub"},
    {"mid-bass", "Mid Bass"},
    {"808", "808"},
    {"reese", "Reese"},
    {"acid", "Acid"},
    {"growl", "Growl"},
    {"pluck-bass", "Pluck Bass"},
    {"contrabass", "Contrabass"},
    {"piano", "Piano"},
    {"electric-piano", "Electric Piano"},
    {"keys", "Keys"},
    {"organ", "Organ"},
    {"electric-guitar", "Electric Guitar"},
    {"acoustic-guitar", "Acoustic Guitar"},
    {"bells", "Bells"},
    {"mallets", "Mallets"},
    {"strings", "Strings"},
    {"violin", "Violin"},
    {"viola", "Viola"},
    {"cello", "Cello"},
    {"harp", "Harp"},
    {"brass", "Brass"},
    {"woodwinds", "Woodwinds"},
    {"synth", "Synth"},
    {"modular", "Modular"},
    {"granular", "Granular"},
    {"lead", "Lead"},
    {"pad", "Pad"},
    {"pluck", "Pluck"},
    {"arp", "Arp"},
    {"chords", "Chords"},
    {"lead-vocal", "Lead Vocal"},
    {"backing-vocals", "Backing Vocals"},
    {"choir", "Choir"},
    {"vocal-chop", "Vocal Chop"},
    {"fx", "FX"},
    {"riser", "Riser"},
    {"impact", "Impact"},
    {"atmos", "Atmos"},
    {"texture", "Texture"},
    {"noise", "Noise"},
    {"sample", "Sample"},
}};
}  // namespace track_role_detail

/// The stable id a project file and the Remote API carry.
constexpr std::string_view trackRoleId(TrackRole role) {
    return track_role_detail::kEntries[static_cast<std::size_t>(role)].id;
}

constexpr std::string_view trackRoleName(TrackRole role) {
    return track_role_detail::kEntries[static_cast<std::size_t>(role)].name;
}

constexpr std::optional<TrackRole> trackRoleFromId(std::string_view id) {
    for (int i = 0; i < kTrackRoleCount; ++i)
        if (track_role_detail::kEntries[static_cast<std::size_t>(i)].id == id)
            return static_cast<TrackRole>(i);
    return std::nullopt;
}

}  // namespace magda
