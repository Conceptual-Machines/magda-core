// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MiniChainRow.hpp"

#include <BinaryData.h>

#include <algorithm>

#include "../../../audio/DeviceParameterList.hpp"
#include "../../../core/ParameterUtils.hpp"
#include "../../../engine/AudioEngine.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "../chain/layout/NodeHeaderStyles.hpp"
#include "../common/SvgButton.hpp"
#include "../common/TextSlider.hpp"
#include "core/ChainNodePath.hpp"
#include "core/StringTable.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"

namespace magda {

MiniChainRow::MiniChainRow() {
    setInterceptsMouseClicks(true, true);
    paramSliders_.reserve(kMaxExpandedParams);
    trackedParamIndices_.reserve(kMaxExpandedParams);
    trackedParams_.reserve(kMaxExpandedParams);
}

MiniChainRow::~MiniChainRow() {
    stopTimer();
}

void MiniChainRow::setDevice(const ChainNodePath& devicePath, AudioEngine* engine,
                             const juce::String& name, bool bypassed) {
    const bool deviceChanged = devicePath_ != devicePath;
    devicePath_ = devicePath;
    engine_ = engine;
    deviceName_ = name;
    bypassed_ = bypassed;
    if (deviceChanged) {
        paramsResolved_ = false;
        paramSliders_.clear();
        paramLabels_.clear();
        trackedParamIndices_.clear();
        trackedParams_.clear();
        trackedParams_.clear();
        retainExpandedForFadeOut_ = false;
        paramsFadeActive_ = false;
        paramsAlpha_ = 1.0f;
    }

    // "Open native editor" icon. Only genuine external plugins (VST3/AU/VST)
    // have a native editor window worth popping; every MAGDA-internal device
    // (the magda_* Faust effects, native instruments, analysis)
    // reports PluginFormat::Internal and edits inline, so it gets no icon.
    const auto* devInfo = devicePath_.isValid()
                              ? TrackManager::getInstance().getDeviceInChainByPath(devicePath_)
                              : nullptr;
    const bool wantUiButton = devInfo != nullptr && devInfo->format != PluginFormat::Internal;
    if (wantUiButton && uiButton_ == nullptr) {
        uiButton_ = std::make_unique<SvgButton>("UI", BinaryData::open_in_new_svg,
                                                BinaryData::open_in_new_svgSize);
        daw::ui::node_header::applyHeaderIconStyle(
            *uiButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        uiButton_->setTooltip(tr("mixer.device_window.tooltip"));
        uiButton_->onClick = [this]() {
            if (engine_ == nullptr)
                return;
            const bool isOpen = engine_->toggleDeviceEditor(devicePath_);
            uiButton_->setToggleState(isOpen, juce::dontSendNotification);
            uiButton_->setActive(isOpen);
        };
        addAndMakeVisible(*uiButton_);
    }
    if (uiButton_) {
        uiButton_->setVisible(wantUiButton);
        setPluginEditorOpen(wantUiButton && engine_ != nullptr &&
                            engine_->isDeviceEditorOpen(devicePath_));
    }
    updateTimerState();

    repaint();
}

void MiniChainRow::setBypassedState(bool bypassed) {
    if (bypassed_ == bypassed)
        return;
    bypassed_ = bypassed;
    repaint();
}

void MiniChainRow::setPluginEditorOpen(bool open) {
    if (uiButton_ == nullptr)
        return;
    uiButton_->setToggleState(open, juce::dontSendNotification);
    if (uiButton_->isActive() != open)
        uiButton_->setActive(open);
}

void MiniChainRow::setExpanded(bool expanded) {
    if (expanded_ == expanded)
        return;
    expanded_ = expanded;
    if (expanded_) {
        retainExpandedForFadeOut_ = false;
        if (!paramsResolved_)
            resolveParams();
    } else {
        retainExpandedForFadeOut_ = !trackedParamIndices_.empty();
    }
    startParamsFade(expanded_);
    const bool showParams = isParamsLaidOut();
    for (auto& slider : paramSliders_)
        if (slider)
            slider->setVisible(showParams);
    for (auto& label : paramLabels_)
        if (label)
            label->setVisible(showParams);
    applyParamsAlpha();
    updateTimerState();
    resized();
    repaint();
    if (onExpandChanged)
        onExpandChanged();
}

int MiniChainRow::preferredHeight() const {
    if (!isParamsLaidOut() || trackedParamIndices_.empty())
        return kCollapsedHeight;
    const int fullParamsHeight =
        static_cast<int>(trackedParamIndices_.size()) * kParamRowHeight + 2;
    if (!paramsFadeActive_)
        return kCollapsedHeight + (expanded_ ? fullParamsHeight : 0);
    return kCollapsedHeight + juce::roundToInt(static_cast<float>(fullParamsHeight) * paramsAlpha_);
}

void MiniChainRow::resolveParams() {
    paramsResolved_ = true;
    paramSliders_.clear();
    paramLabels_.clear();
    trackedParamIndices_.clear();
    if (!devicePath_.isValid() || engine_ == nullptr)
        return;

    // Read values from the device model and write through TrackManager, both in
    // display units. This is the same path the device chain uses, so the mini
    // row stays in sync regardless of how the device maps display values onto
    // its live parameter (Faust devices keep a normalized 0..1 native param).
    auto* devInfo = TrackManager::getInstance().getDeviceInChainByPath(devicePath_);
    if (devInfo == nullptr)
        return;
    const auto path = devicePath_;

    auto addParamSlider = [&](const ParameterInfo& paramInfo) {
        if (paramInfo.paramIndex < 0)
            return;

        trackedParamIndices_.push_back(paramInfo.paramIndex);
        trackedParams_.push_back(paramInfo);

        auto label = std::make_unique<juce::Label>();
        label->setText(paramInfo.name, juce::dontSendNotification);
        label->setFont(FontManager::getInstance().getUIFont(9.0f));
        label->setColour(juce::Label::textColourId, ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        label->setJustificationType(juce::Justification::centredLeft);
        label->setInterceptsMouseClicks(false, false);
        label->setAlpha(paramsAlpha_);
        label->setVisible(isParamsLaidOut());
        addAndMakeVisible(*label);
        paramLabels_.push_back(std::move(label));

        // Same value control as the device chain: a TextSlider that displays
        // the parameter's real value and formats/parses it from ParameterInfo.
        auto slider = std::make_unique<daw::ui::TextSlider>(daw::ui::TextSlider::Format::Decimal);
        slider->setParameterInfo(paramInfo);
        slider->setTooltip(paramInfo.tooltip.isNotEmpty() ? paramInfo.tooltip : paramInfo.name);
        slider->setValue(ParameterUtils::modelToRealValue({paramInfo.currentValue}, paramInfo),
                         juce::dontSendNotification);
        slider->setFont(FontManager::getInstance().getUIFont(10.0f));
        slider->setTextColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        // By value: this outlives the list it was described from, and a
        // hosted plugin's ordinary parameter is not in the document to look up
        // again (docs/specs/hosted-plugin-parameter-control.md).
        slider->onValueChanged = [path, described = paramInfo](double v) {
            TrackManager::getInstance().setDeviceParameterValue(
                path, described,
                ParameterUtils::realToModelValue(static_cast<float>(v), described));
        };
        slider->setAlpha(paramsAlpha_);
        slider->setVisible(isParamsLaidOut());
        addAndMakeVisible(*slider);
        paramSliders_.push_back(std::move(slider));
    };

    // What the plugin has (#2634).
    const auto parameters = deviceParameterList(*devInfo, devicePath_);

    const auto parameterAt = [&parameters](int slot) -> const ParameterInfo* {
        const auto found = std::ranges::find(parameters, slot, &ParameterInfo::paramIndex);
        return found == parameters.end() ? nullptr : &*found;
    };

    // 1) Explicit user selection from the parameter config dialog's "Mini"
    //    column (slots, #2638), in the order chosen.
    for (const int slot : devInfo->miniMixerParameters) {
        if (static_cast<int>(trackedParamIndices_.size()) >= kMaxExpandedParams)
            break;
        if (const auto* paramInfo = parameterAt(slot); paramInfo != nullptr && !paramInfo->hidden)
            addParamSlider(*paramInfo);
    }

    // 2) Fallback (no explicit selection): first N non-hidden parameters in
    //    device order.
    if (trackedParamIndices_.empty()) {
        for (const auto& paramInfo : parameters) {
            if (static_cast<int>(trackedParamIndices_.size()) >= kMaxExpandedParams)
                break;
            if (paramInfo.hidden)
                continue;
            addParamSlider(paramInfo);
        }
    }
}

void MiniChainRow::startParamsFade(bool expanding) {
    paramsFadeActive_ = true;
    paramsFadeStartMs_ = juce::Time::getMillisecondCounterHiRes();
    paramsFadeStartAlpha_ = expanding ? 0.0f : paramsAlpha_;
    paramsFadeTargetAlpha_ = expanding ? 1.0f : 0.0f;
    paramsAlpha_ = paramsFadeStartAlpha_;
}

void MiniChainRow::advanceParamsFade() {
    if (!paramsFadeActive_)
        return;

    const auto elapsed = juce::Time::getMillisecondCounterHiRes() - paramsFadeStartMs_;
    const auto progress = static_cast<float>(juce::jlimit(0.0, 1.0, elapsed / kParamsFadeMs));
    paramsAlpha_ =
        paramsFadeStartAlpha_ + (paramsFadeTargetAlpha_ - paramsFadeStartAlpha_) * progress;
    applyParamsAlpha();
    resized();
    repaint();
    if (onExpandChanged)
        onExpandChanged();

    if (progress < 1.0f)
        return;

    paramsFadeActive_ = false;
    paramsAlpha_ = expanded_ ? 1.0f : 0.0f;
    if (!expanded_) {
        retainExpandedForFadeOut_ = false;
        for (auto& slider : paramSliders_)
            if (slider)
                slider->setVisible(false);
        for (auto& label : paramLabels_)
            if (label)
                label->setVisible(false);
    }
    applyParamsAlpha();
    resized();
    repaint();
    if (onExpandChanged)
        onExpandChanged();
    updateTimerState();
}

void MiniChainRow::applyParamsAlpha() {
    for (auto& slider : paramSliders_)
        if (slider)
            slider->setAlpha(paramsAlpha_);
    for (auto& label : paramLabels_)
        if (label)
            label->setAlpha(paramsAlpha_);
}

void MiniChainRow::updateTimerState() {
    // Collapsed plugin rows still follow windows opened or closed elsewhere.
    if ((uiButton_ != nullptr && uiButton_->isVisible() && engine_ != nullptr) ||
        (expanded_ && !trackedParamIndices_.empty()) || paramsFadeActive_)
        startTimerHz(30);
    else
        stopTimer();
}

void MiniChainRow::timerCallback() {
    // Ask the engine that owns the rendered instance, including when its own
    // window close button was used (#2668).
    if (isShowing() && uiButton_ != nullptr && uiButton_->isVisible() && engine_ != nullptr)
        setPluginEditorOpen(engine_->isDeviceEditorOpen(devicePath_));

    advanceParamsFade();

    // Keep the sliders in sync with the live parameter values (automation,
    // external changes, etc.). Skips notification to avoid feedback loops.
    if (!expanded_)
        return;
    const auto* devInfo = TrackManager::getInstance().getDeviceInChainByPath(devicePath_);
    if (devInfo == nullptr)
        return;
    for (size_t i = 0; i < paramSliders_.size(); ++i) {
        auto* slider = paramSliders_[i].get();
        if (slider == nullptr || slider->isBeingDragged())
            continue;
        if (i >= trackedParams_.size())
            continue;
        const auto& described = trackedParams_[i];

        // The document holds a value only for what a host control drives; for
        // everything else the plugin's own last report is the value.
        const auto* held = devInfo->findParameterByIndex(described.paramIndex);
        if (held == nullptr && hostedEditPending(described.paramIndex))
            continue;  // Its completion reads the plugin; the cache is older.

        const auto model = held != nullptr ? std::optional{held->currentValue}
                                           : observedValue(described.paramIndex);
        if (!model.has_value())
            continue;

        const auto v = static_cast<double>(
            ParameterUtils::modelToRealValue(ParameterModelValue{*model}, described));
        if (std::abs(slider->getValue() - v) > 1e-6)
            slider->setValue(v, juce::dontSendNotification);
    }
}

/// What the engine last saw the plugin report for @p paramIndex.
std::optional<float> MiniChainRow::observedValue(int paramIndex) const {
    auto* engine = TrackManager::getInstance().getAudioEngine();
    return engine != nullptr ? engine->observedParameter(devicePath_, paramIndex) : std::nullopt;
}

bool MiniChainRow::hostedEditPending(int paramIndex) const {
    auto* engine = TrackManager::getInstance().getAudioEngine();
    return engine != nullptr && engine->hostedEditPending(devicePath_, paramIndex);
}

void MiniChainRow::paint(juce::Graphics& g) {
    auto headRect = getLocalBounds().removeFromTop(kCollapsedHeight);

    // Row background
    g.setColour(ActiveTheme::getColour(ActiveTheme::BUTTON_NORMAL));
    g.fillRect(headRect);

    // Bypass dot — green when active, dim when bypassed.
    constexpr int dotSize = 8;
    auto dotBounds = bypassRect_.withSizeKeepingCentre(dotSize, dotSize).toFloat();
    g.setColour(bypassed_ ? ActiveTheme::getColour(ActiveTheme::TEXT_DISABLED)
                          : ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE));
    g.fillEllipse(dotBounds);

    // Device name
    g.setFont(FontManager::getInstance().getUIFont(10.0f));
    g.setColour(bypassed_ ? ActiveTheme::getColour(ActiveTheme::TEXT_DIM)
                          : ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    g.drawText(deviceName_, nameRect_.reduced(2, 0), juce::Justification::centredLeft, true);

    // Chevron (down when expanded, right when collapsed).
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    auto centre = chevronRect_.getCentre().toFloat();
    juce::Path arrow;
    if (expanded_) {
        arrow.addTriangle(centre.x - 4.0f, centre.y - 2.0f, centre.x + 4.0f, centre.y - 2.0f,
                          centre.x, centre.y + 3.0f);
    } else {
        arrow.addTriangle(centre.x - 2.0f, centre.y - 4.0f, centre.x - 2.0f, centre.y + 4.0f,
                          centre.x + 3.0f, centre.y);
    }
    g.fillPath(arrow);
}

void MiniChainRow::resized() {
    auto headRect = getLocalBounds().removeFromTop(kCollapsedHeight);
    constexpr int dotZoneWidth = 16;
    constexpr int chevronZoneWidth = 14;
    bypassRect_ = headRect.removeFromLeft(dotZoneWidth);
    chevronRect_ = headRect.removeFromRight(chevronZoneWidth);
    if (uiButton_ != nullptr && uiButton_->isVisible()) {
        auto uiZone = headRect.removeFromRight(16);
        uiButton_->setBounds(uiZone.withSizeKeepingCentre(14, 14));
    }
    nameRect_ = headRect;

    if (isParamsLaidOut() && !paramSliders_.empty()) {
        auto paramsArea = getLocalBounds().withTrimmedTop(kCollapsedHeight + 2);
        for (size_t i = 0; i < paramSliders_.size(); ++i) {
            auto* slider = paramSliders_[i].get();
            auto* label = (i < paramLabels_.size()) ? paramLabels_[i].get() : nullptr;
            if (slider == nullptr)
                continue;
            auto row = paramsArea.removeFromTop(kParamRowHeight);
            if (label != nullptr) {
                auto labelArea =
                    row.removeFromLeft(juce::jlimit(28, 48, row.getWidth() * 35 / 100));
                label->setBounds(labelArea.reduced(2, 0));
            }
            slider->setBounds(row.reduced(2, 2));
        }
    }
}

void MiniChainRow::lookAndFeelChanged() {
    // Param name labels cache a concrete text colour, so a theme switch needs
    // them re-applied rather than just repainted. The TextSlider values and the
    // SvgButton re-resolve their own colours from stored roles on repaint.
    for (auto& label : paramLabels_)
        if (label)
            label->setColour(juce::Label::textColourId,
                             ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
}

juce::String MiniChainRow::getTooltip() {
    const auto pos = getMouseXYRelative();
    if (!devicePath_.isValid() || pos.getY() >= kCollapsedHeight)
        return {};
    return tr(bypassRect_.contains(pos) ? "mixer.device_power.tooltip"
                                        : "mixer.device_row.tooltip");
}

void MiniChainRow::mouseDown(const juce::MouseEvent& event) {
    if (!devicePath_.isValid())
        return;
    const auto pos = event.getPosition();
    if (bypassRect_.contains(pos)) {
        // Update local state and repaint first, then notify. setDeviceInChain
        // BypassedByPath fires a synchronous devicePropertyChanged that may
        // rebuild/destroy this row, so touch no members after the call.
        const bool newBypassed = !bypassed_;
        const auto path = devicePath_;
        bypassed_ = newBypassed;
        repaint();
        TrackManager::getInstance().setDeviceInChainBypassedByPath(path, newBypassed);
        return;
    }
    // Toggle expand on click anywhere else in the row head.
    if (pos.getY() < kCollapsedHeight)
        setExpanded(!expanded_);
}

}  // namespace magda
