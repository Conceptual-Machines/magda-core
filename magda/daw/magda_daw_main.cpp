// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>

#include "../../magda/agents/llama_model_manager.hpp"
#include "../../magda/agents/llm_client_factory.hpp"
#include "../../magda/agents/llm_presets.hpp"
#include "../../magda/agents/model_downloader.hpp"
#include "../../magda/agents/speech_transcriber.hpp"
#include "../../magda/agents/user_agents.hpp"
#include "api/magda_api_live.hpp"
#include "api/osc_command_sink_live.hpp"
#include "api/osc_feedback_live.hpp"
#include "api/remote_api_host.hpp"
#include "api/remote_audit.hpp"
#include "api/remote_service.hpp"
#include "api/remote_speech_to_text.hpp"
#include "api/remote_subscriptions.hpp"
#include "audio/AudioThumbnailManager.hpp"
#include "audio/MidiBridge.hpp"
#include "audio/controllers/ControllerParamReader.hpp"
#include "audio/controllers/ControllerParamWriter.hpp"
#include "audio/controllers/ControllerRouter.hpp"
#include "audio/io/AudioDeviceOpenMark.hpp"
#include "audio/osc/OscService.hpp"
#include "core/AppPaths.hpp"
#include "core/ClipManager.hpp"
#include "core/Config.hpp"
#include "core/InstanceInbox.hpp"
#include "core/LaunchCommand.hpp"
#include "core/ModulatorEngine.hpp"
#include "core/PluginPreferences.hpp"
#include "core/PresetManager.hpp"
#include "core/ProcessExit.hpp"
#include "core/StringTable.hpp"
#include "core/TrackManager.hpp"
#include "core/UIScale.hpp"
#include "core/UpdateChecker.hpp"
#include "core/controllers/ControllerActivation.hpp"
#include "core/controllers/ControllerProfileRegistry.hpp"
#include "engine/AudioEngine.hpp"
#include "engine/PluginService.hpp"
#include "extensions/Extension.hpp"
#include "extensions/LinkRouter.hpp"
#include "magda/scripting/LuaController.hpp"
#include "magda/scripting/LuaScriptStore.hpp"
#include "media_db/MediaDbContext.hpp"
#include "osc_app.hpp"
#include "project/ProjectManager.hpp"
#include "scripting_app.hpp"
#include "ui/dialogs/SplashScreen.hpp"
#include "ui/panels/content/SpeechModel.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/themes/MainLookAndFeel.hpp"
#include "ui/themes/UserTheme.hpp"
#include "ui/windows/MainWindow.hpp"
#include "version.hpp"

using namespace juce;

namespace {
// Previous std::terminate handler, so we still abort (or chain) after logging.
std::terminate_handler g_previousTerminateHandler = nullptr;

// Logs the active exception's type/message and a stack backtrace before the
// process aborts. Unhandled C++ exceptions thrown inside an event callback
// propagate out through AppKit and call std::terminate, which the crash
// reporter records only as a bare SIGABRT in the message loop with no throw
// site. This handler captures the throw site to magda.log so intermittent
// crashes are self-diagnosing. Must be noexcept and captureless (it is passed
// to std::set_terminate as a plain function pointer).
void magdaTerminateHandler() noexcept {
    juce::String msg;
    msg << "\n=== UNHANDLED EXCEPTION (std::terminate) ===\n";
    if (auto ex = std::current_exception()) {
        try {
            std::rethrow_exception(ex);
        } catch (const std::exception& e) {
            msg << "Type: std::exception\nwhat(): " << e.what() << "\n";
        } catch (...) {
            msg << "Type: non-std::exception (unknown)\n";
        }
    } else {
        msg << "(no active exception - direct std::terminate call)\n";
    }
    msg << "Backtrace:\n" << juce::SystemStats::getStackBacktrace() << "\n";

    // FileLogger flushes on each write, so the message is on disk before abort.
    juce::Logger::writeToLog(msg);

    if (g_previousTerminateHandler != nullptr)
        g_previousTerminateHandler();
    std::abort();
}

/** @brief Delete the debug logs 0.11 to 0.20 appended to without bound. */
void removeRetiredDebugLogs(const juce::File& logDir) {
    for (const auto* name :
         {"adsr-audio-trigger.log", "arrange-range-select.log", "mixer-select.log"})
        logDir.getChildFile(name).deleteFile();

    juce::File("/tmp/magda-adsr-audio-trigger.log").deleteFile();
    juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("magda-adsr-audio-trigger.log")
        .deleteFile();
}
}  // namespace

class MagdaDAWApplication : public JUCEApplication {
  private:
    std::unique_ptr<juce::FileLogger> fileLogger_;
    std::unique_ptr<magda::AudioEngine> daw_engine_;
    // Lua-driven MIDI controller scripts (issue #592). Lives in the app layer
    // so the engine library (magda_daw) doesn't pull magda_scripting into its link line.
    std::unique_ptr<magda::scripting::LuaController> luaController_;
    // Remote API (#1856): dispatcher, model bridge and WebSocket transport.
    // Owned here so it is torn down before the managers its bridge listens to.
    std::unique_ptr<magda::remote::RemoteApiHost> remoteApi_;
    // OSC control surfaces (#1757): the UDP listener and the routing behind it.
    // Owned here for the same reason as the remote API — it holds a socket
    // whose receive thread posts work against the model.
    std::unique_ptr<magda::osc::OscService> oscService_;
    // OSC feedback (#2091): the answering half. Declared after the service so
    // it is destroyed before it — it holds a tap on the service's router.
    std::unique_ptr<magda::OscFeedbackProjector> oscFeedback_;
    // Latches true once the deferred startup auto-load has fired. The
    // engine's onMidiDevicesReady callback runs on every device-list
    // change, but we only want to auto-load the active script once.
    bool scriptAutoLoaded_ = false;
    std::unique_ptr<magda::MainWindow> mainWindow_;
    std::unique_ptr<magda::MainLookAndFeel> lookAndFeel_;
    std::unique_ptr<magda::SplashScreen> splashScreen_;
    // False for a second launch the single-instance gate turns away before
    // initialise() runs; JUCE still calls shutdown() on it. Latched early so a
    // failed engine init still gets the full teardown.
    bool runningAsApp_ = false;
    // Set once the startup project is in place; a file opened earlier waits in pendingProject_.
    bool startupFinished_ = false;
    juce::File pendingProject_;
#if JUCE_LINUX || JUCE_BSD
    std::unique_ptr<magda::InstanceInbox> instanceInbox_;
#endif

