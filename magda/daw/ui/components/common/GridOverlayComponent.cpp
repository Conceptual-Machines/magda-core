// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "GridOverlayComponent.hpp"

#include "../../layout/LayoutConfig.hpp"
#include "../../themes/ActiveTheme.hpp"

namespace magda {

GridOverlayComponent::GridOverlayComponent() {
    setInterceptsMouseClicks(false, false);
}

GridOverlayComponent::~GridOverlayComponent() = default;

void GridOverlayComponent::setController(TimelineController* controller) {
    timelineListener_.reset(controller);

    if (controller) {
        // Sync initial state
        const auto& state = controller->getState();
        currentZoom = state.zoom.horizontalZoom;
        scrollX_ = state.zoom.scrollX;
        timelineLengthBeats = state.timelineLengthBeats;
        displayMode = state.display.timeDisplayMode;
        tempoBPM = state.tempo.bpm;
        timeSignatures_ = state.tempo.timeSignatures();
        gridQuantize = state.display.gridQuantize;

        repaint();
    }
}

void GridOverlayComponent::setZoom(double zoom) {
    if (currentZoom != zoom) {
        currentZoom = zoom;
        repaint();
    }
}

void GridOverlayComponent::setTimelineLengthBeats(double lengthBeats) {
    if (timelineLengthBeats != lengthBeats) {
        timelineLengthBeats = lengthBeats;
        repaint();
    }
}

void GridOverlayComponent::setTimeDisplayMode(TimeDisplayMode mode) {
    if (displayMode != mode) {
        displayMode = mode;
        repaint();
    }
}

void GridOverlayComponent::setTempo(double bpm) {
    if (tempoBPM != bpm) {
        tempoBPM = bpm;
        repaint();
    }
}

// ===== TimelineStateListener Implementation =====

void GridOverlayComponent::timelineStateChanged(const TimelineState& state, ChangeFlags changes) {
    bool needsRepaint = false;

    // Zoom/scroll changes
    if (hasFlag(changes, ChangeFlags::Zoom) || hasFlag(changes, ChangeFlags::Scroll)) {
        currentZoom = state.zoom.horizontalZoom;
        scrollX_ = state.zoom.scrollX;
        needsRepaint = true;
    }

    // General cache sync with dirty checks
    if (timelineLengthBeats != state.timelineLengthBeats) {
        timelineLengthBeats = state.timelineLengthBeats;
        needsRepaint = true;
    }
    if (displayMode != state.display.timeDisplayMode) {
        displayMode = state.display.timeDisplayMode;
        needsRepaint = true;
    }

    // Tempo doesn't affect grid pixel positions (ppb zoom) — just store it
    tempoBPM = state.tempo.bpm;
    if (hasFlag(changes, ChangeFlags::Tempo)) {
        auto signatures = state.tempo.timeSignatures();
        if (timeSignatures_ != signatures) {
            timeSignatures_ = std::move(signatures);
            needsRepaint = true;
        }
        if (movingChangeBar_ != state.tempo.movingChangeBar) {
            movingChangeBar_ = state.tempo.movingChangeBar;
            needsRepaint = true;
        }
    }

    if (gridQuantize.autoGrid != state.display.gridQuantize.autoGrid ||
        gridQuantize.numerator != state.display.gridQuantize.numerator ||
        gridQuantize.denominator != state.display.gridQuantize.denominator) {
        gridQuantize = state.display.gridQuantize;
        needsRepaint = true;
    }

    if (needsRepaint)
        repaint();
}

HorizontalMapping GridOverlayComponent::mapping() const {
    return {currentZoom, scrollX_, leftPadding};
}

// ===== Paint =====

void GridOverlayComponent::paint(juce::Graphics& g) {
    auto area = getLocalBounds();
    // The grid sits on top of the arrangement but reads as behind the clips.
    // Only the clips over what is being painted: a playhead strip is a pixel wide (#3747).
    if (getOccludedAreas)
        for (const auto& occluded : getOccludedAreas(g.getClipBounds()))
            g.excludeClipRegion(occluded);
    drawTimeGrid(g, area);
    drawBeatOverlay(g, area);
    drawMovingChange(g);
}

void GridOverlayComponent::drawMovingChange(juce::Graphics& g) const {
    if (movingChangeBar_ == 0)
        return;
    const int x = mapping().beatToPixel(timeSignatures_.barStart(movingChangeBar_ - 1), getWidth());
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY_SOFT));
    g.fillRect(x, 0, 1, getHeight());
}

