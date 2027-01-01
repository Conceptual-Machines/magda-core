// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/GainEnvelopeUI.hpp"

#include <algorithm>
#include <cmath>

#include "ScopeScale.hpp"
#include "audio/plugins/GainEnvelopePlugin.hpp"
#include "core/ControlTarget.hpp"
#include "core/TrackManager.hpp"
#include "ui/components/chain/modulation/SyncDivisionUi.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/themes/SmallButtonLookAndFeel.hpp"

namespace magda::daw::ui {

namespace {

using daw::audio::GainEnvelopePlugin;
using daw::audio::GainEnvelopeTelemetry;

/// The curve editor insets its curve by this much, room for a point at the edge.
constexpr int kPointMargin = 8;
/// The controls stay together when the faceplate is expanded into the arrangement.
constexpr int kMaxRowWidth = 900;

struct Caption {
    const char* name;
    const char* help;
};
constexpr std::array<Caption, 9> kCaptions{
    {{"Depth", "Depth: how much of the curve is applied"},
     {"Sync", "Sync: how long the curve lasts"},
     {"Mode", "Mode: play the curve once for each trigger, or repeat it"},
     {"Retrig", "Retrigger: a new trigger starts the curve again before it ends"},
     {"Ch", "Channels: apply the gain to the stereo signal or to the sides only"},
     {"Fall", "Fall: how long the gain takes to drop, and to jump at a trigger"},
     {"Rise", "Rise: how long the gain takes to come up"},
     {"Thresh", "Threshold: the level at which audio starts the curve"},
     {"Hold", "Hold: how long the audio stays below the threshold before it can start the curve "
              "again"}}};

magda::ControlTarget curveTarget(const magda::ChainNodePath& path, int param) {
    return magda::ControlTarget::pluginParam(path, param);
}

juce::String wholeMs(double value) {
    return juce::String(juce::roundToInt(value)) + " ms";
}

}  // namespace

GainEnvelopeUI::GainEnvelopeUI() {
    curveEditor_.setDeviceStyle(true);
    curveEditor_.setPadding(0);
    curveEditor_.setCurveColour(ActiveTheme::ACCENT_INFO);
    curveEditor_.setGridDivisionsX(4);
    curveEditor_.setGridDivisionsY(1);
    addAndMakeVisible(curveEditor_);
    setupControls();
    applyColours();
    startTimerHz(30);
}

GainEnvelopeUI::~GainEnvelopeUI() {
    stopTimer();
    for (auto* button : {&modeButton_, &retriggerButton_, &stereoButton_, &sidesButton_})
        button->setLookAndFeel(nullptr);
}

void GainEnvelopeUI::setupControls() {
    const auto font = FontManager::getInstance().getUIFont(11.0f);
    for (std::size_t i = 0; i < captions_.size(); ++i) {
        captions_[i].setText(kCaptions[i].name, juce::dontSendNotification);
        captions_[i].setFont(font);
        captions_[i].setJustificationType(juce::Justification::centred);
        captions_[i].setTooltip(kCaptions[i].help);
        addAndMakeVisible(captions_[i]);
    }

    const auto addSlider = [&](TextSlider& slider, int caption, double low, double high,
                               double step) {
        slider.setRange(low, high, step);
        slider.setFont(font);
        slider.setTooltip(kCaptions[static_cast<std::size_t>(caption)].help);
        addAndMakeVisible(slider);
    };

    addSlider(depthSlider_, 0, 0.0, 100.0, 1.0);
    depthSlider_.setDefaultValue(100.0);
    depthSlider_.setValue(100.0, juce::dontSendNotification);
    depthSlider_.setValueFormatter(
        [](double value) { return juce::String(juce::roundToInt(value)) + " %"; });
    depthSlider_.onValueChanged = [this](double value) {
        const auto path = currentPath();
        magda::TrackManager::getInstance().setModLinkAmount(
            path, 0, curveTarget(path, GainEnvelopePlugin::kGainParamIndex),
            static_cast<float>(-value / 100.0));
    };

    const auto divisionAt = [](double value) {
        return juce::jlimit(0, kNumSyncDivisions - 1, juce::roundToInt(value));
    };
    addSlider(divisionSlider_, 1, 0.0, kNumSyncDivisions - 1, 1.0);
    divisionSlider_.setValue(syncDivisionToIndex(magda::SyncDivision::Quarter),
                             juce::dontSendNotification);
    divisionSlider_.setShowFillIndicator(false);
    divisionSlider_.setRightClickEditsText(false);
    divisionSlider_.setValueFormatter(
        [divisionAt](double value) { return syncDivisionLabelForIndex(divisionAt(value)); });
    divisionSlider_.onValueChanged = [this, divisionAt](double value) {
        magda::TrackManager::getInstance().setModSyncDivision(
            currentPath(), 0, indexToSyncDivision(divisionAt(value)));
    };

    const auto addButton = [this](juce::TextButton& button, const juce::String& text,
                                  const juce::String& help) {
        button.setButtonText(text);
        button.setTooltip(help);
        button.setClickingTogglesState(true);
        button.setLookAndFeel(&SmallButtonLookAndFeel::getInstance());
        addAndMakeVisible(button);
    };
    addButton(modeButton_, "1-Shot", kCaptions[2].help);
    modeButton_.onClick = [this] {
        magda::TrackManager::getInstance().setModOneShot(currentPath(), 0,
                                                         modeButton_.getToggleState());
        refreshFromModel();
    };
    addButton(retriggerButton_, "On", kCaptions[3].help);
    retriggerButton_.onClick = [this] { writeTrigger(); };

    const auto addChannelButton = [&](juce::TextButton& button, const juce::String& text,
                                      const juce::String& help, int mode) {
        addButton(button, text, help);
        button.setRadioGroupId(0x5343);
        button.onClick = [this, mode] {
            if (onParameterChanged)
                onParameterChanged(GainEnvelopePlugin::kChannelModeParamIndex,
                                   static_cast<float>(mode));
        };
    };
    addChannelButton(stereoButton_, "ST", "Stereo: apply the gain to the whole signal", 0);
    addChannelButton(sidesButton_, "SD", "Sides: apply the gain to the sides only", 1);
    stereoButton_.setToggleState(true, juce::dontSendNotification);

    const auto addParameter = [&](LinkableTextSlider& slider, int caption, int param, double high,
                                  double step) {
        slider.setParamIndex(param);
        slider.setRange(0.0, high, step);
        slider.setFont(font);
        slider.setTooltip(kCaptions[static_cast<std::size_t>(caption)].help);
        slider.onValueChanged = [this, param](double value) {
            if (onParameterChanged)
                onParameterChanged(param, static_cast<float>(value));
        };
        addAndMakeVisible(slider);
    };
    addParameter(fallSlider_, 5, GainEnvelopePlugin::kFallParamIndex, 50.0, 0.1);
    fallSlider_.setValueFormatter([](double value) { return juce::String(value, 1) + " ms"; });
    addParameter(riseSlider_, 6, GainEnvelopePlugin::kRiseParamIndex, 500.0, 1.0);
    riseSlider_.setValueFormatter(wholeMs);

    addSlider(thresholdSlider_, 7, -60.0, 0.0, 1.0);
    thresholdSlider_.setDefaultValue(-20.0);
    thresholdSlider_.setValue(-20.0, juce::dontSendNotification);
    thresholdSlider_.setValueFormatter(
        [](double value) { return juce::String(juce::roundToInt(value)) + " dB"; });
    thresholdSlider_.onValueChanged = [this](double) { writeTrigger(); };
    addSlider(holdSlider_, 8, 0.0, 1000.0, 1.0);
    holdSlider_.setDefaultValue(50.0);
    holdSlider_.setValue(50.0, juce::dontSendNotification);
    holdSlider_.setValueFormatter(wholeMs);
    holdSlider_.onValueChanged = [this](double) { writeTrigger(); };
}

void GainEnvelopeUI::applyColours() {
    for (std::size_t i = 0; i < captions_.size(); ++i)
        captions_[i].setColour(juce::Label::textColourId,
                               i >= 7 && !audioTriggered_
                                   ? ActiveTheme::getColour(ActiveTheme::TEXT_DISABLED)
                                   : ActiveTheme::getSecondaryTextColour());
    for (auto* button : {&modeButton_, &retriggerButton_, &stereoButton_, &sidesButton_}) {
        button->setColour(juce::TextButton::buttonColourId,
                          ActiveTheme::getColour(ActiveTheme::SURFACE));
        button->setColour(juce::TextButton::buttonOnColourId,
                          ActiveTheme::getAccentColour().withAlpha(0.6f));
        button->setColour(juce::TextButton::textColourOffId, ActiveTheme::getTextColour());
        button->setColour(juce::TextButton::textColourOnId, ActiveTheme::getTextColour());
    }
}

void GainEnvelopeUI::lookAndFeelChanged() {
    applyColours();
    repaint();
}

magda::ChainNodePath GainEnvelopeUI::currentPath() const {
    return getNodePath ? getNodePath() : magda::ChainNodePath{};
}

magda::DeviceInfo* GainEnvelopeUI::liveDevice() const {
    return magda::TrackManager::getInstance().getDeviceInChainByPath(currentPath());
}

magda::ModInfo* GainEnvelopeUI::liveCurve() const {
    auto* device = liveDevice();
    return device != nullptr && !device->mods.empty() ? &device->mods.front() : nullptr;
}

void GainEnvelopeUI::writeTrigger() {
    const auto* curve = liveCurve();
    if (curve == nullptr)
        return;
    magda::TrackManager::getInstance().setModCurveTrigger(
        currentPath(), 0,
        {.mode = curve->triggerMode,
         .retrigger = retriggerButton_.getToggleState(),
         .thresholdDb = static_cast<float>(thresholdSlider_.getValue()),
         .holdMs = static_cast<float>(holdSlider_.getValue())});
    refreshFromModel();
}

void GainEnvelopeUI::updateFromDevice(const magda::DeviceInfo& device) {
    updateFromParameters(device.parameters);
    refreshFromModel();
}

void GainEnvelopeUI::refreshFromModel() {
    auto* curve = liveCurve();
    if (curve == nullptr)
        return;

    if (curveEditor_.getModInfo() != curve)
        curveEditor_.setModInfo(curve);
    else
        curveEditor_.syncFromModInfo();
    curveEditor_.setUndoTarget(currentPath(), 0);
    curveEditor_.setShowLoopRegion(curve->useLoopRegion);

    divisionSlider_.setValue(syncDivisionToIndex(curve->syncDivision), juce::dontSendNotification);
    modeButton_.setToggleState(curve->oneShot, juce::dontSendNotification);
    modeButton_.setButtonText(curve->oneShot ? "1-Shot" : "Loop");
    retriggerButton_.setToggleState(curve->retrigger, juce::dontSendNotification);
    retriggerButton_.setButtonText(curve->retrigger ? "On" : "Off");
    thresholdSlider_.setValue(curve->audioThresholdDb, juce::dontSendNotification);
    holdSlider_.setValue(curve->audioHoldMs, juce::dontSendNotification);
    if (const auto* link =
            curve->getLink(curveTarget(currentPath(), GainEnvelopePlugin::kGainParamIndex)))
        depthSlider_.setValue(-link->amount * 100.0, juce::dontSendNotification);

    audioTriggered_ = curve->triggerMode == magda::LFOTriggerMode::Audio;
    thresholdSlider_.setEnabled(audioTriggered_);
    holdSlider_.setEnabled(audioTriggered_);
    applyColours();
    repaint();
}

void GainEnvelopeUI::updateFromParameters(const std::vector<magda::ParameterInfo>& params) {
    for (const auto& info : params) {
        if (info.paramIndex == GainEnvelopePlugin::kFallParamIndex)
            fallSlider_.setValue(info.currentValue, juce::dontSendNotification);
        else if (info.paramIndex == GainEnvelopePlugin::kRiseParamIndex)
            riseSlider_.setValue(info.currentValue, juce::dontSendNotification);
        else if (info.paramIndex == GainEnvelopePlugin::kChannelModeParamIndex) {
            stereoButton_.setToggleState(info.currentValue < 0.5f, juce::dontSendNotification);
            sidesButton_.setToggleState(info.currentValue >= 0.5f, juce::dontSendNotification);
        }
    }
}

std::vector<LinkableTextSlider*> GainEnvelopeUI::getLinkableSliders() {
    return {&fallSlider_, &riseSlider_};
}

void GainEnvelopeUI::timerCallback() {
    if (!isShowing() || columns_.empty())
        return;
    const auto source =
        std::dynamic_pointer_cast<GainEnvelopeTelemetry>(telemetry(GainEnvelopeTelemetry::kKey));
    if (source == nullptr)
        return;
    const auto position = source->writePosition();
    if (position == lastPosition_)
        return;

    // A rebuilt device counts from zero again.
    const auto arrived = position > lastPosition_ ? position - lastPosition_ : position;
    lastPosition_ = position;
    const auto wanted = std::min(arrived, std::size_t{8190});
    frames_.resize(wanted - wanted % GainEnvelopeTelemetry::kFrameSize);
    source->readLatest(frames_.data(), static_cast<int>(frames_.size()));
    for (std::size_t at = 0; at < frames_.size(); at += GainEnvelopeTelemetry::kFrameSize)
        addFrame(frames_.data() + at);
    repaint(graphArea_);
}

void GainEnvelopeUI::addFrame(const float* frame) {
    gain_ = frame[5];
    if (frame[0] < 0.0f) {
        lastColumn_ = -1;
        return;
    }

    const int last = static_cast<int>(columns_.size()) - 1;
    const int column = juce::jlimit(0, last, static_cast<int>(frame[0] * columns_.size()));
    const Column now{frame[1], frame[2], frame[3], frame[4]};
    // The first column shows where the signal settles: a jump shorter than a pixel is no spike.
    if (column == lastColumn_ && column > 0) {
        auto& held = columns_[static_cast<std::size_t>(column)];
        held = {std::min(held.inLow, now.inLow), std::max(held.inHigh, now.inHigh),
                std::min(held.outLow, now.outLow), std::max(held.outHigh, now.outHigh)};
        return;
    }
    // A short curve has fewer frames than columns.
    const int from = lastColumn_ >= 0 && column > lastColumn_ ? lastColumn_ + 1 : column;
    std::fill(columns_.begin() + from, columns_.begin() + column + 1, now);
    lastColumn_ = column;
}

float GainEnvelopeUI::yForGain(float gain) const {
    return static_cast<float>(plotArea_.getBottom()) -
           juce::jlimit(0.0f, 1.0f, gain) * static_cast<float>(plotArea_.getHeight());
}

void GainEnvelopeUI::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    paintScale(g);
    paintSignal(g);
    paintMeter(g);
}

