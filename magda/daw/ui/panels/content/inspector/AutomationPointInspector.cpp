// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AutomationPointInspector.hpp"

#include <cmath>

#include "../../state/TimelineController.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "clip/ClipInspectorStyle.hpp"
#include "core/AutomationCommands.hpp"
#include "core/AutomationInfo.hpp"
#include "core/ControlTarget.hpp"
#include "core/ParameterUtils.hpp"
#include "core/UndoManager.hpp"

namespace magda::daw::ui {

AutomationPointInspector::AutomationPointInspector() {
    headerName_.setFont(FontManager::getInstance().getUIFont(14.0f));
    headerName_.setColour(juce::Label::textColourId, ActiveTheme::getTextColour());
    headerName_.setBorderSize({});
    addChildComponent(headerName_);
    headerSubline_.setFont(FontManager::getInstance().getMonoFont(10.0f));
    headerSubline_.setColour(juce::Label::textColourId,
                             ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    headerSubline_.setBorderSize({});
    addChildComponent(headerSubline_);

    clip_style::caption(valueLabel_, "Value");
    addChildComponent(valueLabel_);
    valueValue_ =
        std::make_unique<magda::DraggableValueLabel>(magda::DraggableValueLabel::Format::Raw);
    clip_style::field(*valueValue_);
    valueValue_->onValueChange = [this]() {
        if (!selection_.isValid())
            return;
        const double curReal = valueValue_->getValue();
        const double deltaReal = curReal - valueDragStart_;
        if (std::abs(deltaReal) < 1.0e-9)
            return;

        auto& undo = magda::UndoManager::getInstance();
        undo.beginCompoundOperation("Set Automation Value");
        for (auto pid : selection_.pointIds) {
            const auto* p = findPoint(pid);
            if (!p)
                continue;
            const double newReal =
                juce::jlimit(static_cast<double>(info_.minValue),
                             static_cast<double>(info_.maxValue), normToReal(p->value) + deltaReal);
            const double newNorm = juce::jlimit(0.0, 1.0, realToNorm(newReal));
            undo.executeCommand(std::make_unique<magda::MoveAutomationPointCommand>(
                selection_.laneId, selection_.clipId, pid, p->beatPosition, newNorm));
        }
        undo.endCompoundOperation();
        valueDragStart_ = curReal;
    };
    valueValue_->setTooltip("Value of the selected points. Drag up or down, or Alt-click to type.");
    addChildComponent(*valueValue_);

    clip_style::caption(posLabel_, "Position");
    addChildComponent(posLabel_);
    posValue_ =
        std::make_unique<magda::DraggableValueLabel>(magda::DraggableValueLabel::Format::BarsBeats);
    posValue_->setBarsBeatsIsPosition(true);
    clip_style::field(*posValue_);
    posValue_->setRange(0.0, 100000.0, 0.0);
    posValue_->onValueChange = [this]() {
        if (!selection_.isSinglePoint())
            return;
        const auto* p = findPoint(selection_.pointIds.front());
        if (!p)
            return;
        const double newBeat = juce::jmax(0.0, posValue_->getValue());
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::MoveAutomationPointCommand>(
                selection_.laneId, selection_.clipId, selection_.pointIds.front(), newBeat,
                p->value));
    };
    posValue_->setTooltip("Position of the point. Drag up or down, or Alt-click to type.");
    addChildComponent(*posValue_);
}

AutomationPointInspector::~AutomationPointInspector() {
    magda::AutomationManager::getInstance().removeListener(this);
}

void AutomationPointInspector::onActivated() {
    magda::AutomationManager::getInstance().addListener(this);
}

void AutomationPointInspector::onDeactivated() {
    magda::AutomationManager::getInstance().removeListener(this);
}

void AutomationPointInspector::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getBackgroundColour());
}

const std::vector<magda::AutomationPoint>* AutomationPointInspector::sourcePoints() const {
    auto& mgr = magda::AutomationManager::getInstance();
    if (selection_.clipId != magda::INVALID_AUTOMATION_CLIP_ID) {
        if (const auto* clip = mgr.getClip(selection_.clipId))
            return &clip->points;
        return nullptr;
    }
    if (const auto* lane = mgr.getLane(selection_.laneId); lane && lane->isAbsolute())
        return &lane->absolutePoints;
    return nullptr;
}

const magda::AutomationPoint* AutomationPointInspector::findPoint(
    magda::AutomationPointId id) const {
    const auto* pts = sourcePoints();
    if (!pts)
        return nullptr;
    for (const auto& p : *pts)
        if (p.id == id)
            return &p;
    return nullptr;
}

double AutomationPointInspector::normToReal(double normalized) const {
    return magda::ParameterUtils::normalizedToReal(static_cast<float>(normalized), info_);
}

double AutomationPointInspector::realToNorm(double real) const {
    return magda::ParameterUtils::realToNormalized(static_cast<float>(real), info_);
}

