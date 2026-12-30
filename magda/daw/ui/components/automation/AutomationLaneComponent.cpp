// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AutomationLaneComponent.hpp"

#include <algorithm>
#include <cmath>
#include <magda/sdk/curve/AutomationCurveSimplifier.hpp>
#include <vector>

#include "../../../core/AutomationCommands.hpp"
#include "../../../core/ParameterUtils.hpp"
#include "../../../core/UndoManager.hpp"
#include "../../state/TimelineController.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/CursorManager.hpp"
#include "../../themes/FontManager.hpp"

namespace magda {

AutomationLaneComponent::AutomationLaneComponent(AutomationLaneId laneId) : laneId_(laneId) {
    setName("AutomationLaneComponent");

    // Register listeners
    AutomationManager::getInstance().addListener(this);
    SelectionManager::getInstance().addListener(this);

    setupHeader();
    rebuildContent();
}

AutomationLaneComponent::~AutomationLaneComponent() {
    AutomationManager::getInstance().removeListener(this);
    SelectionManager::getInstance().removeListener(this);
}

void AutomationLaneComponent::setupHeader() {
    // Name label is now painted by TrackHeadersPanel
    // Start curve editor in pencil draw mode by default
    if (curveEditor_) {
        curveEditor_->setDrawMode(AutomationDrawMode::Pencil);
    }
}

void AutomationLaneComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds();

    // Background
    juce::Colour bgColour = isSelected_
                                ? ActiveTheme::getColour(ActiveTheme::AUTOMATION_LANE_SELECTED)
                                : ActiveTheme::getColour(ActiveTheme::AUTOMATION_LANE_BACKGROUND);
    g.fillAll(bgColour);

    // Reserve the top handle strip first (top-handle hosts), so the header
    // background lines up with the one the header column paints.
    bounds.removeFromTop(headerTop());

    // Header area - just a simple background (name is painted by TrackHeadersPanel)
    auto headerBounds = bounds.removeFromTop(HEADER_HEIGHT);
    g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_LANE_HEADER));
    g.fillRect(headerBounds);

    // Header border
    g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_DIVIDER));
    g.drawHorizontalLine(headerBounds.getBottom() - 1, 0.0f, static_cast<float>(getWidth()));

    // Resize handle strip: bottom edge by default, top edge for bottom-anchored
    // hosts (the master automation band).
    auto resizeArea = getResizeHandleArea();
    g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_DIVIDER));
    g.fillRect(resizeArea);
    g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_DIVIDER_LIGHT));
    int handleLineY =
        resizeHandleAtTop_ ? RESIZE_HANDLE_HEIGHT - 1 : getHeight() - RESIZE_HANDLE_HEIGHT;
    g.drawHorizontalLine(handleLineY, 0.0f, static_cast<float>(getWidth()));

    // Alt-pencil preview: the clip being drawn, before the mouse-up commit.
    if (isDrawingClip_) {
        const int contentY = headerTop() + HEADER_HEIGHT;
        const int contentHeight =
            getHeight() - contentY - (resizeHandleAtTop_ ? 0 : RESIZE_HANDLE_HEIGHT);
        const int x0 = mapping().beatToPixel(drawClipStartBeat_, getWidth());
        const int x1 = mapping().beatToPixel(drawClipEndBeat_, getWidth());
        const auto rect = juce::Rectangle<int>(x0, contentY, juce::jmax(2, x1 - x0),
                                               juce::jmax(1, contentHeight));
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.15f));
        g.fillRoundedRectangle(rect.toFloat(), 3.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.5f));
        g.drawRoundedRectangle(rect.toFloat().reduced(0.5f), 3.0f, 1.0f);
    }
}

void AutomationLaneComponent::setClipCopyGhost(double startBeat, double lengthBeats) {
    hasCopyGhost_ = true;
    copyGhostStartBeat_ = startBeat;
    copyGhostLengthBeats_ = lengthBeats;
    repaint();
}

void AutomationLaneComponent::clearClipCopyGhost() {
    if (!hasCopyGhost_)
        return;
    hasCopyGhost_ = false;
    repaint();
}

