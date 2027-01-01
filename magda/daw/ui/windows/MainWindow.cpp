// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MainWindow.hpp"

#include <BinaryData.h>

#include <utility>
#include <vector>

#include "../../api/magda_api_live.hpp"
#include "../../api/remote_api_host.hpp"
#include "../../api/remote_clients.hpp"
#include "../../api/remote_project_commands.hpp"
#include "../../core/ClipCommands.hpp"
#include "../../core/ClipManager.hpp"
#include "../../core/SelectionManager.hpp"
#include "../../engine/AudioEngine.hpp"
#include "../../profiling/PerformanceProfiler.hpp"
#include "../components/common/ResizeSeam.hpp"
#include "../components/mixer/LevelMeter.hpp"
#include "../components/timeline/ClipImage.hpp"
#include "../components/timeline/TimelineImage.hpp"
#include "../debug/DebugDialog.hpp"
#include "../debug/DebugSettings.hpp"
#include "../dialogs/ExportAudioDialog.hpp"
#include "../dialogs/TrackManagerDialog.hpp"
#include "../dialogs/settings/SettingsWindow.hpp"
#include "../layout/LayoutConfig.hpp"
#include "../panels/BottomPanel.hpp"
#include "../panels/CapturePanel.hpp"
#include "../panels/FooterBar.hpp"
#include "../panels/LeftPanel.hpp"
#include "../panels/PanelFocusTracker.hpp"
#include "../panels/RightPanel.hpp"
#include "../panels/TransportPanel.hpp"
#include "../state/KeyMappingStore.hpp"
#include "../state/TimelineController.hpp"
#include "../state/TimelineEvents.hpp"
#include "../themes/ActiveTheme.hpp"
#include "../themes/DialogLookAndFeel.hpp"
#include "../themes/FileBrowserLookAndFeel.hpp"
#include "../themes/FontManager.hpp"
#include "../themes/MixerMetrics.hpp"
#include "../themes/SettingsLookAndFeel.hpp"
#include "../themes/SmallButtonLookAndFeel.hpp"
#include "../themes/SmallComboBoxLookAndFeel.hpp"
#include "../themes/ThemeFileWatcher.hpp"
#include "../themes/UserTheme.hpp"
#include "../utils/RecordToggle.hpp"
#include "../views/MainView.hpp"
#include "../views/MixerView.hpp"
#include "../views/SessionView.hpp"
#include "AIConsoleHost.hpp"
#include "AppShortcuts.hpp"
#include "CpuLoadWindow.hpp"
#include "FloatingWindows.hpp"
#include "WindowCapture.hpp"
#include "audio/MidiBridge.hpp"
#include "audio/midi/QwertyMidiKeyboard.hpp"
#include "audio/plugins/engine/EngineExternalDevice.hpp"
#include "audio/transport/AbletonLinkSession.hpp"
#include "audio/transport/MidiClockFollower.hpp"
#include "core/AutomationManager.hpp"
#include "core/Config.hpp"
#include "core/LinkModeManager.hpp"
#include "core/ModulatorEngine.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "core/UserAlert.hpp"
#include "engine/AudioEngine.hpp"
#include "engine/OfflineRenderRefusal.hpp"
#include "engine/PlaybackPositionTimer.hpp"
#include "extensions/Extension.hpp"
#include "project/ProjectManager.hpp"
#include "stem_separation/StemSeparationService.hpp"

#if JUCE_WINDOWS
    #include <dwmapi.h>
    #include <windows.h>
    #pragma comment(lib, "dwmapi.lib")
    #ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
        #define DWMWA_USE_IMMERSIVE_DARK_MODE 20
    #endif
#endif

namespace magda {

// Non-blocking notification shown during device initialization
class MainWindow::MainComponent::LoadingOverlay : public juce::Component, private juce::Timer {
  public:
    LoadingOverlay() {
        setInterceptsMouseClicks(false, false);  // Non-blocking - clicks pass through
    }

    ~LoadingOverlay() override {
        stopTimer();
    }

    void setMessage(const juce::String& msg) {
        message_ = msg;
        repaint();
    }

    void showWithFade() {
        alpha_ = 1.0f;
        setVisible(true);
        stopTimer();
    }

    void hideWithFade() {
        // Start fade-out after a brief delay
        startTimer(50);
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds();

        // Position in bottom-right corner with padding
        const int padding = 16;
        const int width = 280;
        const int height = 50;
        auto notificationBounds =
            juce::Rectangle<int>(bounds.getWidth() - width - padding,
                                 bounds.getHeight() - height - padding, width, height);

        // Apply alpha for fade effect
        float bgAlpha = 0.9f * alpha_;

        // Box background with rounded corners
        g.setColour(ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND).withAlpha(bgAlpha));
        g.fillRoundedRectangle(notificationBounds.toFloat(), 6.0f);

        // Box border
        g.setColour(juce::Colour(0xff4a90d9).withAlpha(bgAlpha));  // Blue accent
        g.drawRoundedRectangle(notificationBounds.toFloat(), 6.0f, 1.5f);

        // Spinner dots animation
        auto spinnerArea = notificationBounds.removeFromLeft(40);
        drawSpinner(g, spinnerArea.reduced(10).toFloat(), alpha_);

        // Message text
        g.setColour(juce::Colours::white.withAlpha(alpha_));
        g.setFont(FontManager::getInstance().getUIFont(12.0f));
        g.drawFittedText(message_, notificationBounds.reduced(8, 4),
                         juce::Justification::centredLeft, 2);
    }

  private:
    juce::String message_ = trEllipsis("main_window.loading.initializing");
    float alpha_ = 1.0f;
    int spinnerFrame_ = 0;

    void timerCallback() override {
        alpha_ -= 0.1f;
        if (alpha_ <= 0.0f) {
            alpha_ = 0.0f;
            setVisible(false);
            stopTimer();
        }
        repaint();
    }

    void drawSpinner(juce::Graphics& g, juce::Rectangle<float> area, float alpha) {
        // Simple animated dots
        spinnerFrame_ = (spinnerFrame_ + 1) % 12;
        const int numDots = 3;
        float dotSize = 4.0f;
        float spacing = 6.0f;

        float startX = area.getCentreX() - (numDots * spacing) / 2.0f;
        float y = area.getCentreY();

        for (int i = 0; i < numDots; ++i) {
            float phase = std::fmod((spinnerFrame_ / 4.0f) + i * 0.3f, 1.0f);
            float dotAlpha = 0.3f + 0.7f * std::sin(phase * juce::MathConstants<float>::pi);
            g.setColour(juce::Colour(0xff4a90d9).withAlpha(dotAlpha * alpha));
            g.fillEllipse(startX + i * spacing, y - dotSize / 2, dotSize, dotSize);
        }
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LoadingOverlay)
};

// ResizeHandle for panel resizing
class MainWindow::MainComponent::ResizeHandle : public juce::Component {
  public:
    enum Direction { Horizontal, Vertical };

    ResizeHandle(Direction dir) : direction(dir) {
        setMouseCursor(direction == Horizontal ? juce::MouseCursor::LeftRightResizeCursor
                                               : juce::MouseCursor::UpDownResizeCursor);
        setRepaintsOnMouseActivity(true);
    }

    void paint(juce::Graphics& g) override {
        daw::ui::paintResizeSeam(g, *this, direction == Horizontal);
    }

    void mouseDown(const juce::MouseEvent& event) override {
        startDragPosition = direction == Horizontal ? event.x : event.y;
    }

    void mouseDrag(const juce::MouseEvent& event) override {
        auto currentPos = direction == Horizontal ? event.x : event.y;
        auto delta = currentPos - startDragPosition;

        if (onResize) {
            onResize(delta);
        }
    }

    void mouseDoubleClick(const juce::MouseEvent&) override {
        if (onDoubleClick)
            onDoubleClick();
    }

    std::function<void(int)> onResize;
    std::function<void()> onDoubleClick;

  private:
    Direction direction;
    int startDragPosition = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ResizeHandle)
};

// MainWindow implementation
MainWindow::MainWindow(AudioEngine* audioEngine)
    : DocumentWindow(extensions::currentEdition().productName, ActiveTheme::getBackgroundColour(),
                     DocumentWindow::allButtons),
      externalAudioEngine_(audioEngine) {
    juce::Logger::writeToLog("[MainWindow] Constructor started");
    // Use native window decorations on every platform, including Linux. Linux
    // previously forced JUCE-drawn decorations to dodge KWin/Wayland clipping
    // the top of the client area (and hiding the menu bar) for XWayland windows
    // that request native decorations. JUCE's drawn title bar brought its own
    // problems though: its maximise button toggled WM fullscreen instead of a
    // real maximise (#1279). Native decorations let the WM handle maximise
    // correctly. The menu-bar clipping may still surface under Wayland/XWayland.
    setUsingNativeTitleBar(true);
    setResizable(true, true);

    juce::Logger::writeToLog("[MainWindow] Creating MainComponent...");
    mainComponent = new MainComponent(externalAudioEngine_);
    juce::Logger::writeToLog("[MainWindow] MainComponent created");
    setContentOwned(mainComponent, true);  // Window takes ownership

    // Register command manager key mappings on the DocumentWindow so that
    // shortcuts (Cmd+T, Cmd+Z, etc.) work regardless of which child
    // component has keyboard focus. Previously this was on MainComponent,
    // which missed events when a child (e.g. track name label) consumed
    // focus after track creation.
    addKeyListener(mainComponent->getCommandManager().getKeyMappings());

    // Wire QWERTY keyboard toggle to register/unregister on THIS window
    if (mainComponent->getQwertyKeyboard()) {
        // Hand the keyboard pointer to the transport panel so right-clicking
        // its toggle can pop up the keyboard-layout hint.
        mainComponent->transportPanel->setQwertyKeyboard(mainComponent->getQwertyKeyboard());
        mainComponent->transportPanel->onQwertyKeyboardToggled = [this](bool enabled) {
            if (!mainComponent)
                return;
            auto* kb = mainComponent->getQwertyKeyboard();
            if (!kb)
                return;
            kb->setEnabled(enabled);
            if (enabled)
                addKeyListener(kb);
            else
                removeKeyListener(kb);

            // Enable/disable the QWERTY device and notify the routing
            // selectors to refresh their cached device lists.
            MidiBridge::getInstance().setQwertyEnabled(enabled);
            MidiBridge::getInstance().notifyMidiDeviceListChanged();
            DBG("QWERTY keyboard " << (enabled ? "ON" : "OFF"));
        };
    }

    // Setup menu bar
    juce::Logger::writeToLog("[MainWindow] Setting up menu bar...");
    setupMenuBar();
    juce::Logger::writeToLog("[MainWindow] Menu bar ready");

    // Size and position the window within the display's work area
    const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
    if (display != nullptr) {
        auto workArea = display->userBounds.toNearestInt();  // Excludes taskbar
        // Leave some margin so the title bar and window frame are fully visible
        int margin = 10;
        int w = juce::jmin(LayoutConfig::defaultWindowWidth, workArea.getWidth() - margin * 2);
        int h = juce::jmin(LayoutConfig::defaultWindowHeight, workArea.getHeight() - margin * 2);
        setBoundsConstrained(workArea.withSizeKeepingCentre(w, h));
    } else {
        setSize(LayoutConfig::defaultWindowWidth, LayoutConfig::defaultWindowHeight);
        centreWithSize(getWidth(), getHeight());
    }
    juce::Logger::writeToLog("[MainWindow] Calling setVisible(true)...");
    setVisible(true);
#if JUCE_LINUX
    // JUCE puts ICON_BIG only in macOS and Windows bundles; without this, a window with no
    // matching desktop entry shows no icon, and one with a stale entry shows its old icon.
    if (auto* peer = getPeer())
        peer->setIcon(juce::ImageCache::getFromMemory(BinaryData::app_icon_png,
                                                      BinaryData::app_icon_pngSize));
#endif
    juce::Logger::writeToLog("[MainWindow] Window is now visible");

    // Listen for project changes to update window title
    ProjectManager::getInstance().addListener(this);
    Config::getInstance().addListener(this);
    applyThemeFromConfig();
    applyDensityFromConfig();
    updateWindowTitle();

    // Start modulation engine at 60 FPS (updates LFO values in background)
    magda::ModulatorEngine::getInstance().startTimer(16);
    startTimer(500);
}

