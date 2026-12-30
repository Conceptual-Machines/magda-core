// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <set>
#include <utility>
#include <vector>

#include "../layout/LayoutConfig.hpp"
#include "core/ClipTypes.hpp"
#include "core/TempoMap.hpp"
#include "core/TempoUtils.hpp"
#include "core/TimeSignatureMap.hpp"
#include "core/TypeIds.hpp"

namespace magda {

// Time display mode for timeline
enum class TimeDisplayMode {
    Seconds,   // Display as 0.0s, 1.0s, 2.0s, etc.
    BarsBeats  // Display as 1.1.1, 1.2.1, 2.1.1, etc. (bar.beat.subdivision)
};

// Grid quantize setting (numerator/denominator + auto toggle)
struct GridQuantize {
    bool autoGrid = true;  // When true, use smart grid based on zoom level
    int numerator = 1;     // e.g. 1, 2, 3
    int denominator =
        DEFAULT_TIME_SIGNATURE_DENOMINATOR;  // Reduced stored fraction; custom values allow 1..64

    // Display-only: effective grid when in auto mode (set by MIDI editors)
    int autoEffectiveNumerator = 1;
    int autoEffectiveDenominator = 16;

    // Returns beat fraction: numerator/denominator relative to whole note (4 beats)
    // e.g. 1/4 = 1 beat, 1/8 = 0.5 beats, 3/8 = 1.5 beats
    double toBeatFraction() const {
        return (4.0 * numerator) / denominator;
    }
};

/**
 * Centralized grid utilities. Beat subdivisions and bar multiples are
 * computed as powers of 2, so the grid scales to any zoom level.
 *
 * Beat fractions: 2^n for n = minBeatPow..maxBeatPow (fractions of a beat).
 *   e.g. 2^-2 = 1/4 beat = 1/16 note, 2^0 = 1 beat = 1/4 note, 2^1 = 2 beats = 1/2 note.
 *
 * Display: denominator = 4 / beatFraction (whole-note relative).
 *   e.g. beatFraction=0.25 -> 1/16, beatFraction=1.0 -> 1/4, beatFraction=2.0 -> 1/2.
 */
struct GridConstants {
    // Range of beat fraction powers: 2^minBeatPow .. 2^maxBeatPow
    static constexpr int minBeatPow = -16;  // 2^-16 beat: lines stay 50px apart at 1e6 ppb (#3569)
    static constexpr int maxBeatPow = 1;    // 2^1  = 2 beats  = 1/2 note

    // Max bar multiple power: 2^0 .. 2^maxBarPow bars
    static constexpr int maxBarPow = 5;  // 2^5 = 32 bars

    // Get beat fraction for a given power
    static constexpr double beatFraction(int pow) {
        // Manual constexpr pow2: positive shifts up, negative shifts down
        if (pow >= 0) {
            return static_cast<double>(1 << pow);
        } else {
            return 1.0 / static_cast<double>(1 << (-pow));
        }
    }

    // Get display denominator for a beat fraction (whole-note relative: 4/fraction)
    static constexpr int denominator(int pow) {
        // denom = 4 / beatFraction = 4 * 2^(-pow) = 2^(2-pow)
        int shift = 2 - pow;
        return (shift >= 0) ? (1 << shift) : 1;
    }

    /**
     * Find the first beat subdivision where pixelSpacing >= minPixels.
     * Returns the beat fraction, or -1 if none found (caller should try bar multiples).
     */
    static double findBeatSubdivision(double zoom, double beatLength, int minPixels) {
        for (int p = minBeatPow; p <= maxBeatPow; p++) {
            double frac = beatLength * beatFraction(p);
            if (static_cast<int>(frac * zoom) >= minPixels) {
                return frac;
            }
        }
        return -1.0;
    }

