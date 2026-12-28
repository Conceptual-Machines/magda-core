// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/LFOCurveEditorWindow.hpp"

#include "ui/components/common/DeviceControls.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/windows/FloatingWindows.hpp"

namespace magda::daw::ui {

// ============================================================================
// LFOCurveEditorContent
// ============================================================================

LFOCurveEditorContent::LFOCurveEditorContent(magda::ModInfo* modInfo,
                                             std::function<void()> onWaveformChanged,
                                             std::function<void()> onDragPreview)
    : modInfo_(modInfo) {
    // Configure the curve editor
    curveEditor_.setName("popupLFO");
    curveEditor_.setModInfo(modInfo);
    curveEditor_.setCurveColour(ActiveTheme::ACCENT_ATTENTION);
    curveEditor_.setDeviceStyle(true);
    curveEditor_.onWaveformChanged = [this, changed = std::move(onWaveformChanged)]() {
        presetCombo_.syncSelection();
        if (changed)
            changed();
    };
    curveEditor_.onDragPreview = std::move(onDragPreview);
    addAndMakeVisible(curveEditor_);

    setupControls();
    updateControlsFromModInfo();
}

void LFOCurveEditorContent::setupControls() {
    // Sync toggle button
    syncToggle_.setButtonText("Free");
    syncToggle_.setClickingTogglesState(true);
    syncToggle_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    syncToggle_.onClick = [this]() {
        bool synced = syncToggle_.getToggleState();
        syncToggle_.setButtonText(synced ? "Sync" : "Free");
        rateSlider_.setVisible(!synced);
        syncDivisionCombo_.setVisible(synced);
        if (modInfo_) {
            modInfo_->tempoSync = synced;
        }
        if (onTempoSyncChanged) {
            onTempoSyncChanged(synced);
        }
    };
    syncToggle_.setTooltip("Sync: the rate follows the tempo. Free: the rate is in Hz.");
    addAndMakeVisible(syncToggle_);

    // Rate slider (Hz)
    rateSlider_.setRange(0.01, 20.0, 0.01);
    rateSlider_.setValue(1.0, juce::dontSendNotification);
    device_controls::styleValue(rateSlider_);
    rateSlider_.onValueChanged = [this](double value) {
        if (modInfo_) {
            modInfo_->rate = static_cast<float>(value);
        }
        if (onRateChanged) {
            onRateChanged(static_cast<float>(value));
        }
    };
    rateSlider_.setTooltip("Rate: cycles per second. Drag up or down, or Alt-click to type.");
    addAndMakeVisible(rateSlider_);

    // Sync division combo
    syncDivisionCombo_.addItem("1 Bar", static_cast<int>(magda::SyncDivision::Whole) + 100);
    syncDivisionCombo_.addItem("1/2", static_cast<int>(magda::SyncDivision::Half) + 100);
    syncDivisionCombo_.addItem("1/4", static_cast<int>(magda::SyncDivision::Quarter) + 100);
    syncDivisionCombo_.addItem("1/8", static_cast<int>(magda::SyncDivision::Eighth) + 100);
    syncDivisionCombo_.addItem("1/16", static_cast<int>(magda::SyncDivision::Sixteenth) + 100);
    syncDivisionCombo_.addItem("1/32", static_cast<int>(magda::SyncDivision::ThirtySecond) + 100);
    syncDivisionCombo_.setSelectedId(static_cast<int>(magda::SyncDivision::Quarter) + 100,
                                     juce::dontSendNotification);
    syncDivisionCombo_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    syncDivisionCombo_.onChange = [this]() {
        int id = syncDivisionCombo_.getSelectedId();
        if (id >= 100) {
            auto division = static_cast<magda::SyncDivision>(id - 100);
            if (modInfo_) {
                modInfo_->syncDivision = division;
            }
            if (onSyncDivisionChanged) {
                onSyncDivisionChanged(division);
            }
        }
    };
    syncDivisionCombo_.setTooltip("Rate: the length of one cycle in bars or beats.");
    addChildComponent(syncDivisionCombo_);

    // Loop/One-shot toggle
    loopOneShotToggle_.setButtonText("Loop");
    loopOneShotToggle_.setClickingTogglesState(true);
    loopOneShotToggle_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    loopOneShotToggle_.onClick = [this]() {
        bool oneShot = loopOneShotToggle_.getToggleState();
        loopOneShotToggle_.setButtonText(oneShot ? "1-Shot" : "Loop");
        if (modInfo_) {
            modInfo_->oneShot = oneShot;
        }
        if (onOneShotChanged) {
            onOneShotChanged(oneShot);
        }
    };
    loopOneShotToggle_.setTooltip(
        "Loop: the curve repeats. 1-Shot: the curve plays once and holds its last value.");
    addAndMakeVisible(loopOneShotToggle_);

    // MSEG toggle (loop region)
    msegToggle_.setButtonText("MSEG");
    msegToggle_.setClickingTogglesState(true);
    msegToggle_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    msegToggle_.onClick = [this]() {
        bool useLoop = msegToggle_.getToggleState();
        curveEditor_.setShowLoopRegion(useLoop);
        if (modInfo_) {
            modInfo_->useLoopRegion = useLoop;
        }
        if (onLoopRegionChanged) {
            onLoopRegionChanged(useLoop);
        }
    };
    msegToggle_.setTooltip("MSEG: repeat only the part of the curve between the two loop markers. "
                           "Drag a marker to move it.");
    addAndMakeVisible(msegToggle_);

    addAndMakeVisible(presetCombo_);

    // Save preset button
    savePresetButton_ = std::make_unique<magda::SvgButton>("Save Preset", BinaryData::save_svg,
                                                           BinaryData::save_svgSize);
    savePresetButton_->setNormalColor(ActiveTheme::DEVICE_DIM);
    savePresetButton_->setHoverColor(ActiveTheme::DEVICE_TEXT);
    savePresetButton_->setTooltip("Save the curve as a preset.");
    savePresetButton_->onClick = [this]() { presetCombo_.showSaveDialog(); };
    addAndMakeVisible(savePresetButton_.get());

    // Reset button
    resetButton_ = std::make_unique<magda::SvgButton>("Reset Curve", BinaryData::refresh_svg,
                                                      BinaryData::refresh_svgSize);
    resetButton_->setNormalColor(ActiveTheme::DEVICE_DIM);
    resetButton_->setHoverColor(ActiveTheme::DEVICE_TEXT);
    resetButton_->setTooltip("Reset curve");
    resetButton_->onClick = [this]() {
        presetCombo_.loadFactoryPreset(magda::CurvePreset::Triangle);
    };
    addAndMakeVisible(resetButton_.get());

    // Grid label
    gridLabel_.setText("GRID", juce::dontSendNotification);
    gridLabel_.setFont(device_controls::labelFont(9.0f));
    gridLabel_.setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
    addAndMakeVisible(gridLabel_);

    // Grid X divisions
    gridXCombo_.addItem("2", 2);
    gridXCombo_.addItem("4", 4);
    gridXCombo_.addItem("8", 8);
    gridXCombo_.addItem("16", 16);
    gridXCombo_.addItem("32", 32);
    gridXCombo_.setSelectedId(4, juce::dontSendNotification);
    gridXCombo_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    gridXCombo_.onChange = [this]() {
        curveEditor_.setGridDivisionsX(gridXCombo_.getSelectedId());
    };
    gridXCombo_.setTooltip("Number of grid columns.");
    addAndMakeVisible(gridXCombo_);

    // Grid Y divisions
    gridYCombo_.addItem("2", 2);
    gridYCombo_.addItem("4", 4);
    gridYCombo_.addItem("8", 8);
    gridYCombo_.addItem("16", 16);
    gridYCombo_.setSelectedId(4, juce::dontSendNotification);
    gridYCombo_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    gridYCombo_.onChange = [this]() {
        curveEditor_.setGridDivisionsY(gridYCombo_.getSelectedId());
    };
    gridYCombo_.setTooltip("Number of grid rows.");
    addAndMakeVisible(gridYCombo_);

    // Snap X toggle
    snapXToggle_.setButtonText("X");
    snapXToggle_.setClickingTogglesState(true);
    snapXToggle_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    snapXToggle_.onClick = [this]() { curveEditor_.setSnapX(snapXToggle_.getToggleState()); };
    snapXToggle_.setTooltip("Snap points to the grid columns.");
    addAndMakeVisible(snapXToggle_);

    // Snap Y toggle
    snapYToggle_.setButtonText("Y");
    snapYToggle_.setClickingTogglesState(true);
    snapYToggle_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    snapYToggle_.onClick = [this]() { curveEditor_.setSnapY(snapYToggle_.getToggleState()); };
    snapYToggle_.setTooltip("Snap points to the grid rows.");
    addAndMakeVisible(snapYToggle_);

    // Loop-marker snap toggle (snaps loop points to the X grid)
    loopSnapToggle_.setButtonText("Lp");
    loopSnapToggle_.setClickingTogglesState(true);
    loopSnapToggle_.setToggleState(curveEditor_.getSnapLoop(), juce::dontSendNotification);
    loopSnapToggle_.setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    loopSnapToggle_.onClick = [this]() {
        curveEditor_.setSnapLoop(loopSnapToggle_.getToggleState());
    };
    loopSnapToggle_.setTooltip("Snap the loop markers to the grid columns.");
    addAndMakeVisible(loopSnapToggle_);
}

void LFOCurveEditorContent::setModInfo(magda::ModInfo* modInfo) {
    modInfo_ = modInfo;
    curveEditor_.setModInfo(modInfo);
    updateControlsFromModInfo();
}

void LFOCurveEditorContent::updateControlsFromModInfo() {
    if (!modInfo_)
        return;

    // Sync settings
    syncToggle_.setToggleState(modInfo_->tempoSync, juce::dontSendNotification);
    syncToggle_.setButtonText(modInfo_->tempoSync ? "Sync" : "Free");
    rateSlider_.setValue(modInfo_->rate, juce::dontSendNotification);
    rateSlider_.setVisible(!modInfo_->tempoSync);
    syncDivisionCombo_.setSelectedId(static_cast<int>(modInfo_->syncDivision) + 100,
                                     juce::dontSendNotification);
    syncDivisionCombo_.setVisible(modInfo_->tempoSync);

    // Loop/one-shot
    loopOneShotToggle_.setToggleState(modInfo_->oneShot, juce::dontSendNotification);
    loopOneShotToggle_.setButtonText(modInfo_->oneShot ? "1-Shot" : "Loop");

    // MSEG
    msegToggle_.setToggleState(modInfo_->useLoopRegion, juce::dontSendNotification);
    curveEditor_.setShowLoopRegion(modInfo_->useLoopRegion);

    presetCombo_.syncSelection();
}

void LFOCurveEditorContent::lookAndFeelChanged() {
    // Re-apply cached theme colours after a live theme switch.
    gridLabel_.setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
}

void LFOCurveEditorContent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::DEVICE_BG));

    // Header and footer strips, ruled off from the curve.
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_HEAD));
    g.fillRect(getLocalBounds().removeFromTop(HEADER_HEIGHT));
    g.fillRect(getLocalBounds().removeFromBottom(FOOTER_HEIGHT));
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
    g.drawHorizontalLine(HEADER_HEIGHT - 1, 0.0f, static_cast<float>(getWidth()));
    g.drawHorizontalLine(getHeight() - FOOTER_HEIGHT, 0.0f, static_cast<float>(getWidth()));

    device_controls::paintGraph(
        g, curveEditor_.getBounds().reduced(curveEditor_.getPadding()).toFloat());
    if (rateSlider_.isVisible())
        device_controls::paintField(g, rateSlider_.getBounds().toFloat());
}