MainWindow::~MainWindow() {
    DBG("  [5a] MainWindow::~MainWindow start");
    stopTimer();

    // Remove QWERTY keyboard listener from this window before content is destroyed
    if (mainComponent) {
        if (auto* kb = mainComponent->getQwertyKeyboard()) {
            removeKeyListener(kb);
            kb->setEnabled(false);
        }
    }

    ProjectManager::getInstance().removeListener(this);
    Config::getInstance().removeListener(this);

#if JUCE_DEBUG
    // Print profiling report if enabled, then shutdown to clear JUCE objects
    auto& monitor = magda::PerformanceMonitor::getInstance();
    if (monitor.isEnabled()) {
        auto report = monitor.generateReport();
        DBG("\n" << report.toStdString());
        monitor.shutdown();  // Clear stats map before JUCE cleanup
    }
#endif

#if JUCE_MAC
    DBG("  [5b] Clearing macOS menu bar...");
    juce::MenuBarModel::setMacMainMenu(nullptr);
#else
    DBG("  [5b] Clearing menu bar...");
    setMenuBar(nullptr);
#endif

    removeKeyListener(mainComponent->getCommandManager().getKeyMappings());
    DBG("  [5c] MainWindow::~MainWindow - about to destroy content");
}

void MainWindow::minimisationStateChanged(bool isNowMinimised) {
    floatingWindowOwnerMinimised(isNowMinimised);
}

void MainWindow::timerCallback() {
    if (permissionPromptActive_)
        return;
    auto* host = remote::activeHost();
    if (host == nullptr)
        return;
    const auto request = host->clients().nextPermissionRequest();
    if (!request)
        return;

    permissionPromptActive_ = true;
    juce::StringArray requested;
    for (const auto& name : remote::scopeNames(request->scopes))
        requested.add(name);
    const auto transport = request->transports.isEmpty() ? juce::String("remote connection")
                                                         : request->transports.joinIntoString(", ");
    const auto message = request->client + " via " + transport + " requested " +
                         requested.joinIntoString(", ") +
                         " access. The current request was "
                         "denied; any grant applies to future requests.";
    const auto keepLabel =
        host->clients().peekScopes(request->client).value_or(remote::defaultClientScopes()) ==
                remote::defaultClientScopes()
            ? "Keep read-only"
            : "Keep current access";
    const auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions{}
                                     .withIconType(juce::MessageBoxIconType::QuestionIcon)
                                     .withTitle("Remote client permissions")
                                     .withMessage(message)
                                     .withButton("Allow requested & remember", 1)
                                     .withButton(keepLabel, 2)
                                     .withButton("Review permissions", 0)
                                     .withAssociatedComponent(this),
                                 [safeThis, host, request = *request](int result) {
                                     if (safeThis == nullptr)
                                         return;
                                     if (remote::activeHost() == host)
                                         host->clients().resolvePermissionRequest(
                                             request.client, request.scopes, result == 1);
                                     safeThis->permissionPromptActive_ = false;
                                     if (result == 3)
                                         SettingsWindow::show(SettingsSectionId::Connections,
                                                              "Clients");
                                 });
}

void MainWindow::configChanged() {
    applyThemeFromConfig();
    applyDensityFromConfig();
    applyFontFromConfig();

    if (mainComponent != nullptr)
        mainComponent->applyTooltipsFromConfig();
}

void MainWindow::MainComponent::applyTooltipsFromConfig() {
    if (const bool show = Config::getInstance().getShowTooltips();
        show != (tooltipWindow_ != nullptr))
        tooltipWindow_ = show ? std::make_unique<juce::TooltipWindow>(this) : nullptr;
}

namespace {
// Force a recursive relayout: parent resized() repositions children, but a
// child whose bounds don't change (as with spacing-only density edits) is not
// re-laid-out by JUCE, so descend and resized() every component explicitly.
void relayoutRecursively(juce::Component& c) {
    c.resized();
    for (auto* child : c.getChildren())
        if (child != nullptr)
            relayoutRecursively(*child);
}
}  // namespace

void MainWindow::applyDensityFromConfig() {
    const auto scale = static_cast<float>(Config::getInstance().getUIDensityScale());
    if (scale == appliedDensityScale_)
        return;
    appliedDensityScale_ = scale;

    LayoutConfig::getInstance().applyDensityScale(scale);
    MixerMetrics::getInstance().applyDensityScale(scale);

    // Density touches spacing tokens read throughout the tree; relayout and
    // repaint every open window so the new spacing takes effect immediately.
    for (int i = juce::TopLevelWindow::getNumTopLevelWindows(); --i >= 0;) {
        if (auto* window = juce::TopLevelWindow::getTopLevelWindow(i)) {
            relayoutRecursively(*window);
            window->repaint();
        }
    }
}

void MainWindow::applyFontFromConfig() {
    const auto& config = Config::getInstance();
    const auto& family = config.getUIFontFamily();
    const auto scale = config.getUIFontScale();
    if (family == appliedFontFamily_ && scale == appliedFontScale_)
        return;
    appliedFontFamily_ = family;
    appliedFontScale_ = scale;

    // JUCE keeps the typeface it resolved for text that names no font.
    juce::Typeface::clearTypefaceCache();

    // FontManager resolves the family and scale live; broadcast a look-and-feel
    // change so every component re-fetches its fonts and repaints. Components
    // that fetch fonts in paint()/lookAndFeelChanged update immediately; the few
    // that cache a juce::Font at construction pick it up on their next rebuild.
    refreshThemedLookAndFeels();
}

void MainWindow::applyThemeFromConfig() {
    const auto& requestedTheme = Config::getInstance().getTheme();
    if (requestedTheme == appliedTheme_)
        return;

    const auto result = applyThemeById(requestedTheme);
    for (const auto& warning : result.warnings)
        DBG("[Theme] " << requestedTheme << ": " << warning);
    if (!result.ok)
        DBG("[Theme] Unknown/invalid theme '" << requestedTheme << "'; using dark");

    refreshThemedLookAndFeels();

    // Hot-reload only makes sense for editable user files; built-ins never
    // change on disk, so disarm the watcher when one is selected. After a
    // failed load, keep watching the requested file (sourceFile is the
    // candidate path) so fixing or creating it recovers without a restart.
    if (result.sourceFile != juce::File()) {
        activeThemeFile_ = result.sourceFile;
        if (themeWatcher_ == nullptr)
            themeWatcher_ =
                std::make_unique<ThemeFileWatcher>([this]() { onActiveThemeFileChanged(); });
        themeWatcher_->watch(activeThemeFile_);
    } else if (themeWatcher_ != nullptr) {
        themeWatcher_->stop();
    }

    // Record what is actually installed: the requested theme on success, the
    // dark fallback otherwise. Recording the failed request would make the
    // requested == applied early-return above swallow every later attempt to
    // re-apply the same id after the user fixes the file.
    appliedTheme_ = result.ok ? requestedTheme : ThemeManager::kDarkThemeId;
}

void MainWindow::onActiveThemeFileChanged() {
    const auto warnings = reapplyUserThemeFile(activeThemeFile_);
    if (!warnings)
        return;  // a bad in-progress edit; keep the last good palette on screen

    for (const auto& warning : *warnings)
        DBG("[Theme] hot-reload " << activeThemeFile_.getFileName() << ": " << warning);

    // The watched file always belongs to the currently-configured theme, so a
    // successful (re)load means that theme is now installed. Keep the dedupe
    // key in step: after a failed initial load it still says "dark".
    appliedTheme_ = Config::getInstance().getTheme();

    refreshThemedLookAndFeels();
}

void MainWindow::refreshThemedLookAndFeels() {
    if (auto* lookAndFeel =
            dynamic_cast<juce::LookAndFeel_V4*>(&juce::LookAndFeel::getDefaultLookAndFeel())) {
        ActiveTheme::applyToLookAndFeel(*lookAndFeel);
    }
    ActiveTheme::applyToLookAndFeel(daw::ui::DialogLookAndFeel::getInstance());
    ActiveTheme::applyToLookAndFeel(daw::ui::SettingsLookAndFeel::getInstance());
    ActiveTheme::applyToLookAndFeel(daw::ui::SmallButtonLookAndFeel::getInstance());
    ActiveTheme::applyToLookAndFeel(daw::ui::FlatTabButtonLookAndFeel::getInstance());
    ActiveTheme::applyToLookAndFeel(daw::ui::SmallComboBoxLookAndFeel::getInstance());
    // Not an ActiveTheme::applyToLookAndFeel target: it pushes its own scrollbar
    // colour into its table, which no repaint would refresh.
    daw::ui::FileBrowserLookAndFeel::getInstance().refreshThemeColours();

#if JUCE_WINDOWS
    // Keep native chrome in step with live theme changes. DWM expects FALSE
    // for a light title bar and TRUE for Dark/High Contrast.
    if (auto* peer = getPeer()) {
        if (auto hwnd = static_cast<HWND>(peer->getNativeHandle())) {
            BOOL useDarkMode = ThemeManager::isLightTheme() ? FALSE : TRUE;
            DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDarkMode,
                                  sizeof(useDarkMode));
        }
    }
#endif

    // Theme colours live in both JUCE colour IDs and custom paint code. A
    // look-and-feel change reaches every child so controls that cache colours
    // can refresh, while repaint covers direct ActiveTheme lookups at paint time.
    for (int i = juce::TopLevelWindow::getNumTopLevelWindows(); --i >= 0;) {
        if (auto* window = juce::TopLevelWindow::getTopLevelWindow(i))
            window->sendLookAndFeelChange();
    }
}

