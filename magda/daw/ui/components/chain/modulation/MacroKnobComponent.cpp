// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/MacroKnobComponent.hpp"

#include "BinaryData.h"
#include "core/AutomationInfo.hpp"
#include "core/AutomationManager.hpp"
#include "core/LinkModeManager.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"
#include "core/controllers/BindingRegistry.hpp"
#include "core/controllers/MidiLearnCoordinator.hpp"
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

MacroKnobComponent::MacroKnobComponent(int macroIndex) : macroIndex_(macroIndex) {
    // Initialize macro with default values
    currentMacro_ = magda::MacroInfo(macroIndex);

    // Name label - editable on double-click
    nameLabel_.setText(currentMacro_.name, juce::dontSendNotification);
    nameLabel_.setFont(FontManager::getInstance().getUIFont(11.5f));
    nameLabel_.setBorderSize({});
    nameLabel_.setJustificationType(juce::Justification::centredLeft);
    nameLabel_.setEditable(false, true, false);  // Single-click doesn't edit, double-click does
    nameLabel_.onTextChange = [this]() { onNameLabelEdited(); };
    // Pass single clicks through to parent for selection (double-click still edits)
    nameLabel_.setInterceptsMouseClicks(false, false);
    // The card shows no name; the label appears only while one is typed.
    nameLabel_.onEditorHide = [this]() { nameLabel_.setVisible(false); };
    addChildComponent(nameLabel_);

    // Value slider - visible for macros (unlike mods)
    valueSlider_.setRange(0.0, 1.0, 0.01);
    valueSlider_.setValue(currentMacro_.value, juce::dontSendNotification);
    valueSlider_.setFont(FontManager::getInstance().getMonoFont(10.5f));
    valueSlider_.setShowFillIndicator(false);
    valueSlider_.setJustification(juce::Justification::centredLeft);
    valueSlider_.setValueFormatter(
        [](double value) { return juce::String(juce::roundToInt(value * 100.0)) + "%"; });
    valueSlider_.onValueChanged = [this](double value) {
        currentMacro_.value = static_cast<float>(value);
        if (onValueChanged) {
            onValueChanged(currentMacro_.value);
        }
    };
    addAndMakeVisible(valueSlider_);

    // Link button - toggles link mode for this macro (using link_flat icon)
    linkButton_ = std::make_unique<magda::SvgButton>("Link", BinaryData::link_flat_svg,
                                                     BinaryData::link_flat_svgSize);
    linkButton_->setNormalColor(ActiveTheme::getSecondaryTextColour());
    linkButton_->setHoverColor(ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION));
    linkButton_->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION));
    linkButton_->setActiveBackgroundColor(
        ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION).withAlpha(0.2f));
    linkButton_->onClick = [this]() { onLinkButtonClicked(); };
    addAndMakeVisible(*linkButton_);

    // Register for link mode notifications
    magda::LinkModeManager::getInstance().addListener(this);

    // Register for binding registry and selection changes (automap dot)
    magda::BindingRegistry::getInstance().addListener(this);
    magda::ControllerRegistry::getInstance().addListener(this);
    magda::SelectionManager::getInstance().addListener(this);
}

MacroKnobComponent::~MacroKnobComponent() {
    magda::LinkModeManager::getInstance().removeListener(this);
    magda::BindingRegistry::getInstance().removeListener(this);
    magda::ControllerRegistry::getInstance().removeListener(this);
    magda::SelectionManager::getInstance().removeListener(this);
}

void MacroKnobComponent::updateAutomationTarget() {
    // Build the AutomationTarget for this macro so TextSlider can listen to
    // AutomationManager and paint the standard purple highlight when a lane
    // exists. Mirrors the way plugin-param sliders register themselves.
    if (parentPath_.trackId == magda::INVALID_TRACK_ID || parentPath_.isPostFx() ||
        macroIndex_ < 0) {
        valueSlider_.clearAutomationTarget();
        return;
    }

    magda::AutomationTarget target;
    target.kind = magda::ControlTarget::Kind::DeviceMacro;
    target.devicePath.trackId = parentPath_.trackId;
    target.devicePath = parentPath_;
    target.paramIndex = macroIndex_;
    valueSlider_.setAutomationTarget(target);
}

