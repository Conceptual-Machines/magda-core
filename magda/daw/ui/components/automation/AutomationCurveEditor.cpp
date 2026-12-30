// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AutomationCurveEditor.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>

#include "AutomationLaneComponent.hpp"
#include "core/AutomationCommands.hpp"
#include "core/ParameterUtils.hpp"
#include "core/RangesHelpers.hpp"
#include "core/UndoManager.hpp"
#include "ui/components/common/HelpText.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda {

AutomationCurveEditor::AutomationCurveEditor(AutomationLaneId laneId) : laneId_(laneId) {
    setName("AutomationCurveEditor");

    // Wire up base class snapping to automation snapping.
    // Gated on the lane's snapEditsToBeatGrid flag so recorded automation remains unsnapped.
    CurveEditorBase::snapXToGrid = [this](double x) -> double {
        if (AutomationManager::getInstance().isWriteModeEnabled())
            return x;
        const auto* lane = AutomationManager::getInstance().getLane(laneId_);
        if (lane && !lane->snapEditsToBeatGrid)
            return x;
        if (snapBeatToGrid) {
            return snapBeatToGrid(x);
        }
        return x;
    };

    // Y snap: delegate to ParameterUtils using the lane's parameter info.
    // Wired via the base class so drag-previews jump live instead of
    // only snapping on release.
    // Disable Y snap during recording so continuous movement is captured without
    // the snap pulling values to discrete steps and creating false direction changes.
    CurveEditorBase::snapYToGrid = [this](double y) -> double {
        if (AutomationManager::getInstance().isWriteModeEnabled())
            return y;
        if (snapValueToGrid)
            return snapValueToGrid(y);
        return applyValueSnap(y);
    };

    CurveEditorBase::getGridSpacingX = [this](double atBeat) -> double {
        if (getGridSpacingBeats) {
            return getGridSpacingBeats(atBeat);
        }
        return 1.0;  // Default: 1 beat
    };

    // Register listeners
    AutomationManager::getInstance().addListener(this);
    SelectionManager::getInstance().addListener(this);

    refreshCurveColour();
    rebuildPointComponents();
}

void AutomationCurveEditor::refreshCurveColour() {
    const auto* lane = AutomationManager::getInstance().getLane(laneId_);
    const bool disabled = lane && isAutomationPersistentlyDisabled(lane->authorityState);
    setCurveColour(disabled ? ActiveTheme::TEXT_DISABLED : ActiveTheme::ACCENT_MODULATION);
}

AutomationCurveEditor::~AutomationCurveEditor() {
    AutomationManager::getInstance().removeListener(this);
    SelectionManager::getInstance().removeListener(this);
}

// AutomationManagerListener
void AutomationCurveEditor::automationLanesChanged() {
    pointsCacheDirty_ = true;
    rebuildPointComponents();
}

void AutomationCurveEditor::automationLanePropertyChanged(AutomationLaneId laneId) {
    if (laneId == laneId_) {
        refreshCurveColour();
        repaint();
    }
}

void AutomationCurveEditor::automationPointsChanged(AutomationLaneId laneId) {
    if (laneId == laneId_) {
        // Clear preview when points are committed
        previewPointId_ = INVALID_CURVE_POINT_ID;
        pointsCacheDirty_ = true;
        rebuildPointComponents();
    }
}

void AutomationCurveEditor::automationClipsChanged(AutomationLaneId laneId) {
    // Only clip-mode editors source their points from a clip; lane editors
    // ignore clip traffic.
    if (laneId == laneId_ && clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        previewPointId_ = INVALID_CURVE_POINT_ID;
        pointsCacheDirty_ = true;
        rebuildPointComponents();
        repaint();
    }
}

void AutomationCurveEditor::automationPointDragPreview(AutomationLaneId laneId,
                                                       AutomationPointId pointId,
                                                       double previewTime, double previewValue) {
    if (laneId != laneId_)
        return;

    // previewTime arrives in model coordinates (clip-local); the preview
    // state and point components live in editor coordinates.
    previewPointId_ = pointId;
    previewX_ = previewTime + clipOffset_;
    previewY_ = previewValue;

    // Update the point component position for visual feedback
    for (auto& pc : pointComponents_) {
        if (pc->getPointId() == static_cast<uint32_t>(pointId)) {
            int x = xToPixel(previewX_);
            int y = yToPixel(previewValue);
            pc->setCentrePosition(x, y);
            break;
        }
    }

    repaint();
}

// SelectionManagerListener
void AutomationCurveEditor::selectionTypeChanged(SelectionType newType) {
    juce::ignoreUnused(newType);
    syncSelectionState();
}

void AutomationCurveEditor::automationPointSelectionChanged(
    const AutomationPointSelection& selection) {
    juce::ignoreUnused(selection);
    syncSelectionState();
}