  public:
    /** Convenience accessor used by the free functions in scripting_app.hpp. */
    static MagdaDAWApplication* getMagdaInstance() noexcept {
        return dynamic_cast<MagdaDAWApplication*>(JUCEApplication::getInstance());
    }

    bool reloadActiveLuaScript();
    bool loadLuaScript(const juce::File& file);
    void unloadLuaScript();
    juce::String activeLuaScriptName() const;
    static void revealLuaScriptsFolder();

    /// Handles for the OSC section of ControllersDialog (osc_app.hpp), which
    /// only reads through them. Null before deferred init has run, and after
    /// shutdown has torn them down.
    magda::osc::OscService* oscService() noexcept {
        return oscService_.get();
    }
    magda::OscFeedbackProjector* oscFeedback() noexcept {
        return oscFeedback_.get();
    }

  private:
    // Cancellable deferred init timer — destroyed in shutdown() to prevent
    // callbacks into a partially torn-down application.
    struct InitTimer : public juce::Timer {
        MagdaDAWApplication& app;
        explicit InitTimer(MagdaDAWApplication& a) : app(a) {}
        void timerCallback() override {
            stopTimer();
            app.finishInitialisation();
        }
    };
    std::unique_ptr<InitTimer> initTimer_;
    std::thread modelLoadThread_;
    std::thread sampleTaggerLoadThread_;

  public:
    MagdaDAWApplication() = default;

    // Not the edition's name: JUCE keys the single-instance lock on it, and every
    // edition shares one install's data.
    const String getApplicationName() override {
        return "MAGDA";
    }
    const String getApplicationVersion() override {
        return MAGDA_VERSION;
    }

    /** MAGDA is single-instance (#2031).

        Returning false here makes JUCE hand a second launch's command line to
        the running app via anotherInstanceStarted() and quit the new process,
        so double-clicking a .mgd opens the project in the DAW that is already
        up instead of starting a rival one. Two instances would fight over the
        audio device (most ASIO drivers are single-client, so the second one
        gets no audio at all) and race each other writing the shared config,
        log and caches under the user data dir.

        A build with MAGDA_ALLOW_MULTIPLE_INSTANCES on lets every launch run on
        its own, for testing two instances side by side (#3658).
    */
    bool moreThanOneInstanceAllowed() override {
#if MAGDA_ALLOW_MULTIPLE_INSTANCES
        return true;
#else
        // JUCE asks this just before it hands the command line to the running instance.
        magda::allowRunningInstanceToTakeFocus();
    #if JUCE_LINUX || JUCE_BSD
        // The name JUCE gives its single-instance lock.
        magda::InstanceInbox::handOver(magda::InstanceInbox::defaultSocket(),
                                       "juceAppLock_" + getApplicationName(),
                                       getCommandLineParameters());
    #endif
        return false;
#endif
    }

