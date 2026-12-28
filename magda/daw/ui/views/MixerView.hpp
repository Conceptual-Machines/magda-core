// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "../components/chain/custom_ui/OscilloscopeUI.hpp"
#include "../components/chain/custom_ui/SpectrumAnalyzerUI.hpp"
#include "../components/common/ChordAuditionControl.hpp"
#include "../components/common/MixerDebugPanel.hpp"
#include "../components/common/MonitorControl.hpp"
#include "../components/common/SvgButton.hpp"
#include "../components/common/TextSlider.hpp"
#include "../components/common/TrackRoleIcon.hpp"
#include "../components/mixer/ClickableLabel.hpp"
#include "../components/mixer/MasterChannelStrip.hpp"
#include "../components/mixer/MiniChainList.hpp"
#include "../components/mixer/MixerToggleRail.hpp"
#include "../components/mixer/RoutingSelector.hpp"
#include "../components/mixer/SendRowControls.hpp"
#include "../components/navigation/MainViewScrollContainer.hpp"
#include "../components/tracks/ChordFoldControls.hpp"
#include "../components/tracks/TrackSeparatorView.hpp"
#include "../themes/MixerLookAndFeel.hpp"
#include "../themes/MixerMetrics.hpp"
#include "../utils/TrackNamesSnapshot.hpp"
#include "TrackWidthPresetButtons.hpp"
#include "audio/MidiBridge.hpp"
#include "audio/io/AudioIOControl.hpp"
#include "core/Config.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"
#include "core/ViewModeController.hpp"

namespace magda {

namespace daw::audio {
class MagdaDevice;
}

// Forward declarations
class AudioEngine;
class PinnedSectionDivider;
class UndoableCommand;

/**
 * @brief Mixer view - channel strip mixer interface
 *
 * Shows:
 * - Channel strips for each track with fader, pan, meters
 * - Mute/Solo/Record arm buttons per channel
 * - Master channel on the right
 */
class MixerView : public juce::Component,
                  public juce::DragAndDropTarget,
                  public juce::Timer,
                  public TrackManagerListener,
                  public SelectionManagerListener,
                  public MidiBridge::Listener,
                  private HardwareChannels::Listener,
                  private ConfigListener,
                  private juce::ChangeListener {
  public:
    explicit MixerView(AudioEngine* audioEngine = nullptr);
    ~MixerView() override;

    void setAudioEngine(AudioEngine* audioEngine) {
        audioEngine_ = audioEngine;
    }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() final;
    void lookAndFeelChanged() override;
    void configChanged() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

    // Timer callback for meter animation
    void timerCallback() override;

    /// Runs the meter timer only while the mixer is on screen.
    void visibilityChanged() override;

    // TrackManagerListener
    void tracksChanged() override;
    void midiDeviceListChanged() override;

    /** @brief Rebuild the strips' routing menus against what is open now (#2748). */
    void hardwareChannelsChanged() override;
    void trackPropertyChanged(int trackId) override;
    void trackDevicesChanged(TrackId trackId) override;
    void devicePropertyChanged(const ChainNodePath& devicePath) override;
    void masterChannelChanged() override;
    void trackSelectionChanged(TrackId trackId) final;

    // SelectionManagerListener
    void selectionTypeChanged(SelectionType newType) override;
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>& trackIds) override;