void AutomationCurveEditor::setLaneId(AutomationLaneId laneId) {
    if (laneId_ != laneId) {
        laneId_ = laneId;
        pointsCacheDirty_ = true;
        rebuildPointComponents();
    }
}

void AutomationCurveEditor::setDrawMode(AutomationDrawMode mode) {
    CurveDrawMode curveMode;
    switch (mode) {
        case AutomationDrawMode::Select:
            curveMode = CurveDrawMode::Select;
            break;
        case AutomationDrawMode::Pencil:
            curveMode = CurveDrawMode::Pencil;
            break;
        case AutomationDrawMode::Line:
            curveMode = CurveDrawMode::Line;
            break;
        case AutomationDrawMode::Curve:
            curveMode = CurveDrawMode::Curve;
            break;
    }
    CurveEditorBase::setDrawMode(curveMode);
}

AutomationDrawMode AutomationCurveEditor::getAutomationDrawMode() const {
    switch (CurveEditorBase::getDrawMode()) {
        case CurveDrawMode::Select:
            return AutomationDrawMode::Select;
        case CurveDrawMode::Pencil:
            return AutomationDrawMode::Pencil;
        case CurveDrawMode::Line:
            return AutomationDrawMode::Line;
        case CurveDrawMode::Curve:
            return AutomationDrawMode::Curve;
    }
    return AutomationDrawMode::Select;
}

void AutomationCurveEditor::setPixelsPerBeat(double ppb) {
    if (std::abs(ppb - pixelsPerBeat_) < 0.001)
        return;
    pixelsPerBeat_ = ppb;
    updatePointPositions();
    repaint();
}

double AutomationCurveEditor::pixelToX(int px) const {
    return ((px - edgeInsetPx_ + viewScrollPx_) / pixelsPerBeat_) + clipOffset_;
}

int AutomationCurveEditor::xToPixel(double x) const {
    // Clamped so two far-off points still subtract inside int at deep zoom (#3569).
    constexpr double limit = (1 << 30) - 1;
    const double px = std::round((x - clipOffset_) * pixelsPerBeat_ - viewScrollPx_) + edgeInsetPx_;
    return static_cast<int>(juce::jlimit(-limit, limit, px));
}

double AutomationCurveEditor::xToPixelF(double x) const {
    return (x - clipOffset_) * pixelsPerBeat_ - viewScrollPx_ + edgeInsetPx_;
}

void AutomationCurveEditor::paintGrid(juce::Graphics& g) {
    if (paintUnderlay)
        paintUnderlay(g);

    // Vertical gridlines at the current quantization, on the same pixel
    // columns as the ruler ticks (xToPixel mirrors the ruler's rounding).
    if (showBeatGrid_ && getGridSpacingBeats && pixelsPerBeat_ > 0.0) {
        const double res = getGridSpacingBeats(pixelToX(0));
        if (res > 0.0 && res * pixelsPerBeat_ >= 4.0) {
            const double domainStart = pixelToX(0);
            const double domainEnd = pixelToX(getWidth());
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0x14 / 255.0f));
            for (double beat = std::ceil(domainStart / res - 1.0e-9) * res; beat <= domainEnd;
                 beat += res) {
                g.drawVerticalLine(xToPixel(beat), 0.0f, static_cast<float>(getHeight()));
            }
        }
    }

    paintClipBorders(g);

    const auto* lane = AutomationManager::getInstance().getLane(laneId_);
    if (!lane) {
        CurveEditorBase::paintGrid(g);
        return;
    }

    auto paramInfo = getParameterInfoForTarget(lane->target);

    // Build list of normalized grid positions based on parameter type
    const auto tickAt = [&paramInfo](double realValue) {
        return static_cast<double>(
            ParameterUtils::realToNormalized(static_cast<float>(realValue), paramInfo));
    };

    std::vector<double> gridNorms;

    if (paramInfo.scale == ParameterScale::FaderDB) {
        // dB values that make sense for a fader
        static constexpr double kDbTicks[] = {6.0,   3.0,   0.0,   -6.0,  -12.0,
                                              -18.0, -24.0, -36.0, -48.0, -60.0};
        gridNorms = kDbTicks | std::views::transform(tickAt) | toStd<std::vector<double>>();
    } else if (lane->target.kind == ControlTarget::Kind::TrackPan) {
        // Pan: fine divisions from -1 to +1
        const auto panAt = [&tickAt](int step) { return tickAt(-1.0 + step * 0.25); };
        gridNorms =
            std::views::iota(0, 9) | std::views::transform(panAt) | toStd<std::vector<double>>();
    } else if (paramInfo.isBipolar()) {
        // Symmetric real-value grid so 0 lands exactly at mid-lane.
        // Quarter + half divisions give a readable ±max, ±50%, 0 grid.
        const float absMax = std::max(std::abs(paramInfo.minValue), std::abs(paramInfo.maxValue));
        static constexpr double kFractions[] = {-1.0, -0.5, 0.0, 0.5, 1.0};
        const auto scaledTickAt = [&tickAt, absMax](double fraction) {
            return tickAt(fraction * absMax);
        };
        gridNorms = kFractions | std::views::transform(scaledTickAt) | toStd<std::vector<double>>();
    } else {
        // Generic: 10% increments
        const auto tenthStep = [](int step) { return step / 10.0; };
        gridNorms = std::views::iota(1, 10) | std::views::transform(tenthStep) |
                    toStd<std::vector<double>>();
    }

    auto bounds = getLocalBounds();
    auto width = static_cast<float>(bounds.getWidth());

    // For bipolar parameters the neutral-value line (0 dB, 0 st, …) should
    // read as the rest position. Draw it noticeably brighter than the rest
    // of the grid.
    double zeroNorm = -1.0;
    if (paramInfo.isBipolar()) {
        zeroNorm = static_cast<double>(ParameterUtils::realToNormalized(0.0f, paramInfo));
    }

    for (double norm : gridNorms) {
        if (norm <= 0.01 || norm >= 0.99)
            continue;
        int y = yToPixel(norm);
        bool isZeroLine = zeroNorm >= 0.0 && std::abs(norm - zeroNorm) < 0.002;
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT)
                        .withAlpha(isZeroLine ? 0x50 / 255.0f : 0x18 / 255.0f));
        g.drawHorizontalLine(y, 0.0f, width);
    }
}

