// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/ModsPanelComponent.hpp"

#include "core/ModulatorType.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

// AddModButton implementation
AddModButton::AddModButton() {
    setInterceptsMouseClicks(false, false);
}

void AddModButton::setPrimary(bool primary) {
    if (primary_ != primary) {
        primary_ = primary;
        // Mods fill the slots in order, so only the next free one takes a click.
        setInterceptsMouseClicks(primary_, false);
        repaint();
    }
}

void AddModButton::paint(juce::Graphics& g) {
    if (!primary_)
        return;
    const bool hovered = isMouseOver(true);

    g.setColour(
        ActiveTheme::getColour(hovered ? ActiveTheme::DEVICE_DIM : ActiveTheme::DEVICE_DIM2));
    g.setFont(FontManager::getInstance().getUIFont(10.5f));
    g.drawText("+ Add mod", getLocalBounds().reduced(4, 4), juce::Justification::centred);
}

void AddModButton::mouseDown(const juce::MouseEvent& /*e*/) {
    showAddMenu();
}

void AddModButton::showAddMenu() {
    juce::PopupMenu menu;

    menu.addItem(1, "LFO");
    menu.addItem(2, "Curve");
    menu.addItem(3, "Envelope");
    menu.addItem(4, "Random");
    menu.addItem(5, "Follower");

    // Extension types follow the built-in kinds (#3638).
    const auto extensions = magda::modulatorTypes();
    constexpr int kFirstExtensionItem = 100;
    if (!extensions.empty())
        menu.addSeparator();
    for (std::size_t i = 0; i < extensions.size(); ++i)
        menu.addItem(kFirstExtensionItem + static_cast<int>(i), extensions[i]->displayName);

    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(this), [this, extensions](int result) {
            if (!onAddMod)
                return;
            const auto extension = static_cast<std::size_t>(result - kFirstExtensionItem);
            if (result >= kFirstExtensionItem && extension < extensions.size()) {
                onAddMod(magda::ModType::Extension, magda::LFOWaveform::Sine,
                         extensions[extension]->id);
            } else if (result == 1) {
                // Standard LFO with sine wave
                onAddMod(magda::ModType::LFO, magda::LFOWaveform::Sine, {});
            } else if (result == 2) {
                // Curve LFO with custom waveform
                onAddMod(magda::ModType::LFO, magda::LFOWaveform::Custom, {});
            } else if (result == 3) {
                // ADSR envelope generator (waveform unused)
                onAddMod(magda::ModType::Envelope, magda::LFOWaveform::Sine, {});
            } else if (result == 4) {
                // Random modulator (waveform unused)
                onAddMod(magda::ModType::Random, magda::LFOWaveform::Sine, {});
            } else if (result == 5) {
                // Envelope follower (waveform unused)
                onAddMod(magda::ModType::Follower, magda::LFOWaveform::Sine, {});
            }
        });
}

void AddModButton::mouseEnter(const juce::MouseEvent& /*e*/) {
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    repaint();  // Show the button
}

void AddModButton::mouseExit(const juce::MouseEvent& /*e*/) {
    setMouseCursor(juce::MouseCursor::NormalCursor);
    repaint();  // Hide the button
}

// ModsPanelComponent implementation

ModsPanelComponent::ModsPanelComponent() : PagedControlPanel(magda::MODS_PER_PAGE) {
    // Enable page management - users can add more pages of empty slots
    setCanAddPage(true);
    setCanRemovePage(true);
    setMinPages(1);  // Always keep at least 1 page

    // Start with 1 page (4 slots) with + buttons in empty slots
    ensureSlotCount(allocatedPages_ * magda::MODS_PER_PAGE);
    markPrimarySlot();
}

void ModsPanelComponent::markPrimarySlot() {
    for (int i = 0; i < static_cast<int>(addButtons_.size()); ++i)
        addButtons_[static_cast<std::size_t>(i)]->setPrimary(i == currentModCount_);
}