    void initialise(const String& commandLine) override {
        runningAsApp_ = true;

#if (JUCE_LINUX || JUCE_BSD) && !MAGDA_ALLOW_MULTIPLE_INSTANCES
        instanceInbox_ = std::make_unique<magda::InstanceInbox>(
            magda::InstanceInbox::defaultSocket(), [](const juce::String& line) {
                juce::MessageManager::callAsync([line] {
                    if (auto* app = getMagdaInstance())
                        app->anotherInstanceStarted(line);
                });
            });
#endif
        // Queued before any link a later launch sends.
        if (const auto link = magda::linkFromCommandLine(commandLine); link.isNotEmpty())
            magda::extensions::LinkRouter::getInstance().open(link);

        // 0. Configurable user-data paths. Two-phase resolution (issue:
        //    custom data dir).
        //    Phase 1: env vars only — Config not yet loaded. Lets MAGDA_DATA_DIR
        //    redirect even before config.json is read. Files created by font
        //    init / look-and-feel / etc. land in the right place.
        magda::paths::resolve();

        // 1. Load Config from its always-OS-default path. config.json itself
        //    cannot move with the data dir override (chicken-and-egg: we
        //    have to read it to know where to redirect to).
        magda::Config::getInstance().load();
        magda::registerLocalLLMClientProvider();

        //    Phase 2: re-resolve now that Config has provided any persisted
        //    path overrides.
        magda::paths::resolve();

        // The configured language, before the first window that shows text.
        if (const auto lang = juce::String(magda::Config::getInstance().getLanguage());
            lang != "en")
            magda::StringTable::getInstance().loadLanguage(lang);

        // Extensions before the log header and the splash, which name the edition.
        magda::extensions::createExtensions();
        const auto& edition = magda::extensions::currentEdition();
        auto editionVersion = edition.productName + " " + edition.displayVersion();
        if (edition.version.isNotEmpty())
            editionVersion << " (MAGDA " << MAGDA_VERSION << ")";

        // 2. File logger — set up only NOW so it lands in the configured
        //    data dir / Logs. The 4-5 ms of pre-logger init below this
        //    runs without logging, which is fine; nothing of substance
        //    logged there pre-refactor either.
        auto logDir = magda::paths::logsDir();
        if (!logDir.createDirectory()) {
            logDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("MAGDA-Logs");
            logDir.createDirectory();
        }
        fileLogger_ = std::make_unique<juce::FileLogger>(
            logDir.getChildFile("magda.log"), edition.productName + " v" + edition.displayVersion(),
            1024 * 512);
        juce::Logger::setCurrentLogger(fileLogger_.get());
        removeRetiredDebugLogs(magda::paths::logsDir());
        juce::Logger::writeToLog("=== " + editionVersion + " starting ===");
        for (const auto& id : magda::extensions::loadedExtensionIds())
            juce::Logger::writeToLog("[extensions] Loaded " + id);
        juce::Logger::writeToLog("OS: " + juce::SystemStats::getOperatingSystemName());
        juce::Logger::writeToLog("Command line: " + magda::commandLineForLog(commandLine));
        juce::Logger::writeToLog(
            "Data dir: " + magda::paths::dataDir().getFullPathName() +
            (magda::paths::dataDirOverriddenByEnv() ? " (MAGDA_DATA_DIR override)" : ""));

        // Install the terminate handler now that the file logger exists, so any
        // unhandled C++ exception logs its throw site + backtrace to magda.log
        // before aborting (otherwise the crash reporter shows only a bare
        // SIGABRT in the message loop with no throw site).
        g_previousTerminateHandler = std::set_terminate(magdaTerminateHandler);

        // Teach the controllers layer how to tell whether the profile system is
        // the active input surface. A loaded Lua script owns the surface and
        // suppresses profile automap/pinned indicators; this provider keeps that
        // knowledge in the app layer so core/controllers needs no scripting dep.
        magda::controllers::setProfileSurfaceActiveProvider(
            [] { return magda::scripting_app::activeLuaScriptName().isEmpty(); });

        // Eagerly create the configured per-user folders so they exist on
        // disk immediately after launch — users expect to find them when
        // they look at the paths shown in Preferences. PresetManager is a
        // singleton whose ctor mkdir's Chains/Racks/Devices; touching it
        // here forces that. LuaScriptStore::ensureExists() does the same
        // for Scripts/Controllers/.
        magda::PresetManager::getInstance();
        magda::PluginPreferences::getInstance();
        magda::scripting::LuaScriptStore{}.ensureExists();

        // 3. Initialize fonts
        magda::FontManager::getInstance().initialize();

        // 4. Set up the persisted theme before creating any UI. Dark remains
        // the compatibility default if a config file names an unavailable
        // future/custom theme.
        // Handles built-ins and persisted user JSON themes alike; resets to
        // dark internally if the id is unknown or the file is invalid.
        magda::applyThemeById(magda::Config::getInstance().getTheme());
        lookAndFeel_ = std::make_unique<magda::MainLookAndFeel>();
        magda::ActiveTheme::applyToLookAndFeel(*lookAndFeel_);
        juce::LookAndFeel::setDefaultLookAndFeel(lookAndFeel_.get());

        // 5. Apply HiDPI scale before any window is created.
        // setGlobalScaleFactor must run before TopLevelWindows exist for clean
        // sizing; see juce_TopLevelWindow.cpp.
        const double uiScale = magda::resolveStartupScale();
        juce::Desktop::getInstance().setGlobalScaleFactor(static_cast<float>(uiScale));
        juce::Logger::writeToLog("UI scale: " + juce::String(uiScale, 2) + "x");

        // 2c. Show splash screen
        splashScreen_ = magda::SplashScreen::create();

        // Defer heavy initialization so the message loop can paint the splash.
        // A short timer delay gives macOS time to composite the window.
        initTimer_ = std::make_unique<InitTimer>(*this);
        initTimer_->startTimer(100);
    }