void MainWindow::closeButtonPressed() {
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

// A window's background is a per-component colour override, so it survives the
// look-and-feel change that repaints everything else and would keep the palette
// the window was constructed under. It is not hidden behind the content either:
// the in-window menu bar (Windows and Linux) draws its fill at 40% alpha, so the
// stale colour shows straight through as a strip along the top of the window.
void MainWindow::lookAndFeelChanged() {
    juce::DocumentWindow::lookAndFeelChanged();
    setBackgroundColour(ActiveTheme::getBackgroundColour());
}

void MainWindow::applyPanelVisibilityFromConfig() {
    if (!mainComponent)
        return;
    auto& config = Config::getInstance();
    mainComponent->leftPanelCollapsed = config.getLeftPanelCollapsed();
    mainComponent->rightPanelCollapsed = config.getRightPanelCollapsed();
    mainComponent->bottomPanelCollapsed = config.getBottomPanelCollapsed();
    mainComponent->resized();
}

void MainWindow::applyLayoutFromConfig() {
    if (!mainComponent)
        return;
    MenuManager::getInstance().menuItemsChanged();
    if (mainComponent->mainView)
        mainComponent->mainView->resized();
}

juce::ApplicationCommandManager& MainWindow::getCommandManager() {
    jassert(mainComponent != nullptr);
    return mainComponent->getCommandManager();
}

void MainWindow::updateWindowTitle() {
    auto& pm = ProjectManager::getInstance();
    juce::String title = extensions::currentEdition().productName;
    if (pm.hasOpenProject()) {
        auto name = pm.getProjectName();
        if (name.isNotEmpty())
            title += " - " + name;
        if (pm.isDirty())
            title += " *";
    }
    setName(title);
}

void MainWindow::projectOpened(const ProjectInfo&) {
    updateWindowTitle();
    const auto generation = ++projectOpenGeneration_;
    if (!ProjectManager::getInstance().interactiveRecoveryAllowedForCurrentOpen())
        return;
    const auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    // The project-open notification arrives before the async completion callback
    // dismisses the loading overlay. Defer the snapshot so recovery UI cannot
    // open behind that overlay, then keep filesystem probes off the message thread.
    juce::MessageManager::callAsync([safeThis, generation] {
        if (safeThis == nullptr || !safeThis->isCurrentProjectGeneration(generation))
            return;

        auto referenced = ProjectManager::getInstance().getReferencedMediaFiles();
        juce::Thread::launch([safeThis, generation, referenced = std::move(referenced)]() mutable {
            auto missing = ProjectManager::findMissingMediaFiles(referenced);
            juce::MessageManager::callAsync(
                [safeThis, generation, missing = std::move(missing)]() mutable {
                    if (safeThis != nullptr && safeThis->isCurrentProjectGeneration(generation))
                        safeThis->offerMissingMediaRecovery(std::move(missing), generation);
                });
        });
    });
}

void MainWindow::projectSaved(const ProjectInfo&) {
    updateWindowTitle();
}

void MainWindow::projectClosed() {
    ++projectOpenGeneration_;
    updateWindowTitle();
}

void MainWindow::projectDirtyStateChanged(bool) {
    updateWindowTitle();
}

// MainComponent implementation
MainWindow::MainComponent::MainComponent(AudioEngine* externalEngine) {
    juce::Logger::writeToLog("[MainComponent] Constructor started");
    setWantsKeyboardFocus(true);

    applyTooltipsFromConfig();

    // Register this component as a command target for keyboard shortcuts
    commandManager.registerAllCommandsForTarget(this);

    // Context-aware command resolution (#25): leave the first target unset so
    // ApplicationCommandManager resolves from the focused component up the
    // ApplicationCommandTarget chain. MainComponent is the top-level target
    // every child walks up to, so global shortcuts (Cmd+Z, save, play...)
    // still resolve from anywhere; a focused view that implements
    // ApplicationCommandTarget (and chains getNextCommandTarget() back here)
    // can intercept its own context commands first. With MainComponent as the
    // only target today this is behaviour-neutral.
    commandManager.setFirstCommandTarget(nullptr);

    // Register command manager key mappings on this component so that
    // registered shortcuts (Cmd+Z, Cmd+Shift+Z, etc.) are handled
    // globally when key events bubble up to this top-level component.
    addKeyListener(commandManager.getKeyMappings());

    // Now that the commands (and their default keys) are registered, load any
    // user shortcut remaps and keep them persisted on change (#20).
    keyMappingStore_ = std::make_unique<KeyMappingStore>(commandManager);
    keyMappingStore_->restore();

    // Let the menu bar render its shortcut hints from these (live) mappings
    // instead of hardcoded per-platform strings (#1352).
    // Extensions add commands after the saved remaps load, so each addition loads them again.
    MenuManager::getInstance().setCommandManager(&commandManager, [this] {
        if (keyMappingStore_ != nullptr)
            keyMappingStore_->restore();
    });

    // Plugin editor windows are separate top-level windows in the engine layer,
    // outside this component's key chain. Inject the command manager so they can
    // route unconsumed keys (Space = play/stop, etc.) back to the transport.
    daw::audio::engine_adapter::EngineExternalDevice::setApplicationCommands(&commandManager, this);
    // MAGDA's own floating windows route unconsumed keys the same way.
    setAppShortcuts(&commandManager, this);
    setFloatingWindowOwner(this);
    daw::audio::engine_adapter::EngineExternalDevice::setFloatingWindowHooks(&floatOverMainWindow,
                                                                             &releaseToMainWindow);

    // Use external engine if provided, otherwise create our own
    if (externalEngine) {
        externalAudioEngine_ = externalEngine;  // Store external engine pointer
        juce::Logger::writeToLog("[MainComponent] Using external audio engine");
    } else {
        // Create audio engine FIRST (before creating views that need it)
        juce::Logger::writeToLog("[MainComponent] Creating internal audio engine...");
        audioEngine_ = createDefaultAudioEngine();
        if (!audioEngine_->initialize()) {
            juce::Logger::writeToLog("[MainComponent] WARNING: Failed to initialize audio engine");
        }
        externalEngine = audioEngine_.get();
        juce::Logger::writeToLog("[MainComponent] Internal audio engine created");
    }

    // Initialize TrackManager with audio engine for routing operations
    TrackManager::getInstance().setAudioEngine(externalEngine);

    // Initialize panel sizes from LayoutConfig, scaled to display size
    auto& layout = LayoutConfig::getInstance();

    // Scale side panel defaults based on screen width
    if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()) {
        int screenWidth = display->userBounds.toNearestInt().getWidth();
        if (screenWidth >= 2560) {  // Large display (1440p+)
            leftPanelWidth = rightPanelWidth = 400;
        } else if (screenWidth >= 1920) {  // Full HD
            leftPanelWidth = rightPanelWidth = 350;
        } else {
            leftPanelWidth = rightPanelWidth = layout.defaultLeftPanelWidth;
        }
        bottomPanelHeight = layout.defaultBottomPanelHeight;
    } else {
        leftPanelWidth = rightPanelWidth = layout.defaultLeftPanelWidth;
        bottomPanelHeight = layout.defaultBottomPanelHeight;
    }

    // Listen for debug settings changes
    daw::ui::DebugSettings::getInstance().addListener([this]() {
        bottomPanelHeight = daw::ui::DebugSettings::getInstance().getBottomPanelHeight();
        resized();
    });

    // Initialize panel visibility and collapse state from Config
    auto& config = Config::getInstance();
    leftPanelVisible = config.getShowLeftPanel();
    rightPanelVisible = config.getShowRightPanel();
    bottomPanelVisible = config.getShowBottomPanel();

    // Restore persisted collapse state
    leftPanelCollapsed = config.getLeftPanelCollapsed();
    rightPanelCollapsed = config.getRightPanelCollapsed();
    bottomPanelCollapsed = config.getBottomPanelCollapsed();

    // Restore persisted panel sizes (0 = use defaults already set above)
    // Clamp against layout constraints to handle stale config values
    if (config.getLeftPanelWidth() > 0)
        leftPanelWidth = juce::jmax(layout.minPanelWidth, config.getLeftPanelWidth());
    if (config.getRightPanelWidth() > 0)
        rightPanelWidth = juce::jmax(layout.minPanelWidth, config.getRightPanelWidth());
    if (config.getBottomPanelHeight() > 0)
        bottomPanelHeight = juce::jmax(layout.minBottomPanelHeight, config.getBottomPanelHeight());

    // Create panels
    juce::Logger::writeToLog("[MainComponent] Creating TransportPanel...");
    transportPanel = std::make_unique<TransportPanel>();
    addAndMakeVisible(*transportPanel);

    juce::Logger::writeToLog("[MainComponent] Creating LeftPanel...");
    leftPanel = std::make_unique<LeftPanel>();
    leftPanel->setAudioEngine(externalEngine);
    leftPanel->onCollapseChanged = [this](bool collapsed) {
        leftPanelCollapsed = collapsed;
        resized();
    };
    addAndMakeVisible(*leftPanel);

    juce::Logger::writeToLog("[MainComponent] Creating RightPanel...");
    rightPanel = std::make_unique<RightPanel>();
    rightPanel->setAudioEngine(externalEngine);
    rightPanel->onCollapseChanged = [this](bool collapsed) {
        rightPanelCollapsed = collapsed;
        resized();
    };
    addAndMakeVisible(*rightPanel);

    juce::Logger::writeToLog("[MainComponent] Creating BottomPanel...");
    bottomPanel = std::make_unique<BottomPanel>();
    bottomPanel->setAudioEngine(externalEngine);
    bottomPanel->onCollapseChanged = [this](bool collapsed) {
        bottomPanelCollapsed = collapsed;
        resized();
    };
    bottomPanel->onFullscreenToggleRequested = [this]() { toggleEditorFullscreen(); };
    // A tab may switch during setup, before the footer and resize handles exist.
    bottomPanel->onActiveContentChanged = [this]() {
        if (footerBar != nullptr && bottomResizer != nullptr)
            resized();
    };
    bottomPanel->onHeaderDoubleClick = [this]() {
        auto& layout = LayoutConfig::getInstance();
        // Ask the active content for its preferred height. Falls back to
        // the layout default if the content returns 0 (no preference).
        int optimalHeight = bottomPanel->getPanelHeightRange().ideal;
        if (auto* content = bottomPanel->getActiveContent(); optimalHeight <= 0 && content)
            optimalHeight = content->getOptimalPanelHeight(getHeight());
        if (optimalHeight <= 0)
            optimalHeight = layout.defaultBottomPanelHeight;
        int maxHeight = static_cast<int>(getHeight() * layout.maxBottomPanelRatio);
        const int minHeight = minimumBottomPanelHeight();
        bottomPanelHeight =
            juce::jlimit(minHeight, juce::jmax(minHeight, maxHeight), optimalHeight);
        setBottomPanelCollapsed(false);
        resized();
    };
    addAndMakeVisible(*bottomPanel);

    juce::Logger::writeToLog("[MainComponent] Creating FooterBar...");
    footerBar = std::make_unique<FooterBar>(&commandManager);
    footerBar->onControllersClicked = [] { SettingsWindow::show(SettingsSectionId::Controllers); };
    footerBar->onLocalModelsClicked = [] { SettingsWindow::show(SettingsSectionId::AI, "Local"); };
    footerBar->onAbletonLinkClicked = [] {
        SettingsWindow::show(SettingsSectionId::Connections,
                             magda::technicalText(magda::TechnicalTextToken::AbletonLink));
    };
    footerBar->onRemoteClientsClicked = [] {
        SettingsWindow::show(SettingsSectionId::Connections, "Clients");
    };
    addAndMakeVisible(*footerBar);

    // Create views (now audioEngine is valid - use externalEngine which points to either external
    // or internal)
    juce::Logger::writeToLog("[MainComponent] Creating MainView...");
    mainView = std::make_unique<MainView>(externalEngine);
    addAndMakeVisible(*mainView);
    juce::Logger::writeToLog("[MainComponent] MainView created");

    juce::Logger::writeToLog("[MainComponent] Creating SessionView...");
    sessionView = std::make_unique<SessionView>();
    sessionView->setTimelineController(&mainView->getTimelineController());
    sessionView->setAudioEngine(externalEngine);
    addChildComponent(*sessionView);

    // Wire timeline controller to panels (for inspector tempo updates)
    leftPanel->setTimelineController(&mainView->getTimelineController());
    rightPanel->setTimelineController(&mainView->getTimelineController());
    bottomPanel->setTimelineController(&mainView->getTimelineController());

    juce::Logger::writeToLog("[MainComponent] Creating MixerView...");
    mixerView = std::make_unique<MixerView>(externalEngine);
    addChildComponent(*mixerView);
    juce::Logger::writeToLog("[MainComponent] MixerView created");

    SettingsWindow::setContext(&commandManager, getAudioEngine());
    setSettingsOpener(&SettingsWindow::show);

    focusTracker_ = std::make_unique<daw::ui::PanelFocusTracker>(*this);
    focusTracker_->addRegion(*mainView, daw::ui::FocusRegion::Content);
    focusTracker_->addRegion(*sessionView, daw::ui::FocusRegion::Content);
    focusTracker_->addRegion(*mixerView, daw::ui::FocusRegion::Content);
    focusTracker_->addRegion(*bottomPanel, daw::ui::FocusRegion::Bottom);
    focusTracker_->addRegion(*leftPanel, daw::ui::FocusRegion::Left);
    focusTracker_->addRegion(*rightPanel, daw::ui::FocusRegion::Right);

    // Wire up callbacks between views and transport
    mainView->onLoopRegionChanged = [this](double startBeats, double endBeats, bool enabled) {
        transportPanel->setLoopRegion(startBeats, endBeats, enabled);
    };
    mainView->onPlayheadPositionChanged = [this](double beats, double seconds) {
        transportPanel->setPlayheadPosition(beats, seconds);
        // Follow the tempo curve: show the BPM at the playhead, not a static
        // scalar. Walks the tempo map (constant tempo -> unchanged readout).
        // Not under a sync source: the tempo is flat, and the map carries its phase nudges.
        const auto* tm = mainView->getTimelineController().tempoMap();
        const auto synced = (linkSession_ && linkSession_->isEnabled()) ||
                            (clockFollower_ && clockFollower_->isEnabled());
        if (tm != nullptr && !synced)
            transportPanel->setLiveTempoDisplay(tm->bpmAt(beats));
    };
    mainView->onTimeSelectionChanged = [this](double startBeats, double endBeats,
                                              bool hasTimeSelection) {
        transportPanel->setTimeSelection(startBeats, endBeats, hasTimeSelection);
        // Refresh menu enabled state so Copy/Duplicate/Delete reflect time selection
        bool hasSelection = hasTimeSelection;
        if (!hasSelection) {
            // Check if there's still a clip or note selection
            hasSelection = !SelectionManager::getInstance().getSelectedClips().empty() ||
                           SelectionManager::getInstance().getNoteSelection().isValid();
        }
        bool isPlaying = false, isRecording = false, isLooping = false, hasEditCursor = false;
        if (mainView) {
            const auto& ts = mainView->getTimelineController().getState();
            isPlaying = ts.playhead.isPlaying;
            isRecording = ts.playhead.isRecording;
            isLooping = ts.loop.enabled;
            hasEditCursor = ts.editCursorPosition >= 0;
        }
        MenuManager::getInstance().updateMenuStates(
            false, false, hasSelection, hasEditCursor, leftPanelVisible, rightPanelVisible,
            bottomPanelVisible, isPlaying, isRecording, isLooping);
    };
    mainView->onEditCursorChanged = [this](double beats) {
        transportPanel->setEditCursorPosition(beats);
    };
    mainView->onPunchRegionChanged = [this](double startBeats, double endBeats, bool punchInEnabled,
                                            bool punchOutEnabled) {
        transportPanel->setPunchRegion(startBeats, endBeats, punchInEnabled, punchOutEnabled);
    };
    mainView->onGridQuantizeChanged = [this](bool autoGrid, int numerator, int denominator,
                                             bool isBars) {
        transportPanel->setGridQuantize(autoGrid, numerator, denominator, isBars);
    };
    mainView->onTempoChanged = [this](double bpm) { transportPanel->setTempo(bpm); };
    mainView->onTimeSignatureChanged = [this](const TimeSignatureMap& signatures) {
        transportPanel->setTimeSignatures(signatures);
    };

    // Wire clip render callback (handles both single and multi-clip render)
    mainView->onClipRenderRequested = [this](ClipId clipId) {
        auto* engine = getAudioEngine();
        if (!engine) {
            DBG("RenderClip: no audio engine available");
            return;
        }
        if (const auto why = offlineRenderRefusal(*engine); why.isNotEmpty()) {
            daw::ui::Toast::showGlobal(why, 5000);
            return;
        }

        auto& selectionManager = SelectionManager::getInstance();
        auto& clipManager = ClipManager::getInstance();
        auto selectedClips = selectionManager.getSelectedClips();

        if (selectedClips.size() > 1) {
            // Multi-clip render: filter to audio clips, compound operation
            std::vector<ClipId> audioClips;
            for (auto cid : selectedClips) {
                auto* c = clipManager.getClip(cid);
                if (c && c->isAudio())
                    audioClips.push_back(cid);
            }
            if (audioClips.empty())
                return;

            UndoManager::getInstance().beginCompoundOperation(tr("main_window.undo.render_clips"));
            std::vector<ClipId> newClips;
            for (auto cid : audioClips) {
                auto cmd = std::make_unique<RenderClipCommand>(cid, engine);
                auto* cmdPtr = cmd.get();
                UndoManager::getInstance().executeCommand(std::move(cmd));
                if (cmdPtr->wasSuccessful()) {
                    newClips.push_back(cmdPtr->getNewClipId());
                }
            }
            UndoManager::getInstance().endCompoundOperation();

            if (!newClips.empty()) {
                std::unordered_set<ClipId> newSelection(newClips.begin(), newClips.end());
                selectionManager.selectClips(newSelection);
            }
        } else {
            // Single clip render
            auto cmd = std::make_unique<RenderClipCommand>(clipId, engine);
            auto* cmdPtr = cmd.get();
            UndoManager::getInstance().executeCommand(std::move(cmd));

            if (cmdPtr->wasSuccessful()) {
                selectionManager.selectClip(cmdPtr->getNewClipId());
            }
        }
    };

    // A track header's double-click has already selected it, so the expanded panel shows its chain.
    mainView->onTrackChainRequested = [this]() {
        if (bottomPanelCollapsed) {
            setBottomPanelCollapsed(false);
            resized();
        }
    };
    // Wire render time selection callback
    mainView->onRenderTimeSelectionRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::renderTimeSelection, false);
    };

    // Wire ripple time-editing callbacks
    mainView->onInsertTimeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::insertTime, false);
    };
    mainView->onDuplicateTimeRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::duplicateTimeRange, false);
    };
    mainView->onDuplicateLoopRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::duplicateLoopRange, false);
    };
    mainView->onSplitAllTracksAtCursorRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::splitAllTracksAtCursor, false);
    };
    mainView->onCopyTimeRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::copyTimeRange, false);
    };
    mainView->onCutTimeRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::cutTimeRange, false);
    };
    mainView->onDeleteTimeRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::deleteTimeRange, false);
    };
    mainView->onCopyLoopRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::copyLoopRange, false);
    };
    mainView->onCutLoopRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::cutLoopRange, false);
    };
    mainView->onDeleteLoopRangeRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::deleteLoopRange, false);
    };
    mainView->onPasteRippleRequested = [this]() {
        getCommandManager().invokeDirectly(CommandIDs::pasteRipple, false);
    };

    // Without a time selection a clip bounce covers the selected clips.
    auto getBounceRange = []() -> BounceRange {
        std::vector<ClipInfo> selectedArrangementClips;
        for (const auto clipId : SelectionManager::getInstance().getSelectedClips()) {
            const auto* clip = ClipManager::getInstance().getClip(clipId);
            if (!clip || clip->view != ClipView::Arrangement)
                continue;
            selectedArrangementClips.push_back(*clip);
        }
        return resolveBounceSelectionRange({}, false, selectedArrangementClips);
    };

    // Wire bounce callbacks
    mainView->onBounceTimeSelectionRequested = [this](TrackBounceTarget target) {
        bounceTimeSelection(target);
    };

    // With a time selection, the clip menu's bounces print the selected tracks (#3633).
    mainView->onBounceInPlaceRequested = [this, getBounceRange](ClipId clipId) {
        if (bounceTimeSelection(TrackBounceTarget::InPlace))
            return;
        auto* engine = getAudioEngine();
        if (!engine) {
            DBG("BounceInPlace: no audio engine available");
            return;
        }
        if (const auto why = offlineRenderRefusal(*engine); why.isNotEmpty()) {
            daw::ui::Toast::showGlobal(why, 5000);
            return;
        }
        auto cmd = std::make_unique<BounceInPlaceCommand>(clipId, engine, getBounceRange());
        // executeCommand always retains the command (undo stack), so reading
        // its error message back afterwards is safe.
        auto* cmdPtr = cmd.get();
        UndoManager::getInstance().executeCommand(std::move(cmd));
        if (auto err = cmdPtr->getErrorMessage(); err.isNotEmpty())
            daw::ui::Toast::showGlobal(err, 5000);
    };

    mainView->onBounceToNewTrackRequested = [this, getBounceRange](ClipId clipId) {
        if (bounceTimeSelection(TrackBounceTarget::NewTrack))
            return;
        auto* engine = getAudioEngine();
        if (!engine) {
            DBG("BounceToNewTrack: no audio engine available");
            return;
        }
        if (const auto why = offlineRenderRefusal(*engine); why.isNotEmpty()) {
            daw::ui::Toast::showGlobal(why, 5000);
            return;
        }

        // Runs one bounce and returns its error message (empty on success).
        // executeCommand retains the command, so the raw pointer stays valid.
        const auto bounceRange = getBounceRange();
        auto runBounce = [bounceRange](ClipId cid, AudioEngine* eng) -> juce::String {
            auto cmd = std::make_unique<BounceToNewTrackCommand>(cid, eng, bounceRange);
            auto* cmdPtr = cmd.get();
            UndoManager::getInstance().executeCommand(std::move(cmd));
            return cmdPtr->getErrorMessage();
        };

        auto selectedClips = SelectionManager::getInstance().getSelectedClips();
        juce::String error;
        if (selectedClips.size() > 1) {
            // Multi-clip bounce: one new track per selected clip, single undo step.
            UndoManager::getInstance().beginCompoundOperation("Bounce Clips To New Tracks");
            for (auto cid : selectedClips) {
                auto e = runBounce(cid, engine);
                if (error.isEmpty())
                    error = e;  // surface the first failure
            }
            UndoManager::getInstance().endCompoundOperation();
        } else {
            error = runBounce(clipId, engine);
        }
        if (error.isNotEmpty())
            daw::ui::Toast::showGlobal(error, 5000);
    };

    juce::Logger::writeToLog("[MainComponent] Setting up resize handles, view mode, callbacks...");
    setupResizeHandles();
    setupViewModeListener();
    setupAudioEngineCallbacks(externalEngine);
    setupLoadingOverlay();
    setupAIConsole();

    // Sync persisted collapse state to PanelController so TabbedPanel UI matches
    // Note: LeftPanel uses PanelLocation::Right and RightPanel uses PanelLocation::Left
    if (leftPanelCollapsed)
        daw::ui::PanelController::getInstance().setCollapsed(daw::ui::PanelLocation::Right, true);
    if (rightPanelCollapsed)
        daw::ui::PanelController::getInstance().setCollapsed(daw::ui::PanelLocation::Left, true);
    if (bottomPanelCollapsed) {
        daw::ui::PanelController::getInstance().setCollapsed(daw::ui::PanelLocation::Bottom, true);
    }