    /**
     * Find the first bar multiple where pixelSpacing >= minPixels.
     * Returns the bar multiple count (1, 2, 4, ...), or the max as fallback.
     */
    static int findBarMultiple(double zoom, double barLengthBeats, int minPixels) {
        for (int p = 0; p <= maxBarPow; p++) {
            int mult = 1 << p;
            double pixelSpacing = zoom * barLengthBeats * mult;
            if (static_cast<int>(pixelSpacing) >= minPixels) {
                return mult;
            }
        }
        return 1 << maxBarPow;
    }

    /** A span of quarter-note beats as a whole-note fraction: 0.8 beats is 1/5. */
    static std::pair<int, int> noteFraction(double beats) {
        for (int den = 1; den <= 1024; ++den) {
            const double num = beats * den / 4.0;
            if (num >= 1.0 - 1.0e-6 && std::abs(num - std::round(num)) < 1.0e-6)
                return {static_cast<int>(std::round(num)), den};
        }
        return {1, std::max(1, static_cast<int>(std::round(4.0 / beats)))};
    }

    /** Set 1 Here (#3651) takes a clip edge drawn within this many pixels of the click. */
    static constexpr double beatOneEdgeCatchPixels = 8.0;

    /** The index of the nearest of @p edges within beatOneEdgeCatchPixels of @p position, or -1. */
    static int beatOneEdge(double position, std::initializer_list<double> edges,
                           double pixelsPerUnit) {
        int best = -1;
        double bestPixels = beatOneEdgeCatchPixels;
        int index = 0;
        for (const double edge : edges) {
            const double pixels = std::abs(edge - position) * pixelsPerUnit;
            if (pixels <= bestPixels) {
                best = index;
                bestPixels = pixels;
            }
            ++index;
        }
        return best;
    }

    /** Set 1 Here's position: the edge beatOneEdge catches, otherwise @p snapped. */
    static double beatOneAt(double position, double snapped, std::initializer_list<double> edges,
                            double pixelsPerUnit) {
        const int edge = beatOneEdge(position, edges, pixelsPerUnit);
        return edge < 0 ? snapped : *(edges.begin() + edge);
    }

    // ===== Grid alignment and classification utilities =====

    /** Check if grid interval evenly divides bars (or spans multiple bars). */
    static bool gridAlignsWithBars(double intervalBeats, double barLengthBeats) {
        double barMod = std::fmod(barLengthBeats, intervalBeats);
        return intervalBeats >= barLengthBeats || barMod < 0.001 ||
               barMod > (intervalBeats - 0.001);
    }

    /** Check if grid interval evenly divides the signature's beat (or spans several). */
    static bool gridAlignsWithBeats(double intervalBeats, double beatLength = 1.0) {
        double beatMod = std::fmod(beatLength, intervalBeats);
        return intervalBeats >= beatLength || beatMod < 0.001 || beatMod > (intervalBeats - 0.001);
    }

    /** Result of classifying a beat position within the bar/beat hierarchy. */
    struct BeatClassification {
        bool isBar;
        bool isBeat;
    };

    /**
     * @brief Classify a beat position as bar start, beat start, or subdivision.
     *
     * @p tolerance must stay under half the grid step, or the lines next to a bar read as bars.
     */
    static BeatClassification classifyBeatPosition(double beatPosition, double barLengthBeats,
                                                   double beatLength = 1.0,
                                                   double tolerance = 0.001) {
        double barRemainder = std::fmod(beatPosition, barLengthBeats);
        bool isBar = barRemainder < tolerance || barRemainder > (barLengthBeats - tolerance);
        double beatRemainder = std::fmod(beatPosition, beatLength);
        bool isBeat =
            isBar || beatRemainder < tolerance || beatRemainder > (beatLength - tolerance);
        return {isBar, isBeat};
    }

    /** @brief The classification tolerance for a grid @p intervalBeats apart. */
    static double toleranceFor(double intervalBeats) {
        return std::min(0.001, intervalBeats * 0.25);
    }

