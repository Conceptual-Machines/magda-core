// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "LinkableValueLabel.hpp"

#include "core/AutomationInfo.hpp"
#include "core/ParameterUtils.hpp"
#include "core/TrackManager.hpp"
#include "modulation/MacroKnobComponent.hpp"
#include "modulation/ModKnobComponent.hpp"
#include "params/ParamLinkResolver.hpp"
#include "params/ParamModulationPainter.hpp"
#include "ui/themes/ActiveTheme.hpp"

namespace magda::daw::ui {

namespace {

// The device parameter's link-mode gesture: a click links at this amount, a drag sets it.
constexpr float kDefaultLinkAmount = 0.3f;
constexpr float kAmountPerPixel = 0.005f;

const magda::MacroArray* macrosAt(const magda::ChainNodePath& path) {
    auto& tracks = magda::TrackManager::getInstance();
    if (path.isTrackLevel) {
        const auto* track = tracks.getTrack(path.trackId);
        return track == nullptr ? nullptr : &track->macros;
    }
    const auto* rack = tracks.getRackByPath(path);
    return rack == nullptr ? nullptr : &rack->macros;
}

const magda::ModArray* modsAt(const magda::ChainNodePath& path) {
    auto& tracks = magda::TrackManager::getInstance();
    if (path.isTrackLevel) {
        const auto* track = tracks.getTrack(path.trackId);
        return track == nullptr ? nullptr : &track->mods;
    }
    const auto* rack = tracks.getRackByPath(path);
    return rack == nullptr ? nullptr : &rack->mods;
}

/// The rack around @p rackPath, or an invalid path for a top-level rack.
magda::ChainNodePath enclosingRack(const magda::ChainNodePath& rackPath) {
    auto path = rackPath;
    while (!path.steps.empty()) {
        path.steps.pop_back();
        if (!path.steps.empty() && path.steps.back().type == magda::ChainStepType::Rack)
            return path;
    }
    return {};
}

/// The owning rack in the device slot, so a selection resolves to its own rack and not to
/// another level's modifier at the same index.
ParamLinkContext linkContextFor(const magda::ControlTarget& target,
                                const magda::ChainNodePath& ownerPath) {
    ParamLinkContext link;
    link.target = target;
    link.devicePath = ownerPath;
    link.deviceMacros = macrosAt(ownerPath);
    link.deviceMods = modsAt(ownerPath);
    if (const auto outer = enclosingRack(ownerPath); outer.isValid()) {
        link.rackMacros = macrosAt(outer);
        link.rackMods = modsAt(outer);
    }
    const auto track = magda::ChainNodePath::trackLevel(ownerPath.trackId);
    link.trackMacros = macrosAt(track);
    link.trackMods = modsAt(track);
    return link;
}

}  // namespace

LinkableValueLabel::LinkableValueLabel(Format format) : magda::DraggableValueLabel(format) {
    amountLabel_.setJustificationType(juce::Justification::centred);
    amountLabel_.setColour(juce::Label::textColourId, juce::Colours::white);
    amountLabel_.setInterceptsMouseClicks(false, false);
    magda::LinkModeManager::getInstance().addListener(this);
}

LinkableValueLabel::~LinkableValueLabel() {
    stopTimer();
    magda::LinkModeManager::getInstance().removeListener(this);
    if (amountLabel_.isOnDesktop())
        amountLabel_.removeFromDesktop();
}

void LinkableValueLabel::setLinkTarget(const magda::ControlTarget& target,
                                       const magda::ChainNodePath& ownerPath) {
    target_ = target;
    ownerPath_ = ownerPath;
    startTimerHz(30);
    repaint();
}

void LinkableValueLabel::paintOverChildren(juce::Graphics& g) {
    if (!target_.isValid())
        return;

    const auto info = magda::getParameterInfoForTarget(target_);
    ModulationPaintContext context;
    context.sliderBounds = getLocalBounds();
    context.cellBounds = getLocalBounds();
    context.currentParamValue =
        displayProportion
            ? displayProportion(getValue())
            : magda::ParameterUtils::realToNormalized(static_cast<float>(getValue()), info);
    context.isInLinkMode = inLinkMode();
    context.isLinkModeDrag = amountDrag_;
    context.linkModeDragCurrentAmount = dragAmount_;
    context.activeMod = linkMod_;
    context.activeMacro = linkMacro_;

    context.linkCtx = linkContextFor(target_, ownerPath_);
    paintModulationIndicators(g, context);
    paintedModulation_ =
        computeTotalModModulation(context.linkCtx) + computeTotalMacroModulation(context.linkCtx);

    if (dragOver_ || inLinkMode()) {
        g.setColour(ActiveTheme::getColour(linkMod_.isValid() ? ActiveTheme::ACCENT_ATTENTION
                                                              : ActiveTheme::ACCENT_MODULATION));
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 3.0f, 1.0f);
    }
}