void AutomationCurveEditor::paintCurve(juce::Graphics& g) {
    if (edgeInsetPx_ <= 0) {
        CurveEditorBase::paintCurve(g);
        return;
    }
    g.saveState();
    g.reduceClipRegion(edgeInsetPx_, 0, juce::jmax(0, getWidth() - 2 * edgeInsetPx_), getHeight());
    CurveEditorBase::paintCurve(g);
    g.restoreState();
}

void AutomationCurveEditor::paintClipBorders(juce::Graphics& g) {
    if (!showClipBorders_ || clipId_ == INVALID_AUTOMATION_CLIP_ID)
        return;
    const auto* clip = AutomationManager::getInstance().getClip(clipId_);
    if (clip == nullptr)
        return;

    // The view span starts at clipOffset_ (0 in the looped one-cycle view,
    // the clip's arrangement start in the absolute view). xToPixel rounds
    // the same way the TimeRuler places its ticks, so the 1px markers land
    // on exactly the ruler's pixel column.
    const bool looped = clip->looping && clip->loopLengthBeats > 0.0;
    const double span = looped ? clip->loopLengthBeats : clip->lengthBeats;
    const int startX = xToPixel(clipOffset_);
    const int endX = xToPixel(clipOffset_ + span);

    // Same colour language as the piano roll's clip boundaries.
    g.setColour(ActiveTheme::getColour(ActiveTheme::CLIP_BOUNDARY));
    g.fillRect(startX, 0, 1, getHeight());
    g.fillRect(endX, 0, 1, getHeight());
}

juce::String AutomationCurveEditor::formatValueLabel(double y) const {
    const auto* lane = AutomationManager::getInstance().getLane(laneId_);
    if (!lane)
        return CurveEditorBase::formatValueLabel(y);

    auto paramInfo = getParameterInfoForTarget(lane->target);
    float realValue = ParameterUtils::normalizedToReal(static_cast<float>(y), paramInfo);
    return ParameterUtils::formatValue(realValue, paramInfo);
}

juce::String AutomationCurveEditor::getTooltip() {
    return helpText("Click to add a point. Drag to select points. Cmd-drag to draw freehand. "
                    "Shift-click to set one grid step. Right-click for the curve menu.");
}

juce::String AutomationCurveEditor::pointTooltip() const {
    return "Drag to move the point. Double-click to delete it. Right-click to type its value.";
}

void AutomationCurveEditor::mouseDown(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu()) {
        isRightClickPending_ = true;
        rightClickX_ = e.x;
        // Right-click ON a point edits its value; right-click on a segment /
        // empty area opens the segment menu.
        const uint32_t pid = pointIdAt(e.x, e.y);
        if (pid != INVALID_CURVE_POINT_ID)
            showPointValueEditor(pid);
        else
            showContextMenu();
        return;
    }
    isRightClickPending_ = false;
    CurveEditorBase::mouseDown(e);
}

uint32_t AutomationCurveEditor::pointIdAt(int x, int y) const {
    for (const auto& pc : pointComponents_)
        if (pc && pc->getBounds().contains(x, y))
            return pc->getPointId();
    return INVALID_CURVE_POINT_ID;
}

