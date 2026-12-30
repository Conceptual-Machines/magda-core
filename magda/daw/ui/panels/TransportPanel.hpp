// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <vector>

#include "../../core/AutomationTypes.hpp"
#include "../../engine/AudioEngine.hpp"
#include "../components/common/BarsBeatsTicksLabel.hpp"
#include "../components/common/DraggableValueLabel.hpp"
#include "../components/common/GridDivisionMenu.hpp"
#include "../components/common/SvgButton.hpp"
#include "AbletonLinkChip.hpp"
#include "CpuDeadlineMark.hpp"
#include "TransportLayout.hpp"
#include "TransportTextWidths.hpp"
#include "core/Config.hpp"
#include "core/MixAnalysisService.hpp"
#include "core/TempoUtils.hpp"
#include "project/ProjectManager.hpp"
#include "ui/state/TransportExtensions.hpp"

namespace magda {

class QwertyMidiKeyboard;

// Greys out / re-enables the transport when an offline mix-analysis render owns
// the edit (#886) -- playback is blocked then, so the controls shouldn't look live.
class TransportPanel : public juce::Component,
                       public juce::TooltipClient,
                       public MixAnalysisService::Listener,
                       private juce::ChangeListener {
  public:
    TransportPanel();
    ~TransportPanel() override;

    // MixAnalysisService::Listener
    void mixAnalysisChanged() override;

    void paint(juce::Graphics& g) override;
    // Draws the W/T/L mode glyph on top of the (now letterless) automation
    // button, and the count-in length inside the count-in ring. Runs after
    // children paint, so the glyphs sit above the SVGs.
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    // Re-pulls every child's themed text colour from the active palette on a
    // runtime theme switch. The value labels cache a concrete Colour, so they
    // need re-applying rather than repainting to pick up the new theme.
    void lookAndFeelChanged() override;

    /** @brief Flip the metronome button and report it, as a click does. */
    void toggleMetronome();
    /** @brief Set the metronome button and report it. */
    void setMetronomeEnabled(bool enabled);

    // Transport control callbacks
    std::function<void()> onPlay;
    std::function<void()> onStop;
    std::function<void()> onRecord;
    std::function<void()> onPause;
    std::function<void(bool)> onLoop;
    std::function<void(double)> onTempoChange;
    std::function<void(bool)> onMetronomeToggle;
    std::function<void(int)> onCountInModeChange;  // 0=none, 1=1bar, 2=2bars, 3=2beats, 4=1beat
    std::function<void(bool)> onSnapToggle;
    std::function<void(int, int)> onTimeSignatureChange;
    std::function<void(bool, int, int)> onGridQuantizeChange;  // (autoGrid, numerator, denominator)
    std::function<void(bool)> onAutomationWriteToggle;
    // Fires whenever the user changes the active automation mode via the
    // transport's split-button menu, OR toggles arm/disarm. The argument is
    // the resolved mode the engine should adopt (Off when disarmed).
    std::function<void(AutomationMode)> onAutomationModeChanged;

    // Navigation callbacks
    std::function<void()> onGoHome;
    std::function<void()> onGoToPrev;
    std::function<void()> onGoToNext;
    std::function<void(double)> onPlayheadEdit;            // beats
    std::function<void(double, double)> onLoopRegionEdit;  // startBeats, endBeats
    std::function<void(bool)> onPunchInToggle;
    std::function<void(bool)> onPunchOutToggle;
    std::function<void(double, double)> onPunchRegionEdit;    // startBeats, endBeats
    std::function<void(double, double)> onTimeSelectionEdit;  // startBeats, endBeats
    std::function<void(double)> onEditCursorEdit;             // beats
    std::function<void()> onBackToArrangement;

    // Positions and ranges are beats; the playhead's seconds feed only the clock text.
    void setPlayheadPosition(double beats, double seconds);
    void setEditCursorPosition(double beats);
    void setTimeSelection(double startBeats, double endBeats, bool hasSelection);
    void setLoopRegion(double startBeats, double endBeats, bool loopEnabled);
    void setTempo(double bpm);
    // Display-only: updates just the BPM readout, e.g. to follow a tempo curve during playback.
    void setLiveTempoDisplay(double bpm);
    void setTimeSignatures(const TimeSignatureMap& signatures);
    void setSnapEnabled(bool enabled);
    void setCountInMode(int mode);
    void setGridQuantize(bool autoGrid, int numerator, int denominator, bool isBars = false);
    void setPunchRegion(double startBeats, double endBeats, bool punchInEnabled,
                        bool punchOutEnabled);

    void setAutomationWriteEnabled(bool enabled);
    void setAutomationMode(AutomationMode mode);
    AutomationMode getAutomationMode() const {
        return automationMode_;
    }
    void setQwertyKeyboardEnabled(bool enabled);

    /** Handed in from MainWindow so right-clicking the QWERTY toggle can pop
     *  up the interactive keyboard layout hint. */
    void setQwertyKeyboard(QwertyMidiKeyboard* keyboard) {
        qwertyKeyboard_ = keyboard;
    }

    std::function<void(bool)> onQwertyKeyboardToggled;

    void mouseDown(const juce::MouseEvent& e) override;

    // Enable/disable transport controls (e.g., during device loading)
    void setTransportEnabled(bool enabled);

    // Sync play state from external sources (e.g., SessionClipScheduler starting transport)
    void setPlaybackState(bool playing);
    void setRecordingState(bool recording);

    // Shows back-to-arrangement while any track plays from Session View.
    void setAnyTrackInSessionMode(bool anyInSession);

    /// The AI console's button (#3836): shown unless the console is off, lit while it is open.
    std::function<void()> onAIConsole;
    void setAIConsoleAvailable(bool available);
    void setAIConsoleOpen(bool open);

    /** @brief Light the Ableton Link chip while Link is on. */
    void setAbletonLink(bool enabled);
    /** @brief Blink the chip's LED while a start waits for the session's downbeat. */
    void setAbletonLinkWaiting(bool waiting);
    /** @brief Where the session is in its bar, which the chip's LED flashes in time with. */
    void setAbletonLinkPhase(std::function<std::optional<double>()> barPhase);

    // CPU usage display (0.0 to 1.0)
    void setCpuUsage(float usage);
    /// The slowest recent block's render time over its deadline; 1.0 or more is a missed block.
    void setCpuDeadline(float worstBlock);

    /// Clicking the CPU readout, which opens the expanded view (#3357).
    std::function<void()> onCpuReadoutClicked;
    void setXrunCount(int count);
    void setAudioDeviceInfo(const juce::String& deviceName, double sampleRate, int bufferSize);

    // The rolling master buffer behind MEM and KEEP (#2311).
    void setMemoryMeter(const RecentCaptureMeter& meter);
    /// The capture button: opens the panel of what was just played (#3053).
    std::function<void()> onCapture;
    void setCapturePanelOpen(bool open);
    /// MEM is the capture buffer's on/off switch.
    void mouseMove(const juce::MouseEvent& e) override;
    juce::String getTooltip() override;

  private:
    void showCountInMenu();
    static juce::String countInModeLabel(int mode);

    // Transport controls (left section)
    std::unique_ptr<SvgButton> playButton;
    std::unique_ptr<SvgButton> stopButton;
    std::unique_ptr<SvgButton> recordButton;
    std::unique_ptr<SvgButton> pauseButton;

    // Navigation buttons
    std::unique_ptr<SvgButton> homeButton;
    std::unique_ptr<SvgButton> prevButton;
    std::unique_ptr<SvgButton> nextButton;

    // Automation write button
    std::unique_ptr<SvgButton> automationWriteButton;
    std::unique_ptr<juce::Label> automationWriteLabel;

    // Loop button
    std::unique_ptr<SvgButton> loopButton;
    std::unique_ptr<SvgButton> backToArrangementButton;  // floats; see updateBackToArrangement
    bool anyTrackInSession_ = false;
    void updateBackToArrangement();

    std::unique_ptr<SvgButton> aiConsoleButton;
    bool aiConsoleAvailable_ = true;

    // QWERTY MIDI keyboard toggle
    std::unique_ptr<SvgButton> qwertyKeyboardButton;
    QwertyMidiKeyboard* qwertyKeyboard_ = nullptr;  // owned by MainWindow

    // Overflow menu button — pinned right, hosts items that don't fit on narrow
    // panels (QWERTY toggle, automation write, etc.). Always visible when any
    // collapsible item is hidden; hidden when everything fits.
    std::unique_ptr<SvgButton> overflowButton;
    void showOverflowMenu();

    // Buttons extensions add (#3673), in the registry's order.
    struct ExtensionButton {
        juce::String id;
        juce::String iconSvg;
        std::unique_ptr<SvgButton> button;
    };
    std::vector<ExtensionButton> extensionButtons_;
    void syncExtensionButtons();
    /// A plain glyph on the tile of the built-in transport icons.
    static void styleTileButton(SvgButton& button);
    static void fitTileButton(SvgButton& button, juce::Rectangle<int> bounds);
    void paintExtensionStatus(juce::Graphics& g) const;
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    // Punch in/out button
    std::unique_ptr<SvgButton> punchInButton;
    std::unique_ptr<SvgButton> punchOutButton;
    // A right-click opens the range popup; the click that follows must not toggle.
    bool punchRightClicked_ = false;
    void showPunchRangePopup();

    // Playhead position (editable BarsBeatsTicksLabel)
    std::unique_ptr<BarsBeatsTicksLabel> playheadPositionLabel;

    // Edit cursor position (editable BarsBeatsTicksLabel)
    std::unique_ptr<BarsBeatsTicksLabel> editCursorLabel;

    // Selection start/end (editable BarsBeatsTicksLabels)
    std::unique_ptr<BarsBeatsTicksLabel> selectionStartLabel;
    std::unique_ptr<BarsBeatsTicksLabel> selectionEndLabel;

    // Loop start/end (editable BarsBeatsTicksLabels)
    std::unique_ptr<BarsBeatsTicksLabel> loopStartLabel;
    std::unique_ptr<BarsBeatsTicksLabel> loopEndLabel;

    // Tempo (DraggableValueLabel)
    std::unique_ptr<DraggableValueLabel> tempoLabel;

    // Grid quantize controls
    std::unique_ptr<juce::TextButton> autoGridButton;
    std::unique_ptr<DraggableValueLabel> gridNumeratorLabel;
    std::unique_ptr<DraggableValueLabel> gridDenominatorLabel;
    std::unique_ptr<juce::Label> gridSlashLabel;
    std::unique_ptr<daw::ui::GridDivisionButton> gridDivisionButton;

    // Metronome, snap, time signature
    std::unique_ptr<SvgButton> metronomeButton;
    /// Switches Ableton Link through Config, which the session follows (#929).
    std::unique_ptr<daw::ui::AbletonLinkChip> linkChip;
    /// Blinks Play while a start waits for the Link session's downbeat (#3188).
    juce::TimedCallback playWaitBlink_{[this] { playButton->setActive(!playButton->isActive()); }};
    // Count-in gets its own icon above the metronome rather than living behind
    // a right-click on it. The menu sets when recording starts, not how the
    // metronome clicks, and hiding it on the metronome invited that reading.
    std::unique_ptr<SvgButton> countInButton;
    std::unique_ptr<juce::TextButton> snapButton;
    std::unique_ptr<DraggableValueLabel> timeSigNumeratorLabel;
    std::unique_ptr<DraggableValueLabel> timeSigDenominatorLabel;

    void updateRangeVisibility();

    // Keeps the latest pass of the rolling master buffer.
    std::unique_ptr<SvgButton> captureButton;
    RecentCaptureMeter memory_;
    bool memoryRecording_ = false;

    static void styleToggle(juce::TextButton& button, juce::Colour offFill, juce::Colour offText,
                            juce::Colour onFill, juce::Colour onText);
    void applyToggleColours();
    void paintFrame(juce::Graphics& g, juce::Rectangle<int> area) const;
    void paintPunchTile(juce::Graphics& g) const;
    void paintMemory(juce::Graphics& g) const;
    void paintRanges(juce::Graphics& g) const;
    void paintCpu(juce::Graphics& g) const;
    void paintCpuDeadline(juce::Graphics& g, juce::Rectangle<float> valueArea) const;

    // Where every child sits and which sections survived the last resized().
    // paint() and the overflow menu read it rather than keeping their own copy
    // of the arithmetic.
    daw::ui::transport::Layout layout_;

    // Button styling
    static void styleTransportButton(SvgButton& button, ColourRole accentRole,
                                     bool activeGlyphUsesAccent = false);
    void setupTransportButtons();
    void setupTimeDisplayBoxes();
    void setupTempoAndQuantize();
    // Re-lays the bar out once a readout's bar number outgrows the digits its
    // box was measured for, or shrinks back.
    void refitTimecodes();
    int timecodeBarDigits_ = daw::ui::transport::kMinTimecodeBarDigits;
    // Applies every themed text colour to the child value labels from the
    // active palette. Shared by initial setup and runtime theme changes.
    void applyThemedLabelColours();
    // Same, for the children that cache a resolved juce::Font rather than
    // fetching one at paint time.
    void applyThemedLabelFonts();

    // State
    bool isPlaying = false;
    bool isRecording = false;
    bool isPaused = false;
    bool isLooping = false;
    bool isAutomationWriteEnabled = false;
    // Selected automation mode for the next arm. Stays sticky across disarm so
    // the user's last choice is preserved when they re-arm. Defaults to Write
    // to match historical single-toggle behavior.
    AutomationMode automationMode_ = AutomationMode::Write;
    void showAutomationModeMenu();
    void emitCurrentAutomationMode();
    void updateAutomationLabelText();
    void updateAutomationWriteLabelVisibility();
    bool isSnapEnabled = true;
    bool isAutoGrid = true;
    int gridNumerator = 1;
    int gridDenominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;
    int lastAutoNumerator = 1;
    int lastAutoDenominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;
    bool lastAutoWasBars = false;
    bool isPunchInEnabled = false;
    bool isPunchOutEnabled = false;
    double currentTempo = DEFAULT_BPM;
    int timeSignatureNumerator = DEFAULT_TIME_SIGNATURE_NUMERATOR;
    int timeSignatureDenominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;
    TimeSignatureMap timeSignatures_;
    /// The most beats a bar of the project has, which the readouts make room for.
    int mostBeatsPerBar() const;
    int countInMode_ = 0;  // 0=none, 1=1bar, 2=2bars, 3=2beats, 4=1beat

    // The playhead in seconds, drawn beside the headline readout.
    juce::String clockText_ = "0:00.000";

    // Cached display state in beats; the clock keeps its seconds
    double cachedPlayheadBeats = 0.0;
    double cachedPlayheadSeconds = 0.0;
    double cachedEditCursorBeats = 0.0;
    double cachedSelectionStart = -1.0;
    double cachedSelectionEnd = -1.0;
    bool cachedSelectionActive = false;
    double cachedLoopStart = -1.0;
    double cachedLoopEnd = -1.0;
    bool cachedLoopEnabled = false;
    double cachedPunchStart = -1.0;
    double cachedPunchEnd = -1.0;
    bool cachedPunchInEnabled = false;
    bool cachedPunchOutEnabled = false;

    // CPU usage display (right side)
    std::unique_ptr<juce::Label> cpuTitleLabel;
    std::unique_ptr<juce::Label> cpuValueLabel;
    float currentCpuUsage = 0.0f;
    float peakCpuUsage = 0.0f;
    int peakDecayCounter_ = 0;
    daw::ui::transport::CpuDeadlineMark cpuDeadline_;
    int currentXrunCount_ = 0;
    juce::String audioDeviceName_;
    double audioSampleRate_ = 0.0;
    int audioBufferSize_ = 0;
    juce::String lastTooltip_;
    void updateCpuTooltip();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TransportPanel)
};

}  // namespace magda