std::optional<float> LinkableValueLabel::activeLinkAmount() const {
    if (linkMod_.isValid()) {
        const auto* mods = modsAt(linkMod_.parentPath);
        if (mods == nullptr || linkMod_.modIndex < 0 ||
            linkMod_.modIndex >= static_cast<int>(mods->size()))
            return std::nullopt;
        const auto* link = (*mods)[static_cast<std::size_t>(linkMod_.modIndex)].getLink(target_);
        return link == nullptr ? std::nullopt : std::optional<float>(link->amount);
    }
    const auto* macros = macrosAt(linkMacro_.parentPath);
    if (macros == nullptr || linkMacro_.macroIndex < 0 ||
        linkMacro_.macroIndex >= static_cast<int>(macros->size()))
        return std::nullopt;
    const auto* link = (*macros)[static_cast<std::size_t>(linkMacro_.macroIndex)].getLink(target_);
    return link == nullptr ? std::nullopt : std::optional<float>(link->amount);
}

void LinkableValueLabel::setActiveLinkAmount(float amount) {
    auto& tracks = magda::TrackManager::getInstance();
    if (linkMod_.isValid())
        tracks.setModLinkAmount(linkMod_.parentPath, linkMod_.modIndex, target_, amount);
    else if (linkMacro_.isValid())
        tracks.setMacroLinkAmount(linkMacro_.parentPath, linkMacro_.macroIndex, target_, amount);
}

void LinkableValueLabel::showAmount(float amount) {
    amountLabel_.setText(juce::String(juce::roundToInt(amount * 100.0f)) + "%",
                         juce::dontSendNotification);
    if (!amountLabel_.isOnDesktop()) {
        amountLabel_.setColour(juce::Label::backgroundColourId,
                               ActiveTheme::getColour(linkMod_.isValid()
                                                          ? ActiveTheme::ACCENT_ATTENTION
                                                          : ActiveTheme::ACCENT_MODULATION)
                                   .withAlpha(0.95f));
        amountLabel_.addToDesktop(juce::ComponentPeer::windowIsTemporary |
                                  juce::ComponentPeer::windowIgnoresMouseClicks);
        const auto screen = getScreenBounds();
        amountLabel_.setBounds(screen.getX(), screen.getY() - 22, screen.getWidth(), 20);
        amountLabel_.setVisible(true);
        amountLabel_.toFront(false);
    }
}

void LinkableValueLabel::mouseDown(const juce::MouseEvent& e) {
    if (!inLinkMode() || !e.mods.isLeftButtonDown()) {
        magda::DraggableValueLabel::mouseDown(e);
        return;
    }
    amountDrag_ = true;
    amountMoved_ = false;
    dragStartAmount_ = activeLinkAmount().value_or(0.0f);
    dragAmount_ = dragStartAmount_;
    dragStartY_ = e.getMouseDownY();
    showAmount(dragAmount_);
    repaint();
}