void AutomationCurveEditor::showPointValueEditor(uint32_t pointId) {
    const auto* lane = AutomationManager::getInstance().getLane(laneId_);
    if (!lane)
        return;

    const CurvePoint* found = nullptr;
    for (const auto& p : getPoints())
        if (p.id == pointId) {
            found = &p;
            break;
        }
    if (!found)
        return;

    const ParameterInfo info = getParameterInfoForTarget(lane->target);
    const double real = ParameterUtils::normalizedToReal(static_cast<float>(found->y), info);

    if (!valueEditor_) {
        valueEditor_ = std::make_unique<juce::TextEditor>();
        valueEditor_->setJustification(juce::Justification::centred);
        valueEditor_->setSelectAllWhenFocused(true);
        valueEditor_->setFont(FontManager::getInstance().getUIFont(11.0f));
        valueEditor_->setColour(juce::TextEditor::backgroundColourId,
                                ActiveTheme::getColour(ActiveTheme::INPUT_BACKGROUND));
        valueEditor_->setColour(juce::TextEditor::textColourId, ActiveTheme::getTextColour());
        valueEditor_->setColour(juce::TextEditor::outlineColourId,
                                ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        valueEditor_->setColour(juce::TextEditor::focusedOutlineColourId,
                                ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        valueEditor_->setColour(juce::CaretComponent::caretColourId, ActiveTheme::getTextColour());
        valueEditor_->setColour(
            juce::TextEditor::highlightColourId,
            ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY).withAlpha(0.4f));
        valueEditor_->onReturnKey = [this]() { commitPointValueEdit(); };
        valueEditor_->onEscapeKey = [this]() { hidePointValueEditor(); };
        valueEditor_->onFocusLost = [this]() { commitPointValueEdit(); };
        addAndMakeVisible(*valueEditor_);
    }

    valueEditPointId_ = pointId;
    valueEditor_->setText(juce::String(real, 2), juce::dontSendNotification);

    constexpr int kW = 56, kH = 18;
    int cx = xToPixel(found->x);
    int cy = yToPixel(found->y);
    valueEditor_->setBounds(juce::jlimit(0, juce::jmax(0, getWidth() - kW), cx - kW / 2),
                            juce::jlimit(0, juce::jmax(0, getHeight() - kH), cy - kH - 6), kW, kH);
    valueEditor_->setVisible(true);
    valueEditor_->grabKeyboardFocus();
    valueEditor_->selectAll();
}

void AutomationCurveEditor::commitPointValueEdit() {
    if (!valueEditor_ || valueEditPointId_ == INVALID_CURVE_POINT_ID)
        return;
    // Capture + clear state first: onPointMoved rebuilds point components and
    // can re-fire onFocusLost, which would otherwise re-enter and re-apply.
    const uint32_t pid = valueEditPointId_;
    const juce::String text = valueEditor_->getText();
    valueEditPointId_ = INVALID_CURVE_POINT_ID;
    valueEditor_->setVisible(false);

    const auto* lane = AutomationManager::getInstance().getLane(laneId_);
    const CurvePoint* found = nullptr;
    for (const auto& p : getPoints())
        if (p.id == pid) {
            found = &p;
            break;
        }
    if (!lane || !found)
        return;
    const ParameterInfo info = getParameterInfoForTarget(lane->target);
    const double norm = juce::jlimit(0.0, 1.0,
                                     static_cast<double>(ParameterUtils::realToNormalized(
                                         static_cast<float>(text.getDoubleValue()), info)));
    onPointMoved(pid, found->x, norm);  // keep the beat, set the value
}

void AutomationCurveEditor::hidePointValueEditor() {
    valueEditPointId_ = INVALID_CURVE_POINT_ID;
    if (valueEditor_)
        valueEditor_->setVisible(false);
}

void AutomationCurveEditor::mouseUp(const juce::MouseEvent& e) {
    // Right-click release must NOT reach CurveEditorBase::mouseUp, which would
    // treat it as a single click and add a new point at the cursor.
    // e.mods on mouseUp doesn't reliably reflect the released button, so also
    // guard with a pending flag set during mouseDown.
    if (isRightClickPending_ || e.mods.isPopupMenu()) {
        isRightClickPending_ = false;
        return;
    }
    CurveEditorBase::mouseUp(e);
}

void AutomationCurveEditor::paintOverChildren(juce::Graphics& g) {
    paintOverrideOverlay(g);

    // Playback indicator: a dot riding the curve (the mod editor's
    // phase-dot language) — position from the transport, value from the
    // model's interpolation, so it shows WHAT plays, not just when.
    if (playheadBeat_ >= 0.0) {
        auto& mgr = AutomationManager::getInstance();
        double value = 0.5;
        bool haveValue = false;
        if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
            if (const auto* clip = mgr.getClip(clipId_)) {
                value = mgr.interpolatePoints(clip->points, playheadBeat_ - clipOffset_);
                haveValue = true;
            }
        } else if (const auto* lane = mgr.getLane(laneId_)) {
            if (lane->isAbsolute()) {
                value = mgr.interpolatePoints(lane->absolutePoints, playheadBeat_);
                haveValue = true;
            }
        }
        if (haveValue) {
            const auto x = static_cast<float>(xToPixelF(playheadBeat_));
            const auto y = static_cast<float>(yToPixelF(value));
            constexpr float dotSize = 7.0f;
            constexpr float dotRadius = dotSize / 2.0f;
            g.setColour(getCurveColour());
            g.fillEllipse(x - dotRadius, y - dotRadius, dotSize, dotSize);
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT));
            g.drawEllipse(x - dotRadius, y - dotRadius, dotSize, dotSize, 1.5f);
        }
    }

    CurveEditorBase::paintOverChildren(g);
}

