// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ModeContent.hpp
 * @brief Content a view mode shows in place of the arrangement's track headers and lanes.
 *
 * The ruler, markers, grid, playhead and the side and bottom panels stay; only the track area
 * is replaced. The inspector can take a section of the mode's own (#3592, #3602), and the corner
 * above the track headers its controls (#3610). Registered by extensions (#3077); a mode with
 * nothing registered is unchanged.
 */
#pragma once

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <utility>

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

/** @brief A button in the corner above the track headers, which a mode can hide. */
enum class CornerButton {
    EditTool,
    ZoomToFit,
    ZoomToSelection,
    ZoomToLoop,
    MarkerLane,
    SecondsRuler,
    IO,
    AddTrack,
    ShowMaster,
    TrackHeights,
};

/** @brief Where a mode's inspector section sits against the selection's inspector. */
enum class InspectorPlacement {
    AboveSelection,
    BelowSelection,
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
    /// The section takes the place of the selection's inspector; this wins over the placement.
    bool inspectorReplacesSelection = false;
    InspectorPlacement inspectorPlacement = InspectorPlacement::AboveSelection;
    /// The corner buttons hidden while the mode is current.
    std::set<CornerButton> hiddenCornerButtons;
    /// The hidden buttons' shortcuts stop too; otherwise they stay active.
    bool hideCornerShortcuts = false;
    /// The mode's controls in the corner, made while the mode is current. They get the corner's
    /// width left after the kept buttons, up to the width they are made with.
    std::function<std::unique_ptr<juce::Component>()> createCornerControls;
};

/** @brief Whether @p button shows in the corner while @p mode is current. */
bool cornerButtonShown(ViewMode mode, CornerButton button);

/** @brief Whether the shortcuts of @p button act while @p mode is current. */
bool cornerShortcutActive(ViewMode mode, CornerButton button);

/** @brief Where a mode's section and the selection's inspector fall in the inspector's stack. */
struct InspectorStack {
    juce::Rectangle<int> section;
    juce::Rectangle<int> inspector;
    int height = 0;
};

/**
 * @brief Stacks a section @p sectionHeight high with an inspector that prefers
 * @p inspectorHeight, in a view @p width by @p viewHeight.
 *
 * Above, the inspector fills the rest of the view; below, it keeps its preferred height and the
 * section follows it. Without an inspector, pass @p hasInspector false.
 */
InspectorStack stackInspector(InspectorPlacement placement, bool hasInspector, int width,
                              int viewHeight, int sectionHeight, int inspectorHeight);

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

/** @brief A component a mode adds: made while its mode is current, dropped when it leaves. */
class ModePartSlot {
  public:
    using Factory = std::function<std::unique_ptr<juce::Component>()> ModeContent::*;
    explicit ModePartSlot(Factory factory) : factory_(factory) {}
    virtual ~ModePartSlot() = default;

    /** @brief Makes or drops the part for @p mode; true when the part changed. */
    bool update(ViewMode mode);
    /** @brief Drops the part, which the next update() makes again; true when there was one. */
    bool clear() {
        return std::exchange(part_, nullptr) != nullptr;
    }

    juce::Component* get() const {
        return part_.get();
    }

  protected:
    /** @brief Reads what else the slot keeps from the content that made its new part. */
    virtual void made(const ModeContent& content) {
        juce::ignoreUnused(content);
    }

  private:
    Factory factory_;
    std::unique_ptr<juce::Component> part_;
    ViewMode mode_ = ViewMode::Arrange;
    int serial_ = 0;
};

/** @brief A mode's inspector section and where it sits. */
class ModeInspectorSlot : public ModePartSlot {
  public:
    ModeInspectorSlot() : ModePartSlot(&ModeContent::createInspector) {}

    bool replacesSelection() const {
        return get() != nullptr && replacesSelection_;
    }
    InspectorPlacement placement() const {
        return get() != nullptr ? placement_ : InspectorPlacement::AboveSelection;
    }

  private:
    void made(const ModeContent& content) override;

    bool replacesSelection_ = false;
    InspectorPlacement placement_ = InspectorPlacement::AboveSelection;
};

/** @brief A mode's controls in the corner above the track headers. */
class ModeCornerSlot : public ModePartSlot {
  public:
    ModeCornerSlot() : ModePartSlot(&ModeContent::createCornerControls) {}

    /** @brief The width the controls were made with; they get no more than this. */
    int preferredWidth() const {
        return get() != nullptr ? preferredWidth_ : 0;
    }

  private:
    void made(const ModeContent& content) override;

    int preferredWidth_ = 0;
};

}  // namespace magda