void GridOverlayComponent::drawTimeGrid(juce::Graphics& g, juce::Rectangle<int> area) {
    if (displayMode == TimeDisplayMode::Seconds) {
        drawSecondsGrid(g, area);
    } else {
        for (const auto& section : timeSignatures_.sections())
            drawBarsBeatsGrid(g, area, section);
    }
}

void GridOverlayComponent::drawSecondsGrid(juce::Graphics& g, juce::Rectangle<int> area) {
    auto& layout = LayoutConfig::getInstance();
    const int minPixelSpacing = layout.minGridPixelSpacing;

    // currentZoom is ppb - convert to pps for seconds-mode grid calculation
    double pps = (tempoBPM > 0) ? currentZoom * tempoBPM / 60.0 : currentZoom;

    // Extended intervals for deep zoom
    const double intervals[] = {0.0001, 0.0002, 0.0005,                           // Sub-millisecond
                                0.001,  0.002,  0.005,                            // Milliseconds
                                0.01,   0.02,   0.05,                             // Centiseconds
                                0.1,    0.2,    0.25,   0.5,                      // Deciseconds
                                1.0,    2.0,    5.0,    10.0, 15.0, 30.0, 60.0};  // Seconds

    double gridInterval = 1.0;
    for (double interval : intervals) {
        if (static_cast<int>(interval * pps) >= minPixelSpacing) {
            gridInterval = interval;
            break;
        }
    }

    // Compute visible time range from pixel bounds to avoid iterating the entire timeline
    double firstVisibleTime = mapping().xToBeat(area.getX()) * 60.0 / juce::jmax(1.0, tempoBPM);
    double lastVisibleTime = mapping().xToBeat(area.getRight()) * 60.0 / juce::jmax(1.0, tempoBPM);
    double startTime = juce::jmax(0.0, std::floor(firstVisibleTime / gridInterval) * gridInterval);
    const double timelineEndTime = timelineLengthBeats * 60.0 / juce::jmax(1.0, tempoBPM);
    double endTime = juce::jmin(lastVisibleTime + gridInterval, timelineEndTime);

    for (double time = startTime; time <= endTime; time += gridInterval) {
        // Convert time to beats, then to pixels
        double beats = time * tempoBPM / 60.0;
        int x = mapping().beatToPixel(beats, getWidth());
        {
            // Determine line brightness based on time hierarchy
            bool isMajor = false;
            if (gridInterval >= 1.0) {
                isMajor = true;
            } else if (gridInterval >= 0.1) {
                isMajor = std::fmod(time, 1.0) < 0.0001;
            } else if (gridInterval >= 0.01) {
                isMajor = std::fmod(time, 0.1) < 0.0001;
            } else if (gridInterval >= 0.001) {
                isMajor = std::fmod(time, 0.01) < 0.0001;
            } else {
                isMajor = std::fmod(time, 0.001) < 0.00001;
            }

            if (isMajor) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.3f));
                g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                           static_cast<float>(x), static_cast<float>(area.getBottom()), 1.0f);
            } else {
                g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.1f));
                g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                           static_cast<float>(x), static_cast<float>(area.getBottom()), 0.5f);
            }
        }
    }
}

