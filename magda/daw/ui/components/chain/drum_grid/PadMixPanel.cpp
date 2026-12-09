// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "drum_grid/PadMixPanel.hpp"

#include <cmath>

#include "core/RackInfo.hpp"
#include "drum_grid/PadNameEditor.hpp"
#include "layout/DeviceShellPainter.hpp"
#include "layout/NodeHeaderStyles.hpp"
#include "ui/components/common/MasterSpeakerButton.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr double kMinGainDb = -60.0;
constexpr int kButtonWidth = 20;
constexpr float kButtonHeight = 20.0f;
}  // namespace

PadMixPanel::PadMixPanel() {
    gainLabel_.setRange(kMinGainDb, 6.0, 0.0);
    panLabel_.setRange(-1.0, 1.0, 0.0);
    for (auto* value : {&gainLabel_, &panLabel_}) {
        value->onDragStart = [this]() { dragging_ = true; };
        value->onDragEnd = [this](double) {
            dragging_ = false;
            if (onGestureEnd)
                onGestureEnd();
        };
        value->onValueChange = [this]() {
            pad_.volume = static_cast<float>(gainLabel_.getValue());
            pad_.pan = static_cast<float>(panLabel_.getValue());
            if (onMixChanged)
                onMixChanged(pad_.volume, pad_.pan);
            if (!dragging_ && onGestureEnd)
                onGestureEnd();
            repaint();
        };
        addChildComponent(*value);
    }

    rootLabel_.setRange(0.0, 127.0, magda::kPadRootNote);
    rootLabel_.setSnapToInteger(true);
    rootLabel_.setTooltip("The note this pad sends its devices");
    rootLabel_.onDragStart = [this]() { rootDragging_ = true; };
    rootLabel_.onDragEnd = [this](double) {
        rootDragging_ = false;
        reportRoot();
    };
    rootLabel_.onValueChange = [this]() {
        if (!rootDragging_)
            reportRoot();
    };
    addChildComponent(rootLabel_);

    chokeLabel_.setRange(0.0, magda::ChainInfo::kMaxChokeGroup, 0.0);
    chokeLabel_.setSnapToInteger(true);
    chokeLabel_.setMinimumText("Off");
    chokeLabel_.setTooltip("A note on a pad in this group stops the others in it");
    chokeLabel_.onDragStart = [this]() { chokeDragging_ = true; };
    chokeLabel_.onDragEnd = [this](double) {
        chokeDragging_ = false;
        reportChoke();
    };
    chokeLabel_.onValueChange = [this]() {
        if (!chokeDragging_)
            reportChoke();
    };
    chokeLabel_.onClick = [this]() { showChokeMenu(); };
    addChildComponent(chokeLabel_);

    muteButton_.setTooltip("Mute pad");
    muteButton_.onClick = [this]() {
        pad_.mute = muteButton_.getToggleState();
        syncMuteGlyph(muteButton_, pad_.mute);
        reportSwitches();
    };
    soloButton_.setTooltip("Solo pad");
    soloButton_.onClick = [this]() {
        pad_.solo = soloButton_.getToggleState();
        reportSwitches();
    };
    powerButton_.setClickingTogglesState(true);
    powerButton_.setTooltip("Pad power");
    powerButton_.onClick = [this]() {
        pad_.bypassed = !powerButton_.getToggleState();
        powerButton_.setActive(!pad_.bypassed);
        reportSwitches();
    };
    for (juce::Component* button :
         {static_cast<juce::Component*>(&muteButton_), static_cast<juce::Component*>(&soloButton_),
          static_cast<juce::Component*>(&powerButton_)})
        addChildComponent(*button);

    styleControls();
}

void PadMixPanel::styleControls() {
    using node_header::DeviceIcon;
    for (auto* value : {&gainLabel_, &panLabel_}) {
        value->setDrawBackground(false);
        value->setDrawBorder(false);
        value->setShowFillIndicator(false);
        value->setShowText(false);
    }
    rootLabel_.setDrawBackground(false);
    rootLabel_.setDrawBorder(false);
    rootLabel_.setShowFillIndicator(false);
    rootLabel_.setFont(FontManager::getInstance().getMonoFont(10.5f));
    rootLabel_.setTextColour(ActiveTheme::getColour(ActiveTheme::DEVICE_VALUE_TEXT));
    chokeLabel_.setDrawBackground(false);
    chokeLabel_.setDrawBorder(false);
    chokeLabel_.setShowFillIndicator(false);
    chokeLabel_.setFont(FontManager::getInstance().getMonoFont(10.5f));
    chokeLabel_.setTextColour(ActiveTheme::getColour(
        pad_.chokeGroup > 0 ? ActiveTheme::DEVICE_VALUE_TEXT : ActiveTheme::DEVICE_DIM2));
    node_header::applyDeviceMuteStyle(muteButton_, kButtonHeight);
    node_header::applyDeviceSoloStyle(soloButton_, kButtonHeight);
    node_header::applyDeviceIconStyle(powerButton_, DeviceIcon::Power, juce::Colour(0xFFE6E6E6),
                                      ActiveTheme::DEVICE_GREEN, kButtonHeight);
    powerButton_.setIconPadding((kButtonHeight - 12.0f) / 2.0f);
}