    // DragAndDropTarget
    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragMove(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

    // Selection
    void selectChannel(int index, bool isMaster = false);
    // Drive strip highlights from SelectionManager (handles both single and
    // multi-selection in one pass). Called from every selection-change event.
    void syncSelectionVisuals();
    /** @brief The selected strip's track. Strip positions do not index the track list. */
    TrackId getSelectedChannelTrackId() const;
    bool isSelectedMaster() const {
        return selectedIsMaster;
    }

    // Callback when channel selection changes (index, isMaster)
    std::function<void(int, bool)> onChannelSelected;

  private:
    // Channel strip component
    class ChannelStrip : public juce::Component, public juce::TooltipClient {
      public:
        ChannelStrip(const TrackInfo& track, AudioEngine* audioEngine, bool isMaster = false);
        ~ChannelStrip() override;

        void paint(juce::Graphics& g) override;
        void paintOverChildren(juce::Graphics& g) override;
        void resized() final;
        void mouseDown(const juce::MouseEvent& event) override;
        void mouseDrag(const juce::MouseEvent& event) override;
        void mouseUp(const juce::MouseEvent& event) override;

        /// Help for the head; the controls below have their own.
        juce::String getTooltip() override;
        void lookAndFeelChanged() override;

        void setMeterLevel(float level);
        void setMeterLevels(float leftLevel, float rightLevel);

        // Clear the held peak value (resets the readout to -inf).
        void resetPeak();
        float getMeterLevel() const {
            return meterLevel;
        }

        void setSelected(bool shouldBeSelected);
        // Name colour for the track colour style: white on a Full bar head, else primary.
        void applyLabelColour();
        bool isSelected() const {
            return selected;
        }

        int getTrackId() const {
            return trackId_;
        }
        bool isMasterChannel() const {
            return isMaster_;
        }
        int preferredChannelWidth() const;
        int faderTopInset() const;

        // Update from track info
        void updateFromTrack(const TrackInfo& track, bool syncMiniChain = false);

        // Callback when channel is clicked
        std::function<void(int trackId, bool isMaster)> onClicked;

        // The strip's head dragged over the mixer, then released.
        std::function<void(TrackId trackId, const juce::MouseEvent& event)> onHeadDrag;
        std::function<void(TrackId trackId)> onHeadDrop;

        /** @brief Outlines the strip as where a dragged track would land. */
        void setGroupDropTarget(bool isTarget);

        /** @brief How much darker to draw its colour. See core/TrackShade.hpp. */
        void setShade(float shade);
        juce::Colour getTrackColour() const {
            return trackColour_;
        }

        // Callback when send area is resized (triggers relayout of all strips)
        std::function<void()> onSendAreaResized;

        /** @brief Re-reads the track's decorations: tooltip, lock and badge room (#3674). */
        void applyDecorations();

      private:
        int trackId_;
        TrackType trackType_;
        bool isMaster_;
        bool isChildTrack_ = false;
        bool trackDisabled_ = false;  // Off, or held off by a missing device (#3101)
        bool selected = false;
        // Dedup for double-delivered mouse events (self mouse listener); see
        // ChannelStrip::mouseDown
        juce::Time lastMouseDownEventTime_;
        bool headPressed_ = false;
        bool headDragging_ = false;
        bool isGroupDropTarget_ = false;
        float shade_ = 0.0f;
        float meterLevel = 0.0f;
        juce::Colour trackColour_;
        juce::String trackName_;
        juce::String unavailable_;        // Missing devices, the tooltip's first line (#3101)
        juce::Rectangle<int> badgeArea_;  // Extension badges in the head (#3674)
        void paintDecorations(juce::Graphics& g) const;

        std::unique_ptr<juce::Label> trackLabel;
        std::unique_ptr<TrackRoleIcon> roleIcon_;  // Null on the master and chord strips (#3504)
        std::unique_ptr<daw::ui::TextSlider> panSlider;
        std::unique_ptr<daw::ui::TextSlider> volumeSlider;
        std::unique_ptr<magda::SvgButton> muteButton;
        std::unique_ptr<magda::ChordAuditionControl> chordSpeakerButton;  // 3-state chord audition
        std::unique_ptr<magda::SvgButton> soloButton;
        std::unique_ptr<magda::SvgButton> recordButton;
        std::unique_ptr<magda::MonitorControl> monitorButton;

        // Routing selectors (toggle + dropdown)
        std::unique_ptr<RoutingSelector> audioInSelector;
        std::unique_ptr<RoutingSelector> audioOutSelector;
        std::unique_ptr<RoutingSelector> midiInSelector;
        std::unique_ptr<RoutingSelector> midiOutSelector;

        // Meter component
        class LevelMeter;
        std::unique_ptr<LevelMeter> levelMeter;
        std::unique_ptr<ClickableLabel> peakLabel;
        float peakValue_ = 0.0f;

        // Stored bounds for layout regions
        juce::Rectangle<int> faderRegion_;  // Entire fader area (for border)
        juce::Rectangle<int> faderArea_;
        juce::Rectangle<int> meterArea_;
        int sendsRegionBottomY_ = -1;  // Y at the bottom of the sends region
                                       // (used to draw a divider). -1 = hidden.

        // dB scale component (ticks + labels between fader and meter)
        class DbScale;
        std::unique_ptr<DbScale> dbScale_;

        // Send slots (dynamic: one per active send on this track)
        struct SendSlot {
            int busIndex;
            std::unique_ptr<juce::Label> nameLabel;
            std::unique_ptr<DraggableValueLabel> levelLabel;
            std::unique_ptr<juce::TextButton> removeButton;
        };
        std::vector<std::unique_ptr<SendSlot>> sendSlots_;
        std::unique_ptr<juce::Viewport> sendViewport_;
        std::unique_ptr<juce::Component> sendContainer_;

        // "+ Add Send" button shown below the sends list when the Sends pane
        // is visible. Click pops the same destination menu as the strip's
        // right-click "Add Send" submenu.
        std::unique_ptr<juce::Button> addSendButton_;
        void showAddSendMenu();

        // Mini Oscilloscope / Spectrum visualizers — shown when the matching
        // mixer rail toggle is on and the track has the post-FX device.
        std::unique_ptr<daw::ui::OscilloscopeUI> miniOscilloscopeUI_;
        std::unique_ptr<daw::ui::SpectrumAnalyzerUI> miniSpectrumUI_;
        std::shared_ptr<daw::ui::OscilloscopeTelemetrySource> miniOscilloscopeTelemetry_;
        std::shared_ptr<daw::ui::SpectrumTelemetrySource> miniSpectrumTelemetry_;
        /// Which device each faceplate last read its settings off. Compared only.
        const daw::audio::MagdaDevice* miniOscilloscopeDevice_ = nullptr;
        const daw::audio::MagdaDevice* miniSpectrumDevice_ = nullptr;
        void refreshMiniAnalyzers();

        /// Re-read the analyser controls when the device behind them changes:
        /// the model's notification comes before the plan that holds it (#2663).
        void refreshAnalyserSettings();

        // Mini FX chain: one row per top-level fx element on this track.
        MiniChainList miniChain_;

        // Send area resize handle
        class SendResizeHandle;
        std::unique_ptr<SendResizeHandle> sendResizeHandle_;

        bool isNestedInGroup() const;
        int headHeight() const;
        /** @brief A group listens to its nested strips too, which handle their own mouse. */
        bool isFromNestedStrip(const juce::MouseEvent& event) const;

        // Expands and collapses a track's children, or folds the chord track
        std::unique_ptr<FoldChevronButton> expandToggle_;

        // Group envelope: child strips nested inside this group strip
        std::vector<juce::Component*> groupChildren_;

        friend class MixerView;

        // Audio engine for routing (not owned)
        AudioEngine* audioEngine_ = nullptr;

        // Routing option-to-track mappings (rebuilt when options are populated)
        std::map<int, TrackId> outputTrackMapping_;
        std::map<int, TrackId> midiOutputTrackMapping_;
        std::map<int, juce::String> outputChannelMapping_;
        std::map<int, TrackId> inputTrackMapping_;
        std::map<int, juce::String> inputChannelMapping_;
        std::map<int, TrackId> midiInputTrackMapping_;

        void setupControls();
        void setupRoutingCallbacks();
        void rebuildSendSlots(const std::vector<SendInfo>& sends);

        // Multi-track relative drag state for volume/pan: when this strip is
        // part of a multi-selection, every selected track shifts by the same
        // delta from its own pre-drag base. Cleared from TextSlider::onDragEnd.
        std::unordered_map<TrackId, float> multiTrackBaseVolumes_;
        std::unordered_map<TrackId, float> multiTrackBasePans_;
        double multiTrackDragStartDb_ = 0.0;
        double multiTrackDragStartPan_ = 0.0;

        std::vector<TrackId> faderHeightResizeTargets_;
        std::unordered_map<TrackId, int> faderHeightResizeStartValues_;
        std::unordered_map<TrackId, int> faderHeightResizeStartEffective_;
        int faderHeightResizeClickedStartInset_ = 0;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChannelStrip)
    };

