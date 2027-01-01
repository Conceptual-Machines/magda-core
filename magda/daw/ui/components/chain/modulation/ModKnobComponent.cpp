// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/ModKnobComponent.hpp"

#include "BinaryData.h"
#include "core/AutomationInfo.hpp"
#include "core/AutomationManager.hpp"
#include "core/LinkModeManager.hpp"
#include "core/ModulatorType.hpp"
#include "core/TrackManager.hpp"
#include "core/controllers/BindingRegistry.hpp"
#include "core/controllers/MidiLearnCoordinator.hpp"
#include "modulation/RackLinkTargets.hpp"
#include "modulation/SyncDivisionUi.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
bool findDevicePathInElements(const std::vector<magda::ChainElement>& elements,
                              const magda::ChainNodePath& parentPath, magda::DeviceId deviceId,
                              magda::ChainNodePath& outPath) {
    for (const auto& element : elements) {
        if (magda::isDevice(element)) {
            const auto& device = magda::getDevice(element);
            if (device.id == deviceId) {
                outPath = parentPath.isTrackLevel
                              ? magda::ChainNodePath::topLevelDevice(parentPath.trackId, deviceId)
                              : parentPath.withDevice(deviceId);
                return true;
            }
        } else if (magda::isRack(element)) {
            const auto& rack = magda::getRack(element);
            auto rackPath = parentPath.isTrackLevel
                                ? magda::ChainNodePath::rack(parentPath.trackId, rack.id)
                                : parentPath.withRack(rack.id);
            for (const auto& chain : rack.chains) {
                if (findDevicePathInElements(chain.elements, rackPath.withChain(chain.id), deviceId,
                                             outPath)) {
                    return true;
                }
            }
        }
    }
    return false;
}

magda::ChainNodePath resolveTargetDevicePath(const magda::ChainNodePath& parentPath,
                                             magda::DeviceId deviceId) {
    if (parentPath.getDeviceId() == deviceId)
        return parentPath;

    auto& tm = magda::TrackManager::getInstance();
    magda::ChainNodePath resolved;
    if (parentPath.isTrackLevel) {
        if (const auto* track = tm.getTrack(parentPath.trackId)) {
            if (findDevicePathInElements(track->chain.fxChainElements, parentPath, deviceId,
                                         resolved))
                return resolved;
        }
    } else if (parentPath.getType() == magda::ChainNodeType::Rack) {
        if (const auto* rack = tm.getRackByPath(parentPath)) {
            for (const auto& chain : rack->chains) {
                if (findDevicePathInElements(chain.elements, parentPath.withChain(chain.id),
                                             deviceId, resolved)) {
                    return resolved;
                }
            }
        }
    }

    return magda::ChainNodePath::topLevelDevice(parentPath.trackId, deviceId);
}
}  // namespace

ModKnobComponent::ModKnobComponent(int modIndex) : modIndex_(modIndex) {
    // Initialize mod with default values
    currentMod_ = magda::ModInfo(modIndex);
    setTooltip("Click to edit the modulator. Right-click to link, rename, bypass or remove it.");

    // Name label - editable on double-click
    nameLabel_.setText(currentMod_.name, juce::dontSendNotification);
    nameLabel_.setFont(FontManager::getInstance().getUIFont(11.5f));
    nameLabel_.setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::DEVICE_TEXT));
    nameLabel_.setBorderSize({});
    nameLabel_.setJustificationType(juce::Justification::centredLeft);
    nameLabel_.setEditable(false, true, false);  // Single-click doesn't edit, double-click does
    nameLabel_.onTextChange = [this]() { onNameLabelEdited(); };
    // Pass single clicks through to parent for selection (double-click still edits)
    nameLabel_.setInterceptsMouseClicks(false, false);
    // The card shows no name; the label appears only while one is typed.
    nameLabel_.onEditorHide = [this]() { nameLabel_.setVisible(false); };
    addChildComponent(nameLabel_);

    // Waveform display (don't intercept mouse clicks - pass through to parent)
    waveformDisplay_.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(waveformDisplay_);

    // Link button - toggles link mode for this mod (using link_flat icon)
    linkButton_ = std::make_unique<magda::SvgButton>("Link", BinaryData::link_flat_svg,
                                                     BinaryData::link_flat_svgSize);
    linkButton_->setNormalColor(ActiveTheme::getSecondaryTextColour());
    linkButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
    linkButton_->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
    linkButton_->setActiveBackgroundColor(
        ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION).withAlpha(0.2f));
    linkButton_->onClick = [this]() { onLinkButtonClicked(); };
    linkButton_->setTooltip("Link: click, then drag a parameter up or down to set how much this "
                            "modulator changes it. Click again to stop.");
    addAndMakeVisible(*linkButton_);

    // Register for link mode notifications
    magda::LinkModeManager::getInstance().addListener(this);

    // Enable keyboard focus for Delete key shortcut
    setWantsKeyboardFocus(true);
}