void AutomationCurveEditor::paintOverrideOverlay(juce::Graphics& g) {
    const auto* lane = AutomationManager::getInstance().getLane(laneId_);
    if (!lane || !isAutomationPersistentlyDisabled(lane->authorityState))
        return;
    if (lane->absolutePoints.empty())
        return;

    auto currentValue = AutomationManager::getInstance().getCurrentTargetValue(lane->target);
    if (!currentValue)
        return;

    const auto content = getContentBounds();
    if (content.isEmpty())
        return;

    const int y = yToPixel(*currentValue);
    const auto overlayColour =
        ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION).withAlpha(0.65f);

    g.setColour(overlayColour.withAlpha(0.12f));
    g.fillRect(content.withY(y - 2).withHeight(4));

    g.setColour(overlayColour);
    g.drawHorizontalLine(y, static_cast<float>(content.getX()),
                         static_cast<float>(content.getRight()));

    const juce::String label = formatValueLabel(*currentValue);
    auto font = FontManager::getInstance().getUIFont(10.0f);
    g.setFont(font);
    const int textW = juce::GlyphArrangement::getStringWidthInt(font, label) + 8;
    const int textH = 14;
    const int tx = juce::jmax(content.getX(), content.getRight() - textW - 4);
    const int ty = juce::jlimit(content.getY(), content.getBottom() - textH, y - textH - 4);
    auto labelRect = juce::Rectangle<int>(tx, ty, textW, textH);

    g.setColour(ActiveTheme::getColour(ActiveTheme::TOOLTIP_BACKGROUND).withAlpha(0xDD / 255.0f));
    g.fillRoundedRectangle(labelRect.toFloat(), 3.0f);
    g.setColour(overlayColour.brighter(0.2f));
    g.drawRoundedRectangle(labelRect.toFloat(), 3.0f, 1.0f);
    g.drawText(label, labelRect, juce::Justification::centred, false);
}

void AutomationCurveEditor::showContextMenu() {
    juce::PopupMenu menu;
    enum { HardCornerItem = 1, SimplifyItem = 2 };

    const auto& selectedIds = getSelectedPointIds();
    const bool hasSelection = !selectedIds.empty();

    // Hard corner toggles the segment under the cursor between a smooth/linear
    // curve and a sharp kink. A segment is owned by its left point.
    const uint32_t segId = findSegmentOwnerAt(pixelToX(rightClickX_));
    bool isHardCorner = false;
    if (segId != INVALID_CURVE_POINT_ID)
        for (const auto& p : getPoints())
            if (p.id == segId) {
                isHardCorner = p.curveType == CurveType::HardCorner;
                break;
            }
    if (segId != INVALID_CURVE_POINT_ID)
        menu.addItem(HardCornerItem, "Hard Corner", true, isHardCorner);

    // Simplify only applies to a selection of points (3+ for RDP to do anything).
    if (hasSelection && selectedIds.size() > 2)
        menu.addItem(SimplifyItem, "Simplify Selected Points");

    if (menu.getNumItems() == 0)
        return;

    auto laneId = laneId_;
    std::set<uint32_t> selectionCopy(selectedIds.begin(), selectedIds.end());
    juce::Component::SafePointer<AutomationCurveEditor> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                       [safe, laneId, selectionCopy, segId, isHardCorner](int result) {
                           if (result == HardCornerItem) {
                               if (safe && segId != INVALID_CURVE_POINT_ID) {
                                   safe->onPointCurveTypeChanged(
                                       segId,
                                       isHardCorner ? CurveType::Linear : CurveType::HardCorner);
                                   safe->updatePointPositions();
                                   safe->repaint();
                               }
                           } else if (result == SimplifyItem) {
                               juce::MessageManager::callAsync([laneId, selectionCopy]() {
                                   std::vector<AutomationPointId> ids;
                                   ids.reserve(selectionCopy.size());
                                   for (auto id : selectionCopy)
                                       ids.push_back(static_cast<AutomationPointId>(id));
                                   AutomationLaneComponent::simplifyLane(laneId, 0.01, ids);
                               });
                           }
                       });
}

const std::vector<CurvePoint>& AutomationCurveEditor::getPoints() const {
    if (pointsCacheDirty_) {
        updatePointsCache();
    }
    return cachedPoints_;
}