    // Channel strips (dynamic based on TrackManager)
    std::vector<std::unique_ptr<ChannelStrip>> channelStrips;
    std::vector<std::unique_ptr<ChannelStrip>> pinnedStrips;  // Aux, beside the master
    std::vector<std::unique_ptr<TrackSeparatorView>> separatorViews_;
    std::unique_ptr<FoldedChordStrip> foldedChordStrip_;
    std::vector<juce::Component*> orderedStrips_;  // flat layout order for channel container
    std::unique_ptr<MasterChannelStrip> masterStrip;
    std::unique_ptr<TrackWidthPresetButtons> widthPresets_;

    // Scrollable area for channels
    std::unique_ptr<WheelForwardingViewport> channelViewport;
    std::unique_ptr<juce::Component> channelContainer;
    std::unique_ptr<MainViewScrollContainer> scrollContainer_;

    // Aux section between channels and master, scrolling apart from the channels
    std::unique_ptr<juce::Component> pinnedContainer;
    std::unique_ptr<WheelForwardingViewport> pinnedViewport_;
    std::unique_ptr<MainViewScrollContainer> pinnedScroll_;
    static constexpr int PINNED_SPACER_WIDTH = 16;

    // The gap between channels and aux strips, dragged to share the width between them
    std::unique_ptr<PinnedSectionDivider> pinnedDivider_;
    int laidOutAuxWidth_ = 0;  // The configured width at the last layout