ModKnobComponent::~ModKnobComponent() {
    magda::LinkModeManager::getInstance().removeListener(this);
}

void ModKnobComponent::setModInfo(const magda::ModInfo& mod, const magda::ModInfo* liveMod) {
    currentMod_ = mod;
    liveModPtr_ = liveMod;
    // Use live mod pointer if available (for animation), otherwise use local copy
    waveformDisplay_.setModInfo(liveMod ? liveMod : &currentMod_);
    nameLabel_.setText(mod.name, juce::dontSendNotification);
    repaint();
}

void ModKnobComponent::setAvailableTargets(
    const std::vector<std::pair<magda::DeviceId, juce::String>>& devices) {
    availableTargets_ = devices;
}

void ModKnobComponent::setDeviceParamNames(
    const std::map<magda::DeviceId, std::vector<juce::String>>& paramNames) {
    deviceParamNames_ = paramNames;
}

void ModKnobComponent::setSelected(bool selected) {
    if (selected_ != selected) {
        selected_ = selected;
        repaint();
    }
}

juce::String ModKnobComponent::typeTag() const {
    switch (currentMod_.type) {
        case magda::ModType::Envelope:
            return "ADSR";
        case magda::ModType::Random:
            return currentMod_.randomType == 1 ? "NOISE" : "S&H";
        case magda::ModType::Follower:
            return "FOL";
        case magda::ModType::Extension: {
            if (magda::articulation_modulator::isArticulations(currentMod_))
                return "KEYS";
            const auto* type = magda::findModulatorType(currentMod_.extensionType);
            return type != nullptr ? type->displayName.toUpperCase() : juce::String("EXT");
        }
        case magda::ModType::LFO:
            break;
    }
    switch (currentMod_.waveform) {
        case magda::LFOWaveform::Sine:
            return "SINE";
        case magda::LFOWaveform::Triangle:
            return "TRI";
        case magda::LFOWaveform::Square:
            return "SQR";
        case magda::LFOWaveform::Saw:
            return "SAW";
        case magda::LFOWaveform::ReverseSaw:
            return "RAMP";
        case magda::LFOWaveform::Custom:
            return "CURVE";
    }
    return {};
}

juce::String ModKnobComponent::timingText() const {
    const auto ms = [](float value) { return juce::String(juce::roundToInt(value)) + " ms"; };
    switch (currentMod_.type) {
        case magda::ModType::Envelope:
            return ms(currentMod_.envAttackMs + currentMod_.envDecayMs);
        case magda::ModType::Follower:
            return ms(currentMod_.followerReleaseMs);
        case magda::ModType::Extension:
            return {};
        case magda::ModType::LFO:
        case magda::ModType::Random:
            break;
    }
    if (currentMod_.tempoSync)
        return syncDivisionLabelForIndex(syncDivisionToIndex(currentMod_.syncDivision));
    return juce::String(currentMod_.rate, currentMod_.rate < 10.0f ? 2 : 1) + " Hz";
}

juce::Rectangle<int> ModKnobComponent::bottomRow() const {
    return getLocalBounds().reduced(CARD_PADDING, 6).removeFromBottom(BOTTOM_ROW_HEIGHT);
}