void AutomationCurveEditor::updatePointsCache() const {
    cachedPoints_.clear();

    const std::vector<AutomationPoint>* sourcePoints = nullptr;

    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        const auto* clip = AutomationManager::getInstance().getClip(clipId_);
        if (clip) {
            sourcePoints = &clip->points;
        }
    } else {
        const auto* lane = AutomationManager::getInstance().getLane(laneId_);
        if (lane && lane->isAbsolute()) {
            sourcePoints = &lane->absolutePoints;
        }
    }

    if (sourcePoints) {
        cachedPoints_.reserve(sourcePoints->size());
        for (const auto& ap : *sourcePoints) {
            CurvePoint cp;
            cp.id = ap.id;
            // Editor-space x: clip points are stored clip-local; clipOffset_
            // shifts them into timeline beats for the absolute (non-looped)
            // clip editor view. Zero for lanes and loop-cycle views.
            cp.x = ap.beatPosition + clipOffset_;
            cp.y = ap.value;
            cp.curveType = toCurveType(ap.curveType);
            cp.tension = ap.tension;
            cp.inHandle.x = ap.inHandle.beatOffset;
            cp.inHandle.y = ap.inHandle.value;
            cp.inHandle.linked = ap.inHandle.linked;
            cp.outHandle.x = ap.outHandle.beatOffset;
            cp.outHandle.y = ap.outHandle.value;
            cp.outHandle.linked = ap.outHandle.linked;
            cachedPoints_.push_back(cp);
        }
    }

    pointsCacheDirty_ = false;
}

void AutomationCurveEditor::onPointAdded(double x, double y, CurveType curveType) {
    AutomationCurveType autoCurveType = toAutomationCurveType(curveType);
    y = applyValueSnap(y);

    // A switch cannot ramp - any intermediate value resolves to off/on
    // downstream, so honouring the editor's Linear/Bezier mode here would
    // draw a slope the parameter never performs.
    if (const auto* lane = AutomationManager::getInstance().getLane(laneId_);
        lane != nullptr && targetWantsSteppedAutomation(lane->target)) {
        autoCurveType = AutomationCurveType::Step;
        y = y >= 0.5 ? 1.0 : 0.0;
    }

    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        UndoManager::getInstance().executeCommand(std::make_unique<AddAutomationPointCommand>(
            laneId_, clipId_, x - clipOffset_, y, autoCurveType));
    } else {
        UndoManager::getInstance().executeCommand(std::make_unique<AddAutomationPointCommand>(
            laneId_, INVALID_AUTOMATION_CLIP_ID, x, y, autoCurveType));
    }
}

void AutomationCurveEditor::onPointDragPreview(uint32_t pointId, double newX, double newY) {
    // Broadcast the in-progress drag so AutomationPlaybackEngine can push the
    // preview value straight into the parameter - this keeps the fader /
    // knob tracking the drag in real time without waiting for the mouseUp
    // commit + full rebake. Visual point movement is already handled by the
    // base-class lambda.
    // previewTime is broadcast in MODEL coordinates (clip-local beats for
    // clip points, lane beats otherwise) so listeners like the timeline
    // clip's mini preview don't need this editor's offset convention.
    AutomationManager::getInstance().notifyPointDragPreview(
        laneId_, static_cast<AutomationPointId>(pointId), newX - clipOffset_, newY);
}

void AutomationCurveEditor::onSelectedPointsMoved(
    const std::map<uint32_t, std::pair<double, double>>& finalPositions) {
    CompoundOperationScope scope("Move Automation Points");
    for (const auto& [pid, pos] : finalPositions) {
        auto pointId = static_cast<AutomationPointId>(pid);
        double x = pos.first;
        double y = pos.second;
        if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
            UndoManager::getInstance().executeCommand(std::make_unique<MoveAutomationPointCommand>(
                laneId_, clipId_, pointId, x - clipOffset_, y));
        } else {
            UndoManager::getInstance().executeCommand(std::make_unique<MoveAutomationPointCommand>(
                laneId_, INVALID_AUTOMATION_CLIP_ID, pointId, x, y));
        }
    }
}

void AutomationCurveEditor::onPointMoved(uint32_t pointId, double newX, double newY) {
    // Value snap is already applied by the base class lambda wrapper
    // before this virtual is invoked, so we don't re-snap here.

    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        UndoManager::getInstance().executeCommand(std::make_unique<MoveAutomationPointCommand>(
            laneId_, clipId_, static_cast<AutomationPointId>(pointId), newX - clipOffset_, newY));
    } else {
        UndoManager::getInstance().executeCommand(std::make_unique<MoveAutomationPointCommand>(
            laneId_, INVALID_AUTOMATION_CLIP_ID, static_cast<AutomationPointId>(pointId), newX,
            newY));
    }
}