void LFOCurveEditorContent::resized() {
    auto bounds = getLocalBounds();

    // Header at top with preset selector, save button, and reset button
    auto header = bounds.removeFromTop(HEADER_HEIGHT);
    header.reduce(6, 3);
    presetCombo_.setBounds(header.removeFromLeft(90));
    header.removeFromLeft(4);  // Gap
    savePresetButton_->setBounds(header.removeFromLeft(18));
    header.removeFromLeft(4);
    resetButton_->setBounds(header.removeFromLeft(18));

    // Footer at bottom
    auto footer = bounds.removeFromBottom(FOOTER_HEIGHT);
    footer.reduce(6, 4);

    constexpr int gap = 6;

    // Rate section: [Sync][Rate/Division]
    constexpr int syncWidth = 38;
    constexpr int rateWidth = 60;

    syncToggle_.setBounds(footer.removeFromLeft(syncWidth));
    footer.removeFromLeft(gap);
    auto rateBounds = footer.removeFromLeft(rateWidth);
    rateSlider_.setBounds(rateBounds);
    syncDivisionCombo_.setBounds(rateBounds);
    footer.removeFromLeft(gap * 2);

    // Mode section: [Loop/1-Shot][MSEG]
    constexpr int modeWidth = 46;
    loopOneShotToggle_.setBounds(footer.removeFromLeft(modeWidth));
    footer.removeFromLeft(gap);
    msegToggle_.setBounds(footer.removeFromLeft(modeWidth));
    footer.removeFromLeft(gap * 2);

    // Grid section: [Grid:][X combo][Y combo][Snap X][Snap Y]
    constexpr int labelWidth = 30;
    constexpr int comboWidth = 38;
    constexpr int snapWidth = 22;

    gridLabel_.setBounds(footer.removeFromLeft(labelWidth));
    gridXCombo_.setBounds(footer.removeFromLeft(comboWidth));
    footer.removeFromLeft(4);
    gridYCombo_.setBounds(footer.removeFromLeft(comboWidth));
    footer.removeFromLeft(gap);
    snapXToggle_.setBounds(footer.removeFromLeft(snapWidth));
    footer.removeFromLeft(4);
    snapYToggle_.setBounds(footer.removeFromLeft(snapWidth));
    footer.removeFromLeft(4);
    loopSnapToggle_.setBounds(footer.removeFromLeft(snapWidth));

    // Curve editor takes the space between header and footer; its padding frames the graph.
    curveEditor_.setBounds(bounds);

    // Bring preset combo to front to ensure it's not hidden
    presetCombo_.toFront(false);
}