void AutomationLaneComponent::paintOverChildren(juce::Graphics& g) {
    // Copy-drag destination. Drawn here, over the clip components, so it stays
    // readable where it overlaps one. Same visual language as the Alt-pencil
    // preview: an outline, clearly not yet a clip.
    if (hasCopyGhost_) {
        const int contentY = headerTop() + HEADER_HEIGHT;
        const int contentHeight =
            getHeight() - contentY - (resizeHandleAtTop_ ? 0 : RESIZE_HANDLE_HEIGHT);
        const int x0 = mapping().beatToPixel(copyGhostStartBeat_, getWidth());
        const int width =
            mapping().beatToPixel(copyGhostStartBeat_ + copyGhostLengthBeats_, getWidth()) - x0;
        const auto rect =
            juce::Rectangle<int>(x0, contentY, juce::jmax(2, width), juce::jmax(1, contentHeight));
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.15f));
        g.fillRoundedRectangle(rect.toFloat(), 3.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.5f));
        g.drawRoundedRectangle(rect.toFloat().reduced(0.5f), 3.0f, 1.0f);
    }

    // Scale labels in the left padding area - painted AFTER children so they appear on top
    auto scaleBounds = getLocalBounds();
    scaleBounds.removeFromTop(headerTop() + HEADER_HEIGHT);
    if (!resizeHandleAtTop_)
        scaleBounds.removeFromBottom(RESIZE_HANDLE_HEIGHT);
    scaleBounds.setWidth(SCALE_LABEL_WIDTH);
    if (scaleLabelVisibleWidth() > 0) {
        juce::Graphics::ScopedSaveState saved(g);
        g.setOrigin(scaleLabelVisibleWidth() - SCALE_LABEL_WIDTH, 0);
        paintScaleLabels(g, scaleBounds);
    }
}

void AutomationLaneComponent::resized() {
    auto bounds = getLocalBounds();

    // Skip the top handle strip (top-handle hosts) and the header area (name is
    // painted by the header column).
    bounds.removeFromTop(headerTop() + HEADER_HEIGHT);

    // Content area. A bottom handle eats into the content; a top handle was
    // already reserved above, so the content runs to the bottom edge.
    auto contentBounds = bounds;
    if (!resizeHandleAtTop_)
        contentBounds.removeFromBottom(RESIZE_HANDLE_HEIGHT);

    // Curve editor starts after scale labels
    if (curveEditor_) {
        auto curveArea = contentBounds;
        curveArea.removeFromLeft(scaleLabelVisibleWidth());
        curveEditor_->setBounds(curveArea);
        curveEditor_->setViewScrollPx(std::max(0.0, scrollX_ - SCALE_LABEL_WIDTH));
    }

    updateClipPositions();
}

void AutomationLaneComponent::mouseDown(const juce::MouseEvent& e) {
    // Check for resize handle
    if (isInResizeArea(e.y)) {
        isResizing_ = true;
        // Track in screen space: a top-edge resize moves this component while we
        // drag, so a component-local delta would collapse to zero.
        resizeStartScreenY_ = e.getScreenPosition().y;
        const auto* lane = getLaneInfo();
        resizeStartHeight_ = juce::jmin(heightCap_, lane ? lane->height : DEFAULT_LANE_HEIGHT);
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        return;
    }

    // Right-click on header shows context menu
    const bool inHeader = e.y >= headerTop() && e.y < headerTop() + HEADER_HEIGHT;
    if (inHeader && e.mods.isPopupMenu()) {
        showContextMenu();
        return;
    }

    if (isInTimeSelectionStrip(e.x, e.y) && e.mods.isLeftButtonDown()) {
        isCreatingTimeSelection_ = true;
        timeSelectionAnchor_ = e.getPosition();
        timeSelectionStartBeat_ = xToBeat(e.x);
        if (snapBeatToGrid)
            timeSelectionStartBeat_ = snapBeatToGrid(timeSelectionStartBeat_);
        SelectionManager::getInstance().selectAutomationLane(laneId_);
        return;
    }

    // Alt pencil: drag on a clip lane's empty area draws a new clip (the
    // same modifier that draws clips in the arrangement and notes in the
    // piano roll).
    if (e.mods.isLeftButtonDown() && e.mods.isAltDown() && canDrawClipAt(e.x, e.y)) {
        double beat = xToBeat(e.x);
        if (snapBeatToGrid)
            beat = snapBeatToGrid(beat);
        isDrawingClip_ = true;
        drawClipStartBeat_ = juce::jmax(0.0, beat);
        drawClipEndBeat_ = drawClipStartBeat_;
        setMouseCursor(CursorManager::getInstance().getNoteDrawCursor());
        repaint();
        return;
    }

    // Click on header selects lane
    if (inHeader) {
        SelectionManager::getInstance().selectAutomationLane(laneId_);
    }
}

void AutomationLaneComponent::mouseDoubleClick(const juce::MouseEvent& e) {
    // Double-click on a clip lane's empty area creates a clip there (the
    // clip components consume double-clicks on themselves).
    const auto* lane = getLaneInfo();
    if (!lane || !lane->isClipBased())
        return;
    if (e.y < headerTop() + HEADER_HEIGHT || isInResizeArea(e.y) || e.x < scaleLabelVisibleWidth())
        return;

    double beat = xToBeat(e.x);
    if (snapBeatToGrid)
        beat = snapBeatToGrid(beat);
    beat = juce::jmax(0.0, beat);

    // Default clip length: one bar, from the timeline's time signature.
    double lengthBeats = 4.0;
    if (auto* tc = TimelineController::getCurrent())
        lengthBeats = tc->getState().tempo.barLengthAt(beat);

    auto cmd = std::make_unique<CreateAutomationClipCommand>(laneId_, beat, lengthBeats);
    auto* cmdPtr = cmd.get();
    UndoManager::getInstance().executeCommand(std::move(cmd));
    if (cmdPtr->getCreatedClipId() != INVALID_AUTOMATION_CLIP_ID)
        SelectionManager::getInstance().selectAutomationClip(cmdPtr->getCreatedClipId(), laneId_);
}

