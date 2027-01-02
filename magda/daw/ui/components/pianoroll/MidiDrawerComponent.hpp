// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "core/ClipTypes.hpp"

namespace magda {

class VelocityLaneComponent;
class CCLaneComponent;
class NoteExpressionLaneComponent;
class ProgramChangeLaneComponent;
class DrawerLaneComponent;
struct DrawerLaneView;
struct MidiNote;
class SvgButton;

/**
 * @brief The MIDI editor's lane: velocity, the clip's CC and pitchbend lanes, or MPE.
 *
 * The picker at the top of the left column chooses what the lane shows. CC mode stacks the
 * added CC/pitchbend lanes, each named in the left column with a close button, and "+"
 * adds one, an extension's lane included (#3639). MPE mode stacks the selected note's slide and
 * pressure. Forwards clip/zoom/scroll to all lanes.
 */
class MidiDrawerComponent : public juce::Component,
                            public juce::TooltipClient,
                            private juce::ChangeListener {
  public:
    MidiDrawerComponent();
    ~MidiDrawerComponent() override;

    // Set the clip to display/edit
    void setClip(ClipId clipId);
    void setClipIds(const std::vector<ClipId>& clipIds);
    ClipId getClipId() const {
        return clipId_;
    }

    // Zoom and scroll settings
    void setPixelsPerBeat(double ppb);
    void setScrollOffset(int offsetX);
    void setLeftPadding(int padding);
    /// The editor's grid step, which extension lanes snap to.
    void setGridBeats(double beats);

    // Display mode
    void setRelativeMode(bool relative);
    void setClipStartBeats(double startBeats);
    void setClipLengthBeats(double lengthBeats);

    // Loop region
    void setLoopRegion(double offsetBeats, double lengthBeats, bool enabled);

    // Refresh all lanes
    void refreshAll();

    // Access to velocity lane for note preview/selection sync
    VelocityLaneComponent* getVelocityLane() const {
        return velocityLane_.get();
    }

    /// The notes selected in the grid: the MPE lanes edit one of them.
    void setSelectedNoteIndices(const std::vector<size_t>& indices);
    /// The notes the MPE lanes draw: those @p isShown accepts.
    void setExpressionNotes(const std::function<bool(const MidiNote&)>& isShown);

    // Left margin (for keyboard/sidebar column that's part of our bounds)
    void setLeftMargin(int margin) {
        leftMargin_ = margin;
    }

    // Layout
    static constexpr int ADD_BUTTON_HEIGHT = 20;
    static constexpr int PREFERRED_LANE_HEIGHT = 80;

    // Show the add-lane menu (the "+" in CC mode)
    void showAddLaneMenu();

    enum class LaneMode { Velocity, CC, MPE };
    void setLaneMode(LaneMode mode);
    LaneMode getLaneMode() const {
        return laneMode_;
    }
    // Fires when the picker changes the mode (not on setLaneMode).
    std::function<void(LaneMode)> onLaneModeChanged;
    // Dim caption at the foot of the left column, e.g. "VEL · selected row".
    void setVelocityCaption(juce::String caption);

    // True when any CC/pitchbend lane is open
    bool hasExtraLanes() const {
        return !ccTabs_.empty();
    }

    // Notified whenever CC/pitchbend lanes are added or removed
    std::function<void()> onLanesChanged;

    void resized() override;
    void paint(juce::Graphics& g) override;
    juce::String getTooltip() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    // Callback when the user drags the top resize handle (desired new height)
    std::function<void(int newHeight)> onResizeDrag;

    // Callbacks for undo integration (set by MidiEditorContent)
    // Velocity callbacks are set directly on the VelocityLaneComponent
    // CC/PB callbacks set on each CCLaneComponent instance

  private:
    // Tab info
    struct TabInfo {
        juce::String name;
        bool isPitchBend = false;
        int ccNumber = -1;  // -1 for velocity, >=0 for CC
        bool isVelocity = false;
        std::unique_ptr<CCLaneComponent> ccLane;
        std::unique_ptr<ProgramChangeLaneComponent> programLane;
        juce::String extensionId;
        std::unique_ptr<DrawerLaneComponent> extensionLane;
        std::unique_ptr<juce::Drawable> icon;
        juce::Colour iconTint{juce::Colours::black};

        juce::Component* component() const;
    };

    /// Calls @p apply on every added lane, CC and program change alike.
    template <typename Apply> void forEachTabLane(Apply&& apply);

    int leftMargin_ = 0;

    ClipId clipId_ = INVALID_CLIP_ID;
    std::vector<ClipId> clipIds_;
    double pixelsPerBeat_ = 50.0;
    int scrollOffsetX_ = 0;
    int leftPadding_ = 2;
    bool relativeMode_ = true;
    double clipStartBeats_ = 0.0;
    double clipLengthBeats_ = 0.0;
    double loopOffsetBeats_ = 0.0;
    double loopLengthBeats_ = 0.0;
    bool loopEnabled_ = false;
    double gridBeats_ = 0.25;

    // Components
    std::unique_ptr<VelocityLaneComponent> velocityLane_;
    std::vector<TabInfo> ccTabs_;  // Additional CC/PB lanes

    /// Slide, then pressure: MPE mode's two rows.
    std::array<std::unique_ptr<NoteExpressionLaneComponent>, 2> expressionLanes_;

    // Lane header column (left margin: control name, close button, "+" button)
    void paintLaneHeaders(juce::Graphics& g);
    void mouseDown(const juce::MouseEvent& e) override;

    LaneMode laneMode_ = LaneMode::Velocity;
    std::array<std::unique_ptr<SvgButton>, 3> laneButtons_;
    juce::String velocityCaption_;
    bool showsCcLanes() const {
        return laneMode_ == LaneMode::CC;
    }
    // Header rows of the left column: the picker, then lane names below it.
    static constexpr int PICKER_HEIGHT = 34;

    // Stacked lane rows (full component coords): the CC lanes in CC mode, the two
    // expression lanes in MPE mode, else the one velocity row.
    int getLaneCount() const {
        if (showsCcLanes())
            return static_cast<int>(ccTabs_.size());
        return laneMode_ == LaneMode::MPE ? static_cast<int>(expressionLanes_.size()) : 1;
    }
    juce::Rectangle<int> getLaneRowBounds(int laneIndex) const;
    /// The close button beside a lane's name.
    juce::Rectangle<int> laneCloseBounds(int laneIndex) const;
    /// The box under a lane's name (DrawerLaneComponent::headerText); empty without one or
    /// where it does not fit.
    juce::Rectangle<int> laneHeaderBox(int laneIndex) const;

    // Lane management
    void addCCTab(int ccNumber);
    void addPitchBendTab();
    void addProgramChangeTab();
    void addArticulationTab();
    void addExtensionTab(const juce::String& id);
    DrawerLaneView extensionView() const;
    void syncExtensionLanes();
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void addTab(TabInfo tab);
    void removeTab(int ccIdx);
    void growDrawerForLanes();

    // Resize handle
    static constexpr int RESIZE_HANDLE_HEIGHT = 4;
    bool isResizing_ = false;
    int resizeStartHeight_ = 0;

    /// Forward the drawer's clip, zoom and scroll to a newly added lane.
    template <typename Lane> void syncLaneSettings(Lane& lane);

    void paintOverChildren(juce::Graphics& g) override;

    // Pitch bend range editor
    std::unique_ptr<juce::Label> pbRangeLabel_;
    void updatePbRangeVisibility();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiDrawerComponent)
};

}  // namespace magda