    /**
     * Compute grid interval in beats, respecting auto/manual mode.
     * Returns the interval in beats (e.g. 0.5 for 1/8, 4.0 for 1 bar in 4/4).
     */
    static double computeGridInterval(const GridQuantize& gridQuantize, double zoom,
                                      double barLengthBeats, double beatLength,
                                      int minPixelSpacing) {
        if (!gridQuantize.autoGrid) {
            return gridQuantize.toBeatFraction();
        }
        double frac = findBeatSubdivision(zoom, beatLength, minPixelSpacing);
        if (frac > 0) {
            return frac;
        }
        int mult = findBarMultiple(zoom, barLengthBeats, minPixelSpacing);
        return barLengthBeats * mult;
    }

    /** @brief The grid interval inside one section of the time signature map. */
    static double computeGridInterval(const GridQuantize& gridQuantize, double zoom,
                                      const TimeSignatureSection& section, int minPixelSpacing) {
        return computeGridInterval(gridQuantize, zoom, section.barLength(), section.beatLength(),
                                   minPixelSpacing);
    }

    /** @brief The drawn grid line nearest to @p beat, the later of two as near. */
    static double nearestGridLine(const TimeSignatureMap& signatures,
                                  const GridQuantize& gridQuantize, double zoom,
                                  int minPixelSpacing, double beat) {
        const auto cell = gridCell(signatures, gridQuantize, zoom, minPixelSpacing, beat);
        return beat - cell.getStart() < cell.getEnd() - beat ? cell.getStart() : cell.getEnd();
    }

    /** @brief The drawn grid lines around @p beat; it starts the cell when it is on one. */
    static juce::Range<double> gridCell(const TimeSignatureMap& signatures,
                                        const GridQuantize& gridQuantize, double zoom,
                                        int minPixelSpacing, double beat) {
        const auto& sections = signatures.sections();
        const auto here = static_cast<std::size_t>(&signatures.at(beat) - sections.data());
        const auto intervalOf = [&](const TimeSignatureSection& section) {
            return computeGridInterval(gridQuantize, zoom, section, minPixelSpacing);
        };
        constexpr double epsilon = 1.0e-9;
        if (intervalOf(sections[here]) <= 0.0)
            return {beat, beat};

        // A section may be shorter than its grid step, so either neighbour can be further off.
        double before = -std::numeric_limits<double>::infinity();
        for (std::size_t i = here + 1; i-- > 0;) {
            const auto& section = sections[i];
            const double interval = intervalOf(section);
            const double origin = section.gridOrigin(interval);
            const double limit = i == here ? beat : section.endBeat - epsilon * interval;
            const double line = origin + std::floor((limit - origin) / interval) * interval;
            if (i == 0 || line >= origin) {
                before = line;
                break;
            }
        }
        double after = std::numeric_limits<double>::infinity();
        for (std::size_t i = here; i < sections.size(); ++i) {
            const auto& section = sections[i];
            const double interval = intervalOf(section);
            const double origin = section.gridOrigin(interval);
            const double line =
                i == here && (i == 0 || beat >= origin)
                    ? origin + (std::floor((beat - origin) / interval) + 1.0) * interval
                    : origin;
            if (line < section.endBeat - epsilon * interval) {
                after = line;
                break;
            }
        }
        return {before, after};
    }
};

/**
 * @brief Beats to x on a viewport-wide arrangement surface, in double (#3569).
 *
 * A surface as wide as the whole timeline cannot hold sample-level zoom: JUCE draws and
 * hit-tests in local float coordinates, which lose whole pixels above 2^24.
 */
struct HorizontalMapping {
    /// How far a pixel column may sit outside the surface before beatToPixel clamps it.
    static constexpr int offscreenMargin = 4096;

    double pixelsPerBeat = 10.0;
    double scrollX = 0.0;  ///< Whole content pixels left of the surface's x = 0.
    int leftPadding = LayoutConfig::TIMELINE_LEFT_PADDING;

    double beatToX(double beats) const {
        return beats * pixelsPerBeat + leftPadding - scrollX;
    }

    double xToBeat(double x) const {
        return pixelsPerBeat > 0.0 ? (x + scrollX - leftPadding) / pixelsPerBeat : 0.0;
    }