    // Resize handle for channel width
    class ChannelResizeHandle : public juce::Component, public juce::SettableTooltipClient {
      public:
        ChannelResizeHandle();
        void setTargetTrackId(TrackId trackId) {
            targetTrackId_ = trackId;
        }
        TrackId targetTrackId() const {
            return targetTrackId_;
        }
        void paint(juce::Graphics& g) override;
        void mouseEnter(const juce::MouseEvent& event) override;
        void mouseExit(const juce::MouseEvent& event) override;
        void mouseDown(const juce::MouseEvent& event) override;
        void mouseDrag(const juce::MouseEvent& event) override;
        void mouseUp(const juce::MouseEvent& event) override;
        void mouseDoubleClick(const juce::MouseEvent& event) override;

        std::function<void(int deltaX, const juce::ModifierKeys& mods)> onResize;
        std::function<void(const juce::ModifierKeys& mods)> onResizeEnd;
        std::function<void(const juce::ModifierKeys& mods)> onReset;

      private:
        bool isHovering_ = false;
        bool isDragging_ = false;
        bool hasConfirmedHorizontalDrag_ = false;
        juce::ModifierKeys lastMods_;
        int dragStartX_ = 0;
        TrackId targetTrackId_ = INVALID_TRACK_ID;
    };
    // One resize handle per top-level strip, sitting on each strip's right edge
    // so a grab point exists between every pair of channel headers (not just at
    // the far right). All handles drive the same global channel width.
    std::vector<std::unique_ptr<ChannelResizeHandle>> channelResizeHandles_;
    void wireChannelResizeHandle(ChannelResizeHandle& handle);
    void layoutChannelResizeHandles(int containerHeight);
    static int getTopLevelStripWidth(const ChannelStrip& strip);
    static int orderedStripWidth(const juce::Component& strip);
    std::vector<TrackId> getLayoutEditTargets(TrackId clickedId, bool allVisible) const;
    void applyChannelWidthDelta(TrackId clickedId, int deltaX, const juce::ModifierKeys& mods);
    void finishChannelWidthResize(const juce::ModifierKeys& mods);
    void resetChannelWidths(TrackId clickedId, const juce::ModifierKeys& mods);
    void applyTrackWidthPreset(int width);
    void commitChannelWidthResize();
    static void executeMixerLayoutCommands(const juce::String& description,
                                           std::vector<std::unique_ptr<UndoableCommand>> commands);