void AutomationLaneComponent::mouseDrag(const juce::MouseEvent& e) {
    if (isDrawingClip_) {
        double beat = xToBeat(e.x);
        if (snapBeatToGrid)
            beat = snapBeatToGrid(beat);
        drawClipEndBeat_ = juce::jmax(drawClipStartBeat_, beat);
        repaint();
        return;
    }

    if (isCreatingTimeSelection_) {
        double endBeat = xToBeat(e.x);
        if (snapBeatToGrid)
            endBeat = snapBeatToGrid(endBeat);

        selectHeaderRange(endBeat);
        return;
    }

    if (isResizing_) {
        int deltaY = e.getScreenPosition().y - resizeStartScreenY_;
        // A top-edge handle grows the lane as the pointer moves up.
        if (resizeHandleAtTop_)
            deltaY = -deltaY;
        const int newHeight =
            juce::jlimit(MIN_LANE_HEIGHT, MAX_LANE_HEIGHT,
                         resizeStartHeight_ + juce::roundToInt(deltaY / verticalZoom_));

        // Update lane height in AutomationManager
        AutomationManager::getInstance().setLaneHeight(laneId_, newHeight);

        // Notify parent to update layout
        if (onHeightChanged) {
            onHeightChanged(laneId_, newHeight);
        }
    }
}

void AutomationLaneComponent::selectHeaderRange(double endBeat) {
    const double start = juce::jmin(timeSelectionStartBeat_, endBeat);
    const double end = juce::jmax(timeSelectionStartBeat_, endBeat);
    if (onTimeSelectionChanged)
        onTimeSelectionChanged(laneId_, start, end);
    if (curveEditor_ != nullptr)
        curveEditor_->showRangeLasso(start, end);
    // A click, or a drag back to where it began, only selects the lane.
    if (end <= start)
        SelectionManager::getInstance().selectAutomationLane(laneId_);
    else if (curveEditor_ != nullptr)
        curveEditor_->selectPointsInRange(start, end);
}