    /** @brief Where the scrollable content ends on a surface @p width wide (at least 1.5 widths).
     */
    double contentRightX(double timelineLengthBeats, int width) const {
        const double contentWidth =
            std::max(std::round(timelineLengthBeats * pixelsPerBeat) + leftPadding, width * 1.5);
        return contentWidth - scrollX;
    }

    /**
     * @brief The pixel column of @p beats on a surface @p width wide.
     *
     * Rounds the content position before the scroll so a column does not move as the view
     * scrolls, and clamps to the margin so a far off-screen beat stays in int range.
     */
    int beatToPixel(double beats, int width) const {
        return static_cast<int>(juce::jlimit(static_cast<double>(-offscreenMargin),
                                             static_cast<double>(width + offscreenMargin),
                                             column(beats)));
    }

    /** @brief The column of @p beats for a child's bounds, which keep their true extent. */
    int beatToBoundsX(double beats) const {
        constexpr double limit = (1 << 30) - 1;  // two edges still subtract inside int
        return static_cast<int>(juce::jlimit(-limit, limit, column(beats)));
    }

    /** @brief The unclamped column of @p beats, rounded before the scroll. */
    double column(double beats) const {
        return std::floor(beats * pixelsPerBeat + 0.5) + leftPadding - scrollX;
    }
};

/**
 * @brief Zoom state for the timeline
 */
struct ZoomState {
    static constexpr double kMinVerticalZoom = 0.5;
    static constexpr double kMaxVerticalZoom = 3.0;

    double horizontalZoom = 10.0;  // Pixels per beat
    double verticalZoom = 1.0;     // Track height multiplier
    double scrollX = 0.0;          // Horizontal scroll in whole content pixels
    int scrollY = 0;               // Vertical scroll position in pixels
    int viewportWidth = 800;       // Current viewport width
    int viewportHeight = 600;      // Current viewport height
};

/**
 * @brief Playhead state (Bitwig-style dual playhead)
 *
 * - editPositionBeats: Where the triangle sits (stationary during playback)
 * - playbackPositionBeats: Where playback currently is (moving cursor)
 *
 * When playback stops, playbackPosition resets to editPosition.
 */
struct PlayheadState {
    double editPosition = 0.0;           // Triangle position in seconds (derived from beats)
    double editPositionBeats = 0.0;      // Triangle position in beats (authoritative)
    double playbackPosition = 0.0;       // Moving cursor position in seconds (derived from beats)
    double playbackPositionBeats = 0.0;  // Moving cursor position in beats (authoritative)
    bool isPlaying = false;              // Is transport playing
    bool isRecording = false;            // Is transport recording

    // Get the "current" position (playback when playing, edit otherwise)
    double getCurrentPosition() const {
        return isPlaying ? playbackPosition : editPosition;
    }

    double getCurrentPositionBeats() const {
        return isPlaying ? playbackPositionBeats : editPositionBeats;
    }

    // For backwards compatibility - returns the effective playhead position
    double getPosition() const {
        return getCurrentPosition();
    }
};

/**
 * @brief Time selection state (temporary range highlight)
 *
 * Supports per-track selection via trackIndices set.
 * Empty trackIndices = all tracks selected (backward compatible).
 */
struct TimeSelection {
    double startTime = -1.0;      // Time in seconds (derived from beats)
    double endTime = -1.0;        // Time in seconds (derived from beats)
    double startBeats = -1.0;     // Position in beats (authoritative)
    double endBeats = -1.0;       // Position in beats (authoritative)
    std::set<int> trackIndices;   // Empty = all tracks
    bool visuallyHidden = false;  // When true, selection is hidden visually but data remains
    bool automationOnly = false;  // Selection was made on automation lanes, not clip lanes
    std::set<AutomationLaneId> automationLaneIds;