void LinkableValueLabel::mouseDrag(const juce::MouseEvent& e) {
    if (!amountDrag_) {
        magda::DraggableValueLabel::mouseDrag(e);
        return;
    }
    dragAmount_ = juce::jlimit(
        -1.0f, 1.0f, dragStartAmount_ + static_cast<float>(dragStartY_ - e.y) * kAmountPerPixel);
    amountMoved_ = true;
    showAmount(dragAmount_);
    juce::Component::SafePointer<LinkableValueLabel> self(this);
    setActiveLinkAmount(dragAmount_);
    if (self != nullptr)
        repaint();
}

void LinkableValueLabel::mouseUp(const juce::MouseEvent& e) {
    if (!amountDrag_) {
        magda::DraggableValueLabel::mouseUp(e);
        return;
    }
    amountDrag_ = false;
    amountLabel_.setVisible(false);
    if (amountLabel_.isOnDesktop())
        amountLabel_.removeFromDesktop();
    juce::Component::SafePointer<LinkableValueLabel> self(this);
    if (!amountMoved_ && !activeLinkAmount().has_value())
        setActiveLinkAmount(kDefaultLinkAmount);
    if (self != nullptr)
        repaint();
}

bool LinkableValueLabel::isInterestedInDragSource(const SourceDetails& details) {
    if (!target_.isValid())
        return false;
    if (const auto* macro = dynamic_cast<MacroKnobComponent*>(details.sourceComponent.get()))
        return isInScopeOf(ownerPath_, macro->getParentPath());
    if (const auto* mod = dynamic_cast<ModKnobComponent*>(details.sourceComponent.get()))
        return isInScopeOf(ownerPath_, mod->getParentPath());
    return false;
}

void LinkableValueLabel::itemDragEnter(const SourceDetails&) {
    dragOver_ = true;
    repaint();
}

void LinkableValueLabel::itemDragExit(const SourceDetails&) {
    dragOver_ = false;
    repaint();
}

void LinkableValueLabel::itemDropped(const SourceDetails& details) {
    dragOver_ = false;
    repaint();
    auto& tracks = magda::TrackManager::getInstance();
    if (const auto* macro = dynamic_cast<MacroKnobComponent*>(details.sourceComponent.get()))
        tracks.setMacroLinkAmount(macro->getParentPath(), macro->getMacroIndex(), target_,
                                  kDefaultLinkAmount);
    else if (const auto* mod = dynamic_cast<ModKnobComponent*>(details.sourceComponent.get()))
        tracks.setModLinkAmount(mod->getParentPath(), mod->getModIndex(), target_,
                                kDefaultLinkAmount);
}

void LinkableValueLabel::modLinkModeChanged(bool active, const magda::ModSelection& selection) {
    linkMod_ = active && target_.isValid() && isInScopeOf(ownerPath_, selection.parentPath)
                   ? selection
                   : magda::ModSelection{};
    setMouseCursor(inLinkMode() ? juce::MouseCursor::PointingHandCursor
                                : juce::MouseCursor::UpDownResizeCursor);
    repaint();
}

void LinkableValueLabel::macroLinkModeChanged(bool active, const magda::MacroSelection& selection) {
    linkMacro_ = active && target_.isValid() && isInScopeOf(ownerPath_, selection.parentPath)
                     ? selection
                     : magda::MacroSelection{};
    setMouseCursor(inLinkMode() ? juce::MouseCursor::PointingHandCursor
                                : juce::MouseCursor::UpDownResizeCursor);
    repaint();
}

// Modifiers move without telling the model's listeners, so their bars follow on a timer, as a
// device parameter's do.
void LinkableValueLabel::timerCallback() {
    if (!target_.isValid())
        return;
    const auto link = linkContextFor(target_, ownerPath_);
    const auto modulation = computeTotalModModulation(link) + computeTotalMacroModulation(link);
    if (modulation != paintedModulation_)
        repaint();
}

}  // namespace magda::daw::ui