void GainEnvelopeUI::paintScale(juce::Graphics& g) const {
    const auto dim = ActiveTheme::getColour(ActiveTheme::TEXT_DIM);
    const auto grid = ActiveTheme::getColour(ActiveTheme::BORDER);
    const auto line = [&](float y, juce::Colour colour) {
        g.setColour(colour);
        g.fillRect(static_cast<float>(plotArea_.getX()), y,
                   static_cast<float>(plotArea_.getWidth()), 1.0f);
    };
    const auto label = [&](float y, const juce::String& text, int x, int width,
                           juce::Justification side) {
        g.setColour(dim);
        const int top =
            juce::jlimit(plotArea_.getY(), plotArea_.getBottom() - 8, juce::roundToInt(y) - 6);
        g.drawText(text, x, top, width, 12, side, false);
    };
    g.setFont(FontManager::getInstance().getUIFont(11.0f));

    // The signal's level on the left, as the Oscilloscope marks it.
    const ScopeScale scope(plotArea_.toFloat());
    for (const float db : ScopeScale::kMarksDb) {
        const float amplitude = juce::Decibels::decibelsToGain(db);
        line(scope.yOf(amplitude), grid);
        line(scope.yOf(-amplitude), grid);
        label(scope.yOf(amplitude), juce::String(static_cast<int>(db)), 0, plotArea_.getX() - 4,
              juce::Justification::centredRight);
    }
    line(scope.centre, grid);

    // The curve's gain on the right, beside the meter.
    const auto markGain = [&](float gain, const juce::String& text) {
        const int x = meterArea_.getRight() + 5;
        label(yForGain(gain), text, x, getWidth() - x, juce::Justification::centredLeft);
    };
    markGain(1.0f, "0");
    markGain(juce::Decibels::decibelsToGain(-6.0f), "-6");
    markGain(juce::Decibels::decibelsToGain(-12.0f), "-12");
    markGain(0.0f, "-inf");
}