void AutomationPointInspector::setSelectedPoints(const magda::AutomationPointSelection& selection) {
    selection_ = selection;
    updateFromSelection();
}

void AutomationPointInspector::automationPointsChanged(magda::AutomationLaneId laneId) {
    if (selection_.isValid() && selection_.laneId == laneId)
        refreshDisplay();
}

void AutomationPointInspector::updateFromSelection() {
    const bool valid = selection_.isValid();
    showControls(valid);
    if (!valid)
        return;

    auto* lane = magda::AutomationManager::getInstance().getLane(selection_.laneId);
    if (!lane) {
        showControls(false);
        return;
    }
    info_ = magda::getParameterInfoForTarget(lane->target);

    headerName_.setText(magda::getDisplayNameForTarget(lane->target), juce::dontSendNotification);
    const auto count = static_cast<int>(selection_.pointIds.size());
    headerSubline_.setText(juce::String(count) + (count == 1 ? " point" : " points"),
                           juce::dontSendNotification);

    using F = magda::DraggableValueLabel::Format;
    if (info_.scale == magda::ParameterScale::FaderDB ||
        info_.unit == magda::technicalText(magda::TechnicalTextToken::Decibels)) {
        valueValue_->setFormat(F::Decibels);
        valueValue_->setSuffix("");
    } else if (lane->target.kind == magda::ControlTarget::Kind::TrackPan) {
        valueValue_->setFormat(F::Pan);
        valueValue_->setSuffix("");
    } else {
        valueValue_->setFormat(F::Raw);
        valueValue_->setSuffix(info_.unit.isNotEmpty() ? " " + info_.unit : "");
        valueValue_->setDecimalPlaces(2);
    }
    valueValue_->setRange(info_.minValue, info_.maxValue,
                          ParameterUtils::modelToRealValue({info_.defaultValue}, info_));
    valueValue_->setDoubleClickResetsValue(false);

    // Position field is single-point only (a delta on many points is unclear).
    const bool single = selection_.isSinglePoint();
    posLabel_.setVisible(single);
    posValue_->setVisible(single);

    refreshDisplay();
    resized();
}

void AutomationPointInspector::refreshDisplay() {
    if (!selection_.isValid())
        return;

    const auto* rep = findPoint(selection_.pointIds.front());
    if (!rep)
        return;

    const double real = normToReal(rep->value);
    valueValue_->setValue(real, juce::dontSendNotification);
    valueDragStart_ = real;

    if (selection_.isSinglePoint()) {
        valueValue_->clearTextOverride();
        if (auto* controller = magda::TimelineController::getCurrent()) {
            const auto& tempo = controller->getState().tempo;
            posValue_->setTimeSignature(tempo.timeSignatureNumerator,
                                        tempo.timeSignatureDenominator);
        }
        posValue_->setValue(rep->beatPosition, juce::dontSendNotification);
        posDragStart_ = rep->beatPosition;
    } else {
        // Multiple points: show the range of values across the selection. The
        // field still drags as a delta applied to every selected point.
        double minR = real, maxR = real;
        for (auto id : selection_.pointIds) {
            if (const auto* p = findPoint(id)) {
                const double r = normToReal(p->value);
                minR = juce::jmin(minR, r);
                maxR = juce::jmax(maxR, r);
            }
        }
        if (maxR - minR > 1.0e-9)
            valueValue_->setTextOverride(valueValue_->formatForDisplay(minR) + " .. " +
                                         valueValue_->formatForDisplay(maxR));
        else
            valueValue_->clearTextOverride();
    }
}

void AutomationPointInspector::showControls(bool show) {
    headerName_.setVisible(show);
    headerSubline_.setVisible(show);
    valueLabel_.setVisible(show);
    valueValue_->setVisible(show);
    const bool single = show && selection_.isSinglePoint();
    posLabel_.setVisible(single);
    posValue_->setVisible(single);
}

void AutomationPointInspector::resized() {
    auto bounds = getLocalBounds().reduced(10, 8);
    if (!selection_.isValid())
        return;

    constexpr int kHeaderHeight = 40;
    constexpr int kRowLabelWidth = 62;
    auto header = bounds.removeFromTop(kHeaderHeight).reduced(0, 2);
    headerName_.setBounds(header.removeFromTop(20));
    headerSubline_.setBounds(header.removeFromTop(14));
    bounds.removeFromTop(6);

    auto row = [&](juce::Label& caption, juce::Component& value) {
        auto r = bounds.removeFromTop(clip_style::kFieldHeight);
        caption.setBounds(r.removeFromLeft(kRowLabelWidth));
        r.removeFromLeft(4);
        value.setBounds(r);
        bounds.removeFromTop(clip_style::kGap);
    };
    row(valueLabel_, *valueValue_);
    if (posValue_->isVisible())
        row(posLabel_, *posValue_);
}

}  // namespace magda::daw::ui