void GridOverlayComponent::drawBarsBeatsGrid(juce::Graphics& g, juce::Rectangle<int> area,
                                             const TimeSignatureSection& section) {
    auto& layout = LayoutConfig::getInstance();
    const int minPixelSpacing = layout.minGridPixelSpacing;

    // Compute visible beat range to avoid iterating the entire timeline
    const double firstVisibleBeat = juce::jmax(section.startBeat, mapping().xToBeat(area.getX()));
    const double lastVisibleBeat =
        juce::jmin(timelineLengthBeats, mapping().xToBeat(area.getRight()));
    if (firstVisibleBeat >= section.endBeat || lastVisibleBeat < section.startBeat)
        return;

    const double barLengthBeats = section.barLength();
    const double sigBeat = section.beatLength();
    const double markerIntervalBeats =
        GridConstants::computeGridInterval(gridQuantize, currentZoom, section, minPixelSpacing);

    // Check if grid interval aligns with bar and beat boundaries
    bool alignsWithBars = GridConstants::gridAlignsWithBars(markerIntervalBeats, barLengthBeats);
    bool alignsWithBeats = GridConstants::gridAlignsWithBeats(markerIntervalBeats, sigBeat);

    // The next section draws the bar line it starts on.
    const auto inSection = [&section](double beat) {
        return beat > section.startBeat - 1.0e-6 && beat < section.endBeat - 1.0e-6;
    };
    const double origin = section.gridOrigin(markerIntervalBeats);
    const double startBeat =
        origin +
        std::floor((firstVisibleBeat - origin) / markerIntervalBeats) * markerIntervalBeats;
    const double endBeat = juce::jmin(lastVisibleBeat + markerIntervalBeats, timelineLengthBeats);

    // Draw grid lines
    for (double beat = startBeat; beat <= endBeat; beat += markerIntervalBeats) {
        if (!inSection(beat))
            continue;
        int x = mapping().beatToPixel(beat, getWidth());

        if (alignsWithBars && alignsWithBeats) {
            // Grid aligns with musical structure — classify normally
            auto [isBarLine, isBeatLine] = GridConstants::classifyBeatPosition(
                beat - section.startBeat, barLengthBeats, sigBeat,
                GridConstants::toleranceFor(markerIntervalBeats));

            if (isBarLine) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.4f));
                g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                           static_cast<float>(x), static_cast<float>(area.getBottom()), 1.5f);
            } else if (isBeatLine) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.2f));
                g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                           static_cast<float>(x), static_cast<float>(area.getBottom()), 1.0f);
            } else {
                g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.05f));
                g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                           static_cast<float>(x), static_cast<float>(area.getBottom()), 0.5f);
            }
        } else {
            // Grid doesn't align — draw all grid lines as subdivision style
            g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.05f));
            g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                       static_cast<float>(x), static_cast<float>(area.getBottom()), 0.5f);
        }
    }

    // For non-aligned grids, draw bar/beat reference lines on top
    if (!alignsWithBars || !alignsWithBeats) {
        const double refStartBeat =
            section.startBeat +
            std::floor((firstVisibleBeat - section.startBeat) / sigBeat) * sigBeat;
        const double refEndBeat = juce::jmin(lastVisibleBeat + sigBeat, timelineLengthBeats);
        for (double beat = refStartBeat; beat <= refEndBeat && inSection(beat); beat += sigBeat) {
            int x = mapping().beatToPixel(beat, getWidth());

            const bool isBarLine =
                GridConstants::classifyBeatPosition(beat - section.startBeat, barLengthBeats).isBar;

            if (isBarLine) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.4f));
                g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                           static_cast<float>(x), static_cast<float>(area.getBottom()), 1.5f);
            } else {
                g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).brighter(0.2f));
                g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                           static_cast<float>(x), static_cast<float>(area.getBottom()), 1.0f);
            }
        }
    }
}

void GridOverlayComponent::drawBeatOverlay(juce::Graphics& g, juce::Rectangle<int> area) {
    // Only draw beat overlay in seconds mode (bars/beats mode handles this in drawBarsBeatsGrid)
    if (displayMode == TimeDisplayMode::BarsBeats) {
        return;
    }

    // Draw beat subdivisions using actual tempo
    g.setColour(ActiveTheme::getColour(ActiveTheme::GRID_LINE).withAlpha(0.5f));

    // currentZoom is ppb - one beat = currentZoom pixels
    const int beatPixelSpacing = static_cast<int>(currentZoom);

    // Only draw beat grid if it's not too dense
    const double totalTimelineBeats = timelineLengthBeats;
    if (beatPixelSpacing >= 10) {
        double firstVisBeat = mapping().xToBeat(area.getX());
        double lastVisBeat = mapping().xToBeat(area.getRight());
        double beatStart = juce::jmax(0.0, std::floor(firstVisBeat));
        double beatEnd = juce::jmin(std::ceil(lastVisBeat) + 1.0, totalTimelineBeats);
        for (double beat = beatStart; beat <= beatEnd; beat += 1.0) {
            int x = mapping().beatToPixel(beat, getWidth());
            g.drawLine(static_cast<float>(x), static_cast<float>(area.getY()),
                       static_cast<float>(x), static_cast<float>(area.getBottom()), 0.5f);
        }
    }
}

}  // namespace magda