void GainEnvelopeUI::paintSignal(juce::Graphics& g) const {
    const auto yOf = [scale = ScopeScale(plotArea_.toFloat())](float sample) {
        return scale.yOf(sample);
    };
    const auto trace = [&](float Column::*low, float Column::*high, juce::Colour colour) {
        g.setColour(colour);
        for (std::size_t i = 0; i < columns_.size(); ++i) {
            const float top = yOf(columns_[i].*high);
            g.fillRect(static_cast<float>(plotArea_.getX()) + static_cast<float>(i), top, 1.0f,
                       std::max(1.0f, yOf(columns_[i].*low) - top));
        }
    };
    trace(&Column::inLow, &Column::inHigh,
          ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.53f));
    trace(&Column::outLow, &Column::outHigh, ActiveTheme::getColour(ActiveTheme::WAVEFORM_NORMAL));

    if (!audioTriggered_)
        return;
    const float threshold =
        juce::Decibels::decibelsToGain(static_cast<float>(thresholdSlider_.getValue()));
    g.setColour(ActiveTheme::getColour(ActiveTheme::STATUS_WARNING));
    for (const float level : {threshold, -threshold}) {
        constexpr float dashes[] = {3.0f, 3.0f};
        g.drawDashedLine({static_cast<float>(plotArea_.getX()), yOf(level),
                          static_cast<float>(plotArea_.getRight()), yOf(level)},
                         dashes, 2);
    }
}