void ModsPanelComponent::ensureKnobCount(int count) {
    // Remove excess knobs if count shrunk
    while (static_cast<int>(knobs_.size()) > count) {
        removeChildComponent(knobs_.back().get());
        knobs_.pop_back();
    }

    // Add new knobs if needed
    while (static_cast<int>(knobs_.size()) < count) {
        int i = static_cast<int>(knobs_.size());
        auto knob = std::make_unique<ModKnobComponent>(i);

        // Wire up callbacks with mod index
        knob->onTargetChanged = [this, i](const magda::ControlTarget& target) {
            if (onModTargetChanged) {
                onModTargetChanged(i, target);
            }
        };

        knob->onLinkRemoved = [this, i](const magda::ControlTarget& target) {
            if (onModLinkRemoved) {
                onModLinkRemoved(i, target);
            }
        };

        knob->onAllLinksCleared = [this, i]() {
            if (onModAllLinksCleared) {
                onModAllLinksCleared(i);
            }
        };

        knob->onNameChanged = [this, i](juce::String name) {
            if (onModNameChanged) {
                onModNameChanged(i, name);
            }
        };

        knob->onClicked = [this, i]() {
            // Deselect all other knobs and select this one
            for (auto& k : knobs_) {
                k->setSelected(false);
            }
            knobs_[i]->setSelected(true);

            if (onModClicked) {
                onModClicked(i);
            }
        };

        knob->onRemoveRequested = [this, i]() {
            if (onModRemoveRequested) {
                onModRemoveRequested(i);
            }
        };

        knob->onEnableToggled = [this, i](bool enabled) {
            if (onModEnableToggled) {
                onModEnableToggled(i, enabled);
            }
        };

        knob->setAvailableTargets(availableDevices_);
        knob->setDeviceParamNames(deviceParamNames_);
        // Modifier list is shared verbatim; the knob skips its own ModId
        // when building the menu (it has currentMod_.id; the parent panel
        // doesn't, since the knob owns its ModInfo).
        knob->setAvailableModifiers(availableModifiers_);
        knob->setParentPath(parentPath_);
        addAndMakeVisible(*knob);
        knobs_.push_back(std::move(knob));
    }
}

void ModsPanelComponent::setAvailableModifiers(
    const std::vector<std::pair<magda::ModId, juce::String>>& modifiers) {
    availableModifiers_ = modifiers;
    for (auto& knob : knobs_) {
        knob->setAvailableModifiers(modifiers);
    }
}

void ModsPanelComponent::ensureSlotCount(int count) {
    // NOTE: Do NOT create knobs here - knobs are created on demand when mods are added
    // via ensureKnobCount(currentModCount_) in setMods()

    // Ensure we have enough add buttons for empty slots
    while (static_cast<int>(addButtons_.size()) < count) {
        int slotIndex = static_cast<int>(addButtons_.size());
        auto addButton = std::make_unique<AddModButton>();

        // Wire up callback with slot index - receives type and waveform from popup menu
        addButton->onAddMod = [this, slotIndex](magda::ModType type, magda::LFOWaveform waveform,
                                                const juce::String& extensionType) {
            if (onAddModRequested) {
                onAddModRequested(slotIndex, type, waveform, extensionType);
            }
        };

        addButton->setTooltip(
            "Add a modulator: LFO, Curve, Envelope, Random, Follower or Articulations.");
        addChildComponent(*addButton);  // Hidden by default
        addButtons_.push_back(std::move(addButton));
    }
}

// Pages of empty slots are the panel's own: nothing in the model holds them.
void ModsPanelComponent::onAddPage() {
    allocatedPages_++;
    ensureSlotCount(allocatedPages_ * magda::MODS_PER_PAGE);
    markPrimarySlot();
    setCurrentPage(allocatedPages_ - 1);
    resized();
    repaint();
}

