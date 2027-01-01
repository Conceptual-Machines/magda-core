// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/ModulatorTriggerSourceMenu.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <array>
#include <memory>
#include <utility>
#include <vector>

#include "core/TrackManager.hpp"
#include "custom_ui/SequencerFaceplate.hpp"

namespace magda::daw::ui {

namespace {

const magda::SidechainConfig* sidechainAt(const magda::ChainNodePath& ownerPath) {
    auto& tm = magda::TrackManager::getInstance();
    if (const auto* device = tm.getDeviceInChainByPath(ownerPath))
        return &device->sidechain;
    if (const auto* rack = tm.getRackByPath(ownerPath))
        return &rack->sidechain;
    return nullptr;
}

juce::String noteName(double note) {
    return juce::MidiMessage::getMidiNoteName(juce::roundToInt(note), true, true, 3);
}

/// A typed note, as a name or a number.
double parseNote(const juce::String& text) {
    const auto typed = text.trim();
    for (int note = 0; note < 128; ++note)
        if (noteName(note).equalsIgnoreCase(typed))
            return note;
    return typed.getDoubleValue();
}

/// The lowest and highest note the source passes. Moving one past the other drags it along.
void addNoteRangeItems(juce::PopupMenu& menu, const magda::ChainNodePath& ownerPath,
                       const magda::SidechainConfig& sidechain) {
    using Box = juce::Component::SafePointer<LinkableTextSlider>;
    const auto boxes = std::make_shared<std::array<Box, 2>>();

    const auto item = [&](const juce::String& caption, std::size_t end, int value) {
        return std::make_unique<sequencer_faceplate::ValueMenuItem>(
            caption, [=](LinkableTextSlider& box) {
                (*boxes)[end] = &box;
                box.setRange(0.0, 127.0, 1.0);
                box.setValueFormatter(noteName);
                box.setValueParser(parseNote);
                box.setValue(value, juce::dontSendNotification);
                box.onValueChanged = [ownerPath, boxes, end](double moved) {
                    const auto* current = sidechainAt(ownerPath);
                    if (current == nullptr)
                        return;
                    auto edited = *current;
                    const int note = juce::jlimit(0, 127, juce::roundToInt(moved));
                    edited.noteLow = end == 0 ? note : std::min(edited.noteLow, note);
                    edited.noteHigh = end == 1 ? note : std::max(edited.noteHigh, note);
                    magda::TrackManager::getInstance().setSidechainConfigByPath(ownerPath, edited);
                    if (auto* low = (*boxes)[0].getComponent())
                        low->setValue(edited.noteLow, juce::dontSendNotification);
                    if (auto* high = (*boxes)[1].getComponent())
                        high->setValue(edited.noteHigh, juce::dontSendNotification);
                };
            });
    };

    menu.addSeparator();
    menu.addCustomItem(2, item("Lowest note", 0, sidechain.noteLow));
    menu.addCustomItem(3, item("Highest note", 1, sidechain.noteHigh));
}

}  // namespace

namespace {

constexpr int kTriggerModeId = 100000;
constexpr std::array kTriggerModes{
    std::pair{magda::LFOTriggerMode::Free, "Free"},
    std::pair{magda::LFOTriggerMode::Transport, "Transport"},
    std::pair{magda::LFOTriggerMode::MIDI, "MIDI"},
    std::pair{magda::LFOTriggerMode::Audio, "Audio"},
};

const magda::ModInfo* modAt(const magda::ChainNodePath& devicePath, int modIndex) {
    const auto* device = magda::TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    return device != nullptr && modIndex >= 0 && modIndex < static_cast<int>(device->mods.size())
               ? &device->mods[static_cast<std::size_t>(modIndex)]
               : nullptr;
}

bool hasTriggerSource(magda::LFOTriggerMode mode) {
    return mode == magda::LFOTriggerMode::MIDI || mode == magda::LFOTriggerMode::Audio;
}

void addTriggerModes(juce::PopupMenu& menu, const magda::ModInfo& mod) {
    menu.addSectionHeader("Trigger");
    for (const auto& [mode, name] : kTriggerModes)
        menu.addItem(kTriggerModeId + static_cast<int>(mode), name, true, mod.triggerMode == mode);
}

void chooseTriggerMode(const magda::ChainNodePath& devicePath, int modIndex,
                       magda::LFOTriggerMode mode) {
    if (const auto* mod = modAt(devicePath, modIndex))
        magda::TrackManager::getInstance().setModCurveTrigger(devicePath, modIndex,
                                                              {.mode = mode,
                                                               .retrigger = mod->retrigger,
                                                               .thresholdDb = mod->audioThresholdDb,
                                                               .holdMs = mod->audioHoldMs});
}

void showMenu(const magda::ChainNodePath& ownerPath, int modIndex, bool withModes,
              std::function<void()> onChanged) {
    auto& tm = magda::TrackManager::getInstance();
    auto* device = tm.getDeviceInChainByPath(ownerPath);
    auto* rack = device ? nullptr : tm.getRackByPath(ownerPath);
    if (!device && !rack)
        return;

    const auto& sidechain = device ? device->sidechain : rack->sidechain;
    const auto& mods = device ? device->mods : rack->mods;

    // The envelope follower always sources audio; otherwise it follows the trigger mode.
    const bool selValid = modIndex >= 0 && modIndex < static_cast<int>(mods.size());
    const bool isFollower =
        selValid && mods[static_cast<size_t>(modIndex)].type == magda::ModType::Follower;
    const bool isAudioMode =
        isFollower || (selValid && mods[static_cast<size_t>(modIndex)].triggerMode ==
                                       magda::LFOTriggerMode::Audio);
    const auto sidechainType =
        isAudioMode ? magda::SidechainConfig::Type::Audio : magda::SidechainConfig::Type::MIDI;

    juce::PopupMenu menu;
    const auto* curve = withModes ? modAt(ownerPath, modIndex) : nullptr;
    if (curve != nullptr)
        addTriggerModes(menu, *curve);

    bool hasSidechain = sidechain.isActive() && sidechain.type == sidechainType;

    struct TrackEntry {
        magda::TrackId id;
        juce::String name;
    };
    auto trackEntries = std::make_shared<std::vector<TrackEntry>>();
    if (curve == nullptr || hasTriggerSource(curve->triggerMode)) {
        if (curve != nullptr)
            menu.addSeparator();
        menu.addSectionHeader("Trigger Source");
        menu.addItem(1, "Self", true, !hasSidechain);

        int itemId = 10;
        for (const auto& track : tm.getTracks()) {
            if (track.id == ownerPath.trackId || !track.carriesSignal())
                continue;
            bool isCurrent = hasSidechain && sidechain.sourceTrackId == track.id;
            menu.addItem(itemId, track.name, true, isCurrent);
            trackEntries->push_back({track.id, track.name});
            itemId++;
        }

        if (hasSidechain && !isAudioMode)
            addNoteRangeItems(menu, ownerPath, sidechain);
    }

    auto isDeviceTarget = device != nullptr;
    auto deviceId = device ? device->id : magda::INVALID_DEVICE_ID;
    menu.showMenuAsync(juce::PopupMenu::Options(), [isDeviceTarget, deviceId, rackPath = ownerPath,
                                                    modIndex, onChanged = std::move(onChanged),
                                                    trackEntries, sidechainType](int result) {
        if (result == 0)
            return;
        if (result >= kTriggerModeId) {
            chooseTriggerMode(rackPath, modIndex,
                              static_cast<magda::LFOTriggerMode>(result - kTriggerModeId));
        } else if (result == 1) {
            if (isDeviceTarget)
                magda::TrackManager::getInstance().clearSidechain(deviceId);
            else
                magda::TrackManager::getInstance().clearRackSidechain(rackPath);
        } else {
            int index = result - 10;
            if (index >= 0 && index < static_cast<int>(trackEntries->size())) {
                if (isDeviceTarget) {
                    magda::TrackManager::getInstance().setSidechainSource(
                        deviceId, (*trackEntries)[index].id, sidechainType);
                } else {
                    magda::TrackManager::getInstance().setRackSidechainSource(
                        rackPath, (*trackEntries)[index].id, sidechainType);
                }
            }
        }
        if (onChanged)
            onChanged();
    });
}

}  // namespace

void showModulatorTriggerSourceMenu(const magda::ChainNodePath& ownerPath, int modIndex) {
    showMenu(ownerPath, modIndex, false, {});
}

void showCurveTriggerMenu(const magda::ChainNodePath& devicePath, int modIndex,
                          std::function<void()> onChanged) {
    showMenu(devicePath, modIndex, true, std::move(onChanged));
}

juce::String curveTriggerText(const magda::ChainNodePath& devicePath, int modIndex) {
    const auto* mod = modAt(devicePath, modIndex);
    if (mod == nullptr)
        return {};
    const auto mode = std::ranges::find(kTriggerModes, mod->triggerMode,
                                        &std::pair<magda::LFOTriggerMode, const char*>::first);
    if (mode == kTriggerModes.end())
        return {};
    if (!hasTriggerSource(mod->triggerMode))
        return mode->second;

    const auto* sidechain = sidechainAt(devicePath);
    const auto* source = sidechain != nullptr && sidechain->isActive()
                             ? magda::TrackManager::getInstance().getTrack(sidechain->sourceTrackId)
                             : nullptr;
    return juce::String(mode->second) + ": " + (source != nullptr ? source->name : "Self");
}

}  // namespace magda::daw::ui