    void finishInitialisation() {
        juce::Logger::writeToLog("finishInitialisation() entered");

        // 3. Initialize audio engine
        //
        // Through the factory, which is where the choice of engine is made
        // (#2551). Naming an implementation here is what made that choice
        // unreachable from the running app while every other site looked
        // wired: this is the site the app actually takes.
        daw_engine_ = magda::createDefaultAudioEngine();

        // Named on the splash as soon as there is one, from the engine itself
        // rather than from the setting, which takes a restart to mean anything
        // (#2559).
        if (splashScreen_ && daw_engine_)
            splashScreen_->setEngine(daw_engine_->engineName());

        // Show plugin scan status on splash screen. Before initialize(), which is where
        // the startup detect runs.
        magda::PluginService::getInstance().setScanStatusCallback(
            [this](const juce::String& status) {
                if (splashScreen_)
                    splashScreen_->setStatus(status);
            });

        if (splashScreen_)
            splashScreen_->setStatus("Initializing audio engine...");

        juce::Logger::writeToLog("Calling daw_engine_->initialize()...");
        if (!daw_engine_->initialize()) {
            juce::Logger::writeToLog("ERROR: Failed to initialize MAGDA Engine");
            quit();
            return;
        }

        juce::Logger::writeToLog("Audio engine initialized");

        // 3a. Wire the Lua controller scripts (issue #592). Owned here so
        // magda_daw stays free of magda_scripting symbols.
        luaController_ =
            std::make_unique<magda::scripting::LuaController>(daw_engine_->getMagdaApi());
        luaController_->attach(magda::MidiBridge::getInstance());
        // Defer the script load until JUCE has opened the MIDI output ports.
        // Loading on_load before that means SysEx sends (DAW-mode handshake,
        // LED priming) get dropped silently and the device behaves as if no
        // script were loaded. Hook fires on first MIDI device-list change
        // after engine init, then on every subsequent change. We only want
        // the auto-load to fire once.
        daw_engine_->setMidiDevicesReadyCallback([this]() {
            if (scriptAutoLoaded_)
                return;
            scriptAutoLoaded_ = true;
            juce::Logger::writeToLog("[lua-debug] onMidiDevicesReady fired - "
                                     "running deferred reloadActiveLuaScript");
            const bool ok = reloadActiveLuaScript();
            juce::Logger::writeToLog(
                "[lua-debug] deferred reloadActiveLuaScript -> " +
                juce::String(ok ? "true" : "false") + " active='" +
                (luaController_ ? luaController_->currentScriptName() : juce::String{}) + "'");
            if (!ok)
                juce::Logger::writeToLog("[lua] No controller script loaded");
        });
        juce::MessageManager::callAsync([this]() {
            if (scriptAutoLoaded_ || luaController_ == nullptr)
                return;
            scriptAutoLoaded_ = true;
            juce::Logger::writeToLog("[lua-debug] startup fallback - "
                                     "running reloadActiveLuaScript");
            const bool ok = reloadActiveLuaScript();
            juce::Logger::writeToLog(
                "[lua-debug] startup fallback reloadActiveLuaScript -> " +
                juce::String(ok ? "true" : "false") + " active='" +
                (luaController_ ? luaController_->currentScriptName() : juce::String{}) + "'");
            if (!ok)
                juce::Logger::writeToLog("[lua] No controller script loaded");
        });

        // 4. Create main window with full UI (pass the audio engine)
        juce::Logger::writeToLog("Creating MainWindow...");
        mainWindow_ = std::make_unique<magda::MainWindow>(daw_engine_.get());
        juce::Logger::writeToLog("MainWindow created");

        // 4b. Remote API (#1856). Off unless configuration says otherwise, and
        // it opens nothing at all when disabled. After the window, because the
        // model bridge attaches to managers the engine has finished setting up.
        // The engine is passed for the `meters` subscription (#1857), which
        // reads the levels the audio path already publishes; nothing else in the
        // remote API touches it.
        magda::remote::setSpeechToText([](const std::vector<float>& samples, double sampleRate,
                                          const juce::String& prompt,
                                          const std::atomic<bool>* abort) {
            const auto result = magda::SpeechTranscriber::getInstance().transcribe(
                magda::SpeechTranscriber::toWhisperRate(
                    samples.data(), static_cast<int>(samples.size()), sampleRate),
                prompt.toStdString(), abort);
            return magda::remote::Transcription{juce::String::fromUTF8(result.text.c_str()),
                                                juce::String::fromUTF8(result.error.c_str())};
        });
        magda::remote::setMcpPromptSource([] {
            return magda::agent::toMcpPrompts(magda::agent::loadAgents(
                magda::paths::stockAgentsDir(), magda::paths::agentsDir()));
        });
        remoteApi_ = std::make_unique<magda::remote::RemoteApiHost>(daw_engine_->getMagdaApi(),
                                                                    daw_engine_.get());
        if (remoteApi_->start()) {
            // The file's name, not its path (#1860). This line goes to the app
            // log, which users paste into bug reports, and the directory it
            // lives in is their home directory.
            juce::Logger::writeToLog("Remote API token written to " +
                                     magda::remote::redactedFileName(remoteApi_->tokenFile()));
        }

        magda::extensions::AppContext extensionContext{*daw_engine_, *mainWindow_,
                                                       remoteApi_->service()};
        magda::extensions::startExtensions(extensionContext);

        // 4c. OSC control surfaces (#1757). Also off unless configuration says
        // otherwise. Parameter control goes through the engine-neutral model
        // seam, so OSC is available under both audio engines.
        {
            auto sink = std::make_unique<magda::OscCommandSinkLive>(
                daw_engine_->getMagdaApi(), remoteApi_->service(),
                std::make_unique<magda::DefaultControllerParamWriter>());
            auto router = std::make_unique<magda::osc::OscRouter>(std::move(sink));
            // Bound addresses go through the same writer, so a parameter driven
            // from an OSC fader lands exactly where a MIDI knob would.
            router->setBindingSink(std::make_unique<magda::OscBindingSinkLive>(
                std::make_unique<magda::DefaultControllerParamWriter>()));
            oscService_ = std::make_unique<magda::osc::OscService>(std::move(router));
            if (oscService_->applyConfig())
                juce::Logger::writeToLog("OSC listening on " + oscService_->boundAddress() + ":" +
                                         juce::String(oscService_->boundPort()));

            // 4d. OSC feedback (#2091). Built on the remote API's change source,
            // which is live whether or not the remote API is listening — the
            // host constructs its dispatcher and model bridge unconditionally
            // and only `start()` is gated on config. So a surface hears back
            // from MAGDA with the WebSocket transport switched off.
            oscFeedback_ = std::make_unique<magda::OscFeedbackProjector>(
                daw_engine_->getMagdaApi(), remoteApi_->service().changes(), oscService_->router(),
                std::make_unique<magda::DefaultControllerParamReader>());
            oscFeedback_->setMeterSource(magda::remote::makeLiveMeterSource(*daw_engine_));
            if (oscFeedback_->applyConfig())
                juce::Logger::writeToLog(
                    "OSC feedback will answer surfaces on port " +
                    juce::String(magda::Config::getInstance().getOscFeedbackPort()));

            // A parameter written by any control surface reaches the OSC
            // bindings that address the same target.
            magda::ControllerRouter::getInstance().setFeedbackSink(
                oscFeedback_->makeControllerFeedbackSink());
        }

        // 5. Dismiss splash screen
        splashScreen_.reset();

        if (const auto crashed = magda::crashedAudioDeviceThisLaunch())
            juce::AlertWindow::showMessageBoxAsync(
                juce::MessageBoxIconType::WarningIcon,
                magda::tr("audio_settings.crash_recovery.title"),
                magda::tr("audio_settings.crash_recovery.message")
                    .replace("{0}", crashed->isNotEmpty()
                                        ? *crashed
                                        : magda::tr("audio_settings.crash_recovery.default")));

        // 6. Auto-load local model if configured and enabled
        {
            auto& config = magda::Config::getInstance();
            if (config.getLoadModelOnStartup() && !config.getLocalModelPath().empty()) {
                magda::LlamaModelManager::Config modelCfg;
                modelCfg.modelPath = config.getLocalModelPath();
                modelCfg.gpuLayers = config.getLocalLlamaGpuLayers();
                modelCfg.contextSize = config.getLocalLlamaContextSize();
                DBG("Auto-loading local model: " << modelCfg.modelPath);
                modelLoadThread_ = std::thread([modelCfg]() {
                    std::string errorMessage;
                    bool ok =
                        magda::LlamaModelManager::getInstance().loadModel(modelCfg, &errorMessage);
                    if (ok) {
                        DBG("Local model loaded successfully");
                    } else {
                        const auto error = errorMessage.empty()
                                               ? juce::String("Failed to load local model")
                                               : juce::String(errorMessage);
                        juce::Logger::writeToLog(error);
                        if (errorMessage.empty())
                            return;

                        juce::MessageManager::callAsync([error]() {
                            juce::AlertWindow::showMessageBoxAsync(
                                juce::MessageBoxIconType::WarningIcon, "Local AI unavailable",
                                error);
                        });
                    }
                });
            }

            // Sample Tagger preload — same idea but for the media-DB
            // encoders + tokenizer. Background thread keeps startup
            // responsive. The lazy accessors are no-ops when files
            // aren't on disk, so the toggle being on without the bundle
            // installed silently does nothing.
            if (config.getLoadSampleTaggerOnStartup()) {
                DBG("Auto-loading Sample Tagger encoders");
                sampleTaggerLoadThread_ = std::thread(
                    []() { magda::media::MediaDbContext::getInstance().preloadModels(); });
            }
        }

        // Recover a never-saved project before honoring a command-line open.
        // A successful recovery owns this startup: immediately replacing the
        // restored project with the command-line file would defeat recovery.
        bool untitledRecoverySucceeded = false;
        auto& projectManager = magda::ProjectManager::getInstance();
        projectManager.startRecoverySession();
        const auto recovery = projectManager.getStartupRecovery();
        if (recovery.snapshot.existsAsFile() && projectManager.markRecoveryOffered(recovery)) {
            switch (projectManager.promptRecovery(recovery, true)) {
                case magda::ProjectManager::RecoveryChoice::Recover:
                    untitledRecoverySucceeded = mainWindow_->recoverProject(recovery);
                    if (!untitledRecoverySucceeded)
                        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                               "Recovery Failed",
                                                               projectManager.getLastError());
                    break;
                case magda::ProjectManager::RecoveryChoice::Discard:
                    projectManager.discardRecovery(recovery);
                    break;
                case magda::ProjectManager::RecoveryChoice::Cancel:
                    break;
            }
        }