// Only a page with no mods on it goes.
void ModsPanelComponent::onRemovePage() {
    const int lastPageStart = (allocatedPages_ - 1) * magda::MODS_PER_PAGE;
    if (allocatedPages_ <= 1 || currentModCount_ > lastPageStart)
        return;
    allocatedPages_--;
    setCurrentPage(juce::jmin(getCurrentPage(), allocatedPages_ - 1));
    resized();
    repaint();
}

void ModsPanelComponent::setMods(const magda::ModArray& mods) {
    currentModCount_ = static_cast<int>(mods.size());
    ensureKnobCount(currentModCount_);

    // Calculate required pages based on mod count
    int requiredPages = currentModCount_ > 0
                            ? (currentModCount_ + magda::MODS_PER_PAGE - 1) / magda::MODS_PER_PAGE
                            : 1;
    if (requiredPages > allocatedPages_) {
        allocatedPages_ = requiredPages;
        ensureSlotCount(allocatedPages_ * magda::MODS_PER_PAGE);
        // Clamp current page if it's now out of range
        if (getCurrentPage() >= allocatedPages_)
            setCurrentPage(juce::jmax(0, allocatedPages_ - 1));
    }

    markPrimarySlot();

    // Update existing mods
    for (size_t i = 0; i < mods.size() && i < knobs_.size(); ++i) {
        // Pass pointer to live mod for waveform animation
        knobs_[i]->setModInfo(mods[i], &mods[i]);
    }

    resized();
    repaint();
}

void ModsPanelComponent::setAvailableDevices(
    const std::vector<std::pair<magda::DeviceId, juce::String>>& devices) {
    availableDevices_ = devices;
    for (auto& knob : knobs_) {
        knob->setAvailableTargets(devices);
    }
}

void ModsPanelComponent::setDeviceParamNames(
    const std::map<magda::DeviceId, std::vector<juce::String>>& paramNames) {
    deviceParamNames_ = paramNames;
    for (auto& knob : knobs_) {
        knob->setDeviceParamNames(paramNames);
    }
}

void ModsPanelComponent::setParentPath(const magda::ChainNodePath& path) {
    parentPath_ = path;
    for (auto& knob : knobs_) {
        knob->setParentPath(path);
    }
}

void ModsPanelComponent::setSelectedModIndex(int modIndex) {
    for (size_t i = 0; i < knobs_.size(); ++i) {
        knobs_[i]->setSelected(static_cast<int>(i) == modIndex);
    }
}

void ModsPanelComponent::repaintWaveforms() {
    DBG("ModsPanelComponent::repaintWaveforms - repainting " + juce::String((int)knobs_.size()) +
        " knobs");
    for (auto& knob : knobs_) {
        knob->repaintWaveform();
    }
}

void ModsPanelComponent::paint(juce::Graphics& g) {
    PagedControlPanel::paint(g);

    // Empty slots are dashed outlines; a mod's card draws its own.
    const int first = getFirstVisibleIndex();
    const float dashes[] = {3.0f, 3.0f};
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE2));
    for (int i = 0; i < getVisibleItemCount(); ++i) {
        if (first + i < currentModCount_)
            continue;
        juce::Path outline;
        outline.addRoundedRectangle(getCellBounds(i).toFloat().reduced(0.5f), 5.0f);
        juce::Path dashed;
        juce::PathStrokeType(1.0f).createDashedStroke(dashed, outline, dashes, 2);
        g.fillPath(dashed);
    }
}

int ModsPanelComponent::getTotalItemCount() const {
    // Return total allocated slots across all pages
    return allocatedPages_ * magda::MODS_PER_PAGE;
}

juce::Component* ModsPanelComponent::getItemComponent(int index) {
    if (index < 0)
        return nullptr;

    // If this slot has a mod, return the knob
    if (index < currentModCount_ && index < static_cast<int>(knobs_.size())) {
        return knobs_[index].get();
    }

    // Otherwise, return the add button for this empty slot
    if (index < static_cast<int>(addButtons_.size())) {
        return addButtons_[index].get();
    }

    return nullptr;
}

juce::Colour ModsPanelComponent::getTitleColour() const {
    return ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
}

}  // namespace magda::daw::ui
