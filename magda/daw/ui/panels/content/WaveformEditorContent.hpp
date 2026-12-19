// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <unordered_set>

#include "PanelContent.hpp"
#include "audio/AudioThumbnailManager.hpp"  // TransientCacheListener
#include "core/ClipDisplayInfo.hpp"
#include "core/ClipManager.hpp"
#include "core/UndoManager.hpp"
#include "ui/components/common/EditorRail.hpp"
#include "ui/components/common/SvgButton.hpp"
#include "ui/components/timeline/TimeRuler.hpp"
#include "ui/components/timeline/ZoomScrollBar.hpp"
#include "ui/components/waveform/WaveformGridComponent.hpp"
#include "ui/state/TimelineController.hpp"

namespace magda::daw::ui {

/**
 * @brief Waveform editor for audio clips
 *
 * Container that manages:
 * - ScrollNotifyingViewport (scrolling)
 * - WaveformGridComponent (scrollable waveform content)
 * - TimeRuler (synchronized with scroll)
 * - Source-relative time ruler
 * - Zoom controls
 *
 * Architecture based on PianoRollContent pattern.
 */
class WaveformEditorContent : public PanelContent,
                              private juce::Timer,
                              public magda::ClipManagerListener,
                              public magda::UndoManagerListener,
                              public TimelineStateListener,
                              public magda::TransientCacheListener {
  public:
    WaveformEditorContent();
    ~WaveformEditorContent() override;

    PanelContentType getContentType() const override {
        return PanelContentType::WaveformEditor;
    }

    PanelContentInfo getContentInfo() const override {
        return {PanelContentType::WaveformEditor, "Waveform", "Audio waveform editor", "Waveform"};
    }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;

    void onActivated() override;
    void onDeactivated() override;

    bool wantsHeader() const override {
        return true;
    }

    // Mouse interaction
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;
    void mouseMagnify(const juce::MouseEvent& event, float scaleFactor) override;

    // ClipManagerListener
    void clipsChanged() override;
    void clipPropertyChanged(magda::ClipId clipId) override;
    void clipSelectionChanged(magda::ClipId clipId) override;

    // UndoManagerListener
    void undoStateChanged() override;

    // TimelineStateListener
    void timelineStateChanged(const TimelineState& state, ChangeFlags changes) override;

    // TransientCacheListener - the detector recomputed/cleared transients for a
    // file (e.g. sensitivity changed); refresh on the callback instead of polling.
    void transientsChanged(const juce::String& filePath) override;

    // Set the clip to edit
    void setClip(magda::ClipId clipId);
    magda::ClipId getEditingClipId() const {
        return editingClipId_;
    }

    // Multi-clip selection (#1499): the editor shows a placeholder listing the
    // selected clips instead of one clip's waveform. An empty/single set
    // restores normal single-clip mode.
    void setMultiClipSelection(const std::unordered_set<magda::ClipId>& clipIds);

    // Waveform editor is always source-relative.
    void setRelativeTimeMode(bool relative);
    static bool isRelativeTimeMode() {
        return true;
    }
    void setSnapEnabledFromUI(bool enabled);
    bool isSnapEnabled() const {
        return snapEnabled_;
    }

    /// Stores the grid on the edited clip, as the MIDI editor does; the arrangement's stays
    /// (#3694).
    void setGridSettingsFromUI(bool autoGrid, int numerator, int denominator);
    double getGridResolutionBeats() const;

    /// Fired by the rail's panel toggle; the owner shows or hides the properties panel.
    std::function<void()> onTogglePropertiesPanel;
    void setPropertiesPanelOpen(bool open);

    // Loop-record take lanes (header TAKES toggle).
    bool editingClipHasMultipleTakes() const;
    bool areTakesExpanded() const;
    void setTakesExpanded(bool expanded);

  private:
    magda::ClipId editingClipId_ = magda::INVALID_CLIP_ID;

    // Names of the multi-selected clips (empty = single-clip mode)
    juce::StringArray multiClipNames_;

    bool relativeTimeMode_ = true;

    // Zoom
    double horizontalZoom_ = 100.0;  // pixels per axis unit: a beat when musical, else a second
    double verticalZoom_ = 1.0;      // amplitude multiplier
    double cachedBpm_ = 120.0;       // last known BPM for zoom scaling on tempo change
    static constexpr double MIN_ZOOM = 5.0;
    static constexpr double MAX_ZOOM = 1e6;  // ~22 px/sample at 44.1kHz — sample-level editing
    static constexpr double MIN_VERTICAL_ZOOM = 0.25;
    static constexpr double MAX_VERTICAL_ZOOM = 4.0;

    // Layout constants
    static constexpr int TIME_RULER_HEIGHT = 22;
    static constexpr int GRID_LEFT_PADDING = 10;
    static constexpr int H_SCROLLBAR_HEIGHT = 12;

    // Components (created in constructor)
    class ScrollNotifyingViewport;  // Forward declaration
    std::unique_ptr<ScrollNotifyingViewport> viewport_;
    std::unique_ptr<WaveformGridComponent> gridComponent_;
    std::unique_ptr<magda::TimeRuler> timeRuler_;
    std::unique_ptr<magda::ZoomScrollBar> horizontalScrollBar_;
    std::unique_ptr<magda::SvgButton> propertiesToggle_;
    std::unique_ptr<magda::SvgButton> spectrogramToggle_;
    std::unique_ptr<magda::SvgButton> transientsToggle_;
    magda::EditorRail rail_;

    /// The grid's envelope overlay, from the clip's flag (#3064).
    void syncGainEnvelope();

    bool snapEnabled_ = false;
    void applySnap(bool enabled);

    /// The clip's manual division, or one that follows the zoom when the clip's grid is Auto.
    void applyClipGridSettings();

    // Playhead overlay
    class PlayheadOverlay;
    std::unique_ptr<PlayheadOverlay> playheadOverlay_;
    double cachedEditPositionBeats_ = 0.0;
    double cachedPlaybackPositionBeats_ = 0.0;
    bool cachedIsPlaying_ = false;
    magda::ClipDisplayInfo cachedDisplayInfo_{};  // Cached for playhead overlay positioning

    /// Edit cursor and playback positions on the ruler's display axis, when inside the clip.
    struct PlayheadPositions {
        std::optional<double> edit;
        std::optional<double> playback;
    };
    PlayheadPositions playheadDisplayPositions() const;
    int displayPositionToX(double displayPosition) const;
    /// The playback line's x, when the arrangement playhead is inside the clip.
    std::optional<int> playbackX() const;
    void updateRulerPlayhead();
    /// Moves the ruler's playhead head and edit handle, and redraws the playhead line.
    void refreshPlayhead();
    /// As refreshPlayhead, redrawing only the line's old and new strips.
    void movePlayhead();

    // Virtual scroll position (replaces viewport-based horizontal scrolling)
    int virtualScrollX_ = 0;
    bool isUpdatingFromScrollBar_ = false;

    int getMaxVirtualScrollX() const;
    void setVirtualScrollX(int x);
    void updateHorizontalScrollBar();

    // Update grid size when clip or zoom changes
    void updateGridSize();

    // Scroll to show clip start
    void scrollToClipStart();

    double projectBpm() const;
    /// The ruler takes pixels per beat; its Unit converts the editor's axis.
    double pixelsPerBeat() const;
    void syncRulerZoom();

    // Anchor-point zoom
    void performAnchorPointZoom(double zoomFactor, int anchorX);
    void zoomToTimeRange(double startTime, double endTime);

    // Update the grid's loop boundary from clip info
    void updateDisplayInfo(const magda::ClipInfo& clip);

    // Warp marker helpers
    void refreshWarpMarkers();

    // Slice helpers
    void sliceAtWarpMarkers();
    void sliceAtGrid();
    void sliceWarpMarkersToDrumGrid();
    void sliceAtGridToDrumGrid();

    // Warp state tracking
    bool wasWarpEnabled_ = false;

    // Transient detection
    bool transientsCached_ = false;
    bool transientsUpdating_ = false;
    float transientSpinnerPhase_ = 0.0f;
    void requestTransientDetection();
    void setTransientsUpdating(bool updating);
    void timerCallback() override;

    // Header drag-zoom state
    bool headerDragActive_ = false;
    int headerDragStartX_ = 0;
    int headerDragStartY_ = 0;
    int headerDragAnchorX_ = 0;
    double headerDragStartZoom_ = 0.0;

    // Waveform zoom drag state (from grid component callback)
    double waveformZoomStartZoom_ = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WaveformEditorContent)
};

}  // namespace magda::daw::ui
