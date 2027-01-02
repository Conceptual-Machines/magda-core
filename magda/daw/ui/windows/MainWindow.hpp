// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "../../core/Config.hpp"
#include "../../core/SelectionManager.hpp"
#include "../components/common/Toast.hpp"
#include "../dialogs/ExportAudioDialog.hpp"
#include "../dialogs/ExportMidiDialog.hpp"
#include "../layout/LayoutConfig.hpp"
#include "CommandIDs.hpp"
#include "MenuManager.hpp"
#include "core/TrackManager.hpp"
#include "core/ViewModeController.hpp"
#include "core/ViewModeState.hpp"
#include "core/controllers/MidiLearnCoordinator.hpp"
#include "project/ProjectManager.hpp"

namespace magda {

enum class TrackBounceTarget;
class TransportPanel;
class CapturePanel;
class ThemeFileWatcher;

class LeftPanel;
class RightPanel;
class MainView;
class SessionView;
class MixerView;
class BottomPanel;
class FooterBar;
class AudioEngine;
class QwertyMidiKeyboard;
class AbletonLinkSession;
class MidiClockFollower;
class PlaybackPositionTimer;
class KeyMappingStore;

namespace daw::ui {
class PanelFocusTracker;
class CpuLoadWindow;
class AIConsoleHost;
}  // namespace daw::ui

class MainWindow : public juce::DocumentWindow,
                   public ProjectManagerListener,
                   private ConfigListener,
                   private juce::Timer {
  public:
    MainWindow(AudioEngine* audioEngine = nullptr);
    ~MainWindow() override;

    void closeButtonPressed() override;
    void lookAndFeelChanged() override;
    void minimisationStateChanged(bool isNowMinimised) override;

    // ProjectManagerListener
    void projectOpened(const ProjectInfo& info) override;
    void projectSaved(const ProjectInfo& info) override;
    void projectClosed() override;
    void projectDirtyStateChanged(bool isDirty) override;

    // ConfigListener
    void configChanged() override;

    void timerCallback() override;

    /**
     * @brief Open a .mgd project file (used by menu, command line, and OS file association).
     *
     * Loads in the background; @p onFinished runs whether or not it opened.
     */
    void openProjectFile(const juce::File& file, std::function<void()> onFinished = {});

    /** Restore a selected recovery snapshot as the current project. */
    bool recoverProject(const RecoveryEntry& entry);
    void showRecoveryBrowser();
    void offerRecovery(const RecoveryEntry& entry);

    /** Import a .dawproject interchange archive as a new unsaved project. */
    void importDawProjectFile(const juce::File& file);

    /** Re-read panel visibility from Config and apply immediately. */
    void applyPanelVisibilityFromConfig();

    /** Re-read layout settings (e.g. headers side) from Config and apply. */
    void applyLayoutFromConfig();

    juce::ApplicationCommandManager& getCommandManager();

  private:
    void updateWindowTitle();
    void applyThemeFromConfig();
    // Re-reads the UI density multiplier, rescales the spacing tokens on
    // LayoutConfig / MixerMetrics, and relayouts every window. Spacing-only
    // token changes don't resize parent panels, so a plain resized() won't
    // cascade; this forces a recursive relayout.
    void applyDensityFromConfig();
    // Re-broadcasts a look-and-feel change when the UI font family changes, so
    // components re-fetch fonts from FontManager and repaint.
    void applyFontFromConfig();
    // Re-applies the active palette to every shared LookAndFeel and broadcasts
    // a look-and-feel change to all top-level windows. Shared by the config
    // switch and hot-reload.
    void refreshThemedLookAndFeels();
    // Hot-reload callback: the active user theme file changed on disk.
    void onActiveThemeFileChanged();
    // Offered after load when clip/take/sampler paths no longer exist. The
    // individual steps are asynchronous so file choosers never block audio or
    // the message thread.
    void offerMissingMediaRecovery(std::vector<ProjectManager::MissingMediaFile> missing,
                                   std::uint64_t generation);
    void chooseMissingMediaSearchFolder(std::vector<ProjectManager::MissingMediaFile> missing,
                                        std::uint64_t generation);
    void locateMissingMediaFiles(std::vector<ProjectManager::MissingMediaFile> missing,
                                 size_t index, std::uint64_t generation, int repairedCount);
    void completeMissingMediaSearch(std::uint64_t generation,
                                    std::vector<ProjectManager::MissingMediaFile> missing,
                                    std::vector<ProjectManager::MissingMediaReplacement> matches,
                                    bool cancelled);
    void finishMissingMediaRecovery(const juce::String& message, std::uint64_t generation);
    bool isCurrentProjectGeneration(std::uint64_t generation) const;
    class MainComponent;
    MainComponent* mainComponent = nullptr;       // Raw pointer - owned by DocumentWindow
    AudioEngine* externalAudioEngine_ = nullptr;  // Non-owning pointer to external engine

    // File chooser for async file import
    std::unique_ptr<juce::FileChooser> fileChooser_;
    std::string appliedTheme_;
    std::uint64_t projectOpenGeneration_ = 0;
    // Last-applied density multiplier; -1 forces the first apply to run.
    float appliedDensityScale_ = -1.0f;
    std::string appliedFontFamily_;
    double appliedFontScale_ = 1.0;
    bool permissionPromptActive_ = false;

    // Hot-reload for user JSON themes: armed while a user theme is active,
    // idle for built-ins. activeThemeFile_ is the file currently watched.
    std::unique_ptr<ThemeFileWatcher> themeWatcher_;
    juce::File activeThemeFile_;

    void setupMenuBar();
    void setupMenuCallbacks();

    // Export helper methods. selection is the arrangement time selection read when
    // the dialog opened, invalid when there was none.
    void performExport(const ExportAudioDialog::Settings& settings, AudioEngine* engine,
                       BeatRange selection);
    // The actual chooser + render flow, after performExport's pre-checks pass.
    void launchAudioExport(const ExportAudioDialog::Settings& settings, AudioEngine* engine,
                           BeatRange selection);
    void performMidiExport(const ExportMidiDialog::Settings& settings, BeatRange selection);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
};

class MainWindow::MainComponent : public juce::Component,
                                  public juce::DragAndDropContainer,
                                  public juce::ApplicationCommandTarget,
                                  public ViewModeListener,
                                  public SelectionManagerListener,
                                  public TrackManagerListener,
                                  public magda::MidiLearnCoordinatorListener {
  public:
    MainComponent(AudioEngine* externalEngine = nullptr);
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Keyboard handling
    bool keyPressed(const juce::KeyPress& key) override;
    /// Whether @p command's key is still down; empty when no key of it is.
    std::function<bool()> heldKeyFor(juce::CommandID command) const;

    // ApplicationCommandTarget
    ApplicationCommandTarget* getNextCommandTarget() override;
    void getAllCommands(juce::Array<juce::CommandID>& commands) override;
    void getCommandInfo(juce::CommandID commandID, juce::ApplicationCommandInfo& result) override;
    bool perform(const InvocationInfo& info) override;

    // ViewModeListener
    void viewModeChanged(ViewMode mode, const AudioEngineProfile& profile) override;

    // SelectionManagerListener
    void selectionTypeChanged(SelectionType newType) override;

    // TrackManagerListener
    void tracksChanged() override;
    void trackPropertyChanged(int trackId) final;

    // MidiLearnCoordinatorListener
    void midiLearnStateChanged(const magda::ChainNodePath& path, int paramIndex,
                               magda::ControlTarget::Kind owner, bool learning) override;
    void midiLearnCompleted(const magda::ChainNodePath& path, int paramIndex,
                            magda::ControlTarget::Kind owner,
                            const magda::Binding& binding) override;
    void midiLearnCleared(const magda::ChainNodePath& path, int paramIndex,
                          magda::ControlTarget::Kind owner, int numRemoved) override;

    // Command manager access
    juce::ApplicationCommandManager& getCommandManager() {
        return commandManager;
    }

    void applyTooltipsFromConfig();

    // Make these public so MainWindow can access them
    bool leftPanelVisible = true;
    bool rightPanelVisible = true;
    bool bottomPanelVisible = true;

    // Collapsed state (panel shows thin bar with expand button)
    bool leftPanelCollapsed = false;
    bool rightPanelCollapsed = false;
    bool bottomPanelCollapsed = false;

    std::unique_ptr<TransportPanel> transportPanel;
    std::unique_ptr<CapturePanel> capturePanel;  // under the transport, opened from capture
    void toggleCapturePanel();
    std::unique_ptr<MainView> mainView;
    std::unique_ptr<SessionView> sessionView;
    std::unique_ptr<MixerView> mixerView;
    std::unique_ptr<FooterBar> footerBar;

    QwertyMidiKeyboard* getQwertyKeyboard() {
        return qwertyKeyboard_.get();
    }

    // Access to audio engine for settings dialog
    AudioEngine* getAudioEngine() {
        // Return external engine if provided, otherwise return owned engine
        return externalAudioEngine_ ? externalAudioEngine_ : audioEngine_.get();
    }

    // Loading overlay control (for async project loading)
    void showLoadingMessage(const juce::String& message);
    void hideLoadingMessage();

    // Toggle MIDI editor fullscreen mode: expand bottomPanel to fill the
    // area between transport and footer. Restores the previous height on
    // exit. Applies to piano roll and drum grid (issue #1282).
    void toggleEditorFullscreen();
    /** @brief The bottom panel's floor: the layout minimum, or more for a device that needs it. */
    int minimumBottomPanelHeight() const;
    bool isEditorFullscreen() const {
        return editorFullscreen_;
    }

  private:
    /// The tracks the arrangement time selection covers, in view order.
    std::vector<TrackId> timeSelectionTrackIds() const;
    /// Bounces the time selection's tracks over its range (#3633); false when there is none.
    bool bounceTimeSelection(TrackBounceTarget target);

    // Command manager for keyboard shortcuts and menu commands
    juce::ApplicationCommandManager commandManager;

    // Persists user keyboard-shortcut remaps (#20). Created after the commands
    // are registered; loads saved overrides and re-saves on any change.
    std::unique_ptr<KeyMappingStore> keyMappingStore_;

    // Current view mode
    ViewMode currentViewMode = ViewMode::Arrange;

    // Audio engine (either owned or external reference)
    std::unique_ptr<AudioEngine> audioEngine_;    // Owned engine (if no external engine)
    AudioEngine* externalAudioEngine_ = nullptr;  // Non-owning pointer to external engine
    std::unique_ptr<PlaybackPositionTimer> positionTimer_;
    std::unique_ptr<QwertyMidiKeyboard> qwertyKeyboard_;
    /// Reset first in the destructor: its hooks reach the timeline and the engine.
    std::unique_ptr<AbletonLinkSession> linkSession_;
    /// Reset beside it, for the same reason (#3190).
    std::unique_ptr<MidiClockFollower> clockFollower_;

    // Main layout panels
    std::unique_ptr<LeftPanel> leftPanel;
    std::unique_ptr<RightPanel> rightPanel;
    std::unique_ptr<BottomPanel> bottomPanel;

    // Panel sizing (initialized from LayoutConfig)
    int leftPanelWidth;
    int rightPanelWidth;
    int bottomPanelHeight;

    // MIDI editor fullscreen state (issue #1282): when on, bottomPanel
    // expands to the maximum height that still leaves the resizer
    // reachable. prevBottomPanelHeight_ snapshots the height to restore.
    bool editorFullscreen_ = false;
    bool relayingOut_ = false;  ///< Guards resized()'s one re-run for a newly measured minimum.
    int prevBottomPanelHeight_ = 0;
    bool prevBottomPanelVisible_ = true;
    bool prevBottomPanelCollapsed_ = false;

    /** @brief Collapse or expand the bottom panel, keeping the footer toggle in step. */
    void setBottomPanelCollapsed(bool collapsed);

    // Resize handles
    class ResizeHandle;
    std::unique_ptr<ResizeHandle> leftResizer;
    std::unique_ptr<ResizeHandle> rightResizer;
    std::unique_ptr<ResizeHandle> bottomResizer;

    // Loading overlay (shown during device initialization)
    class LoadingOverlay;
    std::unique_ptr<LoadingOverlay> loadingOverlay_;

    // Tooltip support — enabled via Config::getShowTooltips()
    std::unique_ptr<juce::TooltipWindow> tooltipWindow_;

    // Toast notification overlay (top-right corner)
    std::unique_ptr<daw::ui::Toast> toast_;

    // Outlines the panel that context commands act on (#3157)
    std::unique_ptr<daw::ui::PanelFocusTracker> focusTracker_;

    // The CPU readout expanded (#3357), made on its first click.
    std::unique_ptr<daw::ui::CpuLoadWindow> cpuLoadWindow_;

    // Opens the AI console in its window or its side panel (#3834)
    std::unique_ptr<daw::ui::AIConsoleHost> aiConsole_;
    void setupAIConsole();

    // Plugin load failures that arrived in the same turn, warned about in one dialog (#3150).
    juce::StringArray pendingLoadFailures_;
    void warnAboutLoadFailures();

    // Setup helpers
    void setupResizeHandles();
    void setupViewModeListener();
    void setupAudioEngineCallbacks(AudioEngine* engine);
    /// Hand the engine whichever sync source is on, Ableton Link or a MIDI clock (#3190).
    void applySyncSource();
    void setupLoadingOverlay();

    // Layout helpers
    void layoutTransportArea(juce::Rectangle<int>& bounds);
    void layoutFooterArea(juce::Rectangle<int>& bounds);
    void layoutSidePanels(juce::Rectangle<int>& bounds);
    void layoutBottomPanel(juce::Rectangle<int>& bounds);
    void layoutContentArea(juce::Rectangle<int>& bounds);

    // View switching helper
    void switchToView(ViewMode mode);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

}  // namespace magda
