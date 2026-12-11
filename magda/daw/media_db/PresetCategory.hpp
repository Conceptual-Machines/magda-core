// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace magda::media {

/** @brief What a preset's category can come from, most trusted first (#3598). */
struct PresetCategorySources {
    /// The category the preset file stores, levels split by '|' or '/'.
    std::string metadata;
    /// Folders between the preset root and the file, outermost first.
    std::vector<std::string> folders;
    /// Names of the vendor and devices, whose folders say nothing about the sound.
    std::vector<std::string> deviceNames;
    std::vector<std::string> tags;
};

/** @brief Whether two category names match, case ignored for ASCII letters as SQLite's NOCASE. */
bool sameCategoryName(std::string_view a, std::string_view b);

/** @brief The category path, levels joined by '/', from the first source that names one. */
std::string presetCategory(const PresetCategorySources& sources);

/** @brief Folders the category reads; past the vendor and plug-in in a standard preset folder. */
std::vector<std::string> presetCategoryFolders(const std::filesystem::path& file,
                                               const std::filesystem::path& root);

/** @brief How many presets one category holds directly. */
struct CategoryCount {
    std::string category;
    int count = 0;
};

/** @brief A category tree node; its count includes every category under it. */
struct CategoryNode {
    std::string name;
    /// The full path, as "Bass/Reese".
    std::string path;
    int count = 0;
    std::vector<CategoryNode> children;
};

/** @brief The tree of @p counts, alphabetical; spellings differing in case share a node. */
std::vector<CategoryNode> categoryTree(const std::vector<CategoryCount>& counts);

/** @brief The attributes a .vstpreset's Info chunk holds that the category reads. */
struct VstPresetInfo {
    /// MusicalInstrument, or MusicalCategory when absent: "Bass|Synth Bass".
    std::string category;
    std::string pluginName;
};

/** @brief Reads the Info chunk of a .vstpreset; nullopt for a file without one. */
std::optional<VstPresetInfo> readVstPresetInfo(const std::filesystem::path& file);

}  // namespace magda::media
