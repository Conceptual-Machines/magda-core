// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "InspectorSections.hpp"

#include <algorithm>
#include <array>
#include <string>

#include "Config.hpp"
#include "StringTable.hpp"

namespace magda::inspector_sections {

namespace {

struct Entry {
    Section section;
    Inspector inspector;
    const char* id;  // stored in the preferences: never rename one
    const char* titleKey;
};

constexpr std::array kEntries{
    Entry{Section::TrackRouting, Inspector::Track, "track.routing", "inspector.routing"},
    Entry{Section::TrackFx, Inspector::Track, "track.fx", "inspector.fx"},
    Entry{Section::TrackSends, Inspector::Track, "track.sends", "inspector.sends"},
    Entry{Section::TrackMods, Inspector::Track, "track.mods", "inspector.mods"},
    Entry{Section::TrackMacros, Inspector::Track, "track.macros", "inspector.macros"},
    Entry{Section::TrackClips, Inspector::Track, "track.clips", "inspector.clips"},
    Entry{Section::TrackArticulations, Inspector::Track, "track.articulations",
          "inspector.articulations"},
    Entry{Section::MasterOutput, Inspector::Master, "master.output", "inspector.output"},
    Entry{Section::MasterRouting, Inspector::Master, "master.routing", "inspector.routing"},
    Entry{Section::MasterFx, Inspector::Master, "master.fx", "inspector.fx"},
    Entry{Section::MasterLatency, Inspector::Master, "master.latency", "inspector.latency"},
    Entry{Section::MasterMods, Inspector::Master, "master.mods", "inspector.mods"},
    Entry{Section::MasterMacros, Inspector::Master, "master.macros", "inspector.macros"},
    Entry{Section::ClipPosition, Inspector::Clip, "clip.clip", "inspector.clip"},
    Entry{Section::ClipMix, Inspector::Clip, "clip.mix", "inspector.mix"},
    Entry{Section::ClipWarp, Inspector::Clip, "clip.warp", "inspector.warp"},
    Entry{Section::ClipPitch, Inspector::Clip, "clip.pitch", "inspector.pitch"},
    Entry{Section::ClipFades, Inspector::Clip, "clip.fades", "inspector.fades"},
    Entry{Section::ClipTimeBend, Inspector::Clip, "clip.timeBend", "inspector.time_bend"},
    Entry{Section::ClipLabels, Inspector::Clip, "clip.labels", "inspector.labels"},
    Entry{Section::ClipLaunch, Inspector::Clip, "clip.launch", "inspector.launch"},
    Entry{Section::DeviceMods, Inspector::Device, "device.mods", "inspector.mods"},
    Entry{Section::DeviceMacros, Inspector::Device, "device.macros", "inspector.macros"},
    Entry{Section::DeviceAbout, Inspector::Device, "device.about", "inspector.about"},
};

const Entry& entryOf(Section section) {
    return *std::ranges::find(kEntries, section, &Entry::section);
}

void store(const std::vector<std::string>& hidden) {
    auto& config = Config::getInstance();
    config.setHiddenInspectorSections(hidden);
    config.save();
}

}  // namespace

std::vector<Section> sectionsOf(Inspector inspector) {
    std::vector<Section> sections;
    for (const auto& entry : kEntries)
        if (entry.inspector == inspector)
            sections.push_back(entry.section);
    return sections;
}

juce::String title(Section section) {
    return tr(entryOf(section).titleKey);
}

juce::String storedId(Section section) {
    return entryOf(section).id;
}

bool isShown(Section section) {
    return !std::ranges::contains(Config::getInstance().getHiddenInspectorSections(),
                                  std::string(entryOf(section).id));
}

void setShown(Section section, bool shown) {
    if (shown == isShown(section))
        return;
    auto hidden = Config::getInstance().getHiddenInspectorSections();
    if (shown)
        std::erase(hidden, entryOf(section).id);
    else
        hidden.emplace_back(entryOf(section).id);
    store(hidden);
}

void showAll(Inspector inspector) {
    const auto sections = hiddenIn(inspector);
    if (sections.empty())
        return;
    auto hidden = Config::getInstance().getHiddenInspectorSections();
    for (const auto section : sections)
        std::erase(hidden, entryOf(section).id);
    store(hidden);
}

std::vector<Section> hiddenIn(Inspector inspector) {
    auto sections = sectionsOf(inspector);
    std::erase_if(sections, isShown);
    return sections;
}

}  // namespace magda::inspector_sections