// ============================================================================
// LFOCurveEditorWindow
// ============================================================================

LFOCurveEditorWindow::LFOCurveEditorWindow(magda::ModInfo* modInfo,
                                           std::function<void()> onWaveformChanged,
                                           std::function<void()> onDragPreview)
    : DocumentWindow("LFO Curve Editor", ActiveTheme::getColour(ActiveTheme::DEVICE_BG),
                     DocumentWindow::closeButton),
      content_(modInfo, std::move(onWaveformChanged), std::move(onDragPreview)) {
    // Wire up callbacks
    content_.onRateChanged = [this](float rate) {
        if (onRateChanged)
            onRateChanged(rate);
    };
    content_.onTempoSyncChanged = [this](bool synced) {
        if (onTempoSyncChanged)
            onTempoSyncChanged(synced);
    };
    content_.onSyncDivisionChanged = [this](magda::SyncDivision div) {
        if (onSyncDivisionChanged)
            onSyncDivisionChanged(div);
    };
    content_.onOneShotChanged = [this](bool oneShot) {
        if (onOneShotChanged)
            onOneShotChanged(oneShot);
    };
    content_.onLoopRegionChanged = [this](bool useLoop) {
        if (onLoopRegionChanged)
            onLoopRegionChanged(useLoop);
    };

    setContentNonOwned(&content_, true);

    // Window settings
    setSize(500, 300);
    setResizable(true, true);
    setResizeLimits(400, 200, 1000, 600);
    setUsingNativeTitleBar(false);
    setVisible(true);
    floatOverMainWindow(*this);

    centreWithSize(getWidth(), getHeight());
}

void LFOCurveEditorWindow::closeButtonPressed() {
    setVisible(false);
    if (onWindowClosed) {
        onWindowClosed();
    }
}

void LFOCurveEditorWindow::lookAndFeelChanged() {
    juce::DocumentWindow::lookAndFeelChanged();
    setBackgroundColour(ActiveTheme::getColour(ActiveTheme::DEVICE_BG));
}

}  // namespace magda::daw::ui
