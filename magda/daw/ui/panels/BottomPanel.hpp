// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <functional>
#include <memory>

#include "../components/common/GridDivisionMenu.hpp"
#include "../state/TimelineController.hpp"
#include "TabbedPanel.hpp"
#include "core/ClipManager.hpp"
#include "core/PluginPreferences.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"
#include "project/ProjectManager.hpp"
#include "utils/ScopedListener.hpp"

namespace magda {

class DraggableValueLabel;
class SvgButton;
class EditToolButtons;

namespace daw::audio {
class MagdaDevice;
}

namespace daw::ui {
class AudioClipPropertiesContent;
class ChordPanelContent;
class ClipTimeBendView;
class PostFxPanelContent;
}  // namespace daw::ui

/**
 * @brief Bottom panel with automatic content switching based on selection
 *
 * Automatically shows:
 * - Empty content when nothing is selected
 * - TrackChain when a track is selected (no clip)
 * - PianoRoll when a MIDI clip is selected
 * - WaveformEditor when an audio clip is selected
 * - Tab bar with "Piano Roll" | "Drum Grid" for any MIDI clip
 */
class BottomPanel : public daw::ui::TabbedPanel,
                    public juce::DragAndDropTarget,
                    public ClipManagerListener,
                    public TrackManagerListener,
                    public SelectionManagerListener,
                    public PluginPreferences::Listener,
                    public TimelineStateListener,
                    public ProjectManagerListener,
                    private juce::ChangeListener {
  public:
    BottomPanel();
    ~BottomPanel() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    /** The audio editor's tool keys; the MIDI editors take their own. */
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;
    // Re-applies themed colours to the editor-header controls that capture a
    // resolved juce::Colour at construction (the plain TextButtons and grid
    // labels), so a runtime theme change takes effect without a rebuild. The
    // SvgButtons re-resolve from stored palette roles on repaint and need no
    // help here.
    void lookAndFeelChanged() override;

    // Legacy API for compatibility
    static void setCollapsed(bool collapsed);

    // Get the current content type being displayed
    daw::ui::PanelContentType getActiveContentType() const;

    // Callback for double-click on header — requests optimal panel height
    std::function<void()> onHeaderDoubleClick;

    // Callback when the piano roll's fullscreen toggle is clicked (issue #1282).
    // MainComponent assigns this to actually flip layout state.
    std::function<void()> onFullscreenToggleRequested;

    // Reflect the current fullscreen state on the piano roll's toggle icon.
    // Called by MainComponent after togglePianoRollFullscreen() flips state.
    void setPianoRollFullscreenActive(bool active);

    // ClipManagerListener
    void clipsChanged() override;
    void clipSelectionChanged(ClipId clipId) override;
    void clipPropertyChanged(ClipId clipId) override;

    // TrackManagerListener
    void tracksChanged() override;
    void trackSelectionChanged(TrackId trackId) override;

    // SelectionManagerListener — multi-clip selections bypass ClipManager's
    // single-clip selection, so the panel needs these to react (#1499 editor
    // multi-select: waveform placeholder + multi-capable properties panel).
    void selectionTypeChanged(SelectionType newType) override;
    void multiClipSelectionChanged(const std::unordered_set<ClipId>& clipIds) override;

    // PluginPreferences::Listener
    void drumGridPreferenceChanged(const juce::String& pluginIdentifier) override;

    // TimelineStateListener
    void timelineStateChanged(const TimelineState& state, ChangeFlags changes) override;

    // ProjectManagerListener: the key chip follows the song key
    void projectOpened(const ProjectInfo& info) override;
    void projectClosed() override;
    void projectPropertiesChanged() override;

    // DragAndDropTarget implementation (plugin drops)
    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

  protected:
    juce::Rectangle<int> getTabBarBounds() override;
    juce::Rectangle<int> getContentBounds() override;
    void onContentWillSwitch(daw::ui::PanelContent* outgoing,
                             daw::ui::PanelContent* incoming) override;

  private:
    void updateContentBasedOnSelection();

    bool shouldShowHeaderFor(daw::ui::PanelContent* content) const;
    void syncHeaderVisibility(daw::ui::PanelContent* content);

    // Editor tab icons for switching between Piano Roll and Drum Grid
    std::unique_ptr<SvgButton> pianoRollTab_;
    std::unique_ptr<SvgButton> drumGridTab_;

    // Fullscreen toggle for MIDI editor views (issue #1282).
    // Visible whenever the active content is PianoRoll or DrumGridClipView.
    std::unique_ptr<SvgButton> fullscreenToggle_;
    std::unique_ptr<magda::SvgButton> hideButton_;  // Collapses and reopens the panel
    bool hideButtonShowsOpen_ = false;
    static constexpr int kHideButtonSize = 20;
    /// Centres the hide button in @p slot, its icon following the collapse state.
    void placeHideButton(juce::Rectangle<int> slot);

    // Multi-track overlay selector (ghost notes from other tracks, #1281).
    // Visible alongside the editor tabs; lit while any overlay track is on.
    std::unique_ptr<SvgButton> overlayTracksButton_;
    void updateOverlayTracksButtonState();

    // Centralised header bar — content types populate it via populateHeader()
    class HeaderBar;
    std::unique_ptr<HeaderBar> headerBar_;

    // v1 MIDI editor toolbar: edit tools and the song-key chip (piano roll and drum grid only)
    class KeyChip;
    std::unique_ptr<EditToolButtons> toolButtons_;
    std::unique_ptr<EditToolButtons> envelopeToolButtons_;  // audio editor, envelope mode
    std::unique_ptr<EditToolButtons> sampleToolButtons_;    // audio editor, sample view
    std::unique_ptr<KeyChip> keyChip_;
    class ClipNameChip;
    std::unique_ptr<ClipNameChip> clipNameChip_;
    bool usesV1Toolbar() const;
    int headerHeight() const;
    void layoutV1Toolbar(juce::Rectangle<int> headerBounds);
    void layoutV1AudioToolbar(juce::Rectangle<int> headerBounds);
    void setPropsPanelCollapsed(bool collapsed);
    void showKeyChipMenu();
    void refreshKeyDisplay();
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    void addMidiControlsToHeader();
    void addGridControlsToHeader();
    void removeMidiControlsFromHeader();
    void hideMidiHeaderControls();
    void layoutMidiHeaderControls(juce::Rectangle<int> headerBounds);

    // Clip id of the clip currently open in the active editor (MIDI or waveform),
    // or INVALID_CLIP_ID if the active content isn't a clip editor.
    ClipId getActiveEditingClipId() const;
    /// Tells SelectionManager which clip the panel shows once whatever moved it has settled.
    void queueClipInEditor();
    bool clipInEditorQueued_ = false;
    // Reflect the active clip's source-loop state on the header loop toggle.
    void syncLoopButtonState();
    void syncGainEnvelopeButtonState();
    /** The audio editor toolbox on screen, or null. */
    EditToolButtons* shownAudioTools() const;
    void setGridDivisionFromPicker(int numerator, int denominator);
    /// The open editor's own grid for a clip editor; the arrangement's otherwise (#3694).
    void sendGridToActiveEditor();
    void updateGridDivisionFace();
    void syncClipEnabledButtonState();

    bool showEditorTabs_ = false;
    bool showChordEditor_ = false;  // the chord clip editor, which shares the v1 toolbar
    bool updatingTabs_ = false;     // Guard against re-entrancy
    static constexpr int SIDEBAR_WIDTH = 32;

    // Persisted user preference: which MIDI editor view
    // 0 = Piano Roll (default), 1 = Drum Grid
    int lastEditorTabChoice_ = 0;
    ClipId lastEditorClipId_ = INVALID_CLIP_ID;  // Track which clip we auto-defaulted for

    void onEditorTabChanged(int tabIndex);
    static void showDrumGridTabContextMenu(juce::Point<int> screenPos);

    // Mouse listener attached to drumGridTab_ to forward right-clicks to the
    // context-menu handler. SvgButton's onClick is left-click only.
    std::unique_ptr<juce::MouseListener> drumGridTabRightClick_;

    // Header controls (visible when showEditorTabs_ is true)
    std::unique_ptr<juce::TextButton> timeModeButton_;
    std::unique_ptr<DraggableValueLabel> gridNumeratorLabel_;
    std::unique_ptr<juce::Label> gridSlashLabel_;
    std::unique_ptr<DraggableValueLabel> gridDenominatorLabel_;
    std::unique_ptr<daw::ui::GridDivisionButton> gridDivisionButton_;
    std::unique_ptr<juce::TextButton> autoGridButton_;
    std::unique_ptr<juce::TextButton> snapButton_;
    std::unique_ptr<SvgButton> loopButton_;          // toggles the clip's source loop
    std::unique_ptr<SvgButton> clipEnabledButton_;   // enable/disable the edited clip (#1736)
    std::unique_ptr<SvgButton> gainEnvelopeButton_;  // shows the audio clip's gain envelope (#3064)
    std::unique_ptr<SvgButton> bendButton_;
    std::unique_ptr<SvgButton> chordWheelButton_;  // chord editor: opens the circle-of-fifths wheel

    // Header control state
    bool relativeTimeMode_ = false;
    bool isAutoGrid_ = true;
    int gridNumerator_ = 1;
    int gridDenominator_ = 4;
    bool isSnapEnabled_ = true;

    // RAII listener registration — handles late TimelineController availability
    ScopedListener<TimelineController, TimelineStateListener> timelineListenerGuard_{this};

    bool showPluginDropOverlay_ = false;

    // Cached so a piano roll instance created later picks up the right icon.
    bool pianoRollFullscreenActive_ = false;

    // Audio clip properties side panel (right side, resizable)
    std::unique_ptr<daw::ui::AudioClipPropertiesContent> audioPropsPanel_;
    bool showPropsPanel_ = false;
    bool propsPanelCollapsed_ = false;
    int propsPanelWidth_ = 350;
    static constexpr int PROPS_MIN_WIDTH = 300;
    static constexpr int PROPS_MAX_WIDTH = 500;
    static constexpr int PROPS_COLLAPSE_THRESHOLD = 60;
    static constexpr int RESIZE_HANDLE_SIZE = 3;

    // Resize handle and collapse button for properties panel
    class PropsResizeHandle;
    std::unique_ptr<PropsResizeHandle> propsResizer_;

    // Chord analysis side panel (right side, for MIDI device tracks). The engine
    // it reads is held here, declared first so it outlives the panel.
    std::shared_ptr<daw::audio::MagdaDevice> chordEngineDevice_;
    std::unique_ptr<daw::ui::ChordPanelContent> chordPanel_;
    bool showChordPanel_ = false;
    bool chordPanelCollapsed_ = false;
    int chordPanelWidth_ = 450;
    static constexpr int CHORD_MIN_WIDTH = 300;
    static constexpr int CHORD_MAX_WIDTH = 600;

    std::unique_ptr<PropsResizeHandle> chordResizer_;
    std::unique_ptr<magda::SvgButton> chordCollapseButton_;

    // Post-FX side panel (right side, shown when a track is selected AND the
    // user has opened it via the TrackChain header toggle).
    std::unique_ptr<daw::ui::PostFxPanelContent> postFxPanel_;
    bool showPostFxPanel_ = false;  // derived: TrackChain content && postFxOpen_
    bool postFxOpen_ = false;       // user/auto open state (header toggle)
    // User-resized width, clamped to [POSTFX_MIN_WIDTH, 70% of the panel]. It
    // can shrink well below half and grow up to 70% (the FX chain keeps >= 30%).
    // -1 means "not yet sized" -> opens at ~35% of the panel.
    int postFxPanelWidth_ = -1;
    static constexpr int POSTFX_MIN_WIDTH = 240;

    std::unique_ptr<PropsResizeHandle> postFxResizer_;

    // Time bend side panel (right side, in the MIDI editors), opened by the header's
    // Time Bend button (#3044).
    std::unique_ptr<daw::ui::ClipTimeBendView> timeBendPanel_;
    bool timeBendOpen_ = false;
    bool showTimeBendPanel_ = false;  // derived: timeBendOpen_ && a MIDI clip in the editor
    int timeBendPanelWidth_ = 380;
    static constexpr int TIMEBEND_MIN_WIDTH = 280;
    static constexpr int TIMEBEND_MAX_WIDTH = 900;
    std::unique_ptr<PropsResizeHandle> timeBendResizer_;
    void updateTimeBendPanel(bool inMidiEditor, ClipId selectedClip);

    void ensureChordPanelCreated();
    void ensurePostFxPanelCreated();
    int effectivePostFxWidth() const;  // postFxPanelWidth_ clamped to [min, 70%]
    // Recompute showPostFxPanel_ and (re)create + point the panel at the track.
    // allowAutoReveal opens it when the track already has post-fx devices (used
    // on selection, not when the user explicitly toggles).
    void updatePostFxPanel(bool onTrackChain, TrackId selectedTrack, bool allowAutoReveal);
    void syncPostFxToggleButton();  // wire + light the TrackChain header toggle
    void setPostFxOpen(bool open);  // header-toggle handler
    void setupHeaderControls();
    // Single source for the header controls' themed colours; shared by
    // setupHeaderControls() and lookAndFeelChanged().
    void refreshHeaderControlColours();
    void applyTimeModeToContent();
    void syncGridStateFromTimeline();
    void syncGridControlsFromContent();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(BottomPanel)
};

}  // namespace magda