// Enable profiling if environment variable is set
#if JUCE_DEBUG
    if (auto* enableProfiling = std::getenv("MAGDA_ENABLE_PROFILING")) {
        if (std::string(enableProfiling) == "1") {
            magda::PerformanceMonitor::getInstance().setEnabled(true);
            DBG("Performance profiling enabled via MAGDA_ENABLE_PROFILING");
        }
    }
#endif

    // Create and register the global Toast notification overlay
    toast_ = std::make_unique<daw::ui::Toast>();
    addAndMakeVisible(*toast_);
    toast_->toFront(false);
    daw::ui::Toast::setGlobalHost(toast_.get());
    // Bridge non-UI code's notifyUserAlert() to a toast without giving
    // core/engine/audio a link-time dependency on the UI layer (#2395).
    magda::setUserAlertHandler(
        [](const juce::String& message) { daw::ui::Toast::showGlobal(message, 5000); });
    magda::setPluginLoadFailureHandler(
        [this](const juce::String& plugin, const juce::String& reason) {
            if (pendingLoadFailures_.isEmpty())
                juce::MessageManager::callAsync(
                    [safe = juce::Component::SafePointer<MainComponent>(this)] {
                        if (safe != nullptr)
                            safe->warnAboutLoadFailures();
                    });
            pendingLoadFailures_.add(plugin + ": " + reason);
        });

    // Listen for MIDI Learn events to show toast notifications
    magda::MidiLearnCoordinator::getInstance().addListener(this);

    // Select master channel by default so the inspector isn't empty on startup
    SelectionManager::getInstance().selectTrack(MASTER_TRACK_ID);
    juce::Logger::writeToLog("[MainComponent] Constructor complete");
}

