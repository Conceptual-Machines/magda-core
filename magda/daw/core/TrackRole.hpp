// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file TrackRole.hpp
 * @brief What a track holds, from a fixed set whose icon follows from it (#3504).
 */

#pragma once

#include <array>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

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

/** @brief The role a preset category names, as "Pads" or "Synth Bass", for its icon (#3598). */
inline std::optional<TrackRole> trackRoleForCategory(std::string_view category) {
    std::string key;
    for (const char c : category)
        key += (c == ' ' || c == '_')
                   ? '-'
                   : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 14> kAliases{{
        {"bass", "electric-bass"},
        {"guitar", "electric-guitar"},
        {"vocal", "lead-vocal"},
        {"vox", "lead-vocal"},
        {"hihat", "hi-hat"},
        {"hat", "hi-hat"},
        {"perc", "percussion"},
        {"sfx", "fx"},
        {"atmosphere", "atmos"},
        {"ep", "electric-piano"},
        {"e-piano", "electric-piano"},
        {"string", "strings"},
        {"bell", "bells"},
        {"drum", "drums"},
    }};
    const auto lookup = [](std::string_view word) -> std::optional<TrackRole> {
        for (const auto& [alias, id] : kAliases)
            if (word == alias)
                return trackRoleFromId(id);
        return word == "none" ? std::nullopt : trackRoleFromId(word);
    };
    const auto match = [&](std::string_view word) -> std::optional<TrackRole> {
        if (auto role = lookup(word))
            return role;
        if (word.size() > 1 && word.back() == 's')
            return lookup(word.substr(0, word.size() - 1));
        return std::nullopt;
    };
    if (auto role = match(key))
        return role;
    // "Synth Bass" names a bass, "Soft Pad" a pad.
    if (const auto dash = key.rfind('-'); dash != std::string::npos)
        return match(std::string_view(key).substr(dash + 1));
    return std::nullopt;
}

}  // namespace magda