magda::AutomationTarget MacroKnobComponent::makeAutomationTarget() const {
    magda::AutomationTarget target;
    target.kind = magda::ControlTarget::Kind::DeviceMacro;
    target.devicePath = parentPath_;
    target.paramIndex = macroIndex_;
    return target;
}

void MacroKnobComponent::beginAutomationGesture() {
    auto target = makeAutomationTarget();
    if (!target.isValid() || target.devicePath.isPostFx())
        return;

    auto& mgr = magda::AutomationManager::getInstance();
    mgr.beginTargetGesture(target);
    mgr.setTargetUserTouched(target, true);
    mgr.setTouchBaseline(target, static_cast<double>(dragStartValue_));
}

void MacroKnobComponent::endAutomationGesture() {
    auto target = makeAutomationTarget();
    if (!target.isValid() || target.devicePath.isPostFx())
        return;

    auto& mgr = magda::AutomationManager::getInstance();
    mgr.setTargetUserTouched(target, false);
    mgr.endTargetGesture(target);
    mgr.clearTouchBaseline(target);
}

void MacroKnobComponent::refreshAutomapState() {
    auto& reg = magda::BindingRegistry::getInstance();
    bool active =
        reg.hasActiveBindingFor(magda::ControlTarget::deviceMacro(parentPath_, macroIndex_));
    bool shadowed = active && reg.isAutomapShadowedForMacro(parentPath_, macroIndex_);
    bool learned = reg.hasActiveStaticBindingForMacro(parentPath_, macroIndex_);
    if (active != hasAutomap_ || shadowed != automapShadowed_ || learned != hasLearnedBinding_) {
        hasAutomap_ = active;
        automapShadowed_ = shadowed;
        hasLearnedBinding_ = learned;
        repaint();
    }
}

void MacroKnobComponent::setMacroInfo(const magda::MacroInfo& macro) {
    currentMacro_ = macro;
    nameLabel_.setText(macro.name, juce::dontSendNotification);
    valueSlider_.setValue(macro.value, juce::dontSendNotification);
    resized();  // linked and unlinked cards lay out differently
    repaint();
}

void MacroKnobComponent::setValueOnly(float value) {
    currentMacro_.value = value;
    valueSlider_.setValue(value, juce::dontSendNotification);
    repaint();  // paint() draws the arc from currentMacro_.value
}

void MacroKnobComponent::setAvailableTargets(
    const std::vector<std::pair<magda::DeviceId, juce::String>>& devices) {
    availableTargets_ = devices;
}

void MacroKnobComponent::setDeviceParamNames(
    const std::map<magda::DeviceId, std::vector<juce::String>>& paramNames) {
    deviceParamNames_ = paramNames;
}

void MacroKnobComponent::setAvailableModifiers(
    const std::vector<std::pair<magda::ModId, juce::String>>& mods) {
    availableModifiers_ = mods;
}

void MacroKnobComponent::setSelected(bool selected) {
    if (selected_ != selected) {
        selected_ = selected;
        repaint();
    }
}

