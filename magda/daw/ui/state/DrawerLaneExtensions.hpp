// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file DrawerLaneExtensions.hpp
 * @brief Lanes extensions add to the piano roll's drawer (#3639).
 *
 * Message thread only. A registered lane is offered in the drawer's "+" menu with the CC lanes and
 * stacks with them once added. Its data lives in the clip (ClipInfo::extensionLanes and
 * MidiNote::extensionData), edited through core/ExtensionLaneEdits.
 */
#pragma once

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "core/ClipTypes.hpp"

namespace magda {

/** @brief What the drawer shows a lane: the clip, the zoom, the scroll and the grid. */
struct DrawerLaneView {
    ClipId clipId = INVALID_CLIP_ID;
    double pixelsPerBeat = 50.0;
    int scrollOffsetX = 0;
    int leftPadding = 0;
    /// The editor's grid step, for snapping.
    double gridBeats = 0.25;
    /// Added to a content beat to give the beat the editor draws it at.
    double displayOffsetBeats = 0.0;
    double clipLengthBeats = 0.0;
    double loopOffsetBeats = 0.0;
    double loopLengthBeats = 0.0;
    bool loopEnabled = false;

    /// The lane's x for a beat in the clip's content.
    double xForBeat(double contentBeat) const {
        return (contentBeat + displayOffsetBeats) * pixelsPerBeat + leftPadding - scrollOffsetX;
    }
    double beatAtX(double x) const {
        return (x + scrollOffsetX - leftPadding) / pixelsPerBeat - displayOffsetBeats;
    }
    /// The content beats a lane @p width pixels wide shows.
    std::pair<double, double> visibleBeats(int width) const {
        return {beatAtX(0.0), beatAtX(width)};
    }
};

/** @brief The component an extension's lane draws and edits in. */
class DrawerLaneComponent : public juce::Component {
  public:
    /// On any change of clip, zoom, scroll or grid, and when the clip's data changes.
    virtual void setView(const DrawerLaneView& view) = 0;

    /// What the box under the lane's name says; empty for no box.
    virtual juce::String headerText() const {
        return {};
    }
    virtual juce::String headerTooltip() const {
        return {};
    }
    /// A click on that box, which is @p area on screen.
    virtual void headerClicked(juce::Rectangle<int> area) {
        juce::ignoreUnused(area);
    }
};

/** @brief A lane an extension adds to the drawer. */
struct DrawerLane {
    juce::String name;
    /// A glyph drawn in black or currentColor; the drawer tints it like its lane names.
    juce::String iconSvg;
    std::function<std::unique_ptr<DrawerLaneComponent>()> create;
};

/** @brief The registered drawer lanes, in the order they were first added. */
class DrawerLaneExtensions : public juce::ChangeBroadcaster {
  public:
    static DrawerLaneExtensions& getInstance();

    /** @brief Adds the lane at the end, or replaces the one registered as @p id in its place. */
    void addLane(const juce::String& id, DrawerLane lane);
    /** @brief Closes the lane wherever it is open; its data stays in the clips. */
    void removeLane(const juce::String& id);

    struct Source {
        juce::String id;
        DrawerLane lane;
    };
    const std::vector<Source>& lanes() const {
        return lanes_;
    }
    const DrawerLane* find(const juce::String& id) const;

  private:
    std::vector<Source> lanes_;
};

}  // namespace magda