void ModKnobComponent::paint(juce::Graphics& g) {
    const auto bounds = getLocalBounds().toFloat();
    if (bounds.isEmpty())
        return;

    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
    const bool inLinkMode =
        magda::LinkModeManager::getInstance().isModInLinkMode(parentPath_, modIndex_);

    g.setColour(inLinkMode ? accent.withAlpha(0.15f)
                           : ActiveTheme::getColour(selected_ ? ActiveTheme::DEVICE_ROW_SELECTED
                                                              : ActiveTheme::DEVICE_FIELD));
    g.fillRoundedRectangle(bounds, 5.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_FIELD_BORDER));
    g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);
    if (selected_) {
        g.setColour(accent);
        g.fillRect(juce::Rectangle<float>(0.0f, 4.0f, 2.0f, bounds.getHeight() - 8.0f));
    }

    auto& fonts = FontManager::getInstance();
    if (showsTypeTag()) {
        const auto top = getLocalBounds().reduced(CARD_PADDING, 6).removeFromTop(NAME_LABEL_HEIGHT);
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
        g.setFont(fonts.getMonoFont(9.0f).withExtraKerningFactor(0.06f));
        g.drawText(typeTag(), top, juce::Justification::centredRight, false);
    }

    const auto bottom = bottomRow();
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_VALUE_TEXT));
    g.setFont(fonts.getMonoFont(10.5f));
    const auto count = linkButton_->getBounds().translated(-linkButton_->getWidth() - 2, 0);
    g.drawText(timingText(), bottom.withRight(count.getX() - 2), juce::Justification::centredLeft,
               true);
    if (currentMod_.isLinked()) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
        g.setFont(fonts.getMonoFont(10.0f));
        g.drawText(juce::String(static_cast<int>(currentMod_.links.size())), count,
                   juce::Justification::centredRight, false);
    }

    if (!currentMod_.enabled) {
        g.setColour(juce::Colours::black.withAlpha(0.5f));
        g.fillRoundedRectangle(bounds, 5.0f);
    }
}

void ModKnobComponent::resized() {
    auto inner = getLocalBounds().reduced(CARD_PADDING, 6);
    // The name leaves room for the type tag on its right, when the card is wide enough for one.
    nameLabel_.setBounds(
        inner.removeFromTop(NAME_LABEL_HEIGHT).withTrimmedRight(showsTypeTag() ? 40 : 0));

    const int linkWidth = LINK_BUTTON_HEIGHT + 4;
    linkButton_->setBounds(getLocalBounds()
                               .reduced(4)
                               .removeFromBottom(LINK_BUTTON_HEIGHT)
                               .removeFromRight(linkWidth));

    inner.removeFromBottom(BOTTOM_ROW_HEIGHT + 4);
    inner.removeFromTop(4);
    waveformDisplay_.setBounds(inner);
}

void ModKnobComponent::mouseDown(const juce::MouseEvent& e) {
    // Check if click is on link button - if so, ignore and let button handle it
    if (linkButton_ && linkButton_->getBounds().contains(e.getPosition())) {
        return;
    }

    if (!e.mods.isPopupMenu()) {
        // Track drag start position
        dragStartPos_ = e.getPosition();
        isDragging_ = false;
    }
}

void ModKnobComponent::mouseDrag(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu())
        return;

    // If click started on link button, ignore drag
    if (linkButton_ && linkButton_->getBounds().contains(dragStartPos_)) {
        return;
    }

    // Check if we've moved enough to start a drag
    if (!isDragging_) {
        auto distance = e.getPosition().getDistanceFrom(dragStartPos_);
        if (distance > DRAG_THRESHOLD) {
            isDragging_ = true;

            // Find a DragAndDropContainer ancestor
            if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor(this)) {
                // Create drag description: "mod_drag:trackId:topLevelDeviceId:modIndex"
                // (For now, only supporting top-level devices)
                juce::String desc = DRAG_PREFIX;
                desc += juce::String(parentPath_.trackId) + ":";
                desc += juce::String(parentPath_.topLevelDeviceId) + ":";
                desc += juce::String(modIndex_);

                // Create a snapshot of this component for drag image
                auto snapshot = createComponentSnapshot(getLocalBounds());

                container->startDragging(desc, this, juce::ScaledImage(snapshot), true);
            }
        }
    }
}