void MacroKnobComponent::paint(juce::Graphics& g) {
    const auto bounds = getLocalBounds().toFloat();
    if (bounds.isEmpty())
        return;

    const bool linked = currentMacro_.isLinked();
    const bool inLinkMode =
        magda::LinkModeManager::getInstance().isMacroInLinkMode(parentPath_, macroIndex_);
    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION);

    g.setColour(inLinkMode ? accent.withAlpha(0.15f)
                           : ActiveTheme::getColour(selected_ ? ActiveTheme::DEVICE_ROW_SELECTED
                                                              : ActiveTheme::DEVICE_FIELD));
    g.fillRoundedRectangle(bounds, 5.0f);
    g.setColour(ActiveTheme::getColour(selected_ ? ActiveTheme::DEVICE_ROW_SELECTED_BORDER
                                                 : ActiveTheme::DEVICE_FIELD_BORDER));
    g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);

    // The knob: a disc with a 300-degree track, lit in the accent once the macro reaches something.
    const auto knobArea = getKnobBounds().toFloat();
    const float diameter = juce::jmax(10.0f, juce::jmin(knobArea.getHeight(), knobArea.getWidth()));
    const auto knob = juce::Rectangle<float>(diameter, diameter).withCentre(knobArea.getCentre());
    const float startAngle = juce::MathConstants<float>::pi * (7.0f / 6.0f);
    const float sweep = juce::MathConstants<float>::pi * (5.0f / 3.0f);
    const float valueAngle = startAngle + currentMacro_.value * sweep;
    const float radius = diameter / 2.0f - 1.5f;

    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_KNOB_DISC));
    g.fillEllipse(knob.reduced(3.0f));
    juce::Path track;
    track.addCentredArc(knob.getCentreX(), knob.getCentreY(), radius, radius, 0.0f, startAngle,
                        startAngle + sweep, true);
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE2));
    g.strokePath(track, juce::PathStrokeType(2.0f));
    if (linked) {
        juce::Path arc;
        arc.addCentredArc(knob.getCentreX(), knob.getCentreY(), radius, radius, 0.0f, startAngle,
                          valueAngle, true);
        g.setColour(accent);
        g.strokePath(arc, juce::PathStrokeType(2.0f));
    }
    const float pointer = diameter / 2.0f - 5.0f;
    g.setColour(
        ActiveTheme::getColour(linked ? ActiveTheme::DEVICE_VALUE_TEXT : ActiveTheme::DEVICE_DIM2));
    g.drawLine(knob.getCentreX(), knob.getCentreY(),
               knob.getCentreX() + std::sin(valueAngle) * pointer,
               knob.getCentreY() - std::cos(valueAngle) * pointer, 1.5f);

    // Under the knob, the value (a dash until linked); the link count left of its corner button.
    auto& fonts = FontManager::getInstance();
    if (!linked) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
        g.setFont(fonts.getMonoFont(10.5f));
        g.drawText(juce::String::fromUTF8("\xe2\x80\x93"), valueArea(),
                   juce::Justification::centred, false);
    }
    if (linked) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
        g.setFont(fonts.getMonoFont(10.0f));
        g.drawText(juce::String(static_cast<int>(currentMacro_.links.size())),
                   linkButton_->getBounds().translated(-linkButton_->getWidth() - 2, 0),
                   juce::Justification::centredRight, false);
    }

    // Binding dot, top right: orange for a MIDI Learn mapping, green for an automap default,
    // grey for an automap default a Learn override shadows.
    if (hasAutomap_ || hasLearnedBinding_) {
        constexpr float dotSize = 6.0f;
        constexpr float margin = 5.0f;
        juce::Rectangle<float> dot(bounds.getRight() - margin - dotSize, bounds.getY() + margin,
                                   dotSize, dotSize);
        juce::Colour colour;
        if (hasLearnedBinding_)
            colour = ActiveTheme::getColour(ActiveTheme::MIDI_LEARN).withAlpha(0.9f);
        else if (automapShadowed_)
            colour = ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.55f);
        else
            colour = ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE).withAlpha(0.9f);
        g.setColour(colour);
        g.fillEllipse(dot);
    }
}

void MacroKnobComponent::resized() {
    auto inner = getLocalBounds().reduced(CARD_PADDING, 6);
    nameLabel_.setBounds(inner.withHeight(NAME_LABEL_HEIGHT));

    const int linkWidth = LINK_BUTTON_HEIGHT + 4;
    linkButton_->setBounds(getLocalBounds()
                               .reduced(4)
                               .removeFromBottom(LINK_BUTTON_HEIGHT)
                               .removeFromRight(linkWidth));
    valueSlider_.setBounds(valueArea());
    valueSlider_.setVisible(currentMacro_.isLinked());
    nameLabel_.setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(currentMacro_.isLinked()
                                                    ? ActiveTheme::DEVICE_TEXT
                                                    : ActiveTheme::DEVICE_DIM2));
}

// The knob centred over the value row, as large as the card leaves it (#3201).
juce::Rectangle<int> MacroKnobComponent::getKnobBounds() const {
    auto inner = getLocalBounds().reduced(6);
    inner.removeFromBottom(VALUE_SLIDER_HEIGHT + 2);
    const int size = juce::jmin(inner.getWidth(), inner.getHeight());
    return inner.withSizeKeepingCentre(size, size);
}

