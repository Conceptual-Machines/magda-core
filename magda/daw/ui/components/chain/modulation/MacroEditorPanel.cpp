// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/MacroEditorPanel.hpp"

#include <utility>

#include "core/AutomationInfo.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

// ============================================================================
// MacroLinkMatrixContent
// ============================================================================

void MacroLinkMatrixContent::setLinks(const std::vector<LinkRow>& links) {
    links_ = links;
    setSize(getWidth(), juce::jmax(1, static_cast<int>(links_.size())) * ROW_HEIGHT);
    repaint();
}

void MacroLinkMatrixContent::paint(juce::Graphics& g) {
    auto font = FontManager::getInstance().getUIFont(8.0f);
    g.setFont(font);

    for (int i = 0; i < static_cast<int>(links_.size()); ++i) {
        const auto& link = links_[static_cast<size_t>(i)];
        int y = i * ROW_HEIGHT;
        auto rowBounds = juce::Rectangle<int>(0, y, getWidth(), ROW_HEIGHT);

        // Alternating row background
        if (i % 2 == 0) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE).withAlpha(0.3f));
            g.fillRect(rowBounds);
        }

        auto remaining = rowBounds.reduced(2, 0);

        // Delete button (x) on right - 14px
        auto deleteBounds = remaining.removeFromRight(14);
        g.setColour(ActiveTheme::getSecondaryTextColour());
        g.drawText("x", deleteBounds, juce::Justification::centred);
        remaining.removeFromRight(2);

        // Bipolar toggle - 16px
        auto bipolarBounds = remaining.removeFromRight(16);
        g.setColour(link.bipolar ? ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION)
                                 : ActiveTheme::getSecondaryTextColour());
        g.drawText(link.bipolar ? "Bi" : "Un", bipolarBounds, juce::Justification::centred);
        remaining.removeFromRight(2);

        // Amount - 28px
        auto amountBounds = remaining.removeFromRight(28);
        int percent = static_cast<int>(link.amount * 100.0f);
        g.setColour(ActiveTheme::getTextColour());
        g.drawText(juce::String(percent) + "%", amountBounds, juce::Justification::centredRight);
        remaining.removeFromRight(2);

        // Param name takes remaining space
        g.setColour(ActiveTheme::getTextColour());
        g.drawText(link.paramName, remaining, juce::Justification::centredLeft, true);
    }

    if (links_.empty()) {
        g.setColour(ActiveTheme::getSecondaryTextColour());
        g.drawText("No links", getLocalBounds(), juce::Justification::centred);
    }
}

juce::String MacroLinkMatrixContent::getTooltip() {
    const auto at = getMouseXYRelative();
    if (at.y < 0 || at.y / ROW_HEIGHT >= static_cast<int>(links_.size()))
        return {};
    // The same zones as mouseDown.
    const int fromRight = getWidth() - at.x;
    if (fromRight <= 16)
        return "Remove this link.";
    if (fromRight > 18 && fromRight <= 34)
        return "Bi: the macro moves the parameter up and down from its value. Uni: in one "
               "direction only. Click to change.";
    return "Drag left or right to change how much the macro changes this parameter.";
}

void MacroLinkMatrixContent::mouseDown(const juce::MouseEvent& e) {
    int rowIndex = e.getPosition().y / ROW_HEIGHT;
    if (rowIndex < 0 || rowIndex >= static_cast<int>(links_.size()))
        return;

    int x = e.getPosition().x;
    int width = getWidth();

    // Delete button zone: rightmost 14px + 2px padding
    if (x >= width - 16) {
        if (onDeleteLink)
            onDeleteLink(links_[static_cast<size_t>(rowIndex)].target);
        return;
    }

    // Bipolar toggle zone: next 16px + 2px padding
    if (x >= width - 34 && x < width - 18) {
        if (onToggleBipolar) {
            auto& link = links_[static_cast<size_t>(rowIndex)];
            onToggleBipolar(link.target, !link.bipolar);
        }
        return;
    }

    // Amount drag — anywhere else in the row
    draggingRow_ = rowIndex;
    dragStartAmount_ = links_[static_cast<size_t>(rowIndex)].amount;
    dragStartX_ = e.getPosition().x;
}

void MacroLinkMatrixContent::mouseDrag(const juce::MouseEvent& e) {
    if (draggingRow_ < 0 || draggingRow_ >= static_cast<int>(links_.size()))
        return;

    float delta = static_cast<float>(e.getPosition().x - dragStartX_) / 100.0f;
    float newAmount = juce::jlimit(0.0f, 1.0f, dragStartAmount_ + delta);
    links_[static_cast<size_t>(draggingRow_)].amount = newAmount;
    repaint();

    if (onAmountChanged)
        onAmountChanged(links_[static_cast<size_t>(draggingRow_)].target, newAmount);
}

void MacroLinkMatrixContent::mouseUp(const juce::MouseEvent&) {
    draggingRow_ = -1;
}

// ============================================================================
// MacroEditorPanel
// ============================================================================