void ModKnobComponent::mouseUp(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu()) {
        // Right-click shows context menu
        showContextMenu();
    } else if (!isDragging_) {
        // Left-click (no drag) - select this mod and grab keyboard focus
        grabKeyboardFocus();
        if (onClicked) {
            onClicked();
        }
    }
    isDragging_ = false;
}

bool ModKnobComponent::keyPressed(const juce::KeyPress& key) {
    // Delete or Backspace removes the mod when selected
    if (selected_ && (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)) {
        if (onRemoveRequested) {
            onRemoveRequested();
        }
        return true;
    }
    return false;
}

void ModKnobComponent::modLinkModeChanged(bool active, const magda::ModSelection& selection) {
    // Update button appearance if this is our mod
    bool isOurMod =
        active && selection.parentPath == parentPath_ && selection.modIndex == modIndex_;
    linkButton_->setActive(isOurMod);
    repaint();  // Update orange border
}

void ModKnobComponent::onLinkButtonClicked() {
    // Toggle link mode for this mod
    magda::LinkModeManager::getInstance().toggleModLinkMode(parentPath_, modIndex_);
}

void ModKnobComponent::showContextMenu() {
    juce::PopupMenu menu;

    constexpr int kToggleEnabledId = 1;
    constexpr int kRemoveId = 2;
    constexpr int kRenameId = 3;
    constexpr int kDeviceParamBaseId = 1000;
    constexpr int kUnlinkBaseId = 10000;
    constexpr int kClearAllId = 20000;
    constexpr int kShowAutomationLaneId = 30000;
    constexpr int kModRateBaseId = 40000;
    constexpr int kRackTargetsBaseId = 45000;
    constexpr int kLearnId = 50000;
    constexpr int kClearMidiId = 50001;

    bool isEnabled = currentMod_.enabled;
    menu.addItem(kRenameId, "Rename");
    if (!parentPath_.isPostFx())
        menu.addItem(kShowAutomationLaneId, "Show Automation Lane");
    menu.addItem(kToggleEnabledId, isEnabled ? "Disable" : "Enable");

    menu.addSeparator();

    menu.addSectionHeader("Link to Parameter...");
    menu.addSeparator();

    if (!availableModifiers_.empty()) {
        bool addedAnyModItem = false;
        juce::PopupMenu modsMenu;
        for (size_t mi = 0; mi < availableModifiers_.size(); ++mi) {
            const auto& [modId, modName] = availableModifiers_[mi];
            if (modId == currentMod_.id)
                continue;
            juce::PopupMenu perModMenu;
            magda::ControlTarget t;
            t.kind = magda::ControlTarget::Kind::ModParam;
            t.devicePath = parentPath_;
            t.modId = modId;
            t.modParamIndex = 0;  // Rate
            const bool isCurrentTarget = currentMod_.getLink(t) != nullptr;
            perModMenu.addItem(kModRateBaseId + static_cast<int>(mi), "Rate", true,
                               isCurrentTarget);
            modsMenu.addSubMenu(modName, perModMenu);
            addedAnyModItem = true;
        }
        if (addedAnyModItem)
            menu.addSubMenu("Modulators", modsMenu);
    }

    RackLinkTargets::addTo(menu, parentPath_, kRackTargetsBaseId,
                           [this](const auto& t) { return currentMod_.getLink(t) != nullptr; });

    int itemId = kDeviceParamBaseId;
    juce::PopupMenu* destination = &menu;
    juce::PopupMenu chainMenu;
    juce::String chainTitle;
    auto flushChain = [&]() {
        if (destination != &menu) {
            menu.addSubMenu(chainTitle, chainMenu);
            chainMenu = juce::PopupMenu{};
            destination = &menu;
        }
    };

    for (const auto& [deviceId, deviceName] : availableTargets_) {
        if (deviceId == magda::INVALID_DEVICE_ID) {
            flushChain();
            chainTitle = deviceName;
            chainMenu = juce::PopupMenu{};
            destination = &chainMenu;
            continue;
        }

        juce::PopupMenu deviceMenu;
        auto it = deviceParamNames_.find(deviceId);
        if (it == deviceParamNames_.end())
            continue;

        for (int paramIdx = 0; paramIdx < static_cast<int>(it->second.size()); ++paramIdx) {
            juce::String paramName = it->second[static_cast<size_t>(paramIdx)];
            if (paramName.isEmpty())
                continue;

            magda::ControlTarget t;
            t.devicePath = resolveTargetDevicePath(parentPath_, deviceId);
            t.paramIndex = paramIdx;
            const bool isCurrentTarget = currentMod_.getLink(t) != nullptr;
            deviceMenu.addItem(itemId, paramName, true, isCurrentTarget);
            itemId++;
        }

        destination->addSubMenu(deviceName, deviceMenu);
    }
    flushChain();

    menu.addSeparator();

    std::vector<magda::ControlTarget> unlinkTargets;
    for (const auto& link : currentMod_.links) {
        if (!link.target.isValid())
            continue;
        juce::String paramName;
        if (link.target.kind == magda::ControlTarget::Kind::ModParam ||
            RackLinkTargets::isRackTarget(link.target)) {
            paramName = magda::getDisplayNameForTarget(link.target);
        } else {
            auto it = deviceParamNames_.find(link.target.deviceId());
            if (it != deviceParamNames_.end() && link.target.paramIndex >= 0 &&
                link.target.paramIndex < static_cast<int>(it->second.size())) {
                paramName = it->second[static_cast<size_t>(link.target.paramIndex)];
            }
            if (paramName.isEmpty())
                paramName = "Unresolved parameter";
            for (const auto& [devId, devName] : availableTargets_) {
                if (devId == link.target.deviceId()) {
                    paramName = devName + " - " + paramName;
                    break;
                }
            }
        }
        menu.addItem(kUnlinkBaseId + static_cast<int>(unlinkTargets.size()), "Unlink " + paramName);
        unlinkTargets.push_back(link.target);
    }

    if (unlinkTargets.size() > 1)
        menu.addItem(kClearAllId, "Clear All Links");

    if (parentPath_.isValid() && currentMod_.id != magda::INVALID_MOD_ID) {
        auto& reg = magda::BindingRegistry::getInstance();
        auto& learn = magda::MidiLearnCoordinator::getInstance();
        const auto rateTarget =
            magda::ControlTarget::modParam(parentPath_, currentMod_.id, /*modParamIndex=*/0);
        const bool isLearning = learn.isLearning(rateTarget);
        const int mappingCount = static_cast<int>(reg.findFor(rateTarget).size());

        menu.addSeparator();
        menu.addItem(kLearnId, isLearning ? "Cancel MIDI Learn" : "Learn MIDI");
        menu.addItem(kClearMidiId,
                     "Clear MIDI Mapping" +
                         (mappingCount > 0 ? " (" + juce::String(mappingCount) + ")" : ""),
                     mappingCount > 0);
    }

    menu.addSeparator();

    menu.addItem(kRemoveId, "Remove");

    auto safeThis = juce::Component::SafePointer<ModKnobComponent>(this);
    bool capturedEnabled = isEnabled;
    auto targets = availableTargets_;      // Capture by value for async safety
    auto paramNames = deviceParamNames_;   // Capture by value for async safety
    auto modifiers = availableModifiers_;  // Capture by value for async safety
    auto parentPath = parentPath_;
    auto modId = currentMod_.id;
    auto learnDisplayName = magda::getModParameterDisplayName(currentMod_, 0);

    menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis, capturedEnabled, targets, paramNames,
                                                    modifiers, unlinkTargets, parentPath, modId,
                                                    learnDisplayName](int result) {
        if (safeThis == nullptr || result == 0) {
            return;
        }

        if (result == kToggleEnabledId) {
            // Toggle enable/disable
            if (safeThis->onEnableToggled) {
                safeThis->onEnableToggled(!capturedEnabled);
            }
            return;
        }
        if (result == kRenameId) {
            safeThis->nameLabel_.setVisible(true);
            safeThis->nameLabel_.showEditor();
            return;
        }
        if (result == kShowAutomationLaneId) {
            if (parentPath.isPostFx())
                return;

            auto target = magda::ControlTarget::modParam(parentPath, modId,
                                                         /*modParamIndex=*/0);
            auto& mgr = magda::AutomationManager::getInstance();
            auto laneId = mgr.getOrCreateLane(target, magda::AutomationLaneType::Absolute);
            mgr.setLaneVisible(laneId, true);
            return;
        }
        if (result == kLearnId) {
            auto& learn = magda::MidiLearnCoordinator::getInstance();
            auto target = magda::ControlTarget::modParam(parentPath, modId,
                                                         /*modParamIndex=*/0);
            if (learn.isLearning(target)) {
                learn.cancelLearn();
            } else {
                learn.beginLearn(target, learnDisplayName);
            }
            return;
        }
        if (result == kClearMidiId) {
            magda::MidiLearnCoordinator::getInstance().clearMappings(
                magda::ControlTarget::modParam(parentPath, modId,
                                               /*modParamIndex=*/0));
            return;
        }
        if (result == kRemoveId) {
            // Remove
            if (safeThis->onRemoveRequested) {
                safeThis->onRemoveRequested();
            }
            return;
        }

        // Modulator-rate link selection. The parent's
        // onTargetChanged routes through TrackManager::
        // setXxxControlTarget, which materialises the link
        // (with an audible default amount for ModParam
        // kind) and triggers a refresh — so we don't
        // need to mutate currentMod_ here.
        int modSlot = result - kModRateBaseId;
        if (modSlot >= 0 && modSlot < static_cast<int>(modifiers.size())) {
            magda::ControlTarget t;
            t.kind = magda::ControlTarget::Kind::ModParam;
            t.devicePath = safeThis->parentPath_;
            t.modId = modifiers[static_cast<size_t>(modSlot)].first;
            t.modParamIndex = 0;  // Rate
            if (safeThis->onTargetChanged)
                safeThis->onTargetChanged(t);
            return;
        }

        if (const auto target =
                RackLinkTargets::targetFor(result, parentPath, kRackTargetsBaseId)) {
            if (safeThis->onTargetChanged)
                safeThis->onTargetChanged(*target);
            return;
        }

        if (result == kClearAllId) {
            safeThis->currentMod_.links.clear();
            safeThis->repaint();
            if (safeThis->onAllLinksCleared)
                safeThis->onAllLinksCleared();
            return;
        }

        int unlinkIdx = result - kUnlinkBaseId;
        if (unlinkIdx >= 0 && unlinkIdx < static_cast<int>(unlinkTargets.size())) {
            const auto& target = unlinkTargets[static_cast<size_t>(unlinkIdx)];
            safeThis->currentMod_.removeLink(target);
            safeThis->repaint();
            if (safeThis->onLinkRemoved)
                safeThis->onLinkRemoved(target);
            return;
        }

        int itemId = kDeviceParamBaseId;
        for (const auto& [deviceId, deviceName] : targets) {
            juce::ignoreUnused(deviceName);
            if (deviceId == magda::INVALID_DEVICE_ID)
                continue;

            auto it = paramNames.find(deviceId);
            if (it == paramNames.end())
                continue;
            for (int paramIdx = 0; paramIdx < static_cast<int>(it->second.size()); ++paramIdx) {
                if (it->second[static_cast<size_t>(paramIdx)].isEmpty())
                    continue;
                if (itemId == result) {
                    magda::ControlTarget t;
                    t.devicePath = resolveTargetDevicePath(parentPath, deviceId);
                    t.paramIndex = paramIdx;
                    if (!safeThis->currentMod_.getLink(t)) {
                        magda::ModLink link;
                        link.target = t;
                        link.amount = 1.0f;
                        safeThis->currentMod_.links.push_back(link);
                    }
                    safeThis->repaint();
                    if (safeThis->onTargetChanged)
                        safeThis->onTargetChanged(t);
                    return;
                }
                itemId++;
            }
        }
    });
}

void ModKnobComponent::onNameLabelEdited() {
    auto newName = nameLabel_.getText().trim();
    if (newName.isEmpty()) {
        // Reset to default name if empty
        newName = magda::ModInfo::getDefaultName(modIndex_, currentMod_.type);
        nameLabel_.setText(newName, juce::dontSendNotification);
    }

    if (newName != currentMod_.name) {
        currentMod_.name = newName;
        if (onNameChanged) {
            onNameChanged(newName);
        }
    }
}

}  // namespace magda::daw::ui