        // The normal startup state is a real untitled project, not merely the
        // ProjectManager's pre-UI placeholder. This also enables the regular
        // autosave tick before the user has visited File > New.
        if (!untitledRecoverySucceeded)
            projectManager.newProject();

        // Never sweep the media tree backing a recovered project.
        if (untitledRecoverySucceeded) {
            magda::ProjectManager::cleanupStaleTempDirectories(projectManager.getMediaDirectory());
        } else {
            magda::ProjectManager::cleanupStaleTempDirectories();
        }

        // Open the project the launch asked for (e.g. double-click .mgd in file manager). macOS
        // sends it to anotherInstanceStarted(), not on the command line.
        startupFinished_ = true;
        const auto projectFile =
            pendingProject_ != juce::File()
                ? pendingProject_
                : magda::projectFileFromCommandLine(getCommandLineParameters());
        // A handler may edit the project, which would make a load in progress fail.
        const auto startLinks = [] { magda::extensions::LinkRouter::getInstance().start(); };
        if (!untitledRecoverySucceeded && projectFile != juce::File()) {
            juce::Logger::writeToLog("Opening project from command line: " +
                                     projectFile.getFullPathName());
            mainWindow_->openProjectFile(projectFile, startLinks);
        } else {
            startLinks();
        }

        juce::Logger::writeToLog("=== MAGDA is ready! ===");