void MainWindow::MainComponent::setupAIConsole() {
    using daw::ui::PanelLocation;
    // LeftPanel is PanelLocation::Right and RightPanel is PanelLocation::Left.
    const auto shownFlag = [this](PanelLocation location) -> bool& {
        return location == PanelLocation::Right ? leftPanelVisible : rightPanelVisible;
    };
    daw::ui::AIConsoleHost::SidePanels panels;
    panels.at = [this](PanelLocation location) -> daw::ui::TabbedPanel& {
        if (location == PanelLocation::Right)
            return *leftPanel;
        return *rightPanel;
    };
    panels.isShown = shownFlag;
    panels.show = [this, shownFlag](PanelLocation location) {
        if (shownFlag(location))
            return;
        shownFlag(location) = true;
        resized();
        selectionTypeChanged(SelectionManager::getInstance().getSelectionType());
    };

    aiConsole_ = std::make_unique<daw::ui::AIConsoleHost>(std::move(panels));
    const auto showButton = [this](AIConsoleMode mode) {
        transportPanel->setAIConsoleAvailable(mode != AIConsoleMode::Off);
        commandManager.commandStatusChanged();
    };
    aiConsole_->onModeChanged = showButton;
    aiConsole_->onOpenChanged = [this](bool open) { transportPanel->setAIConsoleOpen(open); };
    transportPanel->onAIConsole = [this] { aiConsole_->toggle(); };
    showButton(Config::getInstance().getAIConsoleMode());
    aiConsole_->refresh();
}

void MainWindow::MainComponent::setupResizeHandles() {
    auto& layout = LayoutConfig::getInstance();

    // Left panel resizer
    leftResizer = std::make_unique<ResizeHandle>(ResizeHandle::Horizontal);
    leftResizer->onResize = [this, &layout](int delta) {
        int newWidth = leftPanelWidth + delta;
        if (newWidth < layout.panelCollapseThreshold) {
            leftPanelCollapsed = true;
            leftPanel->setCollapsed(true);
        } else {
            if (leftPanelCollapsed) {
                leftPanelCollapsed = false;
                leftPanel->setCollapsed(false);
            }
            int maxWidth = static_cast<int>(getWidth() * layout.maxLeftPanelRatio);
            leftPanelWidth = juce::jlimit(layout.minPanelWidth, maxWidth, newWidth);
        }
        resized();
    };
    addAndMakeVisible(*leftResizer);

    // Right panel resizer
    rightResizer = std::make_unique<ResizeHandle>(ResizeHandle::Horizontal);
    rightResizer->onResize = [this, &layout](int delta) {
        int newWidth = rightPanelWidth - delta;
        if (newWidth < layout.panelCollapseThreshold) {
            rightPanelCollapsed = true;
            rightPanel->setCollapsed(true);
        } else {
            if (rightPanelCollapsed) {
                rightPanelCollapsed = false;
                rightPanel->setCollapsed(false);
            }
            int maxWidth = static_cast<int>(getWidth() * layout.maxRightPanelRatio);
            rightPanelWidth = juce::jlimit(layout.minPanelWidth, maxWidth, newWidth);
        }
        resized();
    };
    addAndMakeVisible(*rightResizer);

    // Bottom panel resizer
    bottomResizer = std::make_unique<ResizeHandle>(ResizeHandle::Vertical);
    bottomResizer->onResize = [this, &layout](int delta) {
        // Manual drag exits piano-roll fullscreen so the toggle doesn't
        // jump back to a stale saved height (issue #1282).
        editorFullscreen_ = false;

        int newHeight = bottomPanelHeight - delta;
        if (newHeight < layout.panelCollapseThreshold) {
            setBottomPanelCollapsed(true);
        } else {
            setBottomPanelCollapsed(false);
            int maxHeight = static_cast<int>(getHeight() * layout.maxBottomPanelRatio);
            const int minHeight = minimumBottomPanelHeight();
            bottomPanelHeight =
                juce::jlimit(minHeight, juce::jmax(minHeight, maxHeight), newHeight);
        }
        resized();
    };
    addAndMakeVisible(*bottomResizer);
}

void MainWindow::MainComponent::setupViewModeListener() {
    ViewModeController::getInstance().addListener(this);
    currentViewMode = ViewModeController::getInstance().getViewMode();
    switchToView(currentViewMode);

    // Also listen to selection changes to update menu state
    SelectionManager::getInstance().addListener(this);

    // Listen to track property changes for playback mode updates
    TrackManager::getInstance().addListener(this);
    trackPropertyChanged(INVALID_TRACK_ID);
}