MacroEditorPanel::MacroEditorPanel() {
    // Intercept mouse clicks to prevent propagation to parent
    setInterceptsMouseClicks(true, true);

    // Name label at top (editable)
    nameLabel_.setFont(FontManager::getInstance().getUIFontBold(10.0f));
    nameLabel_.setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
    nameLabel_.setJustificationType(juce::Justification::centred);
    nameLabel_.setText("No Macro Selected", juce::dontSendNotification);
    nameLabel_.setEditable(false, true);  // Single-click doesn't edit, double-click does
    nameLabel_.onTextChange = [this]() {
        if (onNameChanged) {
            onNameChanged(nameLabel_.getText());
        }
    };
    nameLabel_.setTooltip("Name of the macro. Double-click to rename it.");
    addAndMakeVisible(nameLabel_);

    // Value slider
    valueSlider_.setRange(0.0, 1.0, 0.01);
    valueSlider_.setValue(0.5, juce::dontSendNotification);
    valueSlider_.setFont(FontManager::getInstance().getUIFont(9.0f));
    valueSlider_.setShowFillIndicator(false);
    valueSlider_.onValueChanged = [this](double value) {
        currentMacro_.value = static_cast<float>(value);
        if (onValueChanged) {
            onValueChanged(currentMacro_.value);
        }
    };
    valueSlider_.setTooltip("Value of the macro. Drag up or down, or Alt-click to type.");
    addAndMakeVisible(valueSlider_);

    // Link matrix viewport + content
    linkMatrixContent_.onDeleteLink = [this](magda::ControlTarget target) {
        if (onLinkRemoved)
            onLinkRemoved(std::move(target));
    };
    linkMatrixContent_.onAmountChanged = [this](magda::ControlTarget target, float amount) {
        if (onLinkAmountChanged)
            onLinkAmountChanged(std::move(target), amount);
    };
    linkMatrixContent_.onToggleBipolar = [this](magda::ControlTarget target, bool bipolar) {
        if (onLinkBipolarToggled)
            onLinkBipolarToggled(std::move(target), bipolar);
    };
    linkMatrixViewport_.setViewedComponent(&linkMatrixContent_, false);
    linkMatrixViewport_.setScrollBarsShown(true, false);
    addAndMakeVisible(linkMatrixViewport_);
}

void MacroEditorPanel::setMacroInfo(const magda::MacroInfo& macro) {
    currentMacro_ = macro;
    updateFromMacro();
}

void MacroEditorPanel::setSelectedMacroIndex(int index) {
    selectedMacroIndex_ = index;
    if (index < 0) {
        nameLabel_.setText("No Macro Selected", juce::dontSendNotification);
        nameLabel_.setEditable(false, false);
        valueSlider_.setEnabled(false);
        linkMatrixContent_.setLinks({});
    } else {
        nameLabel_.setEditable(false, true);  // Allow double-click editing
        valueSlider_.setEnabled(true);
    }
}

void MacroEditorPanel::updateFromMacro() {
    nameLabel_.setText(currentMacro_.name, juce::dontSendNotification);
    valueSlider_.setValue(currentMacro_.value, juce::dontSendNotification);

    std::vector<MacroLinkMatrixContent::LinkRow> rows;

    // Prefer links vector (new multi-link system)
    for (const auto& link : currentMacro_.links) {
        if (!link.target.isValid())
            continue;
        MacroLinkMatrixContent::LinkRow row;
        row.target = link.target;
        row.amount = link.amount;
        row.bipolar = link.bipolar;
        if (link.target.kind == magda::ControlTarget::Kind::ModParam) {
            // ModParam link: resolve via the mod-name callback. Falls back to
            // a generic "Mod <id> Rate" so the row never appears blank.
            juce::String modName;
            if (modNameResolver_)
                modName = modNameResolver_(link.target.modId, link.target.modParamIndex);
            if (modName.isEmpty())
                modName = magda::getDisplayNameForTarget(link.target);
            row.paramName = modName;
        } else {
            row.paramName = magda::getDisplayNameForTarget(link.target);
        }
        rows.push_back(row);
    }

    linkMatrixContent_.setLinks(rows);
    resized();
}

void MacroEditorPanel::paint(juce::Graphics& g) {
    // Background
    g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND).brighter(0.03f));
    g.fillRect(getLocalBounds());

    // Border
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawRect(getLocalBounds());

    // Section headers
    auto bounds = getLocalBounds().reduced(4);
    bounds.removeFromTop(24);  // Skip name label

    // "Value" label
    g.setColour(ActiveTheme::getSecondaryTextColour());
    g.setFont(FontManager::getInstance().getUIFont(8.0f));
    g.drawText("Value", bounds.removeFromTop(12), juce::Justification::centredLeft);
    bounds.removeFromTop(20);  // Skip value slider
    bounds.removeFromTop(8);

    // "Links" section header
    g.drawText("Links", bounds.removeFromTop(12), juce::Justification::centredLeft);
}

void MacroEditorPanel::resized() {
    auto bounds = getLocalBounds().reduced(4);

    // Name label at top
    nameLabel_.setBounds(bounds.removeFromTop(20));
    bounds.removeFromTop(4);

    // Value label area (painted) + slider
    bounds.removeFromTop(12);  // "Value" label
    valueSlider_.setBounds(bounds.removeFromTop(20));
    bounds.removeFromTop(8);

    // Links section header (painted) + matrix
    bounds.removeFromTop(12);  // "Links" label

    // Link matrix takes remaining space
    if (bounds.getHeight() > 0) {
        linkMatrixViewport_.setBounds(bounds);
        linkMatrixContent_.setSize(bounds.getWidth(), linkMatrixContent_.getHeight());
    }
}

bool MacroEditorPanel::keyPressed(const juce::KeyPress& key) {
    return key == juce::KeyPress::returnKey;
}

void MacroEditorPanel::mouseDown(const juce::MouseEvent& /*e*/) {
    // Consume mouse events to prevent propagation to parent
}

void MacroEditorPanel::mouseUp(const juce::MouseEvent& /*e*/) {
    // Consume mouse events to prevent propagation to parent
}

}  // namespace magda::daw::ui