    bool isActive() const {
        return startBeats >= 0.0 && endBeats > startBeats;
    }
    bool isVisuallyActive() const {
        return isActive() && !visuallyHidden;
    }
    bool isAllTracks() const {
        return trackIndices.empty();
    }
    bool includesTrack(int trackIndex) const {
        return trackIndices.empty() || trackIndices.count(trackIndex) > 0;
    }
    void clear() {
        startTime = -1.0;
        endTime = -1.0;
        startBeats = -1.0;
        endBeats = -1.0;
        trackIndices.clear();
        visuallyHidden = false;
        automationOnly = false;
        automationLaneIds.clear();
    }
    void hideVisually() {
        visuallyHidden = true;
    }
    void showVisually() {
        visuallyHidden = false;
    }
    double getDuration() const {
        return isActive() ? (endTime - startTime) : 0.0;
    }

    double getDurationBeats() const {
        return isActive() ? (endBeats - startBeats) : 0.0;
    }

    void setFromBeats(double start, double end, double bpm) {
        if (start > end)
            std::swap(start, end);
        startBeats = juce::jmax(0.0, start);
        endBeats = juce::jmax(startBeats, end);
        const double validBpm = clampBpm(bpm);
        startTime = startBeats * 60.0 / validBpm;
        endTime = endBeats * 60.0 / validBpm;
    }
};

/**
 * @brief Loop region state (persistent loop markers)
 */
struct LoopRegion {
    double startTime = -1.0;   // Time in seconds (derived from beats)
    double endTime = -1.0;     // Time in seconds (derived from beats)
    double startBeats = -1.0;  // Position in beats (authoritative)
    double endBeats = -1.0;    // Position in beats (authoritative)
    bool enabled = false;

    bool isValid() const {
        return startBeats >= 0.0 && endBeats > startBeats;
    }
    void clear() {
        startTime = -1.0;
        endTime = -1.0;
        startBeats = -1.0;
        endBeats = -1.0;
        enabled = false;
    }
    double getDuration() const {
        return isValid() ? (endTime - startTime) : 0.0;
    }

    double getDurationBeats() const {
        return isValid() ? (endBeats - startBeats) : 0.0;
    }

    void setFromBeats(double start, double end, double bpm) {
        if (start > end)
            std::swap(start, end);
        startBeats = juce::jmax(0.0, start);
        endBeats = juce::jmax(startBeats, end);
        const double validBpm = clampBpm(bpm);
        startTime = startBeats * 60.0 / validBpm;
        endTime = endBeats * 60.0 / validBpm;
    }
};

/**
 * @brief Punch in/out region state (independent markers for punch recording)
 */
struct PunchRegion {
    double startTime = -1.0;   // Time in seconds (derived from beats)
    double endTime = -1.0;     // Time in seconds (derived from beats)
    double startBeats = -1.0;  // Position in beats (authoritative)
    double endBeats = -1.0;    // Position in beats (authoritative)
    bool punchInEnabled = false;
    bool punchOutEnabled = false;

    bool isValid() const {
        return startBeats >= 0.0 && endBeats > startBeats;
    }
    bool isEnabled() const {
        return punchInEnabled || punchOutEnabled;
    }
    void clear() {
        startTime = -1.0;
        endTime = -1.0;
        startBeats = -1.0;
        endBeats = -1.0;
        punchInEnabled = false;
        punchOutEnabled = false;
    }
    double getDuration() const {
        return isValid() ? (endTime - startTime) : 0.0;
    }

    double getDurationBeats() const {
        return isValid() ? (endBeats - startBeats) : 0.0;
    }

    void setFromBeats(double start, double end, double bpm) {
        if (start > end)
            std::swap(start, end);
        startBeats = juce::jmax(0.0, start);
        endBeats = juce::jmax(startBeats, end);
        const double validBpm = clampBpm(bpm);
        startTime = startBeats * 60.0 / validBpm;
        endTime = endBeats * 60.0 / validBpm;
    }