void MainWindow::MainComponent::setupAudioEngineCallbacks(AudioEngine* engine) {
    if (!engine) {
        DBG("Warning: setupAudioEngineCallbacks called with null engine");
        return;
    }

    // Register audio engine as listener on TimelineController
    // This enables the observer pattern: UI -> TimelineController -> AudioEngine
    mainView->getTimelineController().addAudioEngineListener(engine);

    // Inject the position-aware tempo facade (engine -> UI). All beats<->seconds
    // conversions go through this, backed by the engine's tempo sequence.
    mainView->getTimelineController().setTempoMap(engine->tempoMap());
    ClipManager::getInstance().setTempoMap(engine->tempoMap());

    // Create position timer for playhead updates (AudioEngine -> UI)
    // Timer runs continuously and detects play/stop state changes
    positionTimer_ =
        std::make_unique<PlaybackPositionTimer>(*engine, mainView->getTimelineController());
    positionTimer_->onPlayStateChanged = [this](bool playing) {
        if (transportPanel)
            transportPanel->setPlaybackState(playing);
        if (linkSession_)
            linkSession_->transportChanged(playing);
        if (playing)
            LevelMeter::startNewTake();
    };
    positionTimer_->onPhaseWaitChanged = [this](bool waiting) {
        transportPanel->setAbletonLinkWaiting(waiting);
    };
    positionTimer_->onRecordStateChanged = [this](bool recording) {
        if (transportPanel)
            transportPanel->setRecordingState(recording);
    };
    positionTimer_->onSessionPlayheadUpdate =
        [this](const std::unordered_map<ClipId, double>& clipPositions) {
            if (sessionView)
                sessionView->setSessionPlayheadPositions(clipPositions);
        };
    positionTimer_->onCpuUsageUpdate = [this](float cpu, float worstBlock, int xruns,
                                              const juce::String& deviceName, double sampleRate,
                                              int bufferSize) {
        if (transportPanel) {
            transportPanel->setCpuDeadline(worstBlock);
            transportPanel->setCpuUsage(cpu);
            transportPanel->setXrunCount(xruns);
            transportPanel->setAudioDeviceInfo(deviceName, sampleRate, bufferSize);
        }
    };
    transportPanel->onCpuReadoutClicked = [this] {
        auto* engine = getAudioEngine();
        if (engine == nullptr)
            return;
        if (cpuLoadWindow_ == nullptr)
            cpuLoadWindow_ = std::make_unique<daw::ui::CpuLoadWindow>(*engine);
        cpuLoadWindow_->setVisible(true);
        cpuLoadWindow_->toFront(true);
    };
    positionTimer_->onMemoryUpdate = [this](const RecentCaptureMeter& meter) {
        if (transportPanel)
            transportPanel->setMemoryMeter(meter);
    };
    positionTimer_->start();  // Start once and keep running

    // Route Lua-script transport calls through the same TimelineController
    // dispatch the on-screen buttons use, so script play() honours MAGDA's
    // playhead (issue: script play resumed from the engine's stop position
    // instead of editPosition because it bypassed the TimelineController
    // -> locate -> play sequence).
    if (auto* live = dynamic_cast<magda::MagdaApiLive*>(&engine->getMagdaApi())) {
        live->setTransportPlayDispatcher(
            [this]() { mainView->getTimelineController().dispatch(StartPlaybackEvent{}); });
        live->setTransportStopDispatcher(
            [this]() { mainView->getTimelineController().dispatch(StopPlaybackEvent{}); });
        live->setTransportLoopDispatcher([this](bool enabled) {
            // Route straight to the controller event — bypasses
            // MainView::setLoopEnabled's UI-only selection-promotion behavior so
            // a scripted toggle never silently overwrites the saved loop region
            // just because the user happens to have a time selection active.
            mainView->getTimelineController().dispatch(SetLoopEnabledEvent{enabled});
        });
        live->setTransportMetronomeDispatcher([this](bool enabled) {
            if (transportPanel)
                transportPanel->setMetronomeEnabled(enabled);
        });
        // While playing, the edit position is only the return point, so the engine moves too.
        live->setTransportSeekDispatcher([this, engine](double beats) {
            auto& timeline = mainView->getTimelineController();
            timeline.dispatch(SetEditPositionBeatsEvent{beats});
            if (engine->isPlaying())
                engine->locate(timeline.getState().beatsToSeconds(beats));
        });
        live->setTransportRecordDispatcher([this, engine](bool recording) {
            if (recording != engine->isRecording())
                mainView->getTimelineController().dispatch(StartRecordEvent{});
        });
        // As the menu's Open and New do: a project opened over the API otherwise kept the
        // previous project's tempo, loop and markers in the timeline, and the engine's loop flag.
        live->setProjectRestorer([this](const ProjectInfo& info) {
            mainView->getTimelineController().restoreProjectState(info);
            mainView->applyInitialZoomForProject(info);
        });
        // A range set behind the controller's back is lost on the next loop toggle.
        live->setProjectLoopRangeDispatcher([this](double startBeats, double endBeats) {
            mainView->getTimelineController().dispatch(
                SetLoopRegionBeatsEvent{startBeats, endBeats, false});
        });
        // The controller holds the tempo and meter the views read, and updates the engine.
        live->setProjectMeterDispatchers(
            [this](double bpm) { mainView->getTimelineController().dispatch(SetTempoEvent{bpm}); },
            [this](int numerator, int denominator) {
                mainView->getTimelineController().dispatch(
                    SetTimeSignatureEvent{numerator, denominator});
            },
            [this](std::vector<ProjectTimeSignatureChange> changes) {
                mainView->getTimelineController().dispatch(
                    SetTimeSignatureChangesEvent{std::move(changes)});
            });
        live->setViewHooks(
            [this](const TimelineImageRequest& request) {
                return std::optional(
                    drawTimelineImage(request, mainView->getTimelineController().getState()));
            },
            [this](bool allWindows, int maxWidth) -> std::optional<WindowCapture> {
                auto* window = getTopLevelComponent();
                if (window == nullptr || !window->isOnDesktop())
                    return std::nullopt;
                return captureWindows(*window, allWindows, maxWidth);
            });
        live->setClipImageHook([this](const ClipImageRequest& request) {
            return std::optional(
                drawClipImage(request, mainView->getTimelineController().getState()));
        });
        live->setProjectMarkersAccess(
            [this] {
                std::vector<ProjectTimelineMarker> markers;
                for (const auto& marker : mainView->getTimelineController().getState().markers)
                    markers.push_back(
                        {marker.id, marker.positionBeats, marker.name, marker.colour.getARGB()});
                return markers;
            },
            [this](std::vector<ProjectTimelineMarker> markers) {
                auto& timeline = mainView->getTimelineController();
                const double bpm = timeline.getState().tempo.bpm;
                std::vector<TimelineMarker> placed;
                for (const auto& marker : markers) {
                    placed.emplace_back(marker.id, marker.positionBeats, marker.name,
                                        juce::Colour(marker.colourArgb));
                    placed.back().setFromBeats(marker.positionBeats, bpm);
                }
                timeline.dispatch(SetMarkersEvent{std::move(placed)});
            });
    }

    // Wire transport callbacks - just dispatch events, TimelineController notifies audio engine
    if (capturePanel == nullptr) {
        capturePanel = std::make_unique<CapturePanel>(*engine);
        addChildComponent(*capturePanel);
    }
    transportPanel->onCapture = [this]() { toggleCapturePanel(); };

    transportPanel->onPlay = [this]() {
        mainView->getTimelineController().dispatch(StartPlaybackEvent{});
    };

    transportPanel->onStop = [this]() {
        DBG("[MainWindow] transportPanel->onStop dispatching StopPlaybackEvent");
        mainView->getTimelineController().dispatch(StopPlaybackEvent{});
    };

    transportPanel->onPause = [this]() {
        DBG("[MainWindow] transportPanel->onPause dispatching StopPlaybackEvent");
        mainView->getTimelineController().dispatch(StopPlaybackEvent{});
    };

    transportPanel->onRecord = [this]() {
        toggleRecord(mainView->getTimelineController(), getAudioEngine());
    };

    transportPanel->onLoop = [this](bool enabled) {
        mainView->getTimelineController().dispatch(SetLoopEnabledEvent{enabled});
        mainView->setLoopEnabled(enabled);
    };

    transportPanel->onBackToArrangement = [this]() {
        if (auto* engine = getAudioEngine())
            engine->deactivateAllSessionClips();
    };

    // QWERTY MIDI keyboard — created here, wired to MainWindow via the
    // onQwertyKeyboardToggled callback set in the MainWindow constructor
    // (after setContentOwned) so the key listener registers on the
    // DocumentWindow, not on MainComponent.
    qwertyKeyboard_ = std::make_unique<QwertyMidiKeyboard>();

    // The user's tempo and meter edits are undo steps (#3845); a sync source's are not.
    transportPanel->onTempoChange = [engine](double bpm) {
        auto& project = engine->getMagdaApi().project();
        auto meter = remote::SetProjectMeterCommand::read(project);
        meter.tempo = bpm;
        UndoManager::getInstance().executeCommand(
            std::make_unique<remote::SetProjectMeterCommand>(project, meter));
    };

    // Both sync sources ask rather than tell, so switching from one to the other leaves the
    // engine with whichever is on, in either order of the two hearing it (#3190).
    linkSession_ = std::make_unique<AbletonLinkSession>(AbletonLinkSession::Hooks{
        .setProjectTempo =
            [this](double bpm) { mainView->getTimelineController().dispatch(SetTempoEvent{bpm}); },
        .followTempoLane = [this](bool) { applySyncSource(); },
        .setPhaseSource = [this](PhaseSource*) { applySyncSource(); },
        .setTransportPlaying =
            [this](bool playing) {
                auto& timeline = mainView->getTimelineController();
                if (playing)
                    timeline.dispatch(StartPlaybackEvent{});
                else
                    timeline.dispatch(StopPlaybackEvent{});
            },
    });
    linkSession_->onStateChanged = [this] {
        transportPanel->setAbletonLink(linkSession_->isEnabled());
        footerBar->setAbletonLink(linkSession_->isEnabled(), linkSession_->numPeers());
    };
    linkSession_->onStateChanged();
    transportPanel->setAbletonLinkPhase([this]() -> std::optional<double> {
        return linkSession_ ? linkSession_->barPhase() : std::nullopt;
    });

    clockFollower_ = std::make_unique<MidiClockFollower>(MidiClockFollower::Hooks{
        .setProjectTempo =
            [this](double bpm) { mainView->getTimelineController().dispatch(SetTempoEvent{bpm}); },
        .playFrom =
            [this](double beat) {
                auto& timeline = mainView->getTimelineController();
                timeline.dispatch(StopPlaybackEvent{});
                timeline.dispatch(SetEditPositionBeatsEvent{beat});
                timeline.dispatch(StartPlaybackEvent{});
            },
        .stopPlaying = [this] { mainView->getTimelineController().dispatch(StopPlaybackEvent{}); },
        .locate =
            [this](double beat) {
                mainView->getTimelineController().dispatch(SetEditPositionBeatsEvent{beat});
            },
    });
    clockFollower_->onStateChanged = [this] { applySyncSource(); };
    applySyncSource();

    transportPanel->onTimeSignatureChange = [engine](int numerator, int denominator) {
        auto& project = engine->getMagdaApi().project();
        auto meter = remote::SetProjectMeterCommand::read(project);
        meter.numerator = numerator;
        meter.denominator = denominator;
        UndoManager::getInstance().executeCommand(
            std::make_unique<remote::SetProjectMeterCommand>(project, meter));
    };

    mainView->onTimeSignatureChangesEdited = [engine](TimeSignatureChanges changes) {
        UndoManager::getInstance().executeCommand(
            std::make_unique<remote::SetTimeSignatureChangesCommand>(
                engine->getMagdaApi().project(), std::move(changes)));
    };

    transportPanel->onMetronomeToggle = [engine](bool enabled) {
        // Metronome is audio-engine only, not part of timeline state
        engine->setMetronomeEnabled(enabled);
    };

    transportPanel->onCountInModeChange = [engine](int mode) { engine->setCountInMode(mode); };

    // Initialize count-in UI from engine state
    transportPanel->setCountInMode(engine->getCountInMode());

    transportPanel->onSnapToggle = [this](bool enabled) {
        mainView->getTimelineController().dispatch(SetSnapEnabledEvent{enabled});
        // Sync timeline component's snap state
        mainView->syncSnapState();
    };

    transportPanel->onGridQuantizeChange = [this](bool autoGrid, int numerator, int denominator) {
        mainView->getTimelineController().dispatch(
            SetGridQuantizeEvent{autoGrid, numerator, denominator});
    };

    transportPanel->onAutomationWriteToggle = [](bool enabled) {
        AutomationManager::getInstance().setAutomationMode(enabled ? AutomationMode::Write
                                                                   : AutomationMode::Off);
    };
    transportPanel->onAutomationModeChanged = [](AutomationMode mode) {
        AutomationManager::getInstance().setAutomationMode(mode);
    };

    // Navigation callbacks
    transportPanel->onGoHome = [this]() {
        mainView->getTimelineController().dispatch(SetEditPositionBeatsEvent{0.0});
    };
    transportPanel->onGoToPrev = [this]() {
        mainView->getTimelineController().dispatch(GoToPreviousMarkerEvent{});
    };
    transportPanel->onGoToNext = [this]() {
        mainView->getTimelineController().dispatch(GoToNextMarkerEvent{});
    };
    transportPanel->onPlayheadEdit = [this](double beats) {
        mainView->getTimelineController().dispatch(SetEditPositionBeatsEvent{beats});
    };
    transportPanel->onLoopRegionEdit = [this](double startBeats, double endBeats) {
        mainView->getTimelineController().dispatch(SetLoopRegionBeatsEvent{startBeats, endBeats});
    };
    transportPanel->onTimeSelectionEdit = [this](double startBeats, double endBeats) {
        mainView->getTimelineController().dispatch(
            SetTimeSelectionBeatsEvent{startBeats, endBeats, {}});
    };
    transportPanel->onEditCursorEdit = [this](double positionBeats) {
        mainView->getTimelineController().dispatch(SetEditCursorEvent{positionBeats});
    };

    // Punch in/out callbacks
    transportPanel->onPunchInToggle = [this](bool enabled) {
        mainView->getTimelineController().dispatch(SetPunchInEnabledEvent{enabled});
    };
    transportPanel->onPunchOutToggle = [this](bool enabled) {
        mainView->getTimelineController().dispatch(SetPunchOutEnabledEvent{enabled});
    };
    transportPanel->onPunchRegionEdit = [this](double startBeats, double endBeats) {
        mainView->getTimelineController().dispatch(SetPunchRegionBeatsEvent{startBeats, endBeats});
    };
}