    // Left-edge vertical rail of view-toggle buttons (sends, routing, monitor,
    // mini oscilloscope, mini spectrum, mini FX chain). State persisted via
    // Config; the rail's onToggleChanged triggers a relayout of all strips.
    std::unique_ptr<MixerToggleRail> toggleRail_;

    void rebuildChannelStrips();
    void layoutPinnedStrips(juce::Rectangle<int>& bounds);
    void relayoutAllStrips();
    void refreshAllAnalyserSettings();
    // Ensure every non-master track has (or lacks) the Oscilloscope /
    // Spectrum Analyzer post-FX device to match the mixer rail toggles.
    static void reconcileAnalysisDevices();
    bool isResizeDragging_ = false;
    bool highlighting_ = false;  // A decoration highlight was fading on the last tick
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    bool wasPlaying_ = false;             // tracks transport edge to auto-reset peak holds
    std::uint64_t seenPublishCount_ = 0;  // the engine publish the analysers last re-read at
    TrackNamesSnapshot namesAtBuild_;
    bool pendingResizeUpdate_ = false;
    bool pendingSendResizeUpdate_ = false;
    std::vector<TrackId> channelWidthResizeTargets_;
    std::unordered_map<TrackId, int> channelWidthResizeStartValues_;
    std::unordered_map<TrackId, int> channelWidthResizeStartEffective_;
    int channelWidthResizeClickedStartWidth_ = 100;

    // Selection state
    int selectedChannelIndex = 0;  // Track index, -1 for no selection
    bool selectedIsMaster = false;

    // View mode state
    const ViewMode currentViewMode_ = ViewMode::Mix;  // the only mode the mixer is on screen in

    // Custom look and feel for faders
    MixerLookAndFeel mixerLookAndFeel_;

    // Debug panel for tweaking metrics (F12 to toggle)
    std::unique_ptr<MixerDebugPanel> debugPanel_;

    // Channel resize state
    static constexpr int resizeZoneWidth_ = 6;
    static constexpr int minChannelWidth_ = 80;
    static constexpr int maxChannelWidth_ = 160;
    bool isResizingChannel_ = false;
    int resizeStartX_ = 0;
    int resizeStartWidth_ = 0;

    // Audio engine for metering
    AudioEngine* audioEngine_ = nullptr;

    static bool isInChannelResizeZone(const juce::Point<int>& pos);

    // Plugin drag-and-drop state
    bool showPluginDropOverlay_ = false;
    juce::Component::SafePointer<juce::Component> dropTargetStrip_;  // Null = new track
    /** @brief The channel or aux strip showing at @p position, or null. */
    juce::Component* stripUnder(juce::Point<int> position) const;

    // Dragging a strip by its head reorders it, or moves it into or out of a group.
    struct StripDropTarget {
        bool valid = false;
        bool ontoGroup = false;               // Outlines the group; otherwise a line at lineX
        TrackId parentId = INVALID_TRACK_ID;  // The top level when invalid
        TrackId beforeId = INVALID_TRACK_ID;  // The parent's end when invalid
        int lineX = 0;                        // In the channel container
    };
    struct StripColumn {
        juce::Range<int> x;  // In the channel container
        TrackId trackId = INVALID_TRACK_ID;
        TrackId parentId = INVALID_TRACK_ID;
        bool isGroup = false;
    };
    void updateStripShades();
    StripDropTarget stripDropTarget_;
    std::unique_ptr<juce::Component> stripDropLine_;
    /** @brief Every strip's own column, left to right, nested ones after their group's. */
    std::vector<StripColumn> stripColumns() const;
    StripDropTarget findStripDropTarget(TrackId draggedId, int x) const;
    void showStripDropTarget(const StripDropTarget& target);
    void updateStripDropTarget(TrackId draggedId, const juce::MouseEvent& event);
    void dropDraggedStrip(TrackId draggedId);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MixerView)
};

}  // namespace magda
