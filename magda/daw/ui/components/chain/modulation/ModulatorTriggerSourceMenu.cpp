// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/ModulatorTriggerSourceMenu.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <array>
#include <memory>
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

void showModulatorTriggerSourceMenu(const magda::ChainNodePath& ownerPath, int modIndex) {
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

    bool hasSidechain = sidechain.isActive() && sidechain.type == sidechainType;

    menu.addSectionHeader(isAudioMode ? "Audio Trigger Source" : "MIDI Trigger Source");
    menu.addItem(1, "Self", true, !hasSidechain);
    menu.addSeparator();

    struct TrackEntry {
        magda::TrackId id;
        juce::String name;
    };
    auto trackEntries = std::make_shared<std::vector<TrackEntry>>();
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

    auto isDeviceTarget = device != nullptr;
    auto deviceId = device ? device->id : magda::INVALID_DEVICE_ID;
    menu.showMenuAsync(juce::PopupMenu::Options(), [isDeviceTarget, deviceId, rackPath = ownerPath,
                                                    trackEntries, sidechainType](int result) {
        if (result == 0)
            return;
        if (result == 1) {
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
    });
}

}  // namespace magda::daw::ui