    bool operator==(const PunchRegion&) const = default;
};

/**
 * @brief Tempo and time signature state
 */
struct TempoState {
    double bpm = DEFAULT_BPM;
    int timeSignatureNumerator = DEFAULT_TIME_SIGNATURE_NUMERATOR;
    int timeSignatureDenominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;
    /// Changes after bar 1. The numerator and denominator above, and the bar lengths they give,
    /// are bar 1's; a bar further along is timeSignatures()' to say.
    std::vector<ProjectTimeSignatureChange> timeSignatureChanges;
    int movingChangeBar = 0;  ///< The change being dragged along the ruler, by bar; 0 for none.

    // Helper methods
    TimeSignatureMap timeSignatures() const {
        return TimeSignatureMap(timeSignatureNumerator, timeSignatureDenominator,
                                timeSignatureChanges);
    }
    /// The length of the bar @p beat falls in.
    double barLengthAt(double beat) const {
        return timeSignatures().at(beat).barLength();
    }
    double getSecondsPerBeat() const {
        return 60.0 / bpm;
    }
    double beatsPerBar() const {
        return magda::beatsPerBar(timeSignatureNumerator, timeSignatureDenominator);
    }
    double signatureBeatLength() const {
        return magda::signatureBeatLength(timeSignatureDenominator);
    }
    double getSecondsPerBar() const {
        return getSecondsPerBeat() * beatsPerBar();
    }
    double barsToTime(double bars) const {
        double totalBeats = bars * beatsPerBar();
        return totalBeats * getSecondsPerBeat();
    }
};

/**
 * @brief Display configuration
 */
struct DisplayConfig {
    TimeDisplayMode timeDisplayMode = TimeDisplayMode::BarsBeats;
    bool snapEnabled = true;
    bool arrangementLocked = true;
    GridQuantize gridQuantize;
};

/**
 * @brief Arrangement section
 */
struct ArrangementSection {
    double startTime;   // seconds cache derived from beats
    double endTime;     // seconds cache derived from beats
    double startBeats;  // authoritative beat position
    double endBeats;    // authoritative beat position
    juce::String name;
    juce::Colour colour;

    ArrangementSection(double startBeatsIn = 0.0, double endBeatsIn = 0.0,
                       juce::String sectionName = "Section",
                       juce::Colour sectionColour = juce::Colours::blue)
        : startTime(startBeatsIn * 60.0 / DEFAULT_BPM),
          endTime(endBeatsIn * 60.0 / DEFAULT_BPM),
          startBeats(startBeatsIn),
          endBeats(endBeatsIn),
          name(std::move(sectionName)),
          colour(sectionColour) {}

    double getDuration() const {
        return endTime - startTime;
    }

    double getDurationBeats() const {
        return endBeats - startBeats;
    }

    void setFromBeats(double start, double end, double bpm) {
        if (start > end)
            std::swap(start, end);
        startBeats = juce::jmax(0.0, start);
        endBeats = juce::jmax(startBeats, end);
        const double validBpm = clampBpm(bpm);
        startTime = startBeats * 60.0 / validBpm;
        endTime = endBeats * 60.0 / validBpm;
    }
};

/**
 * @brief Named timeline marker
 */
struct TimelineMarker {
    int id = 0;
    double positionTime = 0.0;   // seconds cache derived from beats
    double positionBeats = 0.0;  // authoritative beat position
    juce::String name;
    juce::Colour colour;

    TimelineMarker(int markerId = 0, double beats = 0.0, juce::String markerName = "Marker",
                   juce::Colour markerColour = juce::Colour(0xFF9E9E9E))
        : id(markerId), positionBeats(beats), name(std::move(markerName)), colour(markerColour) {
        positionTime = beats * 60.0 / DEFAULT_BPM;
    }

    void setFromBeats(double beats, double bpm) {
        positionBeats = juce::jmax(0.0, beats);
        positionTime = positionBeats * 60.0 / clampBpm(bpm);
    }
};

/**
 * @brief Complete timeline data snapshot - the single source of truth
 *
 * This struct holds ALL timeline-related state. Components read this snapshot
 * and dispatch events to TimelineController for modifications. Beat fields are
 * authoritative; seconds fields are derived caches for engine/legacy boundaries.
 */
struct TimelineState {
    static constexpr double MIN_ZOOM_RIGHT_LABEL_GUTTER = 70.0;

