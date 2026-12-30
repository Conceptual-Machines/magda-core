// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <vector>

#include "../../../utils/ScopedListener.hpp"
#include "../../layout/LayoutConfig.hpp"
#include "../../state/TimelineController.hpp"
#include "LoopMarkerInteraction.hpp"
#include "core/GestureRouter.hpp"
#include "core/TempoUtils.hpp"
#include "core/TimeSignatureEdits.hpp"

namespace magda {

// Forward declaration
class TimelineController;

// TimeDisplayMode and ArrangementSection are now defined in TimelineState.hpp

class TimelineComponent : public juce::Component,
                          public juce::TooltipClient,
                          public TimelineStateListener {
  public:
    TimelineComponent();
    ~TimelineComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // TimelineStateListener implementation
    void timelineStateChanged(const TimelineState& state, ChangeFlags changes) override;

    // Set the controller reference (called by MainView after construction)
    void setController(TimelineController* controller);
    TimelineController* getController() const {
        return timelineListener_.get();
    }

    // Marker lane visibility — marker guide lines are only drawn when the
    // marker lane is shown.
    void setMarkerLaneVisible(bool visible) {
        if (markerLaneVisible_ != visible) {
            markerLaneVisible_ = visible;
            repaint();
        }
    }

    // Optional seconds ruler: splits the time ruler into bars/beats (top) and
    // seconds (bottom) rows inside its existing height. Display only.
    void setSecondsRulerVisible(bool visible) {
        if (secondsRulerVisible_ != visible) {
            secondsRulerVisible_ = visible;
            repaint();
        }
    }
    bool isSecondsRulerVisible() const {
        return secondsRulerVisible_;
    }

    // Timeline controls
    void setTimelineLengthBeats(double lengthBeats);
    void setPlayheadPositionBeats(double positionBeats);
    void setZoom(double pixelsPerBeat);
    void setScrollX(double scrollX);   // Content pixels left of x = 0, for use without a controller
    void setViewportWidth(int width);  // For calculating minimum zoom

    // Time display mode
    void setTimeDisplayMode(TimeDisplayMode mode);
    TimeDisplayMode getTimeDisplayMode() const {
        return displayMode;
    }

    // Tempo settings
    void setTempo(double bpm);
    double getTempo() const {
        return tempoBPM;
    }

    // Mouse interaction
    void mouseDown(const juce::MouseEvent& event) override;
    juce::String getTooltip() override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;

    // Arrangement section management
    void addSectionBeats(const juce::String& name, double startBeats, double endBeats,
                         juce::Colour colour = juce::Colours::blue);
    void removeSection(int index);
    void clearSections();

    // Arrangement locking
    void setArrangementLocked(bool locked) {
        arrangementLocked = locked;
    }
    bool isArrangementLocked() const {
        return arrangementLocked;
    }

    // Loop region management
    void setLoopRegionBeats(double startBeats, double endBeats);
    void clearLoopRegion();
    bool isLoopEnabled() const {
        return loopInteraction_.isEnabled();
    }
    void setLoopEnabled(bool enabled);
    double getLoopStartBeats() const {
        return loopInteraction_.getStartPosition();
    }
    double getLoopEndBeats() const {
        return loopInteraction_.getEndPosition();
    }

    // Snap to grid
    void setSnapEnabled(bool enabled) {
        snapEnabled = enabled;
    }
    bool isSnapEnabled() const {
        return snapEnabled;
    }
    double getSnapInterval() const;  // The step of a seconds grid, based on zoom

    // Time selection (for visual feedback in ruler area)
    void setTimeSelectionBeats(double startBeats, double endBeats);
    void clearTimeSelection();

    // Callback for playhead position changes
    std::function<void(double, bool)> onPlayheadPositionBeatsChanged;
    // The time signature changes as the user left them, to apply as one undo step (#3858).
    std::function<void(TimeSignatureChanges)> onTimeSignatureChangesEdited;
    std::function<void(int, const ArrangementSection&)> onSectionChanged;
    std::function<void(const juce::String&, double, double)> onSectionAddedBeats;
    std::function<void(double, double, int)>
        onZoomChanged;  // Callback for zoom changes (newZoom, anchorBeats, anchorScreenX)
    std::function<void()> onZoomEnd;  // Callback when zoom operation ends
    std::function<void(double, double)>
        onLoopRegionBeatsChanged;  // Callback when loop region changes
    std::function<void(const ResolvedGesture&)>
        onArrangementGesture;  // Wheel gesture resolved via GestureRouter (#21/#26)
    // Fires when the user drags the ruler strip beneath the loop marker area to
    // select a time range across ALL tracks (every track's clips). Args are
    // (startBeats, endBeats), or (-1, -1) to clear. Distinct from the per-track
    // time selection dragged inside TrackContentPanel.
    // (startBeats, endBeats, movePlayhead). movePlayhead is true only when a new
    // selection is being created, so resizing an existing edge leaves the
    // playhead alone.
    std::function<void(double, double, bool)> onRulerTimeSelectionChanged;
    std::function<void(double, double)>
        onZoomToFitBeatsRequested;  // Callback to zoom to fit a beat range (startBeats, endBeats)

    /// Opens the inline editor on @p bar (from 1), where a new change starts as a copy of the
    /// signature in force.
    void editTimeSignatureAt(int bar);

  private:
    // RAII listener guard — destroyed before cached state below
    ScopedListener<TimelineController, TimelineStateListener> timelineListener_{this};

    // Layout: use LayoutConfig::TIMELINE_LEFT_PADDING directly

    // Local state (cached from controller for quick access during rendering)
    // These are updated via TimelineStateListener callbacks
    double timelineLengthBeats_ = 300.0 * DEFAULT_BPM / 60.0;
    double playheadPositionBeats = 0.0;
    double pixelsPerBeat = 1.0;  // Horizontal zoom
    double scrollX_ = 0.0;       // The ruler is viewport-wide; this is the content offset
    int viewportWidth = 1500;    // Default viewport width for minimum zoom calculation

    // Time display mode and tempo
    TimeDisplayMode displayMode = TimeDisplayMode::BarsBeats;
    double tempoBPM = DEFAULT_BPM;
    TimeSignatureMap timeSignatures_;
    std::vector<TimelineMarker> markers_;

    // Arrangement sections
    std::vector<std::unique_ptr<ArrangementSection>> sections;
    int selectedSectionIndex = -1;
    bool isDraggingSection = false;
    bool isDraggingEdge = false;
    bool isDraggingStart = false;    // true for start edge, false for end edge
    bool arrangementLocked = false;  // Lock arrangement sections to prevent accidental movement

    // Loop marker interaction helper
    LoopMarkerInteraction loopInteraction_;
    void initLoopInteraction();

    // Snap to grid state
    bool snapEnabled = true;    // Snap enabled by default
    GridQuantize gridQuantize;  // Grid quantize settings

    // Time selection state (for ruler highlight)
    double timeSelectionStartBeats = -1.0;
    double timeSelectionEndBeats = -1.0;
    PunchRegion punch_;
    enum class PunchPart : std::uint8_t { None, In, Out, Line };
    PunchPart draggedPunch_ = PunchPart::None;
    PunchRegion punchAtPress_;
    bool isDraggingTimeSelection = false;
    bool timeSelectionResizing_ = false;        // true while dragging an existing edge
    double timeSelectionDragStartBeats = -1.0;  // Initial drag position for time selection

    bool markerLaneVisible_ = true;     // Gates marker guide-line drawing
    bool secondsRulerVisible_ = false;  // Splits the ruler into bars + seconds rows

    // Time signature changes: a dot after the bar number that shows its signature under the mouse.
    // Bars count from 1 as the ruler numbers them, and 0 is none.
    int hoveredChangeBar_ = 0;
    bool isChangePress_ = false;     // The mouse went down on a change, so the gesture is its own
    int pressedChangeBar_ = 0;       // Where the dragged change is now
    bool isDraggingChange_ = false;  // The press has moved far enough to be a drag
    TimeSignatureChanges changesAtPress_;
    int editedChangeBar_ = 0;
    int changesRevision_ = 0;  // An open menu is for the changes as they were
    juce::TextEditor signatureEditor_;

    bool showsTimeSignatureChanges() const {
        return displayMode == TimeDisplayMode::BarsBeats;
    }
    TimeSignatureChanges timeSignatureChanges() const;
    int barLabelY() const;
    /// False when the change before it is too near for both numbers; it then has only its dot.
    bool showsChangeNumber(const TimeSignatureSection& section) const;
    /// Too close to a change's bar number for another label at @p x.
    bool isCrowdedByChange(int x) const;
    /// The signature that replaces the dot of the change starting @p section.
    juce::Rectangle<int> signatureTagBounds(const TimeSignatureSection& section) const;
    int changeBarAt(juce::Point<int> position) const;
    void setHoveredChange(int bar);
    void drawTimeSignatureChanges(juce::Graphics& g);
    void dragTimeSignatureChange(const juce::MouseEvent& event);
    void dropTimeSignatureChange();
    void applyTimeSignatureChanges(TimeSignatureChanges changes);
    void showTimeSignatureChangeMenu(int bar, juce::Point<int> screenPosition);
    void placeSignatureEditor();
    /// False, with the text marked, when it is no signature.
    bool commitSignatureEditor();
    void closeSignatureEditor();
    void focusArrangement();

    // Mouse interaction state
    bool isZooming = false;
    bool isPendingPlayheadClick = false;  // True if we might set playhead on mouseUp
    int mouseDownX = 0;
    int mouseDownY = 0;
    double zoomStartValue = 1.0;
    double zoomAnchorBeats = 0.0;  // Beat position to keep stable during zoom
    int zoomAnchorScreenX = 0;     // Screen X position where anchor should stay
    GestureAxis zoomDragAxis = GestureAxis::Vertical;
    static constexpr int DRAG_THRESHOLD = 5;  // Pixels of movement before it's a drag

    // Helper methods — beats are the native domain
    HorizontalMapping mapping() const;
    int beatToX(double beats) const;
    double pixelToBeats(int pixel) const;
    bool isTickInView(int x) const;
    static constexpr int kLabelHalfWidth = 35;

    // True if x (component-local) is on a time-selection endpoint handle; sets
    // isEndEdge to which edge (true = end, false = start).
    bool hitTimeSelectionEdge(int x, bool& isEndEdge) const;
    double secondsToBeats(double timeInSeconds) const;
    double beatsToSeconds(double beats) const;
    double getTimelineLengthBeats() const;
    double snapBeatsToGrid(double beats) const;
    int secondsDurationToPixels(double durationSeconds) const;  // Seconds display mode only
    void drawTimeMarkers(juce::Graphics& g);
    void drawPlayhead(juce::Graphics& g);
    void drawArrangementSections(juce::Graphics& g);
    void drawSection(juce::Graphics& g, const ArrangementSection& section, bool isSelected) const;
    void drawLoopMarkerFlags(juce::Graphics& g);  // Draws the loop bar
    void drawPunchLine(juce::Graphics& g);        // A diamond per end that is on
    PunchPart punchPartAt(juce::Point<int> at) const;
    void dragPunch(const juce::MouseEvent& event);
    void drawTimeSelection(juce::Graphics& g);
    void drawMarkerGuides(juce::Graphics& g);
    // Draws a bar-number label, masking the dashed marker guide behind it with
    // a small padded background box so the line never slashes through the digits.
    void drawBarNumberLabel(juce::Graphics& g, const juce::String& text, int x, int labelY,
                            int labelHeight, bool strong);
    // Draws a bar's time (bars translated to seconds) in the seconds row, at the
    // same x as the bar number.
    void drawSecondsBandLabel(juce::Graphics& g, int x, const juce::String& text, bool isFirstBar);
    bool secondsRowShown() const;
    // Bar numbers grow when the seconds row is hidden (the bars row is taller).
    float barLabelFontSize() const;

    // The ruler is a fixed-height stack of four rows. When the seconds row is
    // hidden its height folds into the bars row, so the total never changes.
    struct RulerRows {
        int barsTop, barsBottom;
        int secondsTop, secondsBottom;  // equal (zero height) when hidden
        int loopTop, loopBottom;
        int playheadTop, playheadBottom;
        bool hasSeconds;
    };
    RulerRows rulerRows() const;

    // Arrangement interaction helpers
    int findSectionAtPosition(int x, int y) const;
    bool isOnSectionEdge(int x, int sectionIndex, bool& isStartEdge) const;
    juce::String getDefaultSectionName() const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TimelineComponent)
};

}  // namespace magda