double AutomationCurveEditor::applyValueSnap(double normalized) const {
    const auto* lane = AutomationManager::getInstance().getLane(laneId_);
    if (!lane || !lane->snapValue)
        return normalized;
    return ParameterUtils::snapNormalizedToGrid(normalized,
                                                getParameterInfoForTarget(lane->target));
}

void AutomationCurveEditor::onPointDeleted(uint32_t pointId) {
    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        UndoManager::getInstance().executeCommand(std::make_unique<DeleteAutomationPointCommand>(
            laneId_, clipId_, static_cast<AutomationPointId>(pointId)));
    } else {
        UndoManager::getInstance().executeCommand(std::make_unique<DeleteAutomationPointCommand>(
            laneId_, INVALID_AUTOMATION_CLIP_ID, static_cast<AutomationPointId>(pointId)));
    }
}

void AutomationCurveEditor::onPointSelected(uint32_t pointId) {
    // If this point is already part of a multi-selection, don't replace the
    // selection — the user is starting a drag on the group, not re-selecting.
    if (selectedPointIds_.size() > 1 && selectedPointIds_.count(pointId))
        return;
    SelectionManager::getInstance().selectAutomationPoint(laneId_, pointId, clipId_);
}

void AutomationCurveEditor::onPointsSelected(const std::vector<uint32_t>& pointIds) {
    // Lasso selection: publish the whole set so the inspector can edit them
    // together (delta value across all selected points).
    if (pointIds.empty())
        return;
    std::vector<AutomationPointId> ids(pointIds.begin(), pointIds.end());
    SelectionManager::getInstance().selectAutomationPoints(laneId_, ids, clipId_);
}

void AutomationCurveEditor::onTensionChanged(uint32_t pointId, double tension) {
    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetAutomationPointTensionCommand>(
                laneId_, clipId_, static_cast<AutomationPointId>(pointId), tension));
    } else {
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetAutomationPointTensionCommand>(
                laneId_, INVALID_AUTOMATION_CLIP_ID, static_cast<AutomationPointId>(pointId),
                tension));
    }
}

void AutomationCurveEditor::onPointCurveTypeChanged(uint32_t pointId, CurveType newType) {
    AutomationCurveType autoCurveType = toAutomationCurveType(newType);
    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetAutomationPointCurveTypeCommand>(
                laneId_, clipId_, static_cast<AutomationPointId>(pointId), autoCurveType));
    } else {
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetAutomationPointCurveTypeCommand>(
                laneId_, INVALID_AUTOMATION_CLIP_ID, static_cast<AutomationPointId>(pointId),
                autoCurveType));
    }
}

void AutomationCurveEditor::onSegmentShaperChanged(
    uint32_t leftPointId, const CurveHandleData& leftInHandle, const CurveHandleData& leftOutHandle,
    uint32_t rightPointId, const CurveHandleData& rightInHandle,
    const CurveHandleData& rightOutHandle, bool isPreview) {
    // The live bend is drawn from the shaper preview state while dragging.
    // Committing every frame would run an undoable command and rebuild the
    // point components, destroying the handle mid-drag (so the segment "can't
    // be grabbed"). Persist only on release.
    if (isPreview)
        return;
    onHandlesChanged(leftPointId, leftInHandle, leftOutHandle);
    onHandlesChanged(rightPointId, rightInHandle, rightOutHandle);
}

void AutomationCurveEditor::onHandlesChanged(uint32_t pointId, const CurveHandleData& inHandle,
                                             const CurveHandleData& outHandle) {
    // Convert CurveHandleData to BezierHandle
    BezierHandle inH;
    inH.beatOffset = inHandle.x;
    inH.value = inHandle.y;
    inH.linked = inHandle.linked;

    BezierHandle outH;
    outH.beatOffset = outHandle.x;
    outH.value = outHandle.y;
    outH.linked = outHandle.linked;

    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetAutomationPointHandlesCommand>(
                laneId_, clipId_, static_cast<AutomationPointId>(pointId), inH, outH));
    } else {
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetAutomationPointHandlesCommand>(
                laneId_, INVALID_AUTOMATION_CLIP_ID, static_cast<AutomationPointId>(pointId), inH,
                outH));
    }
}

void AutomationCurveEditor::syncSelectionState() {
    auto& selectionManager = SelectionManager::getInstance();
    const auto& selection = selectionManager.getAutomationPointSelection();

    bool isOurSelection = selectionManager.getSelectionType() == SelectionType::AutomationPoint &&
                          selection.laneId == laneId_ &&
                          (clipId_ == INVALID_AUTOMATION_CLIP_ID || selection.clipId == clipId_);

    selectedPointIds_.clear();
    for (auto& pc : pointComponents_) {
        bool isSelected = false;
        if (isOurSelection) {
            isSelected = std::ranges::contains(selection.pointIds, pc->getPointId());
        }
        pc->setSelected(isSelected);
        if (isSelected)
            selectedPointIds_.insert(pc->getPointId());
    }

    repaint();
}