void GainEnvelopeUI::paintMeter(juce::Graphics& g) const {
    g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
    g.fillRect(meterArea_);
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_INFO));
    g.fillRect(meterArea_.toFloat().withBottom(yForGain(gain_)));
}

void GainEnvelopeUI::resized() {
    auto area = getLocalBounds();
    auto row = area.removeFromBottom(38).reduced(6, 0).withTrimmedBottom(6);
    row = row.withSizeKeepingCentre(std::min(row.getWidth(), kMaxRowWidth), row.getHeight());
    graphArea_ = area;

    auto plot = area.reduced(0, 10);
    plot.removeFromLeft(26);
    plot.removeFromRight(28);
    meterArea_ = plot.removeFromRight(12);
    plot.removeFromRight(8);
    plotArea_ = plot;
    curveEditor_.setBounds(plot.expanded(kPointMargin));
    columns_.assign(static_cast<std::size_t>(std::max(0, plot.getWidth())), {});
    lastColumn_ = -1;

    const std::array<juce::Component*, 9> controls{
        &depthSlider_, &divisionSlider_, &modeButton_,      &retriggerButton_, nullptr,
        &fallSlider_,  &riseSlider_,     &thresholdSlider_, &holdSlider_};
    for (std::size_t i = 0; i < controls.size(); ++i) {
        auto cell = row.removeFromLeft(row.getWidth() / static_cast<int>(controls.size() - i))
                        .reduced(2, 0);
        captions_[i].setBounds(cell.removeFromTop(14));
        cell = cell.removeFromTop(18);
        if (controls[i] != nullptr) {
            controls[i]->setBounds(cell);
        } else {
            stereoButton_.setBounds(cell.removeFromLeft(cell.getWidth() / 2));
            sidesButton_.setBounds(cell);
        }
    }
}

}  // namespace magda::daw::ui