void MainWindow::MainComponent::setupLoadingOverlay() {
    // Create loading notification (non-blocking, bottom-right corner)
    loadingOverlay_ = std::make_unique<LoadingOverlay>();
    addChildComponent(*loadingOverlay_);

    // Stem separation shows it: live percent while a split runs, fading out
    // when it completes (#1288). Fires on the message thread.
    magda::stems::StemSeparationService::getInstance().setActivityCallback(
        [this](bool running, float progress) {
            if (running) {
                showLoadingMessage(trEllipsis("main_window.loading.splitting_stems") + " " +
                                   juce::String(static_cast<int>(progress * 100.0F)) + "%");
            } else {
                hideLoadingMessage();
            }
        });
}

void MainWindow::MainComponent::warnAboutLoadFailures() {
    const auto failures = std::exchange(pendingLoadFailures_, {});
    const auto single = failures.size() == 1;
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle(tr(single ? "plugin_settings.dialog.load_failed_title"
                                 : "plugin_settings.dialog.load_failed_title_other"))
            .withMessage(tr(single ? "plugin_settings.dialog.load_failed_message"
                                   : "plugin_settings.dialog.load_failed_message_other") +
                         "\n\n" + failures.joinIntoString("\n"))
            .withButton(tr("dialogs.ok"), 0)
            .withAssociatedComponent(this),
        nullptr);
}

void MainWindow::MainComponent::applySyncSource() {
    auto* engine = getAudioEngine();
    if (engine == nullptr)
        return;

    PhaseSource* source = nullptr;
    if (linkSession_ && linkSession_->isEnabled())
        source = linkSession_.get();
    else if (clockFollower_ && clockFollower_->isEnabled())
        source = clockFollower_.get();
    engine->setTempoLaneFollowed(source == nullptr);
    engine->setPhaseSource(source);
}

MainWindow::MainComponent::~MainComponent() {
    DBG("    [5d] MainComponent::~MainComponent start");
    // Link's session lets the engine go itself; the follower is let go of here.
    if (clockFollower_ != nullptr && clockFollower_->isEnabled())
        if (auto* engine = getAudioEngine())
            engine->setPhaseSource(nullptr);
    clockFollower_.reset();
    linkSession_.reset();
    setSettingsOpener({});
    SettingsWindow::closeIfOpen();
    SettingsWindow::setContext(nullptr, nullptr);
    focusTracker_.reset();
    cpuLoadWindow_.reset();
    aiConsole_.reset();

    // The stem service outlives us (static singleton); drop its reference to
    // this before members die.
    magda::stems::StemSeparationService::getInstance().setActivityCallback(nullptr);

    // Drop the menu bar's reference to our command manager before it dies.
    MenuManager::getInstance().setCommandManager(nullptr);

    // Save panel collapse state and sizes to Config for persistence. The
    // save() is not optional: nothing else flushes Config on the way out, and
    // the app ends in _exit(), so without it these writes only ever reached
    // the in-memory singleton and every session started on the defaults.
    auto& config = Config::getInstance();
    config.setLeftPanelCollapsed(leftPanelCollapsed);
    config.setRightPanelCollapsed(rightPanelCollapsed);
    config.setBottomPanelCollapsed(bottomPanelCollapsed);
    config.setLeftPanelWidth(leftPanelWidth);
    config.setRightPanelWidth(rightPanelWidth);
    config.setBottomPanelHeight(bottomPanelHeight);
    config.save();

    // Remove command manager key listener before destruction
    removeKeyListener(commandManager.getKeyMappings());
    commandManager.setFirstCommandTarget(nullptr);

    // Stop plugin editor windows referencing this command manager once it's gone.
    daw::audio::engine_adapter::EngineExternalDevice::setApplicationCommands(nullptr, nullptr);
    setAppShortcuts(nullptr, nullptr);
    daw::audio::engine_adapter::EngineExternalDevice::setFloatingWindowHooks(nullptr, nullptr);
    setFloatingWindowOwner(nullptr);

    // Stop position timer before destroying
    DBG("    [5e] Stopping position timer...");
    if (positionTimer_) {
        positionTimer_->stop();
        positionTimer_.reset();
    }

    // Unregister audio engine listener before destruction
    DBG("    [5f] Removing audio engine listener...");
    if (audioEngine_ && mainView) {
        mainView->getTimelineController().removeAudioEngineListener(audioEngine_.get());
    }

    DBG("    [5g] Removing ViewModeController listener...");
    ViewModeController::getInstance().removeListener(this);

    DBG("    [5g.1] Removing SelectionManager listener...");
    SelectionManager::getInstance().removeListener(this);

    DBG("    [5g.2] Removing TrackManager listener...");
    TrackManager::getInstance().removeListener(this);

    magda::MidiLearnCoordinator::getInstance().removeListener(this);

    // Clear Toast global host before destroying
    magda::setUserAlertHandler(nullptr);
    magda::setPluginLoadFailureHandler(nullptr);
    daw::ui::Toast::setGlobalHost(nullptr);
    toast_.reset();

    // Explicitly reset unique_ptrs in order to see which one crashes
    DBG("    [5h] Destroying loadingOverlay_...");
    loadingOverlay_.reset();

    // Destroy bottomPanel before mainView — BottomPanel has a ScopedListener
    // on TimelineController (owned by MainView), so it must unregister first.
    DBG("    [5i] Destroying bottomPanel...");
    bottomPanel.reset();

    DBG("    [5j] Destroying mainView...");
    mainView.reset();

    DBG("    [5k] Destroying sessionView...");
    sessionView.reset();

    DBG("    [5l] Destroying mixerView...");
    mixerView.reset();

    DBG("    [5m] Destroying panels...");
    capturePanel.reset();
    transportPanel.reset();
    leftPanel.reset();
    rightPanel.reset();
    footerBar.reset();

    DBG("    [5m] Destroying resize handles...");
    leftResizer.reset();
    rightResizer.reset();
    bottomResizer.reset();

    DBG("    [5n] Destroying internal audioEngine_...");
    ClipManager::getInstance().setTempoMap(nullptr);
    audioEngine_.reset();

    DBG("    [5o] MainComponent::~MainComponent complete");
}

// ============================================================================
// ApplicationCommandTarget Implementation
// ============================================================================

juce::ApplicationCommandTarget* MainWindow::MainComponent::getNextCommandTarget() {
    // Commands this component does not list go on to the extensions' (#3076).
    return &MenuManager::getInstance().getContributedCommands();
}

void MainWindow::MainComponent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getBackgroundColour());
}

void MainWindow::MainComponent::resized() {
    auto& layout = LayoutConfig::getInstance();

    // Re-clamp panel sizes to current window dimensions
    const int maxLeftWidth = static_cast<int>(getWidth() * layout.maxLeftPanelRatio);
    const int maxRightWidth = static_cast<int>(getWidth() * layout.maxRightPanelRatio);
    // Fullscreen mode lets the bottom panel exceed the normal 60% cap.
    // The final clamp lives in layoutBottomPanel(), which also reserves the
    // resize-handle row.
    const int maxBottomHeight = editorFullscreen_
                                    ? getHeight()
                                    : static_cast<int>(getHeight() * layout.maxBottomPanelRatio);

    // Enforce both minimum and maximum so non-collapsed panels stay within valid range
    const int minLeftWidth = leftPanelCollapsed ? 0 : layout.minPanelWidth;
    const int minRightWidth = rightPanelCollapsed ? 0 : layout.minPanelWidth;
    // The active content's minimum is measured once laid out, so the first pass may undershoot.
    const int minBottomHeight = bottomPanelCollapsed ? 0 : minimumBottomPanelHeight();

    leftPanelWidth =
        juce::jlimit(minLeftWidth, std::max(minLeftWidth, maxLeftWidth), leftPanelWidth);
    rightPanelWidth =
        juce::jlimit(minRightWidth, std::max(minRightWidth, maxRightWidth), rightPanelWidth);
    bottomPanelHeight = juce::jlimit(minBottomHeight, std::max(minBottomHeight, maxBottomHeight),
                                     bottomPanelHeight);

    auto bounds = getLocalBounds();

    // Loading overlay covers entire component
    if (loadingOverlay_) {
        loadingOverlay_->setBounds(getLocalBounds());
    }

    // Toast: top-right corner, sized dynamically by Toast::show()
    if (toast_) {
        const int toastPad = 12;
        toast_->setBounds(getWidth() - toast_->getWidth() - toastPad, toastPad, toast_->getWidth(),
                          toast_->getHeight());
        toast_->toFront(false);
    }

    layoutTransportArea(bounds);
    layoutFooterArea(bounds);
    layoutBottomPanel(bounds);
    layoutSidePanels(bounds);
    layoutContentArea(bounds);

    if (!relayingOut_ && !bottomPanelCollapsed && bottomPanelHeight < minimumBottomPanelHeight() &&
        bottomPanelHeight < maxBottomHeight) {
        const juce::ScopedValueSetter<bool> once(relayingOut_, true);
        resized();
    }

    if (aiConsole_ != nullptr)
        aiConsole_->refresh();
}

