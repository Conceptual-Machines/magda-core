// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/TransientUI.hpp"

#include <algorithm>
#include <cmath>

#include "devices/faust/effects/Transient.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {

using devices::faust::Transient;
using devices::faust::TransientTelemetry;

constexpr int kFrames = TransientTelemetry::kFramesPerSecond / 2;
constexpr int kScaleWidth = 28;
/// The controls stay together when the faceplate is expanded into the arrangement.
constexpr int kMaxRowWidth = 700;
constexpr float kGainRangeDb = 24.0f;

struct ControlSpec {
    const char* name;
    const char* help;
};
// In slot order.
constexpr std::array<ControlSpec, Transient::kHostSlotCount> kControls{
    {{"Attack", "Attack: makes the start of each hit louder or quieter"},
     {"Sustain", "Sustain: makes what follows the start of each hit louder or quieter"},
     {"Speed", "Speed: how long the attack lasts"},
     {"Output", "Output: the output level of the device"},
     {"Mix", "Mix: the balance between the input and the shaped sound"},
     {"Clip guard", "Clip guard: softens the peaks that go near 0 dB"}}};

juce::String signedPercent(double value) {
    const int rounded = juce::roundToInt(value);
    return (rounded > 0 ? "+" : "") + juce::String(rounded) + " %";
}

}  // namespace

TransientUI::TransientUI() : frames_(kFrames * TransientTelemetry::kFrameSize, 0.0f) {
    static_assert(kControlCount == Transient::kHostSlotCount);
    for (int slot = 0; slot < kControlCount; ++slot) {
        auto& [label, slider] = controls_[static_cast<size_t>(slot)];
        const auto& spec = kControls[static_cast<size_t>(slot)];
        label.setText(spec.name, juce::dontSendNotification);
        label.setFont(FontManager::getInstance().getUIFont(10.0f));
        label.setJustificationType(juce::Justification::centred);
        label.setTooltip(spec.help);
        slider.setTooltip(spec.help);
        slider.setParamIndex(slot);
        slider.onValueChanged = [this, slot](double value) {
            if (onParameterChanged)
                onParameterChanged(slot, static_cast<float>(value));
        };
        addAndMakeVisible(label);
        addAndMakeVisible(slider);
    }
    applyColours();
    startTimerHz(30);
}

TransientUI::~TransientUI() {
    stopTimer();
}

void TransientUI::applyColours() {
    for (auto& control : controls_)
        control.label.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
}

void TransientUI::lookAndFeelChanged() {
    applyColours();
    repaint();
}

void TransientUI::updateFromParameters(const std::vector<magda::ParameterInfo>& parameters) {
    if (static_cast<int>(parameters.size()) < kControlCount)
        return;
    for (int slot = 0; slot < kControlCount; ++slot) {
        auto& slider = controls_[static_cast<size_t>(slot)].slider;
        const auto& info = parameters[static_cast<size_t>(slot)];
        if (!configured_) {
            slider.setParameterInfo(info);
            if (slot == Transient::kAttackSlot || slot == Transient::kSustainSlot)
                slider.setValueFormatter(signedPercent);
            else if (slot == Transient::kMixSlot)
                slider.setValueFormatter(
                    [](double v) { return juce::String(juce::roundToInt(v * 100.0)) + " %"; });
        }
        slider.setValue(info.currentValue, juce::dontSendNotification);
    }
    configured_ = true;
}

std::vector<LinkableTextSlider*> TransientUI::getLinkableSliders() {
    std::vector<LinkableTextSlider*> sliders;
    for (auto& control : controls_)
        sliders.push_back(&control.slider);
    return sliders;
}

void TransientUI::timerCallback() {
    if (!isShowing())
        return;
    const auto source =
        std::dynamic_pointer_cast<TransientTelemetry>(telemetry(TransientTelemetry::kKey));
    if (source == nullptr || source->writePosition() == lastPosition_)
        return;
    lastPosition_ = source->writePosition();
    if (lastPosition_ < frames_.size())
        return;
    source->readLatest(frames_.data(), static_cast<int>(frames_.size()));
    repaint(levelArea_.getUnion(gainArea_));
}

float TransientUI::frameValue(int frame, int field) const {
    return frames_[static_cast<size_t>(frame * TransientTelemetry::kFrameSize + field)];
}

void TransientUI::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    paintLevels(g);
    paintGains(g);
}

