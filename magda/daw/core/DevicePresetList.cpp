// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DevicePresetList.hpp"

#include <algorithm>
#include <map>
#include <mutex>
#include <utility>

#include "../media_db/PresetCategory.hpp"

namespace magda {

namespace {

juce::String text(const std::string& s) {
    return juce::String::fromUTF8(s.c_str());
}

bool sameCategory(const std::string& a, const std::string& b) {
    return text(a).equalsIgnoreCase(text(b));
}

// The Info chunk of each .vstpreset, read once per modification.
std::string metadataCategory(const juce::File& file) {
    if (!file.hasFileExtension("vstpreset"))
        return {};
    static std::mutex mutex;
    static std::map<juce::String, std::pair<juce::Time, std::string>> cache;
    const auto modified = file.getLastModificationTime();
    const std::lock_guard lock(mutex);
    auto& cached = cache[file.getFullPathName()];
    if (cached.first != modified) {
        const auto info = media::readVstPresetInfo(file.getFullPathName().toStdString());
        cached = {modified, info ? info->category : std::string()};
    }
    return cached.second;
}

std::string categoryOf(const std::vector<std::string>& folders, std::string metadata = {}) {
    media::PresetCategorySources sources;
    sources.metadata = std::move(metadata);
    sources.folders = folders;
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
        out.push_back({name, categoryOf(folders), prefix + name, {}});
    }
}

void addPlugin(const std::vector<PluginPresetScanner::Entry>& entries,
               std::vector<std::string>& folders, std::vector<DevicePresetChoice>& out) {
    for (const auto& entry : entries) {
        if (entry.isFolder) {
            folders.push_back(entry.name.toStdString());
            addPlugin(entry.children, folders, out);
            folders.pop_back();
        } else {
            out.push_back(
                {entry.name, categoryOf(folders, metadataCategory(entry.file)), {}, entry.file});
        }
    }
}

}  // namespace

std::vector<DevicePresetChoice> devicePresetEntries(
    const juce::File& magdaDir, const std::vector<PluginPresetScanner::Entry>& pluginFiles) {
    std::vector<DevicePresetChoice> out;
    std::vector<std::string> folders;
    if (magdaDir.isDirectory())
        addMagda(magdaDir, {}, folders, out);
    addPlugin(pluginFiles, folders, out);

    // Uncategorized presets come after every category.
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.category.empty() != b.category.empty())
            return b.category.empty();
        if (const int byCategory = text(a.category).compareIgnoreCase(text(b.category)))
            return byCategory < 0;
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
        if (sameCategory(entries[i].category, entries[*current].category))
            category.push_back(i);
    const auto at = std::find(category.begin(), category.end(), *current) - category.begin();
    const auto count = static_cast<std::ptrdiff_t>(category.size());
    return category[static_cast<size_t>(((at + step) % count + count) % count)];
}

}  // namespace magda