void MainWindow::MainComponent::toggleCapturePanel() {
    if (capturePanel == nullptr)
        return;
    capturePanel->setVisible(!capturePanel->isVisible());
    transportPanel->setCapturePanelOpen(capturePanel->isVisible());
    resized();
}

void MainWindow::MainComponent::layoutTransportArea(juce::Rectangle<int>& bounds) {
    auto& layout = LayoutConfig::getInstance();

    transportPanel->setBounds(bounds.removeFromTop(layout.transportHeight));
    if (capturePanel != nullptr && capturePanel->isVisible())
        capturePanel->setBounds(bounds.removeFromTop(CapturePanel::kHeight));
    bounds.removeFromTop(layout.panelPadding);  // Spacing below transport
}

void MainWindow::MainComponent::layoutFooterArea(juce::Rectangle<int>& bounds) {
    auto& layout = LayoutConfig::getInstance();

    footerBar->setBounds(bounds.removeFromBottom(layout.footerHeight));
}

void MainWindow::MainComponent::layoutBottomPanel(juce::Rectangle<int>& bounds) {
    auto& layout = LayoutConfig::getInstance();

    if (!bottomPanelVisible) {
        bottomPanel->setVisible(false);
        bottomResizer->setVisible(false);
        return;
    }

    if (bottomPanelCollapsed) {
        bottomPanel->setBounds(bounds.removeFromBottom(layout.collapsedPanelSize));
        bottomPanel->setCollapsed(true);
        bottomPanel->setVisible(true);
        bottomResizer->setVisible(false);
        return;
    }

    // Always reserve a row for the resize handle above the panel.
    // Without this, dragging (or fullscreen) up to the very top makes the
    // handle 0px tall and unreachable, leaving the panel stuck (issue #1282).
    const int reserved = layout.resizeHandleSize;
    const int maxAllowed = std::max(layout.minBottomPanelHeight, bounds.getHeight() - reserved);
    bottomPanelHeight = std::min(bottomPanelHeight, maxAllowed);

    bottomPanel->setBounds(bounds.removeFromBottom(bottomPanelHeight));
    bottomResizer->setBounds(bounds.removeFromBottom(layout.resizeHandleSize));
    bottomPanel->setCollapsed(false);
    bottomPanel->setVisible(true);
    bottomResizer->setVisible(true);
}

int MainWindow::MainComponent::minimumBottomPanelHeight() const {
    const int layoutMinimum = LayoutConfig::getInstance().minBottomPanelHeight;
    return bottomPanel ? juce::jmax(layoutMinimum, bottomPanel->getPanelHeightRange().minimum)
                       : layoutMinimum;
}

void MainWindow::MainComponent::setBottomPanelCollapsed(bool collapsed) {
    if (collapsed == bottomPanelCollapsed)
        return;
    bottomPanelCollapsed = collapsed;
    bottomPanel->setCollapsed(collapsed);
}

void MainWindow::MainComponent::toggleEditorFullscreen() {
    if (!bottomPanel)
        return;

    if (!editorFullscreen_) {
        prevBottomPanelHeight_ = bottomPanelHeight;
        prevBottomPanelVisible_ = bottomPanelVisible;
        prevBottomPanelCollapsed_ = bottomPanelCollapsed;

        bottomPanelVisible = true;
        bottomPanelCollapsed = false;
        // Request the maximum height; layoutBottomPanel() clamps it to the
        // available space minus the resize handle row.
        bottomPanelHeight = getHeight();
        editorFullscreen_ = true;
    } else {
        bottomPanelHeight = prevBottomPanelHeight_;
        bottomPanelVisible = prevBottomPanelVisible_;
        bottomPanelCollapsed = prevBottomPanelCollapsed_;
        editorFullscreen_ = false;
    }

    if (bottomPanel)
        bottomPanel->setPianoRollFullscreenActive(editorFullscreen_);
    resized();
}

void MainWindow::MainComponent::layoutSidePanels(juce::Rectangle<int>& bounds) {
    auto& layout = LayoutConfig::getInstance();

    // Left panel
    if (leftPanelVisible) {
        int effectiveWidth = leftPanelCollapsed ? layout.collapsedPanelSize : leftPanelWidth;
        leftPanel->setBounds(bounds.removeFromLeft(effectiveWidth));
        leftPanel->setCollapsed(leftPanelCollapsed);
        leftPanel->setVisible(true);

        if (!leftPanelCollapsed) {
            leftResizer->setBounds(bounds.removeFromLeft(layout.resizeHandleSize));
            leftResizer->setVisible(true);
        } else {
            leftResizer->setVisible(false);
        }
    } else {
        leftPanel->setVisible(false);
        leftResizer->setVisible(false);
    }

    // Right panel
    if (rightPanelVisible) {
        int effectiveWidth = rightPanelCollapsed ? layout.collapsedPanelSize : rightPanelWidth;
        rightPanel->setBounds(bounds.removeFromRight(effectiveWidth));
        rightPanel->setCollapsed(rightPanelCollapsed);
        rightPanel->setVisible(true);

        if (!rightPanelCollapsed) {
            rightResizer->setBounds(bounds.removeFromRight(layout.resizeHandleSize));
            rightResizer->setVisible(true);
        } else {
            rightResizer->setVisible(false);
        }
    } else {
        rightPanel->setVisible(false);
        rightResizer->setVisible(false);
    }
}

void MainWindow::MainComponent::layoutContentArea(juce::Rectangle<int>& bounds) {
    mainView->setBounds(bounds);
    sessionView->setBounds(bounds);
    mixerView->setBounds(bounds);
}

void MainWindow::MainComponent::viewModeChanged(ViewMode mode,
                                                const AudioEngineProfile& /*profile*/) {
    if (mode != currentViewMode) {
        currentViewMode = mode;
        switchToView(mode);
    }
}

void MainWindow::MainComponent::selectionTypeChanged(SelectionType newType) {
    // Deliberately does NOT expand the bottom panel. Selecting a clip, track or
    // device is not a request to reopen a panel the user collapsed (issue
    // #1963); the panel stays collapsed until an explicit gesture — the footer
    // collapse button, the resizer, a clip double-click — reopens it.

    // Update menu state based on selection
    auto& selectionManager = SelectionManager::getInstance();
    bool hasSelection = ((newType == SelectionType::Clip || newType == SelectionType::MultiClip) &&
                         selectionManager.getSelectedClipCount() > 0) ||
                        (newType == SelectionType::Note && selectionManager.hasNoteSelection());

    // Time selection also counts as "has selection" for copy/duplicate/delete
    if (!hasSelection && mainView) {
        const auto& sel = mainView->getTimelineController().getState().selection;
        if (sel.isActive() && !sel.visuallyHidden)
            hasSelection = true;
    }

    // Get transport and edit cursor state (if available)
    bool isPlaying = false;
    bool isRecording = false;
    bool isLooping = false;
    bool hasEditCursor = false;
    if (mainView) {
        const auto& timelineState = mainView->getTimelineController().getState();
        isPlaying = timelineState.playhead.isPlaying;
        isRecording = timelineState.playhead.isRecording;
        isLooping = timelineState.loop.enabled;
        hasEditCursor = timelineState.editCursorPosition >= 0;
    }

    MenuManager::getInstance().updateMenuStates(
        false, false, hasSelection, hasEditCursor, leftPanelVisible, rightPanelVisible,
        bottomPanelVisible, isPlaying, isRecording, isLooping);
}

void MainWindow::MainComponent::tracksChanged() {
    trackPropertyChanged(INVALID_TRACK_ID);
}

void MainWindow::MainComponent::trackPropertyChanged(int /*trackId*/) {
    if (transportPanel)
        transportPanel->setAnyTrackInSessionMode(
            TrackManager::getInstance().isAnyTrackInSessionMode());
}

void MainWindow::MainComponent::switchToView(ViewMode mode) {
    // Hide all views first
    mainView->setVisible(false);
    sessionView->setVisible(false);
    mixerView->setVisible(false);

    // Show the appropriate view
    switch (mode) {
        case ViewMode::Live:
            sessionView->setVisible(true);
            break;
        case ViewMode::Mix:
            mixerView->setVisible(true);
            break;
        case ViewMode::Arrange:
        case ViewMode::Master:
            // Arrange and Master use MainView (timeline)
            mainView->setVisible(true);
            break;
    }

    DBG("Switched to view mode: " << getViewModeName(mode));
}

void MainWindow::MainComponent::showLoadingMessage(const juce::String& message) {
    if (loadingOverlay_) {
        loadingOverlay_->setMessage(message);
        loadingOverlay_->showWithFade();
        loadingOverlay_->toFront(false);
    }
}

void MainWindow::MainComponent::hideLoadingMessage() {
    if (loadingOverlay_) {
        loadingOverlay_->hideWithFade();
    }
}

void MainWindow::setupMenuBar() {
    setupMenuCallbacks();

#if JUCE_MAC
    // On macOS, use the native menu bar
    const auto appleMenu = MenuManager::getInstance().getAppleMenuItems();
    juce::MenuBarModel::setMacMainMenu(MenuManager::getInstance().getMenuBarModel(), &appleMenu);
#else
    // On other platforms, show menu bar in window
    setMenuBar(MenuManager::getInstance().getMenuBarModel());
#endif
}

// ============================================================================
// MidiLearnCoordinatorListener
// ============================================================================

void MainWindow::MainComponent::midiLearnStateChanged(const magda::ChainNodePath& /*path*/,
                                                      int /*paramIndex*/,
                                                      magda::ControlTarget::Kind /*owner*/,
                                                      bool learning) {
    if (learning) {
        daw::ui::Toast::showGlobal("MIDI Learn armed - move a controller...", 5000);
    }
}

void MainWindow::MainComponent::midiLearnCompleted(const magda::ChainNodePath& /*path*/,
                                                   int /*paramIndex*/,
                                                   magda::ControlTarget::Kind /*owner*/,
                                                   const magda::Binding& binding) {
    juce::String msg = "MIDI mapped";
    if (binding.source.msgType == magda::BindingMsgType::CC)
        msg = "MIDI CC " + juce::String(binding.source.number) + " mapped";
    else if (binding.source.msgType == magda::BindingMsgType::Note)
        msg = "MIDI Note " + juce::String(binding.source.number) + " mapped";
    daw::ui::Toast::showGlobal(msg, 2500);
}

void MainWindow::MainComponent::midiLearnCleared(const magda::ChainNodePath& /*path*/,
                                                 int /*paramIndex*/,
                                                 magda::ControlTarget::Kind /*owner*/,
                                                 int numRemoved) {
    juce::String msg = numRemoved == 1 ? "MIDI mapping cleared"
                                       : juce::String(numRemoved) + " MIDI mappings cleared";
    daw::ui::Toast::showGlobal(msg, 2000);
}

}  // namespace magda