void AutomationLaneComponent::mouseUp(const juce::MouseEvent& e) {
    if (isDrawingClip_) {
        isDrawingClip_ = false;
        double lengthBeats = drawClipEndBeat_ - drawClipStartBeat_;
        if (lengthBeats <= 0.0) {
            // Pencil click without a drag: default one-bar clip, matching
            // the double-click gesture.
            lengthBeats = 4.0;
            if (auto* tc = TimelineController::getCurrent())
                lengthBeats = tc->getState().tempo.barLengthAt(drawClipStartBeat_);
        }
        auto cmd =
            std::make_unique<CreateAutomationClipCommand>(laneId_, drawClipStartBeat_, lengthBeats);
        auto* cmdPtr = cmd.get();
        UndoManager::getInstance().executeCommand(std::move(cmd));
        if (cmdPtr->getCreatedClipId() != INVALID_AUTOMATION_CLIP_ID)
            SelectionManager::getInstance().selectAutomationClip(cmdPtr->getCreatedClipId(),
                                                                 laneId_);
        setMouseCursor(juce::MouseCursor::NormalCursor);
        repaint();
        return;
    }

    if (isCreatingTimeSelection_) {
        double endBeat = xToBeat(e.x);
        if (snapBeatToGrid)
            endBeat = snapBeatToGrid(endBeat);

        selectHeaderRange(endBeat);
        if (curveEditor_ != nullptr)
            curveEditor_->hideRangeLasso();

        isCreatingTimeSelection_ = false;
        return;
    }

    if (isResizing_) {
        isResizing_ = false;
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
}

juce::String AutomationLaneComponent::getTooltip() {
    const auto at = getMouseXYRelative();
    if (isInResizeArea(at.y))
        return "Drag to change the height of the automation lane.";
    if (isInTimeSelectionStrip(at.x, at.y))
        return curveEditor_ != nullptr
                   ? "Drag to select the points in a range. Right-click for the lane menu."
                   : "Drag to select a time range on this automation lane. Right-click for the "
                     "lane menu.";
    if (canDrawClipAt(at.x, at.y))
        return "Double-click to add an automation clip. Alt-drag to draw one.";
    return {};
}

void AutomationLaneComponent::mouseMove(const juce::MouseEvent& e) {
    if (isInResizeArea(e.y)) {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    } else if (e.mods.isAltDown() && canDrawClipAt(e.x, e.y)) {
        setMouseCursor(CursorManager::getInstance().getNoteDrawCursor());
    } else {
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
}

void AutomationLaneComponent::modifierKeysChanged(const juce::ModifierKeys& modifiers) {
    // Pressing/releasing Alt while hovering must swap the pencil cursor
    // without waiting for a mouse move.
    if (!isMouseOver() || juce::Component::isMouseButtonDownAnywhere())
        return;
    const auto pos = getMouseXYRelative();
    if (!isInResizeArea(pos.y) && !isInTimeSelectionStrip(pos.x, pos.y)) {
        setMouseCursor(modifiers.isAltDown() && canDrawClipAt(pos.x, pos.y)
                           ? CursorManager::getInstance().getNoteDrawCursor()
                           : juce::MouseCursor::NormalCursor);
    }
}

bool AutomationLaneComponent::canDrawClipAt(int x, int y) const {
    const auto* lane = getLaneInfo();
    if (lane == nullptr || !lane->isClipBased())
        return false;
    if (y < headerTop() + HEADER_HEIGHT || isInResizeArea(y) || x < scaleLabelVisibleWidth())
        return false;
    // Clip components own their own area; this only sees the empty lane —
    // but guard against overlaps anyway.
    for (const auto& cc : clipComponents_)
        if (cc->getBounds().contains(x, y))
            return false;
    return true;
}

bool AutomationLaneComponent::isInResizeArea(int y) const {
    if (resizeHandleAtTop_)
        return y < RESIZE_HANDLE_HEIGHT;
    return y >= getHeight() - RESIZE_HANDLE_HEIGHT;
}

bool AutomationLaneComponent::isInTimeSelectionStrip(int x, int y) const {
    return y >= headerTop() && y < headerTop() + HEADER_HEIGHT && x >= scaleLabelVisibleWidth();
}

double AutomationLaneComponent::xToBeat(int x) const {
    if (pixelsPerBeat_ <= 0.0)
        return 0.0;
    return juce::jmax(0.0, mapping().xToBeat(x));
}

bool AutomationLaneComponent::hitTest(int x, int y) {
    juce::ignoreUnused(x);
    // Always handle resize area at the bottom - prevent child components from receiving these
    // clicks
    if (isInResizeArea(y)) {
        return true;
    }
    // For other areas, use default behavior (let children handle if they're there)
    return Component::hitTest(x, y);
}

juce::Rectangle<int> AutomationLaneComponent::getResizeHandleArea() const {
    int y = resizeHandleAtTop_ ? 0 : getHeight() - RESIZE_HANDLE_HEIGHT;
    return {0, y, getWidth(), RESIZE_HANDLE_HEIGHT};
}

void AutomationLaneComponent::setResizeHandleAtTop(bool atTop) {
    if (resizeHandleAtTop_ == atTop)
        return;
    resizeHandleAtTop_ = atTop;
    resized();
    repaint();
}

// AutomationManagerListener
void AutomationLaneComponent::automationLanesChanged() {
    rebuildContent();
    repaint();
}

void AutomationLaneComponent::automationLanePropertyChanged(AutomationLaneId laneId) {
    if (laneId == laneId_) {
        if (const auto* lane = getLaneInfo()) {
            nameLabel_.setText(lane->getDisplayName(), juce::dontSendNotification);
        }
        repaint();
    }
}

void AutomationLaneComponent::automationClipsChanged(AutomationLaneId laneId) {
    if (laneId == laneId_) {
        rebuildClipComponents();
    }
}

// SelectionManagerListener
void AutomationLaneComponent::selectionTypeChanged(SelectionType newType) {
    juce::ignoreUnused(newType);
    syncSelectionState();
}

void AutomationLaneComponent::automationLaneSelectionChanged(
    const AutomationLaneSelection& selection) {
    juce::ignoreUnused(selection);
    syncSelectionState();
}

void AutomationLaneComponent::setPixelsPerBeat(double ppb) {
    pixelsPerBeat_ = ppb;
    if (curveEditor_) {
        curveEditor_->setPixelsPerBeat(ppb);
    }
    // Clip components keep their own copy for loop-tick painting and drag
    // deltas — a stale scale there leaves the clip body aligned but its
    // internals off-grid.
    for (auto& cc : clipComponents_)
        cc->setPixelsPerBeat(ppb);
    updateClipPositions();
}

void AutomationLaneComponent::setScrollX(double scrollX) {
    if (scrollX_ == scrollX)
        return;
    scrollX_ = scrollX;
    resized();
    repaint();
}

void AutomationLaneComponent::setTempoBPM(double bpm) {
    tempoBPM_ = bpm;
    if (curveEditor_) {
        curveEditor_->setTempoBPM(bpm);
    }
}

int AutomationLaneComponent::getPreferredHeight() const {
    const auto* lane = getLaneInfo();
    if (lane) {
        return lane->expanded ? (HEADER_HEIGHT + lane->height) : HEADER_HEIGHT;
    }
    return HEADER_HEIGHT + DEFAULT_LANE_HEIGHT;
}

bool AutomationLaneComponent::isExpanded() const {
    const auto* lane = getLaneInfo();
    return lane ? lane->expanded : true;
}

const AutomationLaneInfo* AutomationLaneComponent::getLaneInfo() const {
    return AutomationManager::getInstance().getLane(laneId_);
}

void AutomationLaneComponent::rebuildContent() {
    const auto* lane = getLaneInfo();
    if (!lane)
        return;

    // Update name
    nameLabel_.setText(lane->getDisplayName(), juce::dontSendNotification);

    // Create appropriate content based on lane type
    if (lane->isAbsolute()) {
        // Absolute lane: single curve editor
        curveEditor_ = std::make_unique<AutomationCurveEditor>(laneId_);
        curveEditor_->setPixelsPerBeat(pixelsPerBeat_);
        curveEditor_->setTempoBPM(tempoBPM_);
        curveEditor_->snapBeatToGrid = [this](double x) {
            if (snapBeatToGrid)
                return snapBeatToGrid(x);
            return x;
        };
        curveEditor_->getGridSpacingBeats = [this](double atBeat) -> double {
            if (getGridSpacingBeats)
                return getGridSpacingBeats(atBeat);
            return 1.0;
        };
        curveEditor_->setDrawMode(AutomationDrawMode::Pencil);  // Default to draw mode
        addAndMakeVisible(curveEditor_.get());

        clipComponents_.clear();
    } else {
        // Clip-based lane: clip components
        curveEditor_.reset();
        rebuildClipComponents();
    }

    resized();
}

void AutomationLaneComponent::rebuildClipComponents() {
    clipComponents_.clear();

    const auto* lane = getLaneInfo();
    if (!lane || !lane->isClipBased())
        return;

    auto& manager = AutomationManager::getInstance();
    for (auto clipId : lane->clipIds) {
        const auto* clip = manager.getClip(clipId);
        if (!clip)
            continue;

        auto cc = std::make_unique<AutomationClipComponent>(clipId);
        cc->setPixelsPerBeat(pixelsPerBeat_);
        cc->snapBeatToGrid = [this](double beat) {
            return snapBeatToGrid ? snapBeatToGrid(beat) : beat;
        };
        cc->onClipSelected = [this](AutomationClipId id) {
            SelectionManager::getInstance().selectAutomationClip(id, laneId_);
        };
        cc->onClipDoubleClicked = [this](AutomationClipId id) {
            if (onOpenClipEditor)
                onOpenClipEditor(laneId_, id);
        };
        addAndMakeVisible(cc.get());
        clipComponents_.push_back(std::move(cc));
    }

    updateClipPositions();
}

void AutomationLaneComponent::updateClipPositions() {
    auto& manager = AutomationManager::getInstance();
    int contentY = headerTop() + HEADER_HEIGHT;
    int contentHeight = getHeight() - contentY - (resizeHandleAtTop_ ? 0 : RESIZE_HANDLE_HEIGHT);

    for (auto& cc : clipComponents_) {
        const auto* clip = manager.getClip(cc->getClipId());
        if (!clip)
            continue;

        const int x = beatToBoundsX(clip->startBeats);
        const int width = beatToBoundsX(clip->startBeats + clip->lengthBeats) - x;
        cc->setBounds(x, contentY, juce::jmax(10, width), juce::jmax(10, contentHeight));
    }
}

void AutomationLaneComponent::syncSelectionState() {
    auto& selectionManager = SelectionManager::getInstance();

    bool wasSelected = isSelected_;
    isSelected_ = selectionManager.getSelectionType() == SelectionType::AutomationLane &&
                  selectionManager.getAutomationLaneSelection().laneId == laneId_;

    if (wasSelected != isSelected_) {
        repaint();
    }
}

void AutomationLaneComponent::showContextMenu() {
    juce::PopupMenu menu;

    enum MenuItem { HideLane = 1, SimplifyLane = 2 };

    menu.addItem(HideLane, "Hide Lane");

    // Only offer Simplify when there's meaningful data to reduce.
    const auto* lane = getLaneInfo();
    const bool canSimplify =
        (lane != nullptr) && lane->isAbsolute() && lane->absolutePoints.size() > 2;
    menu.addItem(SimplifyLane, "Simplify Curve", canSimplify);

    auto options = juce::PopupMenu::Options().withTargetComponent(this);

    auto laneId = laneId_;  // Capture for lambda
    menu.showMenuAsync(options, [laneId](int result) {
        switch (result) {
            case HideLane:
                juce::MessageManager::callAsync(
                    [laneId]() { AutomationManager::getInstance().setLaneVisible(laneId, false); });
                break;
            case SimplifyLane:
                juce::MessageManager::callAsync(
                    [laneId]() { AutomationLaneComponent::simplifyLane(laneId, 0.01); });
                break;
            default:
                break;
        }
    });
}

void AutomationLaneComponent::simplifyLane(AutomationLaneId laneId, double epsilon,
                                           const std::vector<AutomationPointId>& pointIdFilter) {
    auto& autoMgr = AutomationManager::getInstance();
    const auto* lane = autoMgr.getLane(laneId);
    if (lane == nullptr || !lane->isAbsolute() || lane->absolutePoints.size() <= 2)
        return;

    // Snapshot IDs + (beat position, value) pairs sorted by beat position. When a filter is
    // supplied we still sort everything by beat position, but only points inside the
    // filter are candidates for removal — others are pinned as "keep" so the
    // user's unselected points survive intact.
    struct Entry {
        AutomationPointId id;
        sdk::AutomationCurveSimplifier::Point p;
        bool inScope;
    };

    std::vector<AutomationPointId> filterSorted(pointIdFilter.begin(), pointIdFilter.end());
    std::ranges::sort(filterSorted);
    const bool hasFilter = !filterSorted.empty();

    std::vector<Entry> entries;
    entries.reserve(lane->absolutePoints.size());
    for (const auto& pt : lane->absolutePoints) {
        bool inScope = !hasFilter || std::ranges::binary_search(filterSorted, pt.id);
        entries.push_back({pt.id, {pt.beatPosition, pt.value}, inScope});
    }
    const auto beatPositionOf = [](const Entry& entry) { return entry.p.beatPosition; };
    std::ranges::sort(entries, {}, beatPositionOf);

    std::vector<sdk::AutomationCurveSimplifier::Point> polyline;
    polyline.reserve(entries.size());
    for (const auto& e : entries)
        polyline.push_back(e.p);

    auto keepIdx = sdk::AutomationCurveSimplifier::simplify(polyline, epsilon);

    std::vector<bool> keep(entries.size(), false);
    for (auto idx : keepIdx)
        keep[idx] = true;
    // Pin out-of-scope points so the filtered variant never deletes them.
    for (size_t i = 0; i < entries.size(); ++i) {
        if (!entries[i].inScope)
            keep[i] = true;
    }

    size_t drops = 0;
    for (bool k : keep)
        if (!k)
            ++drops;
    if (drops == 0)
        return;

    auto& undo = UndoManager::getInstance();
    undo.beginCompoundOperation("Simplify Automation Curve");
    autoMgr.beginNotificationBatch();
    for (size_t i = 0; i < entries.size(); ++i) {
        if (keep[i])
            continue;
        auto cmd = std::make_unique<DeleteAutomationPointCommand>(
            laneId, INVALID_AUTOMATION_CLIP_ID, entries[i].id);
        undo.executeCommand(std::move(cmd));
    }
    autoMgr.endNotificationBatch();
    undo.endCompoundOperation();
}

// Convert real value to normalized position using ParameterInfo
namespace {
double realToNormalizedForTarget(double realValue, const ParameterInfo& info) {
    return static_cast<double>(
        ParameterUtils::realToNormalized(static_cast<float>(realValue), info));
}
}  // namespace

void AutomationLaneComponent::paintScaleLabels(juce::Graphics& g, juce::Rectangle<int> area) {
    if (area.getHeight() <= 0 || area.getWidth() < 25)
        return;

    // Background for scale area
    g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_LANE_SCALE_BACKGROUND));
    g.fillRect(area);

    // Right border
    g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_DIVIDER));
    g.drawVerticalLine(area.getRight() - 1, static_cast<float>(area.getY()),
                       static_cast<float>(area.getBottom()));

    const auto* lane = getLaneInfo();
    if (!lane)
        return;

    paintScaleLabelsFor(g, area, lane->target, [&area](double normalized) {
        return valueToPixel(normalized, area.getHeight());
    });
}

