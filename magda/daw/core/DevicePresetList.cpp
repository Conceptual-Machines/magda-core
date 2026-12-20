// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DevicePresetList.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <utility>

#include "../media_db/PresetCategory.hpp"
#include "../media_db/PresetDbIndexer.hpp"

namespace magda {

namespace {

// Categories group and sort as SQLite's NOCASE compares them: ASCII case ignored.
std::string categoryKey(const std::string& category) {
    std::string key = category;
    for (auto& c : key)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return key;
}

struct FileHints {
    juce::Time modified;
    std::string metadata;
    std::vector<std::string> tags;
};

// What a preset file says of its category: a .vstpreset's Info chunk, an .mps file's tags.
// Read once per modification.
FileHints hintsOf(const juce::File& file) {
    static std::mutex mutex;
    static std::map<juce::String, FileHints> cache;
    const auto modified = file.getLastModificationTime();
    const std::lock_guard lock(mutex);
    auto& cached = cache[file.getFullPathName()];
    if (cached.modified != modified) {
        cached = {modified, {}, {}};
        if (file.hasFileExtension("vstpreset")) {
            if (const auto info = media::readVstPresetInfo(file.getFullPathName().toStdString()))
                cached.metadata = info->category;
        } else if (file.hasFileExtension("mps")) {
            cached.tags = media::readPresetTags(file.loadFileAsString().toStdString());
        }
    }
    return cached;
}

std::string categoryOf(const std::vector<std::string>& folders, const juce::File& file) {
    auto hints = hintsOf(file);
    media::PresetCategorySources sources;
    sources.metadata = std::move(hints.metadata);
    sources.folders = folders;
    sources.tags = std::move(hints.tags);
    return media::presetCategory(sources);
}

void addMagda(const juce::File& dir, const juce::String& prefix, std::vector<std::string>& folders,
              std::vector<DevicePresetChoice>& out) {
    for (const auto& sub : dir.findChildFiles(juce::File::findDirectories, false)) {
        folders.push_back(sub.getFileName().toStdString());
        addMagda(sub, prefix + sub.getFileName() + "/", folders, out);
        folders.pop_back();
    }
    for (const auto& file : dir.findChildFiles(juce::File::findFiles, false, "*.mps")) {
        const auto name = file.getFileNameWithoutExtension();
        out.push_back({name, categoryOf(folders, file), prefix + name, {}, {}});
    }
}

void addPlugin(const std::vector<PluginPresetScanner::Entry>& entries, const juce::String& prefix,
               std::vector<std::string>& folders, std::vector<DevicePresetChoice>& out) {
    for (const auto& entry : entries) {
        if (entry.isFolder) {
            folders.push_back(entry.name.toStdString());
            addPlugin(entry.children, prefix + entry.name + "/", folders, out);
            folders.pop_back();
        } else {
            out.push_back(
                {entry.name, categoryOf(folders, entry.file), {}, entry.file, prefix + entry.name});
        }
    }
}

}  // namespace

std::vector<DevicePresetChoice> devicePresetEntries(
    const std::vector<juce::File>& magdaDirs,
    const std::vector<PluginPresetScanner::Entry>& pluginFiles) {
    std::vector<DevicePresetChoice> out;
    std::vector<std::string> folders;
    for (const auto& dir : magdaDirs) {
        if (!dir.isDirectory())
            continue;
        std::vector<DevicePresetChoice> found;
        addMagda(dir, {}, folders, found);
        for (auto& entry : found)
            if (std::ranges::none_of(out, [&](const auto& e) {
                    return juce::File::areFileNamesCaseSensitive()
                               ? e.magdaPath == entry.magdaPath
                               : e.magdaPath.equalsIgnoreCase(entry.magdaPath);
                }))
                out.push_back(std::move(entry));
    }
    addPlugin(pluginFiles, {}, folders, out);

    // Uncategorized presets come after every category.
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.category.empty() != b.category.empty())
            return b.category.empty();
        if (const auto ka = categoryKey(a.category), kb = categoryKey(b.category); ka != kb)
            return ka < kb;
        return a.name.compareNatural(b.name) < 0;
    });
    return out;
}

std::optional<size_t> findDevicePreset(const std::vector<DevicePresetChoice>& entries,
                                       const juce::String& presetName) {
    if (presetName.isEmpty())
        return std::nullopt;
    for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].magdaPath == presetName)
            return i;
    for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].pluginPath == presetName)
            return i;
    // Projects saved before #3598 name a plug-in preset by its file alone.
    for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].magdaPath.isEmpty() &&
            entries[i].pluginFile.getFileNameWithoutExtension() == presetName)
            return i;
    return std::nullopt;
}

std::optional<size_t> steppedDevicePreset(const std::vector<DevicePresetChoice>& entries,
                                          std::optional<size_t> current, int step) {
    if (entries.empty())
        return std::nullopt;
    if (!current || *current >= entries.size())
        return step < 0 ? entries.size() - 1 : 0;

    std::vector<size_t> category;
    for (size_t i = 0; i < entries.size(); ++i)
        if (media::sameCategoryName(entries[i].category, entries[*current].category))
            category.push_back(i);
    const auto at = std::find(category.begin(), category.end(), *current) - category.begin();
    const auto count = static_cast<std::ptrdiff_t>(category.size());
    return category[static_cast<size_t>(((at + step) % count + count) % count)];
}

}  // namespace magda
