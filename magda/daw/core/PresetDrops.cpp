// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PresetDrops.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <vector>

#include "PadCommands.hpp"
#include "RackDevices.hpp"
#include "TrackCommands.hpp"
#include "TrackManager.hpp"
#include "UndoManager.hpp"

namespace magda {

namespace {

using Kind = PresetManager::PresetRef::Kind;

PresetDropResult failed(const juce::String& title, const juce::String& error) {
    return {false, 0, title, error};
}

PresetDropResult inserted(int count) {
    return {true, count, {}, {}};
}

/// PresetManager::readPresetFileContent(), kept: a drag asks on every mouse move.
std::optional<PresetManager::PresetFileContent> presetContent(const juce::File& file) {
    struct Entry {
        juce::Time modified;
        juce::int64 size = 0;
        std::optional<PresetManager::PresetFileContent> content;
    };
    static std::map<juce::String, Entry> known;
    constexpr size_t kMaxKnown = 1024;

    if (!file.hasFileExtension(".mps"))
        return std::nullopt;
    const auto modified = file.getLastModificationTime();
    const auto size = file.getSize();
    const auto path = file.getFullPathName();
    if (const auto it = known.find(path);
        it != known.end() && it->second.modified == modified && it->second.size == size)
        return it->second.content;

    if (known.size() >= kMaxKnown)
        known.clear();
    auto content = PresetManager::readPresetFileContent(file);
    known[path] = {modified, size, content};
    return content;
}

bool loadChainElements(const PresetManager::PresetRef& ref, std::vector<ChainElement>& elements) {
    auto& presets = PresetManager::getInstance();
    return ref.inLibrary() ? presets.loadChainPreset(ref.name, elements)
                           : presets.loadChainPresetFile(ref.file, elements);
}

bool loadRack(const PresetManager::PresetRef& ref, RackInfo& rack) {
    auto& presets = PresetManager::getInstance();
    return ref.inLibrary() ? presets.loadRackPreset(ref.name, rack)
                           : presets.loadRackPresetFile(ref.file, rack);
}

bool loadDeviceInfo(const PresetManager::PresetRef& ref, DeviceInfo& device) {
    auto& presets = PresetManager::getInstance();
    return ref.inLibrary() ? presets.loadDevicePreset(ref.pluginFolder, ref.name, device)
                           : presets.loadDevicePresetFile(ref.pluginFolder, ref.file, device);
}

bool loadTrack(const PresetManager::PresetRef& ref, PresetManager::TrackPreset& preset) {
    auto& presets = PresetManager::getInstance();
    if (!ref.inLibrary())
        return presets.loadTrackPresetFile(ref.file, preset);
    const auto metadata = presets.getTrackPresetMetadata();
    const auto found = std::ranges::find_if(metadata, [&ref](const auto& m) {
        return (m.category.isEmpty() ? m.name : m.category + "/" + m.name) == ref.name;
    });
    return found != metadata.end() && presets.loadTrackPresetById(found->id, preset);
}

PresetDropResult loadChain(const PresetManager::PresetRef& ref, const ChainNodePath& chainPath,
                           int insertIndex) {
    constexpr auto title = "Load Chain Preset Failed";
    auto& presets = PresetManager::getInstance();
    std::vector<ChainElement> elements;
    if (!loadChainElements(ref, elements))
        return failed(title, presets.getLastError());

    auto& tracks = TrackManager::getInstance();
    if (chainPath.steps.empty()) {
        auto* track = tracks.getTrack(chainPath.trackId);
        if (track == nullptr)
            return failed(title, "Failed to apply preset to track.");
        // Named first: applying it notifies the preset box, which reads the name.
        const auto previousName = track->chainPresetName;
        track->chainPresetName = ref.inLibrary() ? ref.name : juce::String();
        if (!tracks.applyChainPreset(chainPath.trackId, std::move(elements))) {
            track->chainPresetName = previousName;
            return failed(title, "Failed to apply preset to track.");
        }
        return inserted(0);
    }

    const auto count = static_cast<int>(elements.size());
    if (count == 0)
        return inserted(0);
    if (!tracks.insertChainElementsByPath(chainPath, std::move(elements), insertIndex))
        return failed(title, "Failed to add the preset's devices to the chain.");
    return inserted(count);
}

PresetDropResult loadDevice(const PresetManager::PresetRef& ref, const ChainNodePath& chainPath,
                            int insertIndex) {
    constexpr auto title = "Load Device Preset Failed";
    auto& presets = PresetManager::getInstance();
    DeviceInfo device;
    if (!loadDeviceInfo(ref, device))
        return failed(title, presets.getLastError());

    auto& tracks = TrackManager::getInstance();
    const auto added = chainPath.steps.empty()
                           ? tracks.addDeviceToTrack(chainPath.trackId, device, insertIndex)
                           : tracks.addDeviceToChainByPath(chainPath, device, insertIndex);
    if (added == INVALID_DEVICE_ID)
        return failed(title, "This chain can't take the device.");
    return inserted(1);
}

}  // namespace

bool insertRackPreset(const ChainNodePath& chainPath, RackInfo rack, int insertIndex) {
    if (chainPath.trackId == INVALID_TRACK_ID)
        return false;

    std::vector<ChainElement> elements;
    elements.emplace_back(std::make_unique<RackInfo>(std::move(rack)));

    auto command =
        std::make_unique<PasteChainElementsCommand>(chainPath, std::move(elements), insertIndex);
    // The command is only kept, and so only readable, when executeCommand says it mutated.
    const auto* paste = command.get();
    return UndoManager::getInstance().executeCommand(std::move(command)) && paste->didPaste();
}

std::optional<PresetManager::PresetRef> chainDropPreset(const juce::File& file) {
    auto ref = PresetManager::getInstance().classifyPresetFile(file);
    if (!ref.has_value())
        if (const auto content = presetContent(file))
            ref = PresetManager::PresetRef{
                content->kind, file.getFileNameWithoutExtension(), {}, file};
    if (ref.has_value() && ref->kind != Kind::Curve)
        return ref;
    return std::nullopt;
}

bool magdaPresetFitsDevice(const juce::File& file, const DeviceInfo& device) {
    const auto content = presetContent(file);
    return content.has_value() && content->kind == Kind::Device && content->pluginId.isNotEmpty() &&
           content->pluginId == device.pluginId;
}

PresetDropResult loadPresetIntoChain(const PresetManager::PresetRef& ref,
                                     const ChainNodePath& chainPath, int insertIndex) {
    switch (ref.kind) {
        case Kind::Chain:
            return loadChain(ref, chainPath, insertIndex);
        case Kind::Device:
            return loadDevice(ref, chainPath, insertIndex);
        case Kind::Rack: {
            constexpr auto title = "Load Rack Preset Failed";
            auto& presets = PresetManager::getInstance();
            RackInfo rack;
            if (!loadRack(ref, rack))
                return failed(title, presets.getLastError());
            std::vector<ChainElement> elements;
            elements.push_back(makeRackElement(std::move(rack)));
            if (!TrackManager::getInstance().insertChainElementsByPath(
                    chainPath, std::move(elements), insertIndex))
                return failed(title, "Failed to add the rack to the chain.");
            return inserted(1);
        }
        case Kind::Curve:
            break;
    }
    return {};
}

PresetDropResult dropPresetIntoChain(const PresetManager::PresetRef& ref,
                                     const ChainNodePath& chainPath, int insertIndex) {
    // A pad's chain is undone by the grid's pad snapshot, which covers every kind.
    if (chainPath.isPadOwned()) {
        const auto gridPath =
            TrackManager::getInstance().findDevicePath(chainPath.getPadOwnerDeviceId());
        if (!gridPath.isValid())
            return {};
        PresetDropResult result;
        editPads(gridPath, "Load Pad Preset",
                 [&] { result = loadPresetIntoChain(ref, chainPath, insertIndex); });
        return result;
    }

    if (ref.kind != Kind::Rack)
        return loadPresetIntoChain(ref, chainPath, insertIndex);

    auto& presets = PresetManager::getInstance();
    RackInfo rack;
    if (!loadRack(ref, rack))
        return failed("Load Rack Preset Failed", presets.getLastError());
    if (!insertRackPreset(chainPath, std::move(rack), insertIndex))
        return failed("Load Rack Preset Failed", "Failed to add the rack to the chain.");
    return inserted(1);
}

std::vector<PresetManager::PresetRef> chainDropPresets(const juce::StringArray& files) {
    std::vector<PresetManager::PresetRef> presets;
    for (const auto& path : files)
        if (auto ref = chainDropPreset(juce::File(path)))
            presets.push_back(std::move(*ref));
    return presets;
}

std::vector<PresetDropResult> createTracksFromPresets(
    const std::vector<PresetManager::PresetRef>& presets) {
    auto& pm = PresetManager::getInstance();
    auto& undo = UndoManager::getInstance();
    std::vector<PresetDropResult> failures;
    CompoundOperationScope scope("Add Tracks from Presets");

    for (const auto& ref : presets) {
        const auto leaf = ref.name.fromLastOccurrenceOf("/", false, false);
        if (ref.kind == Kind::Chain) {
            PresetManager::TrackPreset preset;
            if (!loadTrack(ref, preset)) {
                failures.push_back(failed("Load Track Preset Failed", pm.getLastError()));
                continue;
            }
            undo.executeCommand(
                std::make_unique<CreateTrackFromPresetCommand>(std::move(preset.track), leaf));
        } else if (ref.kind == Kind::Rack) {
            // Read first, so a broken file is reported instead of leaving an empty track.
            if (RackInfo readable; !loadRack(ref, readable)) {
                failures.push_back(failed("Load Rack Preset Failed", pm.getLastError()));
                continue;
            }
            DeviceInfo rack;
            rack.name = leaf;
            rack.pluginId =
                ref.inLibrary() ? rackPresetDeviceId(ref.name) : rackPresetFileDeviceId(ref.file);
            undo.executeCommand(
                std::make_unique<CreateTrackWithDeviceCommand>(leaf, TrackType::Media, rack));
        } else if (ref.kind == Kind::Device) {
            DeviceInfo device;
            if (!loadDeviceInfo(ref, device)) {
                failures.push_back(failed("Load Device Preset Failed", pm.getLastError()));
                continue;
            }
            undo.executeCommand(
                std::make_unique<CreateTrackWithDeviceCommand>(leaf, TrackType::Media, device));
        }
    }
    return failures;
}

}  // namespace magda
