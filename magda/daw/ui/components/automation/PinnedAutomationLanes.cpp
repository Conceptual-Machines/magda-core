// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PinnedAutomationLanes.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <memory>
#include <ranges>
#include <utility>

#include "../../themes/ActiveTheme.hpp"
#include "AutomationLaneComponent.hpp"
#include "core/AutomationInfo.hpp"
#include "core/RangesHelpers.hpp"

namespace magda {

namespace {

int laneHeightPx(const AutomationLaneInfo& lane, double verticalZoom) {
    return lane.expanded ? (AutomationLaneComponent::HEADER_HEIGHT +
                            static_cast<int>(lane.height * verticalZoom) +
                            AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
                         : AutomationLaneComponent::HEADER_HEIGHT;
}

/** @brief A lane's height at @p y in a band that has @p limit pixels in all. */
int fittedLaneHeight(const AutomationLaneInfo& lane, double verticalZoom, int y, int limit) {
    return std::min(laneHeightPx(lane, verticalZoom), std::max(0, limit - y));
}

/** @brief The set height a lane drawn @p fitted pixels tall stands for, when it is squeezed. */
int heightCap(const AutomationLaneInfo& lane, double verticalZoom, int fitted) {
    if (fitted >= laneHeightPx(lane, verticalZoom))
        return AutomationLaneComponent::MAX_LANE_HEIGHT;
    return static_cast<int>((fitted - AutomationLaneComponent::HEADER_HEIGHT -
                             AutomationLaneComponent::RESIZE_HANDLE_HEIGHT) /
                            verticalZoom);
}

/** @brief The master's band grows upward from the master row, so its lanes resize at the top. */
bool resizesAtTop(PinnedBand band) {
    return band == PinnedBand::Master;
}

/** @brief How far a lane's header sits below the lane's top, clear of a top handle. */
int headerInset(PinnedBand band) {
    return resizesAtTop(band) ? AutomationLaneComponent::RESIZE_HANDLE_HEIGHT : 0;
}

/** @brief The lane a header-button row belongs to. */
AutomationLaneId laneIdOf(const std::unique_ptr<AutoLaneHeaderButtons>& entry) {
    return entry->laneId;
}

}  // namespace

std::vector<AutomationLaneId> visiblePinnedLanes(PinnedBand band) {
    auto& manager = AutomationManager::getInstance();
    std::vector<AutomationLaneId> result;
    // Honour the global "Hide All Automation Lanes" override, same as the
    // per-track lanes, so the toggle affects the pinned bands too.
    if (!manager.isGlobalLaneVisibilityEnabled())
        return result;

    const auto isVisible = [&manager](AutomationLaneId laneId) {
        const auto* lane = manager.getLane(laneId);
        return lane != nullptr && lane->visible;
    };

    const auto lanes = band == PinnedBand::Project ? manager.getEditScopedLanes()
                                                   : manager.getLanesForTrack(MASTER_TRACK_ID);
    std::ranges::copy(lanes | std::views::filter(isVisible), std::back_inserter(result));
    return result;
}

int pinnedBandHeight(PinnedBand band, double verticalZoom) {
    auto& manager = AutomationManager::getInstance();
    const auto heightOf = [&manager, verticalZoom](AutomationLaneId laneId) {
        const auto* lane = manager.getLane(laneId);
        return lane == nullptr ? 0 : laneHeightPx(*lane, verticalZoom);
    };

    return std::ranges::fold_left(visiblePinnedLanes(band) | std::views::transform(heightOf), 0,
                                  std::plus{});
}

int minPinnedBandHeight() {
    return AutomationLaneComponent::HEADER_HEIGHT + AutomationLaneComponent::MIN_LANE_HEIGHT +
           AutomationLaneComponent::RESIZE_HANDLE_HEIGHT;
}

// ============================================================================
// PinnedAutomationHeaderPanel
// ============================================================================

PinnedAutomationHeaderPanel::PinnedAutomationHeaderPanel(PinnedBand band) : band_(band) {
    AutomationManager::getInstance().addListener(this);
    rebuildButtons();
}

PinnedAutomationHeaderPanel::~PinnedAutomationHeaderPanel() {
    AutomationManager::getInstance().removeListener(this);
}

void PinnedAutomationHeaderPanel::setVerticalZoom(double zoom) {
    if (std::abs(zoom - verticalZoom_) < 1e-6)
        return;
    verticalZoom_ = zoom;
    layoutButtons();
    repaint();
}

void PinnedAutomationHeaderPanel::setHeightLimit(int height) {
    if (std::exchange(heightLimit_, height) == height)
        return;
    layoutButtons();
    repaint();
}

void PinnedAutomationHeaderPanel::paint(juce::Graphics& g) {
    auto& manager = AutomationManager::getInstance();
    int y = 0;
    for (auto laneId : visiblePinnedLanes(band_)) {
        const auto* lane = manager.getLane(laneId);
        if (!lane)
            continue;
        int h = fittedLaneHeight(*lane, verticalZoom_, y, heightLimit_);
        paintAutomationLaneHeader(g, *lane, y, getWidth(), h, headerInset(band_));
        if (resizesAtTop(band_)) {
            // The lane's top edge, as its content draws it.
            const int edge = AutomationLaneComponent::RESIZE_HANDLE_HEIGHT;
            g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_DIVIDER));
            g.fillRect(0, y, getWidth(), edge);
            g.setColour(ActiveTheme::getColour(ActiveTheme::AUTOMATION_DIVIDER_LIGHT));
            g.drawHorizontalLine(y + edge - 1, 0.0f, static_cast<float>(getWidth()));
        }
        y += h;
    }
}