    // Core timeline properties
    double timelineLength = 300.0;  // Total length in seconds
    double timelineLengthBeats =
        300.0 * DEFAULT_BPM / 60.0;  // Total length in beats (authoritative for UI)

    // Edit cursor - separate from playhead, used for split/edit operations
    // Set by clicking in lower track zone, independent of playback position
    double editCursorPosition = -1.0;  // seconds cache derived from editCursorBeats
    double editCursorBeats = -1.0;     // beat position, -1 means not set/hidden

    // Sub-states
    ZoomState zoom;
    PlayheadState playhead;
    TimeSelection selection;
    LoopRegion loop;
    PunchRegion punch;
    TempoState tempo;
    DisplayConfig display;

    // Arrangement sections
    std::vector<ArrangementSection> sections;
    int selectedSectionIndex = -1;

    // Named timeline markers
    std::vector<TimelineMarker> markers;
    int selectedMarkerId = 0;
    int nextMarkerId = 1;

    // Layout constant — use LayoutConfig::TIMELINE_LEFT_PADDING directly

    // Position-aware beats<->seconds facade (engine's tempo sequence). Injected
    // by TimelineController; not owned. Null before injection / in headless
    // contexts, in which case conversions fall back to the constant-tempo
    // formula below. Walks the tempo curve, so it is correct under a varying
    // tempo where `beats * 60 / bpm` would drift.
    const TempoMap* tempoMap = nullptr;

    // ===== Beat/time conversion helpers =====

    /** Convert seconds to beats (position-aware via the tempo facade). */
    double secondsToBeats(double seconds) const {
        if (tempoMap)
            return tempoMap->timeToBeat(seconds);
        return seconds * tempo.bpm / 60.0;
    }

    /** Convert beats to seconds (position-aware via the tempo facade). */
    double beatsToSeconds(double beats) const {
        if (tempoMap)
            return tempoMap->beatToTime(beats);
        return beats * 60.0 / tempo.bpm;
    }

    // ===== Coordinate conversion helpers =====
    // horizontalZoom is in pixels per beat.

    /**
     * Convert a time duration to pixels (zoom-dependent, no padding)
     */
    int timeDurationToPixels(double duration) const {
        double beats = secondsToBeats(duration);
        return static_cast<int>(std::round(beats * zoom.horizontalZoom));
    }

    /** @brief True when the grid's lines are seconds: an auto grid in the seconds display. */
    bool usesSecondsGrid() const {
        return display.timeDisplayMode == TimeDisplayMode::Seconds && display.gridQuantize.autoGrid;
    }

    /** @brief Snaps a beat position to the grid; only a seconds grid goes through seconds. */
    double snapBeatsToGrid(double beats) const {
        if (!display.snapEnabled)
            return beats;
        if (usesSecondsGrid())
            return secondsToBeats(snapToSecondsGrid(beatsToSeconds(beats)));
        return GridConstants::nearestGridLine(tempo.timeSignatures(), display.gridQuantize,
                                              zoom.horizontalZoom, 50, beats);
    }

    /**
     * Get snap interval as a beat fraction (for beat-domain snapping) in the bar at @p atBeat
     */
    double getSnapBeatFraction(double atBeat = 0.0) const {
        return GridConstants::computeGridInterval(display.gridQuantize, zoom.horizontalZoom,
                                                  tempo.timeSignatures().at(atBeat), 50);
    }

    /** @brief The beat grid's cell at @p beat, cut short where a time signature change ends it. */
    juce::Range<double> gridCellAt(double beat) const {
        // A snapped beat can sit a rounding error early.
        const double tolerance = 1.0e-7 * getSnapBeatFraction(beat);
        return GridConstants::gridCell(tempo.timeSignatures(), display.gridQuantize,
                                       zoom.horizontalZoom, 50, beat + tolerance);
    }