        // Silent release check, on GitHub or the edition's feed. Rate-limited to once per 24h via
        // Config; never blocks startup and only surfaces UI when an update
        // is actually available.
        if (magda::UpdateChecker::shouldAutoCheck()) {
            magda::UpdateChecker::checkAsync([](const magda::UpdateChecker::Result& r) {
                if (!r.success) {
                    juce::Logger::writeToLog("UpdateChecker: " + r.errorMessage);
                    return;
                }
                magda::UpdateChecker::markChecked();
                if (!r.updateAvailable)
                    return;
                const auto product = magda::extensions::currentEdition().productName;
                juce::AlertWindow::showOkCancelBox(
                    juce::AlertWindow::InfoIcon, product + " " + r.latestVersion + " available",
                    "A new version of " + product + " is available (" + r.latestVersion +
                        "). You're running " + r.currentVersion + ".",
                    "View release", "Later", nullptr,
                    juce::ModalCallbackFunction::create([url = r.releaseUrl](int result) {
                        if (result == 1 && url.isNotEmpty())
                            juce::URL(url).launchInDefaultBrowser();
                    }));
            });
        }
    }

    void shutdown() override {
        // A second launch the single-instance gate turned away built nothing;
        // the teardown below would construct every singleton just to shut it down.
        if (!runningAsApp_) {
            DBG("=== SHUTDOWN (uninitialised process) ===");
            return;
        }

        initTimer_.reset();
#if JUCE_LINUX || JUCE_BSD
        instanceInbox_.reset();
#endif
        startupFinished_ = false;  // Nothing more can open; the window is going.
        DBG("=== SHUTDOWN START ===");

        if (modelLoadThread_.joinable())
            modelLoadThread_.join();
        if (sampleTaggerLoadThread_.joinable())
            sampleTaggerLoadThread_.join();
        // Keeps what has downloaded; Settings offers to resume it next launch (#1830).
        magda::ModelDownloadManager::getInstance().shutdown();

        // Extensions hold the Remote API and UI attached to the window, so they go first.
        DBG("[0] Destroying extensions...");
        magda::extensions::destroyExtensions();

        // Then feedback: it holds a tap on the OSC router, a listener
        // on the remote API's change source and a sink on the controller
        // router, and every one of those outlives it below.
        DBG("[0] OSC feedback shutdown...");
        magda::ControllerRouter::getInstance().setFeedbackSink(std::make_unique<magda::NullSink>());
        oscFeedback_.reset();

        // OSC next: its receive thread is posting work at whatever rate a
        // surface is sending, and what that runs is the remote API's.
        DBG("[0] OSC shutdown...");
        oscService_.reset();

        // Close the remote API before anything else goes away: it holds live
        // sockets whose threads are calling into the dispatcher, and its model
        // bridge is attached to managers that are about to shut down.
        DBG("[0b] Remote API shutdown...");
        remoteApi_.reset();

        // Stop timers first to prevent callbacks during destruction
        DBG("[1] ModulatorEngine shutdown...");
        magda::ModulatorEngine::getInstance().shutdown();  // Destroy timer

        // Clear default LookAndFeel BEFORE destroying windows
        // This ensures components switch away from our custom L&F before we delete them
        DBG("[2] Clearing LookAndFeel...");
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);

        // Destroy UI FIRST while all singletons (ClipManager, TrackManager etc.)
        // are still intact. Component destructors trigger removeChildComponent() →
        // repaint() chains that need valid heap state. If singletons are cleared
        // first, freed data + dangling listener references cause heap corruption.
        DBG("[3a] Destroying MainWindow...");
        mainWindow_.reset();
        magda::daw::ui::SpeechModel::getInstance().shutdown();

        // Tear down the Lua controller before the engine — its dtor
        // unregisters from MidiBridge::removeRawMidiListener.
        DBG("[3b] Destroying LuaController...");
        luaController_.reset();

        // Now shut down singletons — no live UI components reference them
        DBG("[4] TrackManager shutdown...");
        magda::TrackManager::getInstance().shutdown();

        DBG("[5] ClipManager shutdown...");
        magda::ClipManager::getInstance().shutdown();

        DBG("[5b] AudioThumbnailManager shutdown...");
        magda::AudioThumbnailManager::getInstance().shutdown();

        // Now destroy engine
        DBG("[6] Destroying DAW engine...");
        daw_engine_.reset();

        // Destroy our custom LookAndFeel (no components reference it now)
        DBG("[7] Destroying LookAndFeel...");
        lookAndFeel_.reset();

        // Release fonts before JUCE's leak detector runs
        DBG("[8] FontManager shutdown...");
        magda::FontManager::getInstance().shutdown();

        juce::Logger::writeToLog("=== SHUTDOWN COMPLETE ===");
        juce::Logger::setCurrentLogger(nullptr);
        fileLogger_.reset();

        DBG("MAGDA shutdown complete");
        DBG("=== SHUTDOWN END ===");

        // Plugins' static destructors (e.g. "Kick 3") can corrupt the heap; all our own
        // cleanup is done above, so the process ends without them.
        magda::exitWithoutTeardown(getApplicationReturnValue());
    }

    void anotherInstanceStarted(const String& commandLine) override {
        // A second launch that has already quit, or on macOS any file or link the system opens,
        // including the one that started this process. This is the only chance to act on it.
        juce::Logger::writeToLog("Asked to open: " + magda::commandLineForLog(commandLine));

        // The process that would have put a window on screen has just exited, so raise
        // ours instead. Unconditional: a bare relaunch carries no file and would
        // otherwise look like the launch did nothing at all.
        if (mainWindow_ != nullptr) {
            if (mainWindow_->isMinimised())
                mainWindow_->setMinimised(false);
            mainWindow_->toFront(true);
        }

        if (const auto link = magda::linkFromCommandLine(commandLine); link.isNotEmpty()) {
            magda::extensions::LinkRouter::getInstance().open(link);
            return;
        }

        const auto projectFile = magda::projectFileFromCommandLine(commandLine);
        if (projectFile == juce::File())
            return;
        // openProjectFile() prompts on unsaved changes.
        if (startupFinished_)
            mainWindow_->openProjectFile(projectFile);
        else
            pendingProject_ = projectFile;
    }

    void systemRequestedQuit() override {
        auto& pm = magda::ProjectManager::getInstance();
        if (pm.isDirty()) {
            if (!pm.showUnsavedChangesDialog())
                return;  // User cancelled
        }
        pm.prepareForCleanShutdown();
        quit();
    }
};

// -----------------------------------------------------------------------------
// Lua controller scripts — out-of-line method definitions + free functions
// implementing scripting_app.hpp.
// -----------------------------------------------------------------------------