void PinnedAutomationHeaderPanel::resized() {
    layoutButtons();
}

PinnedAutomationHeaderPanel::LaneEdge PinnedAutomationHeaderPanel::laneEdgeAt(int y) const {
    const auto& manager = AutomationManager::getInstance();
    int top = 0;
    for (auto laneId : visiblePinnedLanes(band_)) {
        const auto* lane = manager.getLane(laneId);
        if (lane == nullptr)
            continue;
        const int bottom = top + fittedLaneHeight(*lane, verticalZoom_, top, heightLimit_);
        const int edge =
            resizesAtTop(band_) ? top : bottom - AutomationLaneComponent::RESIZE_HANDLE_HEIGHT;
        if (lane->expanded && y >= edge && y < edge + AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
            return {laneId, bottom - top};
        top = bottom;
    }
    return {};
}

void PinnedAutomationHeaderPanel::mouseMove(const juce::MouseEvent& event) {
    setMouseCursor(laneEdgeAt(event.y).laneId != INVALID_AUTOMATION_LANE_ID
                       ? juce::MouseCursor::UpDownResizeCursor
                       : juce::MouseCursor::NormalCursor);
}

void PinnedAutomationHeaderPanel::mouseDown(const juce::MouseEvent& event) {
    if (event.mods.isPopupMenu())
        return;
    const auto [laneId, fitted] = laneEdgeAt(event.y);
    const auto* lane = AutomationManager::getInstance().getLane(laneId);
    if (lane == nullptr)
        return;
    resizingLane_ = laneId;
    // Screen space: a master lane's drag moves this panel.
    resizeStartScreenY_ = event.getScreenPosition().y;
    resizeStartHeight_ = std::min(lane->height, heightCap(*lane, verticalZoom_, fitted));
}

void PinnedAutomationHeaderPanel::mouseDrag(const juce::MouseEvent& event) {
    if (resizingLane_ == INVALID_AUTOMATION_LANE_ID)
        return;
    const int down =
        juce::roundToInt((event.getScreenPosition().y - resizeStartScreenY_) / verticalZoom_);
    AutomationManager::getInstance().setLaneHeight(
        resizingLane_, juce::jlimit(AutomationLaneComponent::MIN_LANE_HEIGHT,
                                    AutomationLaneComponent::MAX_LANE_HEIGHT,
                                    resizeStartHeight_ + (resizesAtTop(band_) ? -down : down)));
}

void PinnedAutomationHeaderPanel::mouseUp(const juce::MouseEvent& event) {
    resizingLane_ = INVALID_AUTOMATION_LANE_ID;
    mouseMove(event);
}

void PinnedAutomationHeaderPanel::automationLanesChanged() {
    rebuildButtons();
    layoutButtons();
    repaint();
}

void PinnedAutomationHeaderPanel::automationLanePropertyChanged(AutomationLaneId /*laneId*/) {
    // Re-sync toggle visuals (bypass / snap) and reposition; a collapse/expand
    // changes button visibility.
    rebuildButtons();
    layoutButtons();
    repaint();
}

void PinnedAutomationHeaderPanel::rebuildButtons() {
    auto wanted = visiblePinnedLanes(band_);

    // Drop orphans.
    std::erase_if(buttons_, [&](const std::unique_ptr<AutoLaneHeaderButtons>& entry) {
        return !std::ranges::contains(wanted, entry->laneId);
    });

    auto& manager = AutomationManager::getInstance();
    for (auto laneId : wanted) {
        const auto existing = std::ranges::find(buttons_, laneId, laneIdOf);
        if (existing == buttons_.end())
            buttons_.push_back(makeAutoLaneHeaderButtons(laneId, *this));
    }

    for (auto& entry : buttons_) {
        if (const auto* lane = manager.getLane(entry->laneId))
            syncAutoLaneHeaderButtonStates(*entry, *lane);
    }
}

void PinnedAutomationHeaderPanel::layoutButtons() {
    auto& manager = AutomationManager::getInstance();
    int y = 0;
    for (auto laneId : visiblePinnedLanes(band_)) {
        const auto* lane = manager.getLane(laneId);
        if (!lane)
            continue;
        const auto it = std::ranges::find(buttons_, laneId, laneIdOf);
        const int bottom = y + fittedLaneHeight(*lane, verticalZoom_, y, heightLimit_);
        if (it != buttons_.end()) {
            layoutAutoLaneHeaderButtons(**it, *lane, y, getWidth(), headerInset(band_));
            // A short lane's buttons stop short of the next resize edge: its own at the
            // bottom, or the top one of the lane below.
            const int edge = resizesAtTop(band_)
                                 ? bottom
                                 : bottom - AutomationLaneComponent::RESIZE_HANDLE_HEIGHT;
            for (auto* button : {(*it)->snapEditGridBtn.get(), (*it)->snapValueBtn.get(),
                                 (*it)->bypassBtn.get(), (*it)->deleteBtn.get()})
                button->setBounds(
                    button->getBounds().getIntersection({0, y, getWidth(), edge - y}));
        }
        y = bottom;
    }
}

// ============================================================================
// PinnedAutomationContentPanel
// ============================================================================

PinnedAutomationContentPanel::PinnedAutomationContentPanel(PinnedBand band)
    : band_(band), reportedHeight_(pinnedBandHeight(band, verticalZoom_)) {
    AutomationManager::getInstance().addListener(this);
    rebuildLanes();
}

PinnedAutomationContentPanel::~PinnedAutomationContentPanel() {
    AutomationManager::getInstance().removeListener(this);
}

void PinnedAutomationContentPanel::setPixelsPerBeat(double pixelsPerBeat) {
    pixelsPerBeat_ = pixelsPerBeat;
    for (auto& entry : lanes_)
        if (entry.component)
            entry.component->setPixelsPerBeat(pixelsPerBeat);
}

void PinnedAutomationContentPanel::setTempoBPM(double bpm) {
    tempoBPM_ = bpm;
    for (auto& entry : lanes_)
        if (entry.component)
            entry.component->setTempoBPM(bpm);
}

void PinnedAutomationContentPanel::setVerticalZoom(double zoom) {
    if (std::abs(zoom - verticalZoom_) < 1e-6)
        return;
    verticalZoom_ = zoom;
    reportedHeight_ = pinnedBandHeight(band_, zoom);
    layoutLanes();
}

void PinnedAutomationContentPanel::setHeightLimit(int height) {
    if (std::exchange(heightLimit_, height) != height)
        layoutLanes();
}

void PinnedAutomationContentPanel::setTimelineWidth(int widthPx) {
    if (widthPx == timelineWidth_)
        return;
    timelineWidth_ = widthPx;
    layoutLanes();
}

void PinnedAutomationContentPanel::setScrollX(double scrollX) {
    if (scrollX == scrollX_)
        return;
    scrollX_ = scrollX;
    for (auto& entry : lanes_)
        if (entry.component)
            entry.component->setScrollX(scrollX);
}

void PinnedAutomationContentPanel::resized() {
    layoutLanes();
}

void PinnedAutomationContentPanel::automationLanesChanged() {
    rebuildLanes();
    reportHeight();
}

void PinnedAutomationContentPanel::automationLanePropertyChanged(AutomationLaneId /*laneId*/) {
    // A visibility toggle changes which lanes exist (and the band height) but
    // arrives as a property change, not a lanes-changed notification — rebuild
    // when the visible set differs, otherwise just relayout (height/expand).
    auto wanted = visiblePinnedLanes(band_);
    bool sameSet = wanted.size() == lanes_.size();
    for (size_t i = 0; sameSet && i < wanted.size(); ++i)
        sameSet = (wanted[i] == lanes_[i].laneId);

    if (sameSet)
        layoutLanes();
    else
        rebuildLanes();

    reportHeight();
}

void PinnedAutomationContentPanel::reportHeight() {
    const int height = pinnedBandHeight(band_, verticalZoom_);
    if (std::exchange(reportedHeight_, height) != height && onBandHeightChanged)
        onBandHeightChanged();
}

void PinnedAutomationContentPanel::rebuildLanes() {
    for (auto& entry : lanes_)
        if (entry.component)
            removeChildComponent(entry.component.get());
    lanes_.clear();

    for (auto laneId : visiblePinnedLanes(band_)) {
        LaneEntry entry;
        entry.laneId = laneId;
        entry.component = std::make_unique<AutomationLaneComponent>(laneId);
        entry.component->setPixelsPerBeat(pixelsPerBeat_);
        entry.component->setScrollX(scrollX_);
        entry.component->setTempoBPM(tempoBPM_);
        entry.component->snapBeatToGrid = snapBeatToGrid;
        entry.component->getGridSpacingBeats = getGridSpacingBeats;
        entry.component->setResizeHandleAtTop(resizesAtTop(band_));
        entry.component->onHeightChanged = [this](AutomationLaneId, int) {
            layoutLanes();
            reportHeight();
        };
        addAndMakeVisible(*entry.component);
        lanes_.push_back(std::move(entry));
    }
    layoutLanes();
}

void PinnedAutomationContentPanel::layoutLanes() {
    auto& manager = AutomationManager::getInstance();
    int y = 0;
    for (auto& entry : lanes_) {
        const auto* lane = manager.getLane(entry.laneId);
        if (!lane || !entry.component)
            continue;
        int h = fittedLaneHeight(*lane, verticalZoom_, y, heightLimit_);
        entry.component->setBounds(0, y, timelineWidth_, h);
        entry.component->setHeightCap(heightCap(*lane, verticalZoom_, h));
        entry.component->setVerticalZoom(verticalZoom_);
        entry.component->setPixelsPerBeat(pixelsPerBeat_);
        entry.component->setTempoBPM(tempoBPM_);
        y += h;
    }
    setSize(timelineWidth_, y);
}

}  // namespace magda
