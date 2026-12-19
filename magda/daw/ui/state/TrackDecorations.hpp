// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file TrackDecorations.hpp
 * @brief Marks extensions put on tracks: an edge, a badge, tooltip lines, a lock and a
 *        short highlight (#3674).
 *
 * Message thread only. Decorations are keyed by track id, so a rename or move keeps them and a
 * deletion drops them. A change broadcasts; with nothing set the headers and strips are unchanged.
 */
#pragma once

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <map>
#include <optional>
#include <vector>

#include "core/TrackManager.hpp"
#include "core/TypeIds.hpp"

namespace magda {

/** @brief A small mark in a track's name row. */
struct TrackBadge {
    /// One or two letters, shown when there is no icon.
    juce::String text;
    /// A glyph drawn in black or currentColor, tinted for the badge.
    juce::String iconSvg;
    juce::Colour colour;
};

/** @brief What one source shows on one track. */
struct TrackDecoration {
    std::optional<juce::Colour> edge;
    std::optional<TrackBadge> badge;
    juce::StringArray tooltipLines;
    /// Shows a lock and makes the track's controls read-only.
    bool locked = false;
};

/** @brief The decorations set on tracks, one per source and track. */
class TrackDecorations : public juce::ChangeBroadcaster, private TrackManagerListener {
  public:
    static constexpr double kHighlightMs = 1000.0;

    static TrackDecorations& getInstance();
    ~TrackDecorations() override;

    /** @brief Sets @p source's decoration on @p track, replacing its last one. */
    void set(const juce::String& source, TrackId track, TrackDecoration decoration);
    void clear(const juce::String& source, TrackId track);
    /** @brief Clears every decoration @p source set, e.g. when its extension shuts down. */
    void clearSource(const juce::String& source);

    /** @brief The decorations on @p track, in source id order. */
    std::vector<TrackDecoration> on(TrackId track) const;
    bool isLocked(TrackId track) const;
    juce::StringArray tooltipLines(TrackId track) const;

    /** @brief Glows @p track in @p colour, fading out over kHighlightMs from @p nowMs. */
    void highlight(TrackId track, juce::Colour colour,
                   double nowMs = juce::Time::getMillisecondCounterHiRes());
    /** @brief The glow at @p nowMs, its alpha faded; none once it has gone. */
    std::optional<juce::Colour> highlightAt(TrackId track, double nowMs) const;
    bool anyHighlightAt(double nowMs) const;

  private:
    TrackDecorations();
    void tracksChanged() override;

    struct Highlight {
        juce::Colour colour;
        double startMs = 0.0;
    };
    std::map<TrackId, std::map<juce::String, TrackDecoration>> decorations_;
    std::map<TrackId, Highlight> highlights_;
};

}  // namespace magda