void PadMixPanel::lookAndFeelChanged() {
    styleControls();
    repaint();
}

void PadMixPanel::setPad(const PadMixView& pad) {
    pad_ = pad;
    if (!dragging_) {
        gainLabel_.setValue(pad.volume, juce::dontSendNotification);
        panLabel_.setValue(pad.pan, juce::dontSendNotification);
    }
    if (!rootDragging_)
        rootLabel_.setValue(pad.rootNote, juce::dontSendNotification);
    if (!chokeDragging_)
        chokeLabel_.setValue(pad.chokeGroup, juce::dontSendNotification);
    styleControls();
    syncMuteGlyph(muteButton_, pad.mute);
    soloButton_.setToggleState(pad.solo, juce::dontSendNotification);
    powerButton_.setToggleState(!pad.bypassed, juce::dontSendNotification);
    powerButton_.setActive(!pad.bypassed);
    repaint();
}

void PadMixPanel::setMixable(bool mixable) {
    if (mixable_ == mixable)
        return;
    mixable_ = mixable;
    for (juce::Component* control :
         {static_cast<juce::Component*>(&gainLabel_), static_cast<juce::Component*>(&panLabel_),
          static_cast<juce::Component*>(&rootLabel_), static_cast<juce::Component*>(&chokeLabel_),
          static_cast<juce::Component*>(&muteButton_), static_cast<juce::Component*>(&soloButton_),
          static_cast<juce::Component*>(&powerButton_)})
        control->setVisible(mixable);
    resized();
    repaint();
}

void PadMixPanel::reportSwitches() {
    if (onSwitchesChanged)
        onSwitchesChanged(pad_.mute, pad_.solo, pad_.bypassed);
}

void PadMixPanel::reportRoot() {
    const auto root = static_cast<int>(std::round(rootLabel_.getValue()));
    if (root != pad_.rootNote && onRootChanged)
        onRootChanged(root);
}

void PadMixPanel::reportChoke() {
    const auto group = static_cast<int>(std::round(chokeLabel_.getValue()));
    if (group == pad_.chokeGroup)
        return;
    pad_.chokeGroup = group;
    styleControls();
    if (onChokeChanged)
        onChokeChanged(group);
}

void PadMixPanel::showChokeMenu() {
    juce::PopupMenu menu;
    menu.addItem(1, "Off", true, pad_.chokeGroup == 0);
    for (int group = 1; group <= magda::ChainInfo::kMaxChokeGroup; ++group)
        menu.addItem(group + 1, juce::String(group), true, pad_.chokeGroup == group);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&chokeLabel_),
                       [safe = juce::Component::SafePointer<PadMixPanel>(this)](int result) {
                           if (result > 0 && safe != nullptr)
                               safe->chokeLabel_.setValue(result - 1);
                       });
}

void PadMixPanel::paint(juce::Graphics& g) {
    auto& fonts = FontManager::getInstance();
    const auto colour = [](ColourRole role) { return ActiveTheme::getColour(role); };

    g.setColour(colour(ActiveTheme::DEVICE_HEAD2));
    g.fillAll();
    g.setColour(colour(ActiveTheme::DEVICE_LINE));
    g.fillRect(getLocalBounds().withWidth(1));

    g.setColour(device_shell::chainColour(pad_.colourIndex));
    g.fillEllipse(nameArea_.withWidth(8).withSizeKeepingCentre(8, 8).toFloat());
    if (nameEditor_ == nullptr) {
        g.setColour(colour(ActiveTheme::DEVICE_VALUE_TEXT));
        g.setFont(fonts.getUIFontMedium(12.0f));
        g.drawText(pad_.name.isNotEmpty() ? pad_.name : juce::String("empty"), nameTextArea(),
                   juce::Justification::centredLeft, true);
    }
    g.setColour(colour(ActiveTheme::DEVICE_DIM2));
    g.setFont(fonts.getMonoFont(11.0f));
    g.drawText(pad_.note, noteArea_, juce::Justification::centredLeft, false);

    if (!mixable_)
        return;

    g.setColour(colour(ActiveTheme::DEVICE_DIM2));
    g.setFont(fonts.getUIFont(10.5f));
    g.drawText("Gain", gainCaption_, juce::Justification::centredLeft, false);
    g.drawText("Pan", panCaption_, juce::Justification::centredLeft, false);
    g.drawText("Root", rootCaption_, juce::Justification::centredRight, false);
    g.drawText("Choke", chokeCaption_, juce::Justification::centredLeft, false);

    // The root and choke are fields like the faders' wells, their values drawn by the labels.
    for (const auto* field : {&rootLabel_, &chokeLabel_}) {
        const auto well = field->getBounds().toFloat();
        g.setColour(colour(ActiveTheme::DEVICE_WELL));
        g.fillRoundedRectangle(well, 4.0f);
        g.setColour(colour(ActiveTheme::DEVICE_FIELD_BORDER));
        g.drawRoundedRectangle(well.reduced(0.5f), 4.0f, 1.0f);
    }

    g.beginTransparencyLayer(pad_.bypassed ? 0.55f : 1.0f);
    device_shell::paintGainSlider(g, gainLabel_.getBounds(), gainLabel_.getValue(), kMinGainDb);
    device_shell::paintPanSlider(g, panLabel_.getBounds(), panLabel_.getValue());
    g.endTransparencyLayer();
}