namespace {

magda::scripting_app::LuaScriptPorts getLuaScriptPortsFromConfig(const juce::String& scriptName) {
    magda::scripting_app::LuaScriptPorts ports;
    const auto scripts = magda::Config::getInstance().getLuaScripts();
    if (!scripts.isArray())
        return ports;

    for (const auto& item : *scripts.getArray()) {
        auto* obj = item.getDynamicObject();
        if (obj == nullptr || obj->getProperty("scriptName").toString() != scriptName)
            continue;
        ports.midiOutputPort = obj->getProperty("midiOutputPort").toString();
        ports.dawInputPort = obj->getProperty("dawInputPort").toString();
        return ports;
    }
    return ports;
}

void setLuaScriptPortsInConfig(const juce::String& scriptName,
                               const magda::scripting_app::LuaScriptPorts& ports) {
    juce::Array<juce::var> entries;
    const auto scripts = magda::Config::getInstance().getLuaScripts();
    if (scripts.isArray()) {
        for (const auto& item : *scripts.getArray()) {
            auto* obj = item.getDynamicObject();
            if (obj == nullptr || obj->getProperty("scriptName").toString() != scriptName)
                entries.add(item);
        }
    }

    auto* entry = new juce::DynamicObject();
    entry->setProperty("scriptName", scriptName);
    entry->setProperty("midiOutputPort", ports.midiOutputPort);
    entry->setProperty("dawInputPort", ports.dawInputPort);
    entries.add(juce::var(entry));

    auto& cfg = magda::Config::getInstance();
    cfg.setLuaScripts(juce::var(entries));
    cfg.save();
}

}  // namespace

bool MagdaDAWApplication::reloadActiveLuaScript() {
    if (luaController_ == nullptr) {
        juce::Logger::writeToLog("[lua-debug] reloadActiveLuaScript: luaController_ null");
        return false;
    }

    // If a script is already active, reload that exact file. Otherwise pick
    // the persisted active script, then fall back to the alphabetically-first
    // script so a fresh install still has a sensible default to load.
    auto activeName = luaController_->currentScriptName();
    if (activeName.isEmpty()) {
        const auto persisted = magda::Config::getInstance().getActiveLuaScript();
        activeName = juce::String::fromUTF8(persisted.c_str(), static_cast<int>(persisted.size()));
    }

    // Migration: an existing config with activeLuaScript pointing at a bundled
    // factory script means the user was running it under the pre-gate auto-
    // discovery model. Promote it into enabledFactoryLuaScripts so this
    // reload, and every future enumerate, still includes it.
    if (activeName.isNotEmpty()) {
        auto bundledDir = magda::scripting::LuaScriptStore::findBundledScriptsDirectory();
        if (bundledDir.isDirectory() && bundledDir.getChildFile(activeName).existsAsFile()) {
            auto& cfg = magda::Config::getInstance();
            auto enabled = cfg.getEnabledFactoryLuaScripts();
            const auto persistedName = activeName.toStdString();
            if (std::find(enabled.begin(), enabled.end(), persistedName) == enabled.end()) {
                enabled.push_back(persistedName);
                cfg.setEnabledFactoryLuaScripts(std::move(enabled));
                cfg.save();
            }
        }
    }

    auto scripts = magda::scripting_app::enumerateLuaScripts();
    juce::Logger::writeToLog("[lua-debug] reloadActiveLuaScript: scripts.size=" +
                             juce::String(static_cast<int>(scripts.size())) + " activeName='" +
                             activeName + "'");
    if (scripts.empty()) {
        juce::Logger::writeToLog("[lua-debug] reloadActiveLuaScript: no scripts, unloading");
        luaController_->unloadScript();
        magda::MidiBridge::getInstance().setSurfaceOnlyInput({});
        return false;
    }

    juce::File target = scripts.front();
    if (activeName.isNotEmpty()) {
        for (const auto& s : scripts) {
            if (s.getFileName() == activeName) {
                target = s;
                break;
            }
        }
    }
    juce::Logger::writeToLog("[lua-debug] reloadActiveLuaScript: target='" + target.getFileName() +
                             "'");
    return loadLuaScript(target);
}

bool MagdaDAWApplication::loadLuaScript(const juce::File& file) {
    if (luaController_ == nullptr)
        return false;

    const auto ports = getLuaScriptPortsFromConfig(file.getFileName());
    luaController_->setDawInputPort(ports.dawInputPort);
    magda::MidiBridge::getInstance().setSurfaceOnlyInput(ports.dawInputPort);
    if (auto* liveApi = dynamic_cast<magda::MagdaApiLive*>(&daw_engine_->getMagdaApi()))
        liveApi->setDefaultMidiOutputPort(ports.midiOutputPort);

    if (luaController_->loadScript(file)) {
        juce::Logger::writeToLog("[lua] Loaded controller script: " + file.getFileName());
        auto& cfg = magda::Config::getInstance();
        cfg.setActiveLuaScript(file.getFileName().toStdString());
        cfg.save();
        return true;
    }
    magda::MidiBridge::getInstance().setSurfaceOnlyInput({});
    juce::Logger::writeToLog("[lua] Failed to load " + file.getFileName() + ": " +
                             luaController_->lastError());
    return false;
}

void MagdaDAWApplication::unloadLuaScript() {
    if (luaController_ != nullptr)
        luaController_->unloadScript();
    magda::MidiBridge::getInstance().setSurfaceOnlyInput({});
    auto& cfg = magda::Config::getInstance();
    cfg.setActiveLuaScript(std::string{});
    cfg.save();
}

juce::String MagdaDAWApplication::activeLuaScriptName() const {
    return luaController_ != nullptr ? luaController_->currentScriptName() : juce::String{};
}

void MagdaDAWApplication::revealLuaScriptsFolder() {
    magda::scripting::LuaScriptStore store;
    store.ensureExists();
    store.root().revealToUser();
}