    double getSnapInterval() const {
        // If grid override is active, return the fixed interval
        if (!display.gridQuantize.autoGrid) {
            double beatFraction = display.gridQuantize.toBeatFraction();
            return tempo.getSecondsPerBeat() * beatFraction;
        }

        const int minPixelSpacing = 50;  // From LayoutConfig

        if (display.timeDisplayMode == TimeDisplayMode::Seconds) {
            const double intervals[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1,  0.2, 0.25,
                                        0.5,   1.0,   2.0,   5.0,  10.0, 15.0, 30.0, 60.0};
            for (double interval : intervals) {
                if (timeDurationToPixels(interval) >= minPixelSpacing) {
                    return interval;
                }
            }
            return 1.0;
        } else {
            // BarsBeats: zoom is ppb, find first power-of-2 beat fraction that fits
            double frac = GridConstants::findBeatSubdivision(
                zoom.horizontalZoom, tempo.signatureBeatLength(), minPixelSpacing);
            if (frac > 0) {
                return tempo.getSecondsPerBeat() * frac;
            }
            // Fall back to bar multiples
            int mult = GridConstants::findBarMultiple(zoom.horizontalZoom, tempo.beatsPerBar(),
                                                      minPixelSpacing);
            return tempo.getSecondsPerBar() * mult;
        }
    }

    /** @brief Rounds @p time to the seconds grid's step. */
    double snapToSecondsGrid(double time) const {
        const double interval = getSnapInterval();
        return interval > 0 ? std::round(time / interval) * interval : time;
    }

    /**
     * Format a time position for display
     */
    juce::String formatTimePosition(double timeInSeconds) const {
        if (display.timeDisplayMode == TimeDisplayMode::Seconds) {
            if (timeInSeconds < 10.0) {
                return juce::String(timeInSeconds, 1) + "s";
            } else if (timeInSeconds < 60.0) {
                return juce::String(timeInSeconds, 0) + "s";
            } else {
                int minutes = static_cast<int>(timeInSeconds) / 60;
                int seconds = static_cast<int>(timeInSeconds) % 60;
                return juce::String(minutes) + ":" + juce::String(seconds).paddedLeft('0', 2);
            }
        } else {
            double beatsPerSecond = tempo.bpm / 60.0;
            double totalBeats = timeInSeconds * beatsPerSecond;

            const double barBeats = tempo.beatsPerBar();
            const double sigBeat = tempo.signatureBeatLength();
            int bar = static_cast<int>(totalBeats / barBeats) + 1;
            int beatInBar = static_cast<int>(std::fmod(totalBeats, barBeats) / sigBeat) + 1;
            double beatFraction = std::fmod(totalBeats, sigBeat) / sigBeat;
            int subdivision = static_cast<int>(beatFraction * 4) + 1;

            return juce::String(bar) + "." + juce::String(beatInBar) + "." +
                   juce::String(subdivision);
        }
    }

    /**
     * Calculate maximum scroll position
     */
    double getMaxScrollX() const {
        const double timelineWidth = std::round(timelineLengthBeats * zoom.horizontalZoom) +
                                     LayoutConfig::TIMELINE_LEFT_PADDING;
        return juce::jmax(0.0, timelineWidth - zoom.viewportWidth);
    }

    /** @brief The beat mapping every viewport-wide arrangement surface draws with. */
    HorizontalMapping horizontalMapping() const {
        return {zoom.horizontalZoom, zoom.scrollX, LayoutConfig::TIMELINE_LEFT_PADDING};
    }

    /**
     * Calculate minimum zoom level (ppb) to fit timeline in viewport
     */
    double getMinZoom() const {
        if (timelineLengthBeats > 0 && zoom.viewportWidth > 0) {
            const double availableWidth = juce::jmax(
                1.0, static_cast<double>(zoom.viewportWidth - LayoutConfig::TIMELINE_LEFT_PADDING) -
                         MIN_ZOOM_RIGHT_LABEL_GUTTER);
            return availableWidth / timelineLengthBeats;
        }
        return 0.01;
    }
};

}  // namespace magda