void AutomationCurveEditor::rebuildPointComponents() {
    // Update cache before rebuilding
    pointsCacheDirty_ = true;
    updatePointsCache();

    // Call base class implementation
    CurveEditorBase::rebuildPointComponents();
}

void AutomationCurveEditor::onStepStamped(double gridStart, double gridEnd, double y,
                                          uint32_t prevPointId, double prevValue) {
    // Serum-style step stamp: make the grid cell a dip back to the
    // previous value. Left edge cliffs from prevValue down/up to y,
    // cell holds at y, right edge cliffs back to prevValue.
    //
    // A segment's shape is controlled by the point BEFORE it, so to get
    // the left-edge cliff we flip the preceding point's curveType to
    // Step as part of the same undo step. The recovery point inherits
    // the *original* curveType of the preceding point so the segment
    // flowing out of the cell toward whatever existing point comes next
    // keeps its original shape (linear fades stay as linear fades, etc).
    CompoundOperationScope scope("Stamp Automation Step");

    AutomationCurveType originalPrevType = AutomationCurveType::Linear;
    bool prevFound = false;
    bool nextExistsAtGridEnd = false;

    // gridStart/gridEnd are editor-space; clip points are stored clip-local
    // (the onPointAdded calls below subtract clipOffset_ the same way).
    auto gatherContext = [&](const std::vector<AutomationPoint>& points) {
        constexpr double kTimeEps = 1e-6;
        const double localGridEnd = gridEnd - clipOffset_;
        for (const auto& p : points) {
            if (p.id == static_cast<AutomationPointId>(prevPointId)) {
                originalPrevType = p.curveType;
                prevFound = true;
            }
            if (std::abs(p.beatPosition - localGridEnd) < kTimeEps)
                nextExistsAtGridEnd = true;
        }
    };

    if (clipId_ != INVALID_AUTOMATION_CLIP_ID) {
        if (const auto* clip = AutomationManager::getInstance().getClip(clipId_))
            gatherContext(clip->points);
    } else if (const auto* lane = AutomationManager::getInstance().getLane(laneId_)) {
        gatherContext(lane->absolutePoints);
    }

    if (prevPointId != INVALID_CURVE_POINT_ID && prevFound &&
        originalPrevType != AutomationCurveType::Step) {
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetAutomationPointCurveTypeCommand>(
                laneId_, clipId_, static_cast<AutomationPointId>(prevPointId),
                AutomationCurveType::Step));
    }

    // Add the cell's left edge at the click value.
    onPointAdded(gridStart, y, CurveType::Step);

    // Recovery point at gridEnd — only if we have a baseline to return
    // to AND there isn't already a point there. Uses the original prev
    // curveType so downstream interpolation is preserved.
    if (prevPointId != INVALID_CURVE_POINT_ID && gridEnd > gridStart && !nextExistsAtGridEnd) {
        CurveType recoveryType = toCurveType(originalPrevType);
        onPointAdded(gridEnd, prevValue, recoveryType);
    }
}

void AutomationCurveEditor::onDeleteSelectedPoints(const std::set<uint32_t>& pointIds) {
    if (pointIds.empty())
        return;

    {
        CompoundOperationScope scope("Delete Automation Points");
        for (unsigned int pointId : std::views::reverse(pointIds)) {
            onPointDeleted(pointId);
        }
    }

    // The deleted points may still be the published selection. Points inside
    // a clip fall back to the clip selection so the clip editor stays open;
    // lane points clear to nothing (matches the global delete command).
    auto& selectionManager = SelectionManager::getInstance();
    if (clipId_ != INVALID_AUTOMATION_CLIP_ID)
        selectionManager.selectAutomationClip(clipId_, laneId_);
    else if (selectionManager.hasAutomationPointSelection())
        selectionManager.clearAutomationPointSelection();
}

CurveType AutomationCurveEditor::toCurveType(AutomationCurveType type) {
    switch (type) {
        case AutomationCurveType::Linear:
            return CurveType::Linear;
        case AutomationCurveType::Bezier:
            return CurveType::Bezier;
        case AutomationCurveType::Step:
            return CurveType::Step;
        case AutomationCurveType::HardCorner:
            return CurveType::HardCorner;
    }
    return CurveType::Linear;
}

AutomationCurveType AutomationCurveEditor::toAutomationCurveType(CurveType type) {
    switch (type) {
        case CurveType::Linear:
            return AutomationCurveType::Linear;
        case CurveType::Bezier:
            return AutomationCurveType::Bezier;
        case CurveType::Step:
            return AutomationCurveType::Step;
        case CurveType::HardCorner:
            return AutomationCurveType::HardCorner;
    }
    return AutomationCurveType::Linear;
}

}  // namespace magda
