// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ModeContent.hpp
 * @brief Content a view mode shows in place of the arrangement's track headers and lanes.
 *
 * The ruler, markers, grid, playhead and the side and bottom panels stay; only the track area
 * is replaced, and the inspector can take a section of the mode's own (#3592). Registered by
 * extensions (#3077); a mode with nothing registered is unchanged.
 */
#pragma once

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <memory>

#include "core/ViewModeState.hpp"

namespace magda {

class TimelineController;

/** @brief What a mode's content is built against. */
struct ModeContentContext {
    TimelineController& timeline;
};

/** @brief The component a mode shows; told where the header column and the lanes fall inside it. */
class ModeContentComponent : public juce::Component {
  public:
    /** @brief Local rectangles: lane x lines up with the ruler, so draw time from @p lanes' left.
     */
    virtual void setTrackAreaLayout(juce::Rectangle<int> headers, juce::Rectangle<int> lanes) {
        juce::ignoreUnused(headers, lanes);
    }

    /** @brief A track height preset was chosen; content with rows of its own may take it. */
    virtual void setRowHeight(int height) {
        juce::ignoreUnused(height);
    }
};

/** @brief A registered mode: its footer entry and the component that fills the track area. */
struct ModeContent {
    /// Footer entry for the mode, beside Live / Arrange / Mix; no icon, no entry.
    juce::String label;
    juce::String iconSvg;
    juce::Colour accent;
    /// The footer's way out of an exclusive mode; a text button when empty.
    juce::String exitIconSvg;
    /// Entered and left explicitly; see ViewModeController::setExclusive().
    bool exclusive = false;
    /// Called the first time the mode is shown in a MainView, which then owns the component.
    std::function<std::unique_ptr<ModeContentComponent>(ModeContentContext&)> create;
    /// The mode's section of the inspector, made while the mode is current; it keeps its own
    /// height.
    std::function<std::unique_ptr<juce::Component>()> createInspector;
    /// The section takes the place of the selection's inspector rather than sitting above it.
    bool inspectorReplacesSelection = false;
};

/** @brief The registered mode contents. Message thread only; broadcasts when one is added. */
class ModeContentRegistry : public juce::ChangeBroadcaster {
  public:
    static ModeContentRegistry& getInstance();

    void add(ViewMode mode, ModeContent content);
    void remove(ViewMode mode);
    const ModeContent* find(ViewMode mode) const;
    const std::map<ViewMode, ModeContent>& all() const {
        return contents_;
    }
    /// Changes with every add or remove for @p mode, so a registration made again is rebuilt.
    int serial(ViewMode mode) const;

  private:
    std::map<ViewMode, ModeContent> contents_;
    std::map<ViewMode, int> serials_;
};

/** @brief The content a MainView shows: made from the registry, dropped when its mode leaves. */
class ModeContentSlot {
  public:
    /** @brief Makes or drops the content for @p mode; true when a new component was made. */
    bool update(ViewMode mode, ModeContentContext& context);

    ModeContentComponent* get() const {
        return content_.get();
    }

    /** @brief Passes a chosen track height preset to the content, when there is one. */
    void setRowHeight(int height);

  private:
    std::unique_ptr<ModeContentComponent> content_;
    ViewMode mode_ = ViewMode::Arrange;
    int serial_ = 0;
};

/** @brief A mode's inspector section: made while its mode is current, dropped when it leaves. */
class ModeInspectorSlot {
  public:
    /** @brief Makes or drops the section for @p mode; true when the section changed. */
    bool update(ViewMode mode);

    juce::Component* get() const {
        return section_.get();
    }
    bool replacesSelection() const {
        return section_ != nullptr && replacesSelection_;
    }

  private:
    std::unique_ptr<juce::Component> section_;
    ViewMode mode_ = ViewMode::Arrange;
    int serial_ = 0;
    bool replacesSelection_ = false;
};

}  // namespace magda