void AutomationLaneComponent::paintScaleLabelsFor(juce::Graphics& g, juce::Rectangle<int> area,
                                                  const ControlTarget& target,
                                                  const std::function<int(double)>& normToYOffset) {
    // Get parameter info for this target
    ParameterInfo paramInfo = getParameterInfoForTarget(target);

    g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_SCALE_TEXT));
    g.setFont(FontManager::getInstance().getUIFont(9.0f));

    // Helper lambda to draw a label at a real value position
    auto drawLabelAtRealValue = [&](double realValue, const juce::String& label) {
        double normalizedValue = realToNormalizedForTarget(realValue, paramInfo);
        int y = area.getY() + normToYOffset(normalizedValue);

        auto labelBounds = juce::Rectangle<int>(2, y - 5, area.getWidth() - 6, 10);
        if (labelBounds.getY() < area.getY())
            labelBounds.setY(area.getY());
        if (labelBounds.getBottom() > area.getBottom())
            labelBounds.setY(area.getBottom() - 10);

        g.drawText(label, labelBounds, juce::Justification::centredRight);
        g.drawHorizontalLine(y, static_cast<float>(area.getRight() - 4),
                             static_cast<float>(area.getRight() - 1));
    };

    // Choose label values based on parameter scale type
    if (paramInfo.scale == ParameterScale::FaderDB) {
        // Standard dB values for fader-style volume
        std::vector<std::pair<double, juce::String>> dbLabels;

        if (area.getHeight() >= 100) {
            dbLabels = {{6.0, "6"},    {0.0, "0"},    {-6.0, "6"},   {-12.0, "12"},
                        {-24.0, "24"}, {-48.0, "48"}, {-60.0, "inf"}};
        } else if (area.getHeight() >= 60) {
            dbLabels = {{6.0, "6"}, {0.0, "0"}, {-12.0, "12"}, {-60.0, "inf"}};
        } else {
            dbLabels = {{6.0, "6"}, {0.0, "0"}, {-60.0, "inf"}};
        }

        for (const auto& [db, label] : dbLabels) {
            drawLabelAtRealValue(db, label);
        }
    } else if (target.kind == ControlTarget::Kind::TrackPan) {
        // Pan: L, C, R (real values -1, 0, +1)
        drawLabelAtRealValue(1.0, "R");
        drawLabelAtRealValue(0.0, "C");
        drawLabelAtRealValue(-1.0, "L");
    } else if (paramInfo.scale == ParameterScale::Boolean) {
        // Same reasoning as AutomationLaneHeader: a switch has two
        // positions, not a continuous range to sample.
        drawLabelAtRealValue(1.0, "On");
        drawLabelAtRealValue(0.0, "Off");
    } else if (paramInfo.scale == ParameterScale::Discrete && !paramInfo.choices.empty()) {
        if (!paramInfo.labelTicks.empty()) {
            // Curated subset — use the parameter's hand-picked tick set so a
            // dense `choices` array (e.g., ordinal-aligned sync divisions)
            // can keep its full value→string lookup while the axis only shows
            // the meaningful musical divisions.
            for (const auto& [realValue, label] : paramInfo.labelTicks) {
                drawLabelAtRealValue(static_cast<double>(realValue), label);
            }
        } else {
            int numChoices = static_cast<int>(paramInfo.choices.size());
            int maxLabels = juce::jmin(numChoices, area.getHeight() >= 80 ? 5 : 3);
            int step = juce::jmax(1, numChoices / maxLabels);

            for (int i = 0; i < numChoices; i += step) {
                drawLabelAtRealValue(static_cast<double>(i),
                                     paramInfo.choices[static_cast<size_t>(i)]);
            }
        }
    } else {
        std::vector<double> realValuesForLabels;

        if (paramInfo.isBipolar()) {
            // Pick the larger |bound| so ±max and ±half land on the lane
            // regardless of any asymmetry in the underlying range.
            float absMax = std::max(std::abs(paramInfo.minValue), std::abs(paramInfo.maxValue));
            realValuesForLabels = {absMax, absMax * 0.5, 0.0, -absMax * 0.5, -absMax};
        } else {
            // Unipolar: evenly spaced in normalized space.
            for (double norm : {1.0, 0.75, 0.5, 0.25, 0.0}) {
                realValuesForLabels.push_back(static_cast<double>(
                    ParameterUtils::normalizedToReal(static_cast<float>(norm), paramInfo)));
            }
        }

        for (double realValue : realValuesForLabels) {
            // Clamp to range and convert back to normalized for positioning.
            double clamped = juce::jlimit(static_cast<double>(paramInfo.minValue),
                                          static_cast<double>(paramInfo.maxValue), realValue);
            auto normValue = static_cast<double>(
                ParameterUtils::realToNormalized(static_cast<float>(clamped), paramInfo));
            int y = area.getY() + normToYOffset(normValue);

            auto labelBounds = juce::Rectangle<int>(2, y - 5, area.getWidth() - 6, 10);
            if (labelBounds.getY() < area.getY())
                labelBounds.setY(area.getY());
            if (labelBounds.getBottom() > area.getBottom())
                labelBounds.setY(area.getBottom() - 10);

            // Show the real value using the plugin's display text if available,
            // otherwise unit or fallback percentage. displayText expects
            // the plugin-native value - project `clamped` (in info range)
            // back to raw via teMin/teMax so it
            // matches the device-side formatter and the plugin's own UI.
            juce::String label;
            if (paramInfo.displayText) {
                float teRaw =
                    paramInfo.teMinValue +
                    static_cast<float>(normValue) * (paramInfo.teMaxValue - paramInfo.teMinValue);
                label = paramInfo.displayText->format(teRaw);
            }
            if (label.isEmpty() && !paramInfo.valueTable.empty()) {
                int idx = juce::jlimit(
                    0, static_cast<int>(paramInfo.valueTable.size()) - 1,
                    static_cast<int>(std::round(normValue * (paramInfo.valueTable.size() - 1))));
                label = paramInfo.valueTable[static_cast<size_t>(idx)].trim();
            }
            if (label.isEmpty()) {
                juce::String numberText;
                if (paramInfo.isBipolar() && std::abs(clamped) > 0.001) {
                    numberText = (clamped > 0 ? "+" : "-") +
                                 juce::String(static_cast<int>(std::round(std::abs(clamped))));
                } else {
                    numberText = juce::String(static_cast<int>(std::round(clamped)));
                }
                // Only append "%" when the parameter is actually unit-less AND
                // on a 0..1 range; otherwise the suffix is misleading.
                juce::String suffix;
                if (paramInfo.unit.isNotEmpty()) {
                    suffix = paramInfo.unit;
                } else if (paramInfo.minValue == 0.0f && paramInfo.maxValue == 1.0f) {
                    suffix = "%";
                }
                label = numberText + suffix;
            }

            g.drawText(label, labelBounds, juce::Justification::centredRight);
            g.drawHorizontalLine(y, static_cast<float>(area.getRight() - 4),
                                 static_cast<float>(area.getRight() - 1));
        }
    }
}