// The foot row, kept clear of the link button on both sides so the value centres.
juce::Rectangle<int> MacroKnobComponent::valueArea() const {
    const int linkWidth = LINK_BUTTON_HEIGHT + 4;
    return getLocalBounds()
        .reduced(6)
        .removeFromBottom(VALUE_SLIDER_HEIGHT)
        .reduced(linkWidth - 2, 0);
}

void MacroKnobComponent::mouseDown(const juce::MouseEvent& e) {
    if (!e.mods.isPopupMenu()) {
        dragStartPos_ = e.getPosition();
        isDragging_ = false;
        knobValueDragged_ = false;

        // Check if click is in knob area
        if (getKnobBounds().contains(e.getPosition())) {
            isKnobDragging_ = true;
            dragStartValue_ = currentMacro_.value;
            beginAutomationGesture();
        } else {
            isKnobDragging_ = false;
        }
    }
}

void MacroKnobComponent::mouseDrag(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu())
        return;

    if (isKnobDragging_) {
        // Knob dragging - change value based on vertical movement
        // Drag up = increase, drag down = decrease
        float deltaY = static_cast<float>(dragStartPos_.y - e.getPosition().y);
        float sensitivity = 0.005f;  // Adjust for feel
        if (e.mods.isShiftDown())
            sensitivity *= 0.1f;  // Shift: 10x finer for precise values
        float newValue = juce::jlimit(0.0f, 1.0f, dragStartValue_ + deltaY * sensitivity);

        if (newValue != currentMacro_.value) {
            currentMacro_.value = newValue;
            valueSlider_.setValue(newValue, juce::dontSendNotification);
            knobValueDragged_ = true;
            repaint();
            if (onValueChanged) {
                onValueChanged(newValue);
            }
        }
        return;
    }

    // Check if we've moved enough to start a link drag
    if (!isDragging_) {
        auto distance = e.getPosition().getDistanceFrom(dragStartPos_);
        if (distance > DRAG_THRESHOLD) {
            isDragging_ = true;

            // Find a DragAndDropContainer ancestor
            if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor(this)) {
                // Create drag description: "macro_drag:trackId:topLevelDeviceId:macroIndex"
                juce::String desc = DRAG_PREFIX;
                desc += juce::String(parentPath_.trackId) + ":";
                desc += juce::String(parentPath_.topLevelDeviceId) + ":";
                desc += juce::String(macroIndex_);

                // Create a snapshot of this component for drag image
                auto snapshot = createComponentSnapshot(getLocalBounds());

                container->startDragging(desc, this, juce::ScaledImage(snapshot), true);
            }
        }
    }
}

void MacroKnobComponent::mouseUp(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu()) {
        // Right-click shows link menu
        showLinkMenu();
    } else if (!isDragging_ && !knobValueDragged_) {
        // Left-click (no link drag, no knob value change) — select this macro.
        // Clicking on the knob without dragging counts as a select gesture; we
        // only suppress selection when the user actually moved the knob.
        if (onClicked) {
            onClicked();
        }
    }
    isDragging_ = false;
    if (isKnobDragging_)
        endAutomationGesture();
    isKnobDragging_ = false;
    knobValueDragged_ = false;
}

void MacroKnobComponent::macroLinkModeChanged(bool active, const magda::MacroSelection& selection) {
    // Update button appearance if this is our macro
    bool isOurMacro =
        active && selection.parentPath == parentPath_ && selection.macroIndex == macroIndex_;
    linkButton_->setActive(isOurMacro);
    repaint();  // Update purple border
}

void MacroKnobComponent::onLinkButtonClicked() {
    // Toggle link mode for this macro
    magda::LinkModeManager::getInstance().toggleMacroLinkMode(parentPath_, macroIndex_);
}