juce::Rectangle<int> PadMixPanel::nameTextArea() const {
    return nameArea_.withTrimmedLeft(14);
}

void PadMixPanel::mouseDown(const juce::MouseEvent& e) {
    if (!e.mods.isPopupMenu() || !mixable_)
        return;
    juce::PopupMenu menu;
    menu.addItem(1, "Rename");
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
                           juce::Rectangle<int>(e.getScreenX(), e.getScreenY(), 1, 1)),
                       [safe = juce::Component::SafePointer<PadMixPanel>(this)](int result) {
                           if (result == 1 && safe != nullptr)
                               safe->startRename();
                       });
}

void PadMixPanel::mouseDoubleClick(const juce::MouseEvent& e) {
    if (nameArea_.contains(e.getPosition()))
        startRename();
}

void PadMixPanel::startRename() {
    if (!mixable_ || nameEditor_ != nullptr)
        return;

    nameEditor_ = makePadNameEditor(pad_.name, FontManager::getInstance().getUIFontMedium(12.0f));
    nameEditor_->setBounds(nameTextArea().expanded(2, 2).getIntersection(getLocalBounds()));
    nameEditor_->onReturnKey = [this]() { finishRename(true); };
    nameEditor_->onEscapeKey = [this]() { finishRename(false); };
    nameEditor_->onFocusLost = [this]() { finishRename(true); };
    addAndMakeVisible(*nameEditor_);
    nameEditor_->grabKeyboardFocus();
    repaint();
}

void PadMixPanel::finishRename(bool commit) {
    if (nameEditor_ == nullptr || !nameEditor_->isVisible())
        return;

    const auto text = nameEditor_->getText().trim();
    nameEditor_->setVisible(false);
    // Not freed inside its own callback.
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<PadMixPanel>(this)]() {
        if (safe == nullptr)
            return;
        safe->nameEditor_.reset();
        safe->repaint();
    });

    if (commit && text != pad_.name && onRenamed)
        onRenamed(text);
}

void PadMixPanel::resized() {
    auto area = getLocalBounds().reduced(10, 0).withTrimmedTop(10).withTrimmedBottom(4);
    area.removeFromLeft(1);
    // The rows keep their heights; the gaps between them give way when the panel is short.
    constexpr int kRows = 18 + 16 + 14 + 18 + 14 + 18 + 18;
    constexpr int kGaps[] = {10, 10, 8, 10};
    constexpr int kGapTotal = 38;
    const float squeeze =
        juce::jlimit(0.0f, 1.0f, static_cast<float>(area.getHeight() - kRows) / kGapTotal);
    int gapIndex = 0;
    const auto gap = [&] {
        area.removeFromTop(juce::roundToInt(static_cast<float>(kGaps[gapIndex++]) * squeeze));
    };

    nameArea_ = area.removeFromTop(18);
    // The switches end the name row, power last, as on a device header.
    for (juce::Component* button :
         {static_cast<juce::Component*>(&powerButton_), static_cast<juce::Component*>(&soloButton_),
          static_cast<juce::Component*>(&muteButton_)}) {
        button->setBounds(
            nameArea_.removeFromRight(kButtonWidth)
                .withSizeKeepingCentre(kButtonWidth, static_cast<int>(kButtonHeight)));
        nameArea_.removeFromRight(4);
    }
    gap();
    {
        // The pad's note, then the root it sends its devices, on one row.
        auto row = area.removeFromTop(16).withTrimmedLeft(14);
        noteArea_ = row.removeFromLeft(30);
        rootLabel_.setBounds(row.removeFromRight(40));
        row.removeFromRight(6);
        rootCaption_ = row.removeFromRight(30);
    }
    gap();

    gainCaption_ = area.removeFromTop(14);
    gainLabel_.setBounds(area.removeFromTop(18));
    gap();
    panCaption_ = area.removeFromTop(14);
    panLabel_.setBounds(area.removeFromTop(18));
    gap();

    auto chokeRow = area.removeFromTop(18);
    chokeLabel_.setBounds(chokeRow.removeFromRight(40));
    chokeCaption_ = chokeRow;
}

}  // namespace magda::daw::ui