void TransientUI::paintLevels(juce::Graphics& g) const {
    const auto area = levelArea_.toFloat();
    const float middle = area.getCentreY();
    const float half = area.getHeight() * 0.5f - 1.0f;

    const auto trace = [&](int field, juce::Colour colour) {
        juce::Path shape;
        const auto x = [&](int frame) {
            return area.getX() + area.getWidth() * static_cast<float>(frame) / (kFrames - 1);
        };
        const auto height = [&](int frame) {
            return half * std::min(1.0f, frameValue(frame, field));
        };
        shape.startNewSubPath(x(0), middle - height(0));
        for (int frame = 1; frame < kFrames; ++frame)
            shape.lineTo(x(frame), middle - height(frame));
        for (int frame = kFrames - 1; frame >= 0; --frame)
            shape.lineTo(x(frame), middle + height(frame));
        shape.closeSubPath();
        g.setColour(colour);
        g.fillPath(shape);
    };
    const auto out = ActiveTheme::getColour(ActiveTheme::WAVEFORM_NORMAL);
    const auto in = ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY);
    trace(1, out);
    trace(0, in.withAlpha(0.53f));

    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawRect(levelArea_, 1);

    g.setFont(FontManager::getInstance().getUIFont(10.0f));
    auto legend = levelArea_.reduced(6, 3).removeFromTop(12);
    g.setColour(in);
    g.drawText("In", legend.removeFromLeft(16), juce::Justification::centredLeft, false);
    g.setColour(out);
    g.drawText("Out", legend.removeFromLeft(24), juce::Justification::centredLeft, false);
}

void TransientUI::paintGains(juce::Graphics& g) const {
    const auto area = gainArea_.toFloat();
    const auto y = [&](float db) {
        return juce::jmap(juce::jlimit(-kGainRangeDb, kGainRangeDb, db), -kGainRangeDb,
                          kGainRangeDb, area.getBottom() - 1.0f, area.getY() + 1.0f);
    };

    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawRect(gainArea_, 1);
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    g.drawHorizontalLine(juce::roundToInt(y(0.0f)), area.getX(), area.getRight());

    g.setFont(FontManager::getInstance().getUIFont(10.0f));
    const juce::Rectangle<int> scale{0, 0, gainArea_.getX() - 4, 12};
    for (const auto& [db, text] : {std::pair{kGainRangeDb, "+24"}, {0.0f, "0"}, {-24.0f, "-24"}}) {
        const int top =
            juce::jlimit(gainArea_.getY(), gainArea_.getBottom() - 12, juce::roundToInt(y(db)) - 6);
        g.drawText(text, scale.withY(top), juce::Justification::centredRight, false);
    }

    const auto attack = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
    const auto sustain = ActiveTheme::getColour(ActiveTheme::ACCENT_INFO);
    for (const auto& [field, colour] : {std::pair{2, attack}, {3, sustain}}) {
        juce::Path line;
        for (int frame = 0; frame < kFrames; ++frame) {
            const juce::Point<float> at{area.getX() + area.getWidth() * static_cast<float>(frame) /
                                                          (kFrames - 1),
                                        y(frameValue(frame, field))};
            frame == 0 ? line.startNewSubPath(at) : line.lineTo(at);
        }
        g.setColour(colour);
        g.strokePath(line, juce::PathStrokeType(1.5f));
    }

    auto legend = gainArea_.reduced(6, 3).removeFromTop(12);
    g.setColour(attack);
    g.drawText("Attack", legend.removeFromLeft(40), juce::Justification::centredLeft, false);
    g.setColour(sustain);
    g.drawText("Sustain", legend.removeFromLeft(48), juce::Justification::centredLeft, false);
}

juce::String TransientUI::getTooltip() {
    const auto mouse = getMouseXYRelative();
    if (levelArea_.contains(mouse))
        return "Levels: the input and the output over the last half second";
    if (gainArea_.contains(mouse))
        return "Gain: how much the attack and the sustain are raised or lowered";
    return {};
}

void TransientUI::resized() {
    auto area = getLocalBounds().reduced(6);
    auto row = area.removeFromBottom(32);
    row = row.withSizeKeepingCentre(std::min(row.getWidth(), kMaxRowWidth), row.getHeight());
    const int width = row.getWidth() / kControlCount;
    for (auto& control : controls_) {
        auto cell = row.removeFromLeft(width).reduced(2, 0);
        control.label.setBounds(cell.removeFromTop(14));
        control.slider.setBounds(cell.removeFromTop(18));
    }
    area.removeFromBottom(6);
    area.removeFromLeft(kScaleWidth);
    gainArea_ = area.removeFromBottom(area.getHeight() * 37 / 100);
    area.removeFromBottom(8);
    levelArea_ = area;
}

}  // namespace magda::daw::ui