void MacroKnobComponent::showLinkMenu() {
    juce::PopupMenu menu;

    constexpr int kShowAutomationLaneId = 30000;
    constexpr int kRenameId = 60000;
    menu.addItem(kRenameId, "Rename");
    if (!parentPath_.isPostFx())
        menu.addItem(kShowAutomationLaneId, "Show Automation Lane");
    menu.addSeparator();

    menu.addSectionHeader("Link to Parameter...");
    menu.addSeparator();

    // Modulators submenu — macro can drive an LFO's Rate. Only shown when
    // the parent populated availableModifiers_; offset 40000 keeps the IDs
    // out of the way of the device-param items below (start at 1) and the
    // unlink/clear/show-lane items further down.
    constexpr int kModRateBaseId = 40000;
    if (!availableModifiers_.empty()) {
        juce::PopupMenu modsMenu;
        for (size_t mi = 0; mi < availableModifiers_.size(); ++mi) {
            const auto& [modId, modName] = availableModifiers_[mi];
            juce::PopupMenu perModMenu;
            magda::ControlTarget t;
            t.kind = magda::ControlTarget::Kind::ModParam;
            t.devicePath = parentPath_;
            t.modId = modId;
            t.modParamIndex = 0;  // Rate
            const bool isCurrentTarget = currentMacro_.getLink(t) != nullptr;
            perModMenu.addItem(kModRateBaseId + static_cast<int>(mi), "Rate", true,
                               isCurrentTarget);
            modsMenu.addSubMenu(modName, perModMenu);
        }
        menu.addSubMenu("Modulators", modsMenu);
    }

    // A rack's own chain selector (#1808).
    constexpr int kChainSelectId = 45000;
    if (parentPath_.getType() == magda::ChainNodeType::Rack) {
        const auto selector = magda::ControlTarget::rackChainSelector(parentPath_);
        menu.addItem(kChainSelectId, "Chain Select", true,
                     currentMacro_.getLink(selector) != nullptr);

        // Each chain's note delay (#3578).
        constexpr int kNoteDelayBaseId = 45100;
        if (const auto* rack = magda::TrackManager::getInstance().getRackByPath(parentPath_);
            rack != nullptr && !rack->chains.empty()) {
            juce::PopupMenu delays;
            for (std::size_t c = 0; c < rack->chains.size(); ++c) {
                const auto& chain = rack->chains[c];
                const auto target =
                    magda::ControlTarget::rackChainNoteDelay(parentPath_.withChain(chain.id));
                const auto name =
                    chain.name.isNotEmpty() ? chain.name : "Chain " + juce::String(c + 1);
                delays.addItem(kNoteDelayBaseId + static_cast<int>(c), name, true,
                               currentMacro_.getLink(target) != nullptr);
            }
            menu.addSubMenu("Note Delay", delays);
        }
    }

    // Add submenu for each available device, optionally grouped by chain.
    //
    // RackComponent::getAvailableDevices emits a sentinel entry
    // (deviceId == INVALID_DEVICE_ID) before each chain's devices to mark
    // a chain boundary. When we see one we open a per-chain submenu and
    // route subsequent device entries into it; outside any chain (devices
    // on a track, or when the targets come from a non-rack owner) the
    // device submenu is added directly to the top-level menu.
    int itemId = 1;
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
            // Chain-header sentinel — close any open chain submenu and
            // start collecting devices into a new one named after the
            // chain.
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

            // Check if this param is in the links vector
            magda::ControlTarget t;
            t.devicePath = resolveTargetDevicePath(parentPath_, deviceId);
            t.paramIndex = paramIdx;
            bool isCurrentTarget = currentMacro_.getLink(t) != nullptr;

            deviceMenu.addItem(itemId, paramName, true, isCurrentTarget);
            itemId++;
        }

        destination->addSubMenu(deviceName, deviceMenu);
    }
    flushChain();

    menu.addSeparator();

    // Individual unlink items for each existing link
    int unlinkBaseId = 10000;
    std::vector<magda::ControlTarget> unlinkTargets;
    for (const auto& link : currentMacro_.links) {
        if (!link.target.isValid())
            continue;
        juce::String paramName;
        if (link.target.kind == magda::ControlTarget::Kind::ModParam ||
            link.target.kind == magda::ControlTarget::Kind::RackChainSelector ||
            link.target.kind == magda::ControlTarget::Kind::RackChainNoteDelay) {
            paramName = magda::getDisplayNameForTarget(link.target);
        } else {
            auto it = deviceParamNames_.find(link.target.deviceId());
            if (it != deviceParamNames_.end() && link.target.paramIndex >= 0 &&
                link.target.paramIndex < static_cast<int>(it->second.size())) {
                paramName = it->second[static_cast<size_t>(link.target.paramIndex)];
            }
            if (paramName.isEmpty())
                paramName = "Unresolved parameter";
            // Find device name for context
            for (const auto& [devId, devName] : availableTargets_) {
                if (devId == link.target.deviceId()) {
                    paramName = devName + " - " + paramName;
                    break;
                }
            }
        }
        menu.addItem(unlinkBaseId + static_cast<int>(unlinkTargets.size()), "Unlink " + paramName);
        unlinkTargets.push_back(link.target);
    }

    // Clear all links option (only if multiple links)
    int clearAllId = 20000;
    if (unlinkTargets.size() > 1) {
        menu.addItem(clearAllId, "Clear All Links");
    }

    // MIDI Learn / Clear — same pattern as plugin params (ParamLinkMenu).
    // Operates on the macro target (parentPath, macroIndex, owner=DeviceMacro).
    constexpr int kLearnId = 50000;
    constexpr int kClearMidiId = 50001;
    if (parentPath_.isValid()) {
        auto& reg = magda::BindingRegistry::getInstance();
        auto& learn = magda::MidiLearnCoordinator::getInstance();
        const bool isLearning =
            learn.isLearning(magda::ControlTarget::deviceMacro(parentPath_, macroIndex_));
        const int mappingCount = static_cast<int>(
            reg.findFor(magda::ControlTarget::deviceMacro(parentPath_, macroIndex_)).size());

        menu.addSeparator();
        menu.addItem(kLearnId, isLearning ? "Cancel MIDI Learn" : "Learn MIDI");
        menu.addItem(kClearMidiId,
                     "Clear MIDI Mapping" +
                         (mappingCount > 0 ? " (" + juce::String(mappingCount) + ")" : ""),
                     mappingCount > 0);
    }

    // Show menu and handle selection
    auto safeThis = juce::Component::SafePointer<MacroKnobComponent>(this);
    auto targets = availableTargets_;      // Capture by value for async safety
    auto paramNames = deviceParamNames_;   // Capture by value for async safety
    auto modifiers = availableModifiers_;  // Capture by value for async safety
    auto parentPath = parentPath_;
    auto macroIndex = macroIndex_;
    auto displayName = currentMacro_.name;

    menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis, targets, paramNames, modifiers,
                                                    unlinkBaseId, unlinkTargets, clearAllId,
                                                    parentPath, macroIndex,
                                                    displayName](int result) {
        if (safeThis == nullptr || result == 0) {
            return;
        }

        if (result == kRenameId) {
            safeThis->nameLabel_.setVisible(true);
            safeThis->nameLabel_.showEditor();
            return;
        }

        // MIDI Learn / Clear — keep this branch above the device/param walks so
        // the high-numbered IDs don't get re-interpreted as device-param items.
        constexpr int kLearnId = 50000;
        constexpr int kClearMidiId = 50001;
        if (result == kLearnId) {
            auto& learn = magda::MidiLearnCoordinator::getInstance();
            const auto target = magda::ControlTarget::deviceMacro(parentPath, macroIndex);
            if (learn.isLearning(target)) {
                learn.cancelLearn();
            } else {
                juce::String name = magda::getMacroDisplayName(macroIndex, displayName);
                learn.beginLearn(target, name);
            }
            return;
        }
        if (result == kClearMidiId) {
            magda::MidiLearnCoordinator::getInstance().clearMappings(
                magda::ControlTarget::deviceMacro(parentPath, macroIndex));
            return;
        }

        // Modulator-rate link selection. The parent's onTargetChanged routes
        // through TrackManager::setXxxControlTarget, which materialises the
        // link (with an audible default amount for ModParam kind) and
        // triggers a refresh — so we don't need to mutate currentMacro_.
        int modSlot = result - kModRateBaseId;
        if (modSlot >= 0 && modSlot < static_cast<int>(modifiers.size())) {
            magda::ControlTarget t;
            t.kind = magda::ControlTarget::Kind::ModParam;
            t.devicePath = parentPath;
            t.modId = modifiers[static_cast<size_t>(modSlot)].first;
            t.modParamIndex = 0;  // Rate
            if (safeThis->onTargetChanged)
                safeThis->onTargetChanged(t);
            return;
        }

        constexpr int kChainSelectId = 45000;
        if (result == kChainSelectId) {
            if (safeThis->onTargetChanged)
                safeThis->onTargetChanged(magda::ControlTarget::rackChainSelector(parentPath));
            return;
        }

        constexpr int kNoteDelayBaseId = 45100;
        if (result >= kNoteDelayBaseId && result < kNoteDelayBaseId + 1000) {
            const auto* rack = magda::TrackManager::getInstance().getRackByPath(parentPath);
            const auto c = static_cast<std::size_t>(result - kNoteDelayBaseId);
            if (rack != nullptr && c < rack->chains.size() && safeThis->onTargetChanged)
                safeThis->onTargetChanged(magda::ControlTarget::rackChainNoteDelay(
                    parentPath.withChain(rack->chains[c].id)));
            return;
        }

        // Show automation lane for this macro
        constexpr int kShowAutomationLaneId = 30000;
        if (result == kShowAutomationLaneId) {
            if (safeThis->parentPath_.isPostFx())
                return;

            magda::AutomationTarget target;
            target.kind = magda::ControlTarget::Kind::DeviceMacro;
            target.devicePath.trackId = safeThis->parentPath_.trackId;
            target.devicePath = safeThis->parentPath_;
            target.paramIndex = safeThis->macroIndex_;
            auto& mgr = magda::AutomationManager::getInstance();
            auto laneId = mgr.getOrCreateLane(target, magda::AutomationLaneType::Absolute);
            mgr.setLaneVisible(laneId, true);
            return;
        }

        // Clear all links
        if (result == clearAllId) {
            safeThis->currentMacro_.links.clear();
            safeThis->repaint();
            if (safeThis->onAllLinksCleared) {
                safeThis->onAllLinksCleared();
            }
            return;
        }

        // Individual unlink
        int unlinkIdx = result - unlinkBaseId;
        if (unlinkIdx >= 0 && unlinkIdx < static_cast<int>(unlinkTargets.size())) {
            const auto& target = unlinkTargets[static_cast<size_t>(unlinkIdx)];
            safeThis->currentMacro_.removeLink(target);
            safeThis->repaint();
            if (safeThis->onLinkRemoved) {
                safeThis->onLinkRemoved(target);
            }
            return;
        }

        // Calculate which device and param was selected
        int itemId = 1;
        for (const auto& [deviceId, deviceName] : targets) {
            juce::ignoreUnused(deviceName);
            auto it = paramNames.find(deviceId);
            if (it == paramNames.end())
                continue;
            for (int paramIdx = 0; paramIdx < static_cast<int>(it->second.size()); ++paramIdx) {
                if (it->second[static_cast<size_t>(paramIdx)].isEmpty())
                    continue;
                if (itemId == result) {
                    // Add to links vector (not legacy target)
                    magda::ControlTarget t;
                    t.devicePath = resolveTargetDevicePath(parentPath, deviceId);
                    t.paramIndex = paramIdx;
                    if (!safeThis->currentMacro_.getLink(t)) {
                        magda::MacroLink link;
                        link.target = t;
                        link.amount = 1.0f;
                        safeThis->currentMacro_.links.push_back(link);
                    }
                    safeThis->repaint();
                    if (safeThis->onTargetChanged) {
                        safeThis->onTargetChanged(t);
                    }
                    return;
                }
                itemId++;
            }
        }
    });
}

void MacroKnobComponent::onNameLabelEdited() {
    auto newName = nameLabel_.getText().trim();
    if (newName.isEmpty()) {
        // Reset to default name if empty
        newName = "Macro " + juce::String(macroIndex_ + 1);
        nameLabel_.setText(newName, juce::dontSendNotification);
    }

    if (newName != currentMacro_.name) {
        currentMacro_.name = newName;
        if (onNameChanged) {
            onNameChanged(newName);
        }
    }
}

}  // namespace magda::daw::ui