juce::String AutomationLaneComponent::formatScaleValue(double normalizedValue) const {
    const auto* lane = getLaneInfo();
    if (!lane)
        return juce::String(static_cast<int>(normalizedValue * 100)) + "%";

    // Get parameter info and convert to real value
    ParameterInfo paramInfo = getParameterInfoForTarget(lane->target);
    float realValue =
        ParameterUtils::normalizedToReal(static_cast<float>(normalizedValue), paramInfo);

    // Use compact formatting for automation lane labels
    switch (paramInfo.scale) {
        case ParameterScale::FaderDB: {
            // Volume: show absolute dB value (no sign)
            if (normalizedValue <= 0.001) {
                return "inf";
            }
            return juce::String(static_cast<int>(std::abs(std::round(realValue))));
        }

        case ParameterScale::Boolean:
            return realValue >= 0.5f ? "On" : "Off";

        case ParameterScale::Discrete: {
            int index = static_cast<int>(std::round(realValue));
            if (index >= 0 && index < static_cast<int>(paramInfo.choices.size())) {
                return paramInfo.choices[static_cast<size_t>(index)];
            }
            return juce::String(index);
        }

        default:
            break;
    }

    // Handle pan specially (unit is empty but it's a special case)
    if (lane->target.kind == ControlTarget::Kind::TrackPan) {
        if (realValue < -0.02f) {
            int percent = static_cast<int>(std::abs(realValue) * 100);
            return juce::String(percent) + "L";
        } else if (realValue > 0.02f) {
            int percent = static_cast<int>(realValue * 100);
            return juce::String(percent) + "R";
        }
        return "C";
    }

    // Live plugin display text — single source of truth with the device
    // slot and the plugin's own UI. Project MAGDA-normalized [0,1] to the
    // plugin-native range (teMinValue/teMaxValue) before handing to the
    // provider, which expects a raw value.
    if (paramInfo.displayText) {
        float teRaw = paramInfo.teMinValue + static_cast<float>(normalizedValue) *
                                                 (paramInfo.teMaxValue - paramInfo.teMinValue);
        auto text = paramInfo.displayText->format(teRaw);
        if (text.isNotEmpty())
            return text;
    }

    // Value table fallback.
    if (!paramInfo.valueTable.empty()) {
        int idx = juce::jlimit(0, static_cast<int>(paramInfo.valueTable.size()) - 1,
                               static_cast<int>(std::round(static_cast<float>(normalizedValue) *
                                                           (paramInfo.valueTable.size() - 1))));
        auto text = paramInfo.valueTable[static_cast<size_t>(idx)].trim();
        if (text.isNotEmpty())
            return text;
    }

    // Generic: show the real value in the parameter's unit.
    // Fall back to percentage only for unit-less parameters.
    if (paramInfo.unit.isNotEmpty()) {
        int rounded = static_cast<int>(std::round(realValue));
        juce::String numberText;
        if (paramInfo.isBipolar() && rounded > 0)
            numberText = "+" + juce::String(rounded);
        else
            numberText = juce::String(rounded);
        return numberText + paramInfo.unit;
    }
    return juce::String(static_cast<int>(normalizedValue * 100)) + "%";
}

int AutomationLaneComponent::valueToPixel(double value, int areaHeight) {
    return static_cast<int>((1.0 - value) * areaHeight);
}

}  // namespace magda
