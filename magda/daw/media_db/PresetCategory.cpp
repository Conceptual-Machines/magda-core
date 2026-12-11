// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PresetCategory.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace magda::media {

namespace {

std::string trimmed(const std::string& text) {
    return juce::String::fromUTF8(text.c_str()).trim().toStdString();
}

std::string joined(const std::vector<std::string>& levels) {
    std::vector<std::string> kept;
    for (const auto& level : levels) {
        auto name = trimmed(level);
        if (!name.empty() && (kept.empty() || !sameCategoryName(kept.back(), name)))
            kept.push_back(std::move(name));
    }
    std::string out;
    for (const auto& name : kept)
        out += (out.empty() ? "" : "/") + name;
    return out;
}

std::vector<std::string> splitLevels(const std::string& text) {
    std::vector<std::string> levels(1);
    for (const char c : text) {
        if (c == '|' || c == '/')
            levels.emplace_back();
        else
            levels.back() += c;
    }
    return levels;
}

std::string titleCase(std::string text) {
    bool wordStart = true;
    for (auto& c : text) {
        if (wordStart)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        wordStart = c == ' ';
    }
    return text;
}

// Standard preset folders hold <vendor>/<plug-in>/ under: "VST3 Presets", Audio/Presets (AU),
// and .vst3/presets or vst3/presets on Linux.
bool isPresetAnchor(const std::vector<std::string>& folders, size_t i) {
    const auto parent = i > 0 ? std::string_view(folders[i - 1]) : std::string_view();
    return sameCategoryName(folders[i], "VST3 Presets") ||
           (folders[i] == "Presets" && parent == "Audio") ||
           (folders[i] == "presets" && (parent == ".vst3" || parent == "vst3"));
}

template <typename T> bool readValue(std::ifstream& in, T& value) {
    std::array<char, sizeof(T)> bytes{};
    if (!in.read(bytes.data(), bytes.size()))
        return false;
    std::memcpy(&value, bytes.data(), sizeof(T));  // the file is little-endian, as is every target
    return true;
}

}  // namespace

bool sameCategoryName(std::string_view a, std::string_view b) {
    const auto lower = [](char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
                                              [&](char x, char y) { return lower(x) == lower(y); });
}

std::string presetCategory(const PresetCategorySources& sources) {
    if (auto fromMetadata = joined(splitLevels(sources.metadata)); !fromMetadata.empty())
        return fromMetadata;

    std::vector<std::string> folders;
    for (const auto& folder : sources.folders) {
        const bool namesDevice =
            std::any_of(sources.deviceNames.begin(), sources.deviceNames.end(),
                        [&](const std::string& name) { return sameCategoryName(name, folder); });
        if (!namesDevice)
            folders.push_back(folder);
    }
    if (auto fromFolders = joined(folders); !fromFolders.empty())
        return fromFolders;

    for (const auto& tag : sources.tags) {
        if (auto name = trimmed(tag); !name.empty())
            return titleCase(name);
    }
    return {};
}

std::vector<CategoryNode> categoryTree(const std::vector<CategoryCount>& counts) {
    std::vector<CategoryNode> roots;
    for (const auto& entry : counts) {
        auto* level = &roots;
        std::string path;
        for (const auto& name : splitLevels(entry.category)) {
            if (name.empty())
                continue;
            auto node = std::find_if(level->begin(), level->end(), [&](const CategoryNode& n) {
                return sameCategoryName(n.name, name);
            });
            if (node == level->end())
                node = level->insert(
                    level->end(),
                    CategoryNode{name, path + (path.empty() ? "" : "/") + name, 0, {}});
            node->count += entry.count;
            path = node->path;
            level = &node->children;
        }
    }
    const auto sortLevel = [](auto& self, std::vector<CategoryNode>& level) -> void {
        std::sort(level.begin(), level.end(), [](const CategoryNode& a, const CategoryNode& b) {
            return juce::String::fromUTF8(a.name.c_str())
                       .compareIgnoreCase(juce::String::fromUTF8(b.name.c_str())) < 0;
        });
        for (auto& node : level)
            self(self, node.children);
    };
    sortLevel(sortLevel, roots);
    return roots;
}

std::vector<std::string> presetCategoryFolders(const std::filesystem::path& file,
                                               const std::filesystem::path& root) {
    std::vector<std::string> folders;
    for (const auto& part : file.parent_path())
        folders.push_back(part.string());

    size_t start = folders.size();
    bool anchored = false;
    for (size_t i = folders.size(); i-- > 0 && !anchored;) {
        if (isPresetAnchor(folders, i)) {
            start = std::min(i + 3, folders.size());
            anchored = true;
        }
    }
    if (!anchored && !root.empty()) {
        std::vector<std::string> rootParts;
        for (const auto& part : root)
            if (!part.empty())
                rootParts.push_back(part.string());
        if (rootParts.size() <= folders.size() &&
            std::equal(rootParts.begin(), rootParts.end(), folders.begin()))
            start = rootParts.size();
    }
    return {folders.begin() + static_cast<std::ptrdiff_t>(start), folders.end()};
}

std::optional<VstPresetInfo> readVstPresetInfo(const std::filesystem::path& file) {
    // Header: "VST3", version, 32-byte class id, chunk list offset (VST3 SDK vstpresetfile.h).
    std::ifstream in(file, std::ios::binary);
    std::array<char, 4> id{};
    std::int32_t version = 0;
    std::array<char, 32> classId{};
    std::int64_t listOffset = 0;
    if (!in.read(id.data(), id.size()) || std::memcmp(id.data(), "VST3", 4) != 0 ||
        !readValue(in, version) || !in.read(classId.data(), classId.size()) ||
        !readValue(in, listOffset) || listOffset <= 0)
        return std::nullopt;

    in.seekg(listOffset);
    std::int32_t count = 0;
    if (!in.read(id.data(), id.size()) || std::memcmp(id.data(), "List", 4) != 0 ||
        !readValue(in, count))
        return std::nullopt;

    constexpr std::int64_t kMaxInfoBytes = 1 << 20;
    for (std::int32_t i = 0; i < count; ++i) {
        std::int64_t offset = 0;
        std::int64_t size = 0;
        if (!in.read(id.data(), id.size()) || !readValue(in, offset) || !readValue(in, size))
            return std::nullopt;
        if (std::memcmp(id.data(), "Info", 4) != 0)
            continue;
        if (size <= 0 || size > kMaxInfoBytes)
            return std::nullopt;
        std::string xml(static_cast<size_t>(size), '\0');
        in.seekg(offset);
        if (!in.read(xml.data(), size))
            return std::nullopt;

        const auto meta =
            juce::parseXML(juce::String::fromUTF8(xml.data(), static_cast<int>(xml.size())));
        if (meta == nullptr)
            return std::nullopt;
        VstPresetInfo info;
        std::string category;
        for (const auto* attribute : meta->getChildWithTagNameIterator("Attribute")) {
            const auto key = attribute->getStringAttribute("id");
            const auto value = attribute->getStringAttribute("value").toStdString();
            if (key == "MusicalInstrument")
                info.category = value;
            else if (key == "MusicalCategory")
                category = value;
            else if (key == "PlugInName")
                info.pluginName = value;
        }
        if (info.category.empty())
            info.category = std::move(category);
        return info;
    }
    return std::nullopt;
}

}  // namespace magda::media