namespace magda::scripting_app {

bool reloadActiveLuaScript() {
    if (auto* app = MagdaDAWApplication::getMagdaInstance())
        return app->reloadActiveLuaScript();
    return false;
}

bool loadLuaScript(const juce::File& file) {
    if (auto* app = MagdaDAWApplication::getMagdaInstance())
        return app->loadLuaScript(file);
    return false;
}

void unloadLuaScript() {
    if (auto* app = MagdaDAWApplication::getMagdaInstance())
        app->unloadLuaScript();
}

juce::String activeLuaScriptName() {
    if (auto* app = MagdaDAWApplication::getMagdaInstance())
        return app->activeLuaScriptName();
    return {};
}

LuaScriptPorts luaScriptPorts(const juce::String& scriptName) {
    return getLuaScriptPortsFromConfig(scriptName);
}

void setLuaScriptPorts(const juce::String& scriptName, const LuaScriptPorts& ports) {
    setLuaScriptPortsInConfig(scriptName, ports);
    if (auto* app = MagdaDAWApplication::getMagdaInstance()) {
        if (app->activeLuaScriptName() == scriptName)
            app->reloadActiveLuaScript();
    }
}

bool hasAnyLuaScripts() {
    return !enumerateLuaScripts().empty();
}

std::vector<juce::File> enumerateLuaScripts() {
    magda::scripting::LuaScriptStore store;
    store.ensureExists();
    auto userScripts = store.enumerate();

    auto bundledDir = magda::scripting::LuaScriptStore::findBundledScriptsDirectory();
    if (!bundledDir.isDirectory())
        return userScripts;

    juce::StringArray userFilenames;
    for (const auto& f : userScripts)
        userFilenames.add(f.getFileName());

    juce::StringArray enabledFactory;
    for (const auto& name : magda::Config::getInstance().getEnabledFactoryLuaScripts())
        enabledFactory.add(juce::String::fromUTF8(name.c_str(), static_cast<int>(name.size())));

    std::vector<juce::File> merged = userScripts;
    auto bundled =
        bundledDir.findChildFiles(juce::File::findFiles, /*searchRecursively*/ false, "*.lua");
    for (auto& f : bundled) {
        // User pool wins on filename collision (matches profile precedence).
        // Factory scripts only appear once explicitly enabled in the dialog.
        if (userFilenames.contains(f.getFileName()))
            continue;
        if (!enabledFactory.contains(f.getFileName()))
            continue;
        merged.push_back(f);
    }

    std::sort(merged.begin(), merged.end(), [](const juce::File& a, const juce::File& b) {
        return a.getFileName().compareIgnoreCase(b.getFileName()) < 0;
    });
    return merged;
}

std::vector<juce::File> enumerateAvailableFactoryLuaScripts() {
    auto bundledDir = magda::scripting::LuaScriptStore::findBundledScriptsDirectory();
    std::vector<juce::File> out;
    if (!bundledDir.isDirectory())
        return out;

    juce::StringArray enabledFactory;
    for (const auto& name : magda::Config::getInstance().getEnabledFactoryLuaScripts())
        enabledFactory.add(juce::String::fromUTF8(name.c_str(), static_cast<int>(name.size())));

    auto bundled =
        bundledDir.findChildFiles(juce::File::findFiles, /*searchRecursively*/ false, "*.lua");
    for (auto& f : bundled) {
        if (!enabledFactory.contains(f.getFileName()))
            out.push_back(f);
    }
    std::sort(out.begin(), out.end(), [](const juce::File& a, const juce::File& b) {
        return a.getFileName().compareIgnoreCase(b.getFileName()) < 0;
    });
    return out;
}

bool isFactoryLuaScript(const juce::File& file) {
    auto bundledDir = magda::scripting::LuaScriptStore::findBundledScriptsDirectory();
    if (!bundledDir.isDirectory())
        return false;
    return file.getParentDirectory() == bundledDir;
}

juce::File luaScriptsFolder() {
    magda::scripting::LuaScriptStore store;
    store.ensureExists();
    return store.root();
}

void revealLuaScriptsFolder() {
    if (auto* app = MagdaDAWApplication::getMagdaInstance())
        app->revealLuaScriptsFolder();
}

}  // namespace magda::scripting_app

// =============================================================================
// osc_app.hpp — read-only handles onto the OSC stack for the settings UI
// =============================================================================

namespace magda::osc_app {

bool isListening() {
    auto* app = MagdaDAWApplication::getMagdaInstance();
    auto* service = app != nullptr ? app->oscService() : nullptr;
    return service != nullptr && service->isListening();
}

juce::String boundAddress() {
    auto* app = MagdaDAWApplication::getMagdaInstance();
    auto* service = app != nullptr ? app->oscService() : nullptr;
    return service != nullptr ? service->boundAddress() : juce::String();
}

int boundPort() {
    auto* app = MagdaDAWApplication::getMagdaInstance();
    auto* service = app != nullptr ? app->oscService() : nullptr;
    return service != nullptr ? service->boundPort() : 0;
}

std::uint64_t acceptedMessageCount() {
    auto* app = MagdaDAWApplication::getMagdaInstance();
    auto* service = app != nullptr ? app->oscService() : nullptr;
    return service != nullptr ? service->router().acceptedMessageCount() : 0;
}

std::vector<Surface> surfaces() {
    auto* app = MagdaDAWApplication::getMagdaInstance();
    auto* service = app != nullptr ? app->oscService() : nullptr;
    if (service == nullptr)
        return {};

    // The peer table is what has been heard from; the projector is what has been
    // said back. They are joined by peer id rather than by host, because the id
    // is what both of them key on.
    auto* feedback = app->oscFeedback();

    std::vector<Surface> result;
    for (const auto& peer : service->router().peers().snapshot())
        result.push_back(Surface{.host = peer.host,
                                 .received = peer.datagrams,
                                 .sent = feedback != nullptr ? feedback->sentTo(peer.id) : 0,
                                 .lastSeenMs = peer.lastSeenMs});
    return result;
}

}  // namespace magda::osc_app

// JUCE application startup
START_JUCE_APPLICATION(MagdaDAWApplication)
