// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "ChannelNames.hpp"
#include "ClipTypes.hpp"
#include "DefaultColourPalette.hpp"

namespace magda {

class ConfigListener {
  public:
    virtual ~ConfigListener() = default;
    virtual void configChanged() = 0;
};

/**
 * @brief The audio interface the user chose, as AudioIOService saves it (#2746).
 *
 * Channels are explicit indices, never a count: what opens is exactly these,
 * less any the interface does not have.
 */
struct AudioIOSettings {
    std::string backend;
    std::string inputInterface;
    std::string outputInterface;
    double sampleRate = 0.0;  // 0 = the interface's current rate
    int bufferSize = 0;       // 0 = the interface's default
    std::vector<int> inputChannels;
    std::vector<int> outputChannels;
    /// Of those, the ones ticked singly rather than as a pair; what opens is the same.
    std::vector<int> inputMonoChannels;
    std::vector<int> outputMonoChannels;

    bool operator==(const AudioIOSettings&) const = default;
};

/**
 * Configuration class to manage all configurable settings in the DAW
 * This will later be exposed through a UI for user customization
 */
/// The two remote-API transport switches as a config file resolves to them.
struct RemoteApiSwitches {
    bool websocket = false;
    bool mcp = false;
};

/**
 * @brief Read the transport switches out of a config file's `remoteApi` object.
 *
 * Separate from `Config::load` so the one rule with a migration in it can be
 * tested without a config file on disk: a file written before #2142 carries only
 * `enabled`, which meant both listeners, and reading it as anything less would
 * silently switch off a transport somebody was already using.
 *
 * Either new key present wins over the legacy flag, including when it turns a
 * transport off that `enabled` would have started — that is a user who has since
 * made the choice explicitly.
 *
 * Anything that is not an object, including a void var, resolves to both off.
 */
RemoteApiSwitches remoteApiSwitchesFrom(const juce::var& remoteApiObject);

/// Where the AI console lives (#3834). Off hides every way in to it.
enum class AIConsoleMode { Floating, Docked, Off };

class Config {
  public:
    static Config& getInstance();

    void addListener(ConfigListener* l) {
        listeners_.push_back(l);
    }
    void removeListener(ConfigListener* l) {
        listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), l), listeners_.end());
    }

    // Defaults for newly created projects (stored in bars).
    int getDefaultTimelineLengthBars() const {
        return defaultTimelineLengthBars;
    }
    void setDefaultTimelineLengthBars(int bars) {
        defaultTimelineLengthBars = bars;
    }

    int getDefaultZoomViewBars() const {
        return defaultZoomViewBars;
    }
    void setDefaultZoomViewBars(int bars) {
        defaultZoomViewBars = bars;
    }

    // Zoom Configuration
    double getMinZoomLevel() const {
        return minZoomLevel;
    }

    double getMaxZoomLevel() const {
        return maxZoomLevel;
    }

    // Transport Display Configuration
    bool getTransportShowBothFormats() const {
        return transportShowBothFormats;
    }
    void setTransportShowBothFormats(bool show) {
        transportShowBothFormats = show;
    }

    /// Whether the 4OSC conversion prompt has been turned off for good
    /// (#2437). Set by the "don't ask again" tickbox on the prompt itself.
    bool getSkipFourOscConversionPrompt() const {
        return skipFourOscConversionPrompt;
    }
    void setSkipFourOscConversionPrompt(bool skip) {
        skipFourOscConversionPrompt = skip;
    }

    bool getOpenPluginWindowOnDrop() const {
        return openPluginWindowOnDrop;
    }
    void setOpenPluginWindowOnDrop(bool open) {
        openPluginWindowOnDrop = open;
    }

    bool getUnloadPluginsOnFreeze() const {
        return unloadPluginsOnFreeze;
    }
    void setUnloadPluginsOnFreeze(bool unload) {
        unloadPluginsOnFreeze = unload;
    }

    bool getAudioEditorSpectrogram() const {
        return audioEditorSpectrogram;
    }
    void setAudioEditorSpectrogram(bool shown) {
        audioEditorSpectrogram = shown;
    }

    bool getAudioEditorTransients() const {
        return audioEditorTransients;
    }
    void setAudioEditorTransients(bool shown) {
        audioEditorTransients = shown;
    }

    bool getTransportDefaultBarsBeats() const {
        return transportDefaultBarsBeats;
    }
    void setTransportDefaultBarsBeats(bool useBarsBeats) {
        transportDefaultBarsBeats = useBarsBeats;
    }

    // Panel Visibility Configuration
    bool getShowLeftPanel() const {
        return showLeftPanel;
    }
    void setShowLeftPanel(bool show) {
        showLeftPanel = show;
    }

    bool getShowRightPanel() const {
        return showRightPanel;
    }
    void setShowRightPanel(bool show) {
        showRightPanel = show;
    }

    bool getShowBottomPanel() const {
        return showBottomPanel;
    }
    void setShowBottomPanel(bool show) {
        showBottomPanel = show;
    }

    // Panel Collapse State
    bool getLeftPanelCollapsed() const {
        return leftPanelCollapsed;
    }
    void setLeftPanelCollapsed(bool collapsed) {
        leftPanelCollapsed = collapsed;
    }

    bool getRightPanelCollapsed() const {
        return rightPanelCollapsed;
    }
    void setRightPanelCollapsed(bool collapsed) {
        rightPanelCollapsed = collapsed;
    }

    bool getBottomPanelCollapsed() const {
        return bottomPanelCollapsed;
    }
    void setBottomPanelCollapsed(bool collapsed) {
        bottomPanelCollapsed = collapsed;
    }

    // Panel Sizes (0 = use default)
    int getLeftPanelWidth() const {
        return leftPanelWidth;
    }
    void setLeftPanelWidth(int width) {
        leftPanelWidth = width;
    }

    int getRightPanelWidth() const {
        return rightPanelWidth;
    }
    void setRightPanelWidth(int width) {
        rightPanelWidth = width;
    }

    int getBottomPanelHeight() const {
        return bottomPanelHeight;
    }
    void setBottomPanelHeight(int height) {
        bottomPanelHeight = height;
    }

    /** @brief Width dragged for the aux section beside the master (0 = automatic). */
    int getAuxSectionWidth() const {
        return auxSectionWidth;
    }
    void setAuxSectionWidth(int width) {
        auxSectionWidth = width;
    }

    /** @brief Height dragged for the Arrangement's aux section (0 = automatic). */
    int getAuxSectionHeight() const {
        return auxSectionHeight;
    }
    void setAuxSectionHeight(int height) {
        auxSectionHeight = height;
    }

    // Panel tab layout, restored by PanelController on startup. Content types
    // are stable string ids ("pluginBrowser", "inspector", …) rather than tab
    // indices, so changing the enum or the default tab list later cannot
    // silently repoint a saved setting. An empty field means "use the
    // built-in default", which is also what an unknown id falls back to.
    struct PanelTabsConfig {
        std::string activeTab;              // content-type id of the front tab
        std::vector<std::string> tabOrder;  // content-type ids, left to right
    };

    const PanelTabsConfig& getLeftPanelTabs() const {
        return leftPanelTabs;
    }
    void setLeftPanelTabs(PanelTabsConfig tabs) {
        leftPanelTabs = std::move(tabs);
    }

    const PanelTabsConfig& getRightPanelTabs() const {
        return rightPanelTabs;
    }
    void setRightPanelTabs(PanelTabsConfig tabs) {
        rightPanelTabs = std::move(tabs);
    }

    const PanelTabsConfig& getBottomPanelTabs() const {
        return bottomPanelTabs;
    }
    void setBottomPanelTabs(PanelTabsConfig tabs) {
        bottomPanelTabs = std::move(tabs);
    }

    AIConsoleMode getAIConsoleMode() const {
        return aiConsoleMode;
    }
    void setAIConsoleMode(AIConsoleMode mode) {
        aiConsoleMode = mode;
    }

    /// The side panel that last held the docked AI console, by its panelTabs key.
    const std::string& getAIConsoleDock() const {
        return aiConsoleDock;
    }
    void setAIConsoleDock(std::string panel) {
        aiConsoleDock = panel == "left" ? "left" : "right";
    }

    /// The floating AI console's bounds as juce::Rectangle writes them; empty until it has opened.
    const std::string& getAIConsoleBounds() const {
        return aiConsoleBounds;
    }
    void setAIConsoleBounds(std::string bounds) {
        aiConsoleBounds = std::move(bounds);
    }

    /// The physical input channel the AI chat listens on; -1 is the first open one (#3944).
    int getVoiceInputChannel() const {
        return voiceInputChannel;
    }
    void setVoiceInputChannel(int channel) {
        voiceInputChannel = juce::jmax(-1, channel);
    }

    // Track-height presets behind the arranger's S / M / L buttons (#2066)
    int getCompactTrackHeight() const {
        return compactTrackHeight;
    }
    void setCompactTrackHeight(int height) {
        compactTrackHeight = height;
    }

    int getMediumTrackHeight() const {
        return mediumTrackHeight;
    }
    void setMediumTrackHeight(int height) {
        mediumTrackHeight = height;
    }

    int getLargeTrackHeight() const {
        return largeTrackHeight;
    }
    void setLargeTrackHeight(int height) {
        largeTrackHeight = height;
    }

    // Track-width presets behind the buttons on Session View's and the Mixer's left rail
    int getNarrowTrackWidth() const {
        return narrowTrackWidth;
    }
    void setNarrowTrackWidth(int width) {
        narrowTrackWidth = width;
    }

    int getMediumTrackWidth() const {
        return mediumTrackWidth;
    }
    void setMediumTrackWidth(int width) {
        mediumTrackWidth = width;
    }

    int getWideTrackWidth() const {
        return wideTrackWidth;
    }
    void setWideTrackWidth(int width) {
        wideTrackWidth = width;
    }

    // Layout Configuration
    bool getScrollbarOnLeft() const {
        return scrollbarOnLeft;
    }
    void setScrollbarOnLeft(bool onLeft) {
        scrollbarOnLeft = onLeft;
    }

    // When true, the primary-view scrollbars hide on idle and fade in on hover.
    // When false, they are always visible (classic behaviour).
    bool getMainViewScrollbarsAutoHide() const {
        return arrangementScrollbarsAutoHide;
    }
    void setMainViewScrollbarsAutoHide(bool autoHide) {
        arrangementScrollbarsAutoHide = autoHide;
    }

    // UI scale factor for HiDPI displays.
    // 0 = Auto (pick from primary display DPI at startup); >0 = explicit factor (e.g. 1.5).
    double getUIScale() const {
        return uiScale;
    }
    void setUIScale(double scale) {
        uiScale = scale;
    }

    // Built-in UI theme identifier. Theme implementation stays in the UI
    // layer; Config only persists the selected stable identifier.
    const std::string& getTheme() const {
        return theme;
    }
    void setTheme(std::string themeId) {
        theme = themeId.empty() ? "dark" : std::move(themeId);
    }

    // UI spacing density multiplier (1.0 = normal). Scales spacing/padding
    // tokens only (not fonts or widget/track sizes), applied live via the
    // ConfigListener broadcast. Independent from UI scale. Consumed by
    // LayoutConfig / MixerMetrics::applyDensityScale() and densityScaled().
    double getUIDensityScale() const {
        return uiDensityScale;
    }
    void setUIDensityScale(double scale) {
        uiDensityScale = std::clamp(scale, 0.6, 1.4);
    }

    // Track header colour: "spine" (a stripe on the outer edge) or "full" (the head bar).
    const std::string& getTrackColourStyle() const {
        return trackColourStyle;
    }
    void setTrackColourStyle(std::string style) {
        trackColourStyle = style == "full" ? "full" : "spine";
    }

    // Arrangement track headers show the I/O routing column.
    bool getShowTrackIORouting() const {
        return showTrackIORouting;
    }
    void setShowTrackIORouting(bool show) {
        showTrackIORouting = show;
    }

    // Track header mute / solo: "icons" (speaker and ring) or "letters" (M and S).
    const std::string& getMuteSoloStyle() const {
        return muteSoloStyle;
    }
    void setMuteSoloStyle(std::string style) {
        muteSoloStyle = style == "letters" ? "letters" : "icons";
    }

    // Font size scale for MAGDA-owned UI fonts. This is independent from
    // Desktop UI scale, which changes both text and component geometry.
    double getUIFontScale() const {
        return uiFontScale;
    }
    void setUIFontScale(double scale) {
        uiFontScale = std::clamp(scale, 0.8, 1.5);
    }

    // UI font family for MAGDA-owned text. Empty = the bundled Inter default;
    // otherwise a system font family name that FontManager resolves.
    const std::string& getUIFontFamily() const {
        return uiFontFamily;
    }
    void setUIFontFamily(std::string family) {
        uiFontFamily = std::move(family);
    }

    // Extra font multiplier for UI text. This compounds with the global UI font scale.
    // English defaults to 100%; locale defaults can seed it higher for denser scripts.
    double getLocalizedUIFontScale() const {
        return localizedUIFontScale;
    }
    void setLocalizedUIFontScale(double scale) {
        localizedUIFontScale = std::clamp(scale, 1.0, 3.0);
        localizedUIFontScaleExplicit = true;
    }

    bool hasExplicitLocalizedUIFontScale() const {
        return localizedUIFontScaleExplicit;
    }

    double getEffectiveUIFontScale() const {
        return uiFontScale * localizedUIFontScale;
    }

    static double defaultLocalizedUIFontScaleForLanguage(const juce::String& languageCode) {
        const auto lang = languageCode.toLowerCase();
        if (lang == "zh" || lang.startsWith("zh-") || lang.startsWith("zh_"))
            return 1.15;
        if (lang == "ja" || lang.startsWith("ja-") || lang.startsWith("ja_"))
            return 1.10;
        return 1.0;
    }

    // Audio Device Configuration
    std::string getPreferredAudioDevice() const {
        return preferredAudioDevice;
    }
    void setPreferredAudioDevice(const std::string& deviceName) {
        preferredAudioDevice = deviceName;
    }

    std::string getPreferredInputDevice() const {
        return preferredInputDevice;
    }
    void setPreferredInputDevice(const std::string& deviceName) {
        preferredInputDevice = deviceName;
    }

    std::string getPreferredOutputDevice() const {
        return preferredOutputDevice;
    }
    void setPreferredOutputDevice(const std::string& deviceName) {
        preferredOutputDevice = deviceName;
    }

    int getPreferredInputChannels() const {
        return preferredInputChannels;
    }
    void setPreferredInputChannels(int channels) {
        preferredInputChannels = channels;
    }

    int getPreferredOutputChannels() const {
        return preferredOutputChannels;
    }
    void setPreferredOutputChannels(int channels) {
        preferredOutputChannels = channels;
    }

    /** @brief Empty until the user has chosen, or Tracktion's choice has been migrated. */
    const std::optional<AudioIOSettings>& getAudioIO() const {
        return audioIO;
    }
    void setAudioIO(std::optional<AudioIOSettings> settings) {
        audioIO = std::move(settings);
    }

    /** @brief MIDI inputs switched off in Audio Settings, by name: no track lists or hears them. */
    const std::vector<std::string>& getInactiveMidiInputs() const {
        return inactiveMidiInputs;
    }
    void setInactiveMidiInputs(std::vector<std::string> names) {
        inactiveMidiInputs = std::move(names);
    }
    bool isMidiInputActive(const juce::String& name) const;

    /** @brief What the user calls @p interfaceName's channels one way; kept while it is absent. */
    const ChannelNames& getChannelNames(const std::string& interfaceName, bool inputs) const {
        static const ChannelNames none;
        const auto& byInterface = inputs ? inputChannelNames : outputChannelNames;
        const auto it = byInterface.find(interfaceName);
        return it != byInterface.end() ? it->second : none;
    }
    void setChannelName(const std::string& interfaceName, bool inputs, int firstChannel,
                        bool stereo, const std::string& name) {
        if (interfaceName.empty())
            return;
        auto& byInterface = inputs ? inputChannelNames : outputChannelNames;
        auto& names = byInterface[interfaceName];
        names.setName(firstChannel, stereo, name);
        if (names.empty())
            byInterface.erase(interfaceName);
    }

    // Custom Plugin Paths
    std::vector<std::string> getCustomPluginPaths() const {
        return customPluginPaths;
    }
    void setCustomPluginPaths(const std::vector<std::string>& paths) {
        customPluginPaths = paths;
    }

    // Hardware ports auto-enabled for External FX / Instrument inserts
    // (owned by ExternalInsertDeviceEnablement, name-keyed). Device
    // enablement persists globally, so without this set a port MAGDA
    // auto-enabled would come back after a restart looking user-enabled and
    // never be auto-disabled again.
    std::vector<std::string> getAutoEnabledInsertInputs() const {
        return autoEnabledInsertInputs_;
    }
    void setAutoEnabledInsertInputs(const std::vector<std::string>& names) {
        autoEnabledInsertInputs_ = names;
    }
    std::vector<std::string> getAutoEnabledInsertOutputs() const {
        return autoEnabledInsertOutputs_;
    }
    void setAutoEnabledInsertOutputs(const std::vector<std::string>& names) {
        autoEnabledInsertOutputs_ = names;
    }

    // Total plugin count (persisted after last successful scan)
    int getTotalPluginCount() const {
        return totalPluginCount;
    }
    void setTotalPluginCount(int count) {
        totalPluginCount = count;
    }

    // Scan plugins on startup (auto-detect new/removed plugins)
    bool getScanPluginsOnStartup() const {
        return scanPluginsOnStartup;
    }
    void setScanPluginsOnStartup(bool enabled) {
        scanPluginsOnStartup = enabled;
    }

    // Load AI model on startup
    bool getLoadModelOnStartup() const {
        return loadModelOnStartup;
    }
    void setLoadModelOnStartup(bool enabled) {
        loadModelOnStartup = enabled;
    }

    // Transport: when true, pressing Stop snaps the playhead (editPosition)
    // to wherever playback was at the moment of stopping, so the next Play
    // resumes from there. When false (default), the playhead stays put and
    // Play always restarts from the playhead's current location.
    bool getStopUpdatesPlayhead() const {
        return stopUpdatesPlayhead;
    }
    void setStopUpdatesPlayhead(bool enabled) {
        stopUpdatesPlayhead = enabled;
    }

    // Auto-scroll the arrangement to follow the playhead during playback.
    bool getFollowPlayhead() const {
        return followPlayhead;
    }
    void setFollowPlayhead(bool enabled) {
        followPlayhead = enabled;
    }

    // Seed for a newly created project's chord-track audition default.
    bool getChordPreviewOnByDefault() const {
        return chordPreviewOnByDefault;
    }
    void setChordPreviewOnByDefault(bool enabled) {
        chordPreviewOnByDefault = enabled;
    }

    // Adding a chord track also adds a separator right after it (#3228).
    bool getSeparatorAfterChordTrack() const {
        return separatorAfterChordTrack;
    }
    void setSeparatorAfterChordTrack(bool enabled) {
        separatorAfterChordTrack = enabled;
    }

    // BEAT on a clip with no detectable tempo assumes the project tempo instead of waiting
    // for one to be typed. The assumption stays replaceable, as LOOP's is (#3060).
    bool getAssumeProjectTempo() const {
        return assumeProjectTempo;
    }
    void setAssumeProjectTempo(bool enabled) {
        assumeProjectTempo = enabled;
    }

    // Seed for a newly created project's AUTO-XFADE default (#1499).
    bool getAutoCrossfadeByDefault() const {
        return autoCrossfadeByDefault;
    }
    void setAutoCrossfadeByDefault(bool enabled) {
        autoCrossfadeByDefault = enabled;
    }

    // Seed for a newly created project's post-FX fader-side default (#2094).
    bool getPostFxPostFaderByDefault() const {
        return postFxPostFaderByDefault;
    }
    void setPostFxPostFaderByDefault(bool postFader) {
        postFxPostFaderByDefault = postFader;
    }

    // Seed for a newly created project's clip-overlap default (#2003).
    void setClipOverlapPlaysBoth(bool playBoth) {
        clipOverlapPlaysBoth = playBoth;
    }
    bool getClipOverlapPlaysBoth() const {
        return clipOverlapPlaysBoth;
    }

    // Recent Projects
    std::vector<std::string> getRecentProjects() const {
        return recentProjects;
    }
    void addRecentProject(const std::string& path);
    void clearRecentProjects() {
        recentProjects.clear();
    }

    // Browser Favorites
    std::vector<std::string> getBrowserFavorites() const {
        return browserFavorites;
    }
    void setBrowserFavorites(const std::vector<std::string>& paths) {
        browserFavorites = paths;
    }

    /// Inspector sections the user hid, by magda::inspector_sections id (#3890).
    const std::vector<std::string>& getHiddenInspectorSections() const {
        return hiddenInspectorSections;
    }
    void setHiddenInspectorSections(std::vector<std::string> ids) {
        hiddenInspectorSections = std::move(ids);
    }

    // Auto-update check
    bool getAutoCheckUpdates() const {
        return autoCheckUpdates;
    }
    void setAutoCheckUpdates(bool enabled) {
        autoCheckUpdates = enabled;
    }
    int64_t getLastUpdateCheckTimestamp() const {
        return lastUpdateCheckTimestamp;
    }
    void setLastUpdateCheckTimestamp(int64_t ms) {
        lastUpdateCheckTimestamp = ms;
    }

    // Remote API (issue #1856). Off by default: starting a listener is not
    // something a DAW should do because it was installed, even on loopback.
    //
    // Two independent switches, one per transport (#2142). They were one flag
    // while the remote API was understood as "the MCP surface", but a user who
    // drives MAGDA from a script wants the WebSocket and no MCP endpoint, and a
    // user with only an AI host wants the reverse. Neither should have to open a
    // listener they will not use.
    bool getRemoteApiWebSocketEnabled() const {
        return remoteApiWebSocketEnabled;
    }
    void setRemoteApiWebSocketEnabled(bool enabled) {
        remoteApiWebSocketEnabled = enabled;
    }
    bool getRemoteApiMcpEnabled() const {
        return remoteApiMcpEnabled;
    }
    void setRemoteApiMcpEnabled(bool enabled) {
        remoteApiMcpEnabled = enabled;
    }
    /// Whether anything is meant to be listening. Derived, not stored: there is
    /// no third state where the remote API is "on" with both transports off.
    bool getRemoteApiEnabled() const {
        return remoteApiWebSocketEnabled || remoteApiMcpEnabled;
    }
    /// 0 asks the OS for a free port. Clients read the actual one out of the
    /// token file, so a fixed port is a convenience rather than a requirement.
    int getRemoteApiPort() const {
        return remoteApiPort;
    }
    void setRemoteApiPort(int port) {
        remoteApiPort = port;
    }
    /// The MCP endpoint's own port (issue #1858). A second listener rather than
    /// routes on the WebSocket's: an MCP notification stream holds a connection
    /// thread for its lifetime, so its budget is sized separately. 0 asks the OS
    /// for a free port, and the discovery file carries the real one alongside
    /// the WebSocket's.
    int getRemoteApiMcpPort() const {
        return remoteApiMcpPort;
    }
    void setRemoteApiMcpPort(int port) {
        remoteApiMcpPort = port;
    }
    /// Browser origins allowed to connect. Empty means no browser may; native
    /// clients send no Origin and are unaffected.
    const std::vector<std::string>& getRemoteApiAllowedOrigins() const {
        return remoteApiAllowedOrigins;
    }
    void setRemoteApiAllowedOrigins(const std::vector<std::string>& origins) {
        remoteApiAllowedOrigins = origins;
    }
    /**
     * Per-client permission grants (issue #1860), as the JSON array
     * `RemoteClientRegistry` reads and writes.
     *
     * Stored opaquely rather than as typed fields, because the shape belongs to
     * the registry and the scope vocabulary is its to extend. Config's job here
     * is to persist and return it unchanged.
     *
     * A missing entry is not a permission — it is the absence of one, and a
     * client MAGDA has not seen starts read-only. So there is nothing dangerous
     * about this array being absent, hand-edited, or copied between machines:
     * the worst it can do is grant a name the user already chose to grant, and
     * the token that lets anyone use it is not in here.
     */
    const juce::var& getRemoteApiClients() const {
        return remoteApiClients;
    }
    void setRemoteApiClients(juce::var clients) {
        remoteApiClients = std::move(clients);
    }

    // Ableton Link (#929): per user, off until switched on. One sync source at a time, so turning
    // it on stops following a MIDI clock (#3190).
    bool getAbletonLinkEnabled() const {
        return abletonLinkEnabled;
    }
    void setAbletonLinkEnabled(bool enabled) {
        abletonLinkEnabled = enabled;
        if (enabled)
            midiClockInput.clear();
    }
    // Whether play and stop are shared with the session (#3189).
    bool getAbletonLinkStartStopSync() const {
        return abletonLinkStartStopSync;
    }
    void setAbletonLinkStartStopSync(bool enabled) {
        abletonLinkStartStopSync = enabled;
    }
    // Added to the device's output latency when following the session: higher sounds earlier.
    int getAbletonLinkLatencyOffsetMs() const {
        return abletonLinkLatencyOffsetMs;
    }
    void setAbletonLinkLatencyOffsetMs(int ms) {
        abletonLinkLatencyOffsetMs =
            std::clamp(ms, -kAbletonLinkMaxLatencyOffsetMs, kAbletonLinkMaxLatencyOffsetMs);
    }
    static constexpr int kAbletonLinkMaxLatencyOffsetMs = 500;

    // MIDI clock (#3190), by device name: the outputs sent clock, and the input followed, empty
    // for none. Following an input turns Ableton Link off.
    const std::vector<std::string>& getMidiClockOutputs() const {
        return midiClockOutputs;
    }
    void setMidiClockOutputs(std::vector<std::string> names) {
        midiClockOutputs = std::move(names);
    }
    const std::string& getMidiClockInput() const {
        return midiClockInput;
    }
    void setMidiClockInput(std::string name) {
        midiClockInput = std::move(name);
        if (!midiClockInput.empty())
            abletonLinkEnabled = false;
    }

    // OSC control surfaces (issue #1757). Off by default, for the same reason
    // the remote API is: a DAW should not start listening because it was
    // installed. Unlike the remote API there is no token to check — OSC is
    // unauthenticated UDP by design — so the bind address is the whole of the
    // access control and is a setting rather than a constant.
    bool getOscEnabled() const {
        return oscEnabled;
    }
    void setOscEnabled(bool enabled) {
        oscEnabled = enabled;
    }
    /// The UDP port MAGDA listens on. 9000 is the TouchOSC / Open Stage Control
    /// default, so a stock template needs no configuration at either end.
    int getOscReceivePort() const {
        return oscReceivePort;
    }
    void setOscReceivePort(int port) {
        oscReceivePort = port;
    }
    /**
     * Which local interface to bind. Two values are meaningful:
     *
     *  - `0.0.0.0` — every interface, so a tablet on the same Wi-Fi can reach
     *    MAGDA. The default, because a phone or tablet running TouchOSC is the
     *    point of the feature and localhost-only would make it useless.
     *  - `127.0.0.1` — loopback only, for a bridge or show-control process on
     *    this machine.
     *
     * Anything the OS will bind is accepted; these two are what the settings UI
     * offers. Bound as-is rather than validated here, so a user with a specific
     * interface address can name it.
     */
    const std::string& getOscBindAddress() const {
        return oscBindAddress;
    }
    void setOscBindAddress(const std::string& address) {
        oscBindAddress = address;
    }
    /**
     * The port MAGDA answers a surface on (issues #2091, #2096).
     *
     * There is no host beside it and no separate enable, because there is
     * nothing left for either to say. MAGDA reads its own datagrams, so it knows
     * which host a surface is talking from and replies there; feedback is on
     * whenever the listener is, since a MAGDA that can hear a surface and has
     * nothing to answer it with is a state with no use.
     *
     * The port survives that because it is the one thing the sender does not
     * tell us: a surface sends from an ephemeral port and listens on a fixed
     * one, so the port to reply on cannot be inferred from the port a message
     * came from. 9001 is TouchOSC's default receive port, the companion of the
     * 9000 above.
     */
    int getOscFeedbackPort() const {
        return oscFeedbackPort;
    }
    void setOscFeedbackPort(int port) {
        oscFeedbackPort = port;
    }

    // Browser filter settings
    bool getBrowserFilterAudio() const {
        return browserFilterAudio;
    }
    void setBrowserFilterAudio(bool enabled) {
        browserFilterAudio = enabled;
    }
    bool getBrowserFilterMidi() const {
        return browserFilterMidi;
    }
    void setBrowserFilterMidi(bool enabled) {
        browserFilterMidi = enabled;
    }
    bool getBrowserFilterPreset() const {
        return browserFilterPreset;
    }
    void setBrowserFilterPreset(bool enabled) {
        browserFilterPreset = enabled;
    }

    // Sample browser file view: directory tree instead of a flat list (#1699)
    bool getBrowserTreeView() const {
        return browserTreeView;
    }
    void setBrowserTreeView(bool enabled) {
        browserTreeView = enabled;
    }

    // Sample browser preview: file name and waveform above the transport row (#3115)
    bool getBrowserPreviewExpanded() const {
        return browserPreviewExpanded;
    }
    void setBrowserPreviewExpanded(bool expanded) {
        browserPreviewExpanded = expanded;
    }

    // Browser Default Directory
    std::string getBrowserDefaultDirectory() const {
        return browserDefaultDirectory;
    }
    void setBrowserDefaultDirectory(const std::string& dir) {
        browserDefaultDirectory = dir;
    }

    // Last view the media explorer was on at shutdown ("filesystem" / "library").
    std::string getBrowserLastView() const {
        return browserLastView;
    }
    void setBrowserLastView(const std::string& view) {
        browserLastView = view;
    }

    // Grouping the plugin browser restores on startup: "category",
    // "manufacturer", "format", "favorites" or "folders". A stable id rather
    // than the combo box's item number, so reordering that menu later cannot
    // repoint an existing setting; an unrecognised value falls back to
    // "category".
    std::string getPluginBrowserViewMode() const {
        return pluginBrowserViewMode;
    }
    void setPluginBrowserViewMode(const std::string& mode) {
        pluginBrowserViewMode = mode;
    }

    // User-chosen location for the Sample Tagger ONNX bundle. Empty
    // string = default (dataDir/MediaDB/models). MediaDbContext::modelsDir()
    // returns this when set and the directory exists; falls back to the
    // default otherwise. Lets users keep the ~600 MB bundle on an
    // external drive without symlinking.
    std::string getSampleTaggerModelsDir() const {
        return sampleTaggerModelsDir;
    }
    void setSampleTaggerModelsDir(const std::string& dir) {
        sampleTaggerModelsDir = dir;
    }

    // User-chosen location for the optional command-model ONNX bundle.
    // Empty string = default (dataDir/CommandModel/models).
    std::string getCommandModelModelsDir() const {
        return commandModelModelsDir;
    }
    void setCommandModelModelsDir(const std::string& dir) {
        commandModelModelsDir = dir;
    }

    // Folder for the speech-to-text model. Empty = default (dataDir/SpeechToText/models).
    std::string getSpeechModelDir() const {
        return speechModelDir;
    }
    void setSpeechModelDir(const std::string& dir) {
        speechModelDir = dir;
    }

    // Load the Sample Tagger encoders + tokenizer eagerly at app startup
    // instead of waiting for the first DB query that needs them. Eats
    // ~700 MB of RAM and a few seconds of init time, but no first-query
    // hitch later. Off by default.
    bool getLoadSampleTaggerOnStartup() const {
        return loadSampleTaggerOnStartup;
    }
    void setLoadSampleTaggerOnStartup(bool enabled) {
        loadSampleTaggerOnStartup = enabled;
    }

    // Optional override for the media DB directory. Empty string =
    // default (dataDir/MediaDB). MediaDbContext::dbPath() / modelsDir()
    // route through this when set and the directory exists. Lets users
    // park the (potentially large) index on a different drive.
    std::string getMediaDbDir() const {
        return mediaDbDir;
    }
    void setMediaDbDir(const std::string& dir) {
        mediaDbDir = dir;
    }

    // Optional executable/application used by "Edit in External Editor" on audio clips.
    std::string getExternalAudioEditorPath() const {
        return externalAudioEditorPath;
    }
    void setExternalAudioEditorPath(const std::string& path) {
        externalAudioEditorPath = path;
    }

    // Export Audio Configuration
    std::string getExportFormat() const {
        return exportFormat;
    }
    void setExportFormat(const std::string& format) {
        exportFormat = format;
    }

    int getExportBitrateKbps() const {
        return exportBitrateKbps;
    }
    void setExportBitrateKbps(int kbps) {
        exportBitrateKbps = kbps;
    }

    /// The MP3 bitrate-combo item last exported with (ExportFormats.hpp).
    int getExportMp3QualityId() const {
        return exportMp3QualityId;
    }
    void setExportMp3QualityId(int itemId) {
        exportMp3QualityId = itemId;
    }

    double getExportSampleRate() const {
        return exportSampleRate;
    }
    void setExportSampleRate(double rate) {
        exportSampleRate = rate;
    }

    // Render Configuration
    std::string getRenderFolder() const {
        return renderFolder;
    }
    void setRenderFolder(const std::string& folder) {
        renderFolder = folder;
    }

    // ----- Configurable user-data paths --------------------------------
    // Empty string means "use OS default". Resolution + env-var override
    // happens in magda::paths (AppPaths.hpp); these are just the persisted
    // override strings.

    /** Override for `userApplicationDataDirectory/MAGDA/` — logs, scripts,
     *  controller profiles, plugin caches. Empty = OS default. Changes
     *  require a restart to fully apply (file logger + plugin scanner
     *  hold open file handles). */
    std::string getDataDir() const {
        return dataDir;
    }
    void setDataDir(const std::string& d) {
        dataDir = d;
    }

    /** Override for `userDocumentsDirectory/MAGDA/Presets/` — Chains, Racks,
     *  Devices. Empty = OS default. Hot-swappable via Config listeners. */
    std::string getPresetsDir() const {
        return presetsDir;
    }
    void setPresetsDir(const std::string& d) {
        presetsDir = d;
    }

    /** Override for `userDocumentsDirectory/MAGDA/Agents/`, the user's agent folders (#3443).
     *  Empty = OS default. Locked: the MCP endpoint reads it off the message thread (#3447). */
    std::string getAgentsDir() const {
        const std::scoped_lock lock(agentsDirMutex);
        return agentsDir;
    }
    void setAgentsDir(const std::string& d) {
        const std::scoped_lock lock(agentsDirMutex);
        agentsDir = d;
    }

    double getRenderSampleRate() const {
        return renderSampleRate;
    }
    void setRenderSampleRate(double rate) {
        renderSampleRate = rate;
    }

    int getRenderBitDepth() const {
        return renderBitDepth;
    }
    void setRenderBitDepth(int depth) {
        renderBitDepth = depth;
    }

    std::string getRenderFilePattern() const {
        return renderFilePattern;
    }
    void setRenderFilePattern(const std::string& pattern) {
        renderFilePattern = pattern;
    }

    /**
     * Per-install seeds for a new project's credit fields, keyed by
     * ProjectMetadataField::key ("artist", "composer", ...).
     *
     * A map rather than one member per field because the field list lives in
     * ProjectInfo.hpp, which is a layer Config does not know about: keying by
     * the same string the project format uses lets the two stay in step without
     * Config having to name them. Only the fields flagged seededFromDefaults
     * ever appear; the rest describe the work, not the person.
     */
    const std::map<std::string, std::string>& getProjectMetadataDefaults() const {
        return projectMetadataDefaults;
    }
    void setProjectMetadataDefaults(std::map<std::string, std::string> defaults) {
        projectMetadataDefaults = std::move(defaults);
    }

    std::string getBounceFilePattern() const {
        return bounceFilePattern;
    }
    void setBounceFilePattern(const std::string& pattern) {
        bounceFilePattern = pattern;
    }

    int getBounceBitDepth() const {
        return bounceBitDepth;
    }
    void setBounceBitDepth(int depth) {
        bounceBitDepth = depth;
    }

    // LLM-specific settings. This is one possible inference backend, not the
    // configuration identity of an agent workload.
    struct AgentLLMConfig {
        std::string provider = "openai_chat";
        std::string baseUrl;
        std::string apiKey;
        std::string model;
    };

    // Agent role -> inference profile. New backends can be added without
    // redefining agent roles or turning their configuration into "LLM roles".
    struct AgentInferenceConfig {
        std::string backend = "llm";
        AgentLLMConfig llm;

        bool usesLLM() const {
            return backend == "llm";
        }
    };

    std::string getAIPreset() const {
        return aiPreset;
    }
    void setAIPreset(const std::string& preset) {
        aiPreset = preset;
    }

    AgentInferenceConfig getAgentInferenceConfig(const std::string& agentRole) const {
        auto it = agentInferenceConfigs.find(agentRole);
        if (it != agentInferenceConfigs.end())
            return it->second;
        // Faust and Chord were split out of the Music workload after per-agent
        // configs shipped. Keep pre-migration/in-memory configurations working
        // even before they are saved again with the new explicit keys.
        if (agentRole == "faust" || agentRole == "chord" || agentRole == "custom") {
            if (auto music = agentInferenceConfigs.find("music");
                music != agentInferenceConfigs.end())
                return music->second;
        }
        if (agentRole == "chat")
            return inheritedChatConfig();
        return {};
    }
    void setAgentInferenceConfig(const std::string& agentRole, const AgentInferenceConfig& config) {
        agentInferenceConfigs[agentRole] = config;
    }

    /** @brief Whether the chat's edits run without showing the card first (#3927). Off by default.
     */
    bool getAIApplyEditsWithoutAsking() const {
        return aiApplyEditsWithoutAsking;
    }
    void setAIApplyEditsWithoutAsking(bool enabled) {
        aiApplyEditsWithoutAsking = enabled;
    }

    // Temporary backend-specific bridge for existing LLM agents and settings
    // UI. These are not role APIs; callers configuring an agent should use
    // the inference-profile methods above.
    AgentLLMConfig getAgentLLMConfig(const std::string& agentRole) const {
        return getAgentInferenceConfig(agentRole).llm;
    }
    void setAgentLLMConfig(const std::string& agentRole, const AgentLLMConfig& config) {
        auto profile = getAgentInferenceConfig(agentRole);
        profile.backend = "llm";
        profile.llm = config;
        setAgentInferenceConfig(agentRole, profile);
    }

    const std::map<std::string, AgentInferenceConfig>& getAllAgentInferenceConfigs() const {
        return agentInferenceConfigs;
    }

    // Per-provider API credentials (provider name → API key)
    std::string getAICredential(const std::string& provider) const {
        auto it = aiCredentials.find(provider);
        if (it != aiCredentials.end())
            return it->second;
        return {};
    }
    void setAICredential(const std::string& provider, const std::string& key) {
        aiCredentials[provider] = key;
    }
    const std::map<std::string, std::string>& getAllAICredentials() const {
        return aiCredentials;
    }

    /** Resolve the API key for an agent: per-agent key first, then credential by provider. */
    std::string resolveApiKey(const std::string& role) const {
        auto cfg = getAgentLLMConfig(role);
        if (!cfg.apiKey.empty())
            return cfg.apiKey;
        return getAICredential(cfg.provider);
    }

    std::string getLocalLlamaUrl() const {
        return localLlamaUrl;
    }
    void setLocalLlamaUrl(const std::string& url) {
        localLlamaUrl = url;
    }

    // Generic local / OpenAI-compatible HTTP server (LM Studio, Ollama,
    // GPUStack, ...). One server, one model, shared by all agent roles.
    std::string getLocalServerUrl() const {
        return localServerUrl;
    }
    void setLocalServerUrl(const std::string& url) {
        localServerUrl = url;
    }
    std::string getLocalServerApiKey() const {
        return localServerApiKey;
    }
    void setLocalServerApiKey(const std::string& key) {
        localServerApiKey = key;
    }
    std::string getLocalServerModel() const {
        return localServerModel;
    }
    void setLocalServerModel(const std::string& model) {
        localServerModel = model;
    }

    // Local llama-server managed process settings
    std::string getLocalModelPath() const {
        return localModelPath;
    }
    void setLocalModelPath(const std::string& path) {
        localModelPath = path;
    }

    std::string getLocalLlamaBinary() const {
        return localLlamaBinary;
    }
    void setLocalLlamaBinary(const std::string& path) {
        localLlamaBinary = path;
    }

    int getLocalLlamaPort() const {
        return localLlamaPort;
    }
    void setLocalLlamaPort(int port) {
        localLlamaPort = port;
    }

    int getLocalLlamaGpuLayers() const {
        return localLlamaGpuLayers;
    }
    void setLocalLlamaGpuLayers(int layers) {
        localLlamaGpuLayers = layers;
    }

    int getLocalLlamaContextSize() const {
        return localLlamaContextSize;
    }
    void setLocalLlamaContextSize(int size) {
        localLlamaContextSize = size;
    }

    // Legacy accessors — delegate to "music" agent config
    std::string getLLMProvider() const {
        return getAgentLLMConfig("music").provider;
    }
    std::string getLLMBaseUrl() const {
        return getAgentLLMConfig("music").baseUrl;
    }
    std::string getLLMApiKey() const {
        return getAgentLLMConfig("music").apiKey;
    }
    std::string getLLMModel() const {
        return getAgentLLMConfig("music").model;
    }
    std::string getOpenAIApiKey() const {
        return getAgentLLMConfig("music").apiKey;
    }
    std::string getOpenAIModel() const {
        return getAgentLLMConfig("music").model;
    }

    // Legacy setters — write to "music" agent config
    void setLLMProvider(const std::string& p) {
        auto cfg = getAgentLLMConfig("music");
        cfg.provider = p;
        setAgentLLMConfig("music", cfg);
    }
    void setLLMBaseUrl(const std::string& url) {
        auto cfg = getAgentLLMConfig("music");
        cfg.baseUrl = url;
        setAgentLLMConfig("music", cfg);
    }
    void setLLMApiKey(const std::string& key) {
        auto cfg = getAgentLLMConfig("music");
        cfg.apiKey = key;
        setAgentLLMConfig("music", cfg);
    }
    void setLLMModel(const std::string& model) {
        auto cfg = getAgentLLMConfig("music");
        cfg.model = model;
        setAgentLLMConfig("music", cfg);
    }
    void setOpenAIApiKey(const std::string& key) {
        setLLMApiKey(key);
    }
    void setOpenAIModel(const std::string& model) {
        setLLMModel(model);
    }

    // Palette used to seed newly created projects (tracks + clips share it).
    using ColourEntry = DefaultColourEntry;
    static constexpr auto defaultColourPalette = kDefaultColourPalette;

    // Custom colour palette (user-defined via Preferences)
    struct TrackColourEntry {
        uint32_t colour;
        std::string name;
    };

    std::vector<TrackColourEntry> getTrackColourPalette() const {
        return trackColourPalette;
    }
    void setTrackColourPalette(const std::vector<TrackColourEntry>& palette) {
        trackColourPalette = palette;
    }

    // New-project seed for how new clips get their colour.
    // 0 = inherit from parent track, 1 = cycle through default palette
    int getClipColourMode() const {
        return clipColourMode;
    }
    void setClipColourMode(int mode) {
        clipColourMode = mode;
    }

    // Track Deletion Configuration
    bool getConfirmTrackDelete() const {
        return confirmTrackDelete;
    }
    void setConfirmTrackDelete(bool confirm) {
        confirmTrackDelete = confirm;
    }

    // Duplicate Loop Range behaviour: true grows the loop to cover the original
    // plus the new copy; false advances the loop onto just the new copy.
    bool getDuplicateLoopGrows() const {
        return duplicateLoopGrows;
    }
    void setDuplicateLoopGrows(bool grows) {
        duplicateLoopGrows = grows;
    }

    // Tooltip Configuration
    bool getShowTooltips() const {
        return showTooltips;
    }
    void setShowTooltips(bool show) {
        showTooltips = show;
    }
    // Footer line naming the control under the mouse (#2055)
    bool getShowInfoLine() const {
        return showInfoLine;
    }
    void setShowInfoLine(bool show) {
        showInfoLine = show;
    }

    /// Whether the master and live MIDI are kept for capture: off until switched on at MEM.
    bool getCaptureEnabled() const {
        return captureEnabled;
    }
    void setCaptureEnabled(bool enabled) {
        captureEnabled = enabled;
    }

    /// How much of the master the capture buffer keeps, in seconds (#2311); past a minute
    /// the rest is on disk (#3052).
    int getCaptureSeconds() const {
        return captureSeconds;
    }
    void setCaptureSeconds(int seconds) {
        captureSeconds = std::clamp(seconds, 10, kMaxCaptureSeconds);
    }
    static constexpr int kMaxCaptureSeconds = 4 * 60 * 60;

    /// How far ahead of the device tracks nobody is playing render, in ms; 0 is off (#1898).
    /// A start from stopped waits about this long (#3400).
    int getRenderAheadMs() const {
        return renderAheadMs;
    }
    void setRenderAheadMs(int milliseconds) {
        renderAheadMs = std::clamp(milliseconds, 0, kMaxRenderAheadMs);
    }
    static constexpr int kMaxRenderAheadMs = 100;
    /// How many bars Capture Recent Audio takes, at most.
    int getCaptureBars() const {
        return captureBars;
    }
    void setCaptureBars(int bars) {
        captureBars = std::clamp(bars, 1, 64);
    }
    /// Where the capture history's file goes (#3052), such as an external drive; empty is
    /// the system's temp folder.
    std::string getCaptureDir() const {
        return captureDir;
    }
    void setCaptureDir(const std::string& dir) {
        captureDir = dir;
    }

    // Auto-monitor selected track
    bool getAutoMonitorSelectedTrack() const {
        return autoMonitorSelectedTrack;
    }
    void setAutoMonitorSelectedTrack(bool enabled) {
        autoMonitorSelectedTrack = enabled;
    }

    // Mixer view-toggle rail: per-toggle visibility for the mixer's optional
    // panes. All default off; the user opts in via the left rail.
    bool getMixerShowSends() const {
        return mixerShowSends_;
    }
    void setMixerShowSends(bool v) {
        mixerShowSends_ = v;
    }
    bool getMixerShowRouting() const {
        return mixerShowRouting_;
    }
    void setMixerShowRouting(bool v) {
        mixerShowRouting_ = v;
    }
    bool getMixerShowMonitor() const {
        return mixerShowMonitor_;
    }
    void setMixerShowMonitor(bool v) {
        mixerShowMonitor_ = v;
    }
    bool getMixerShowOscilloscope() const {
        return mixerShowOscilloscope_;
    }
    void setMixerShowOscilloscope(bool v) {
        mixerShowOscilloscope_ = v;
    }
    bool getMixerShowSpectrum() const {
        return mixerShowSpectrum_;
    }
    void setMixerShowSpectrum(bool v) {
        mixerShowSpectrum_ = v;
    }
    bool getMixerShowFxChain() const {
        return mixerShowFxChain_;
    }
    void setMixerShowFxChain(bool v) {
        mixerShowFxChain_ = v;
    }

    // Session view-toggle rail: independent from the mixer rail even where the
    // controls reveal similarly named rows.
    bool getSessionShowSends() const {
        return sessionShowSends_;
    }
    void setSessionShowSends(bool v) {
        sessionShowSends_ = v;
    }
    bool getSessionShowRouting() const {
        return sessionShowRouting_;
    }
    void setSessionShowRouting(bool v) {
        sessionShowRouting_ = v;
    }
    bool getSessionShowMonitor() const {
        return sessionShowMonitor_;
    }
    void setSessionShowMonitor(bool v) {
        sessionShowMonitor_ = v;
    }

    // Legacy config value retained for compatibility with existing config.json
    // files. Mixer-analysis devices are now serialized whenever they exist so
    // per-device mini-visualizer settings survive project save/load.
    bool getPersistMixerAnalysis() const {
        return persistMixerAnalysis_;
    }
    void setPersistMixerAnalysis(bool v) {
        persistMixerAnalysis_ = v;
    }

    // Analysis device defaults: the last-used non-colour settings, applied to
    // every newly created Oscilloscope / Spectrum Analyzer. Trace colour is
    // intentionally per-device only; a device restored from a project keeps its
    // own saved colour in pluginState.
    struct OscilloscopeDefaults {
        float timebaseMs = 10.0f;
        /// Index into the analyzer palette. Carried here because the track
        /// header's toggle deletes the device, so nothing device-scoped
        /// survives turning an analyser off and on (#2663).
        int traceColour = 0;
    };
    struct SpectrumDefaults {
        int fftOrder = 11;  // 11 = 2048, 12 = 4096, 13 = 8192
        float slopeDbPerOct = 4.5f;
        float smoothing = 0.5f;
        int traceColour = 0;
    };

    OscilloscopeDefaults getOscilloscopeDefaults() const {
        return oscilloscopeDefaults_;
    }
    void setOscilloscopeDefaults(const OscilloscopeDefaults& d) {
        oscilloscopeDefaults_ = d;
    }
    SpectrumDefaults getSpectrumDefaults() const {
        return spectrumDefaults_;
    }
    void setSpectrumDefaults(const SpectrumDefaults& d) {
        spectrumDefaults_ = d;
    }

    // Preview output channel (stereo pair offset: 0 = outputs 1-2, 2 = outputs 3-4, etc.)
    int getPreviewOutputChannel() const {
        return previewOutputChannel;
    }
    void setPreviewOutputChannel(int channel) {
        channel = std::max(channel, 0);
        // Snap to even (stereo pair boundary)
        channel &= ~1;
        previewOutputChannel = channel;
    }

    // Language / Localization
    std::string getLanguage() const {
        return language;
    }
    void setLanguage(const std::string& lang) {
        language = lang;
    }

    // Auto-save Configuration
    bool getAutoSaveEnabled() const {
        return autoSaveEnabled;
    }
    void setAutoSaveEnabled(bool enabled) {
        autoSaveEnabled = enabled;
    }

    int getAutoSaveIntervalSeconds() const {
        return autoSaveIntervalSeconds;
    }
    void setAutoSaveIntervalSeconds(int seconds) {
        autoSaveIntervalSeconds = std::max(10, seconds);
    }

    // Parameter aliases (user-global layer, serialized to/from config.json)
    juce::var getParamAliases() const {
        return paramAliases_;
    }
    void setParamAliases(const juce::var& aliases) {
        paramAliases_ = aliases;
    }

    // Controllers (serialized to/from config.json "controllers" key)
    juce::var getControllers() const {
        return controllers_;
    }
    void setControllers(const juce::var& c) {
        controllers_ = c;
    }

    // Lua controller script assignments (serialized to/from config.json "luaScripts" key).
    juce::var getLuaScripts() const {
        return luaScripts_;
    }
    void setLuaScripts(const juce::var& scripts) {
        luaScripts_ = scripts;
    }

    std::string getActiveLuaScript() const {
        return activeLuaScript_;
    }
    void setActiveLuaScript(const std::string& scriptName) {
        activeLuaScript_ = scriptName;
    }

    // Filenames of bundled (factory) Lua scripts the user has explicitly
    // enabled in the Controllers dialog. Bundled scripts not in this list
    // stay hidden from the active scripts list and the auto-load picker;
    // user-imported scripts are unaffected.
    std::vector<std::string> getEnabledFactoryLuaScripts() const {
        return enabledFactoryLuaScripts_;
    }
    void setEnabledFactoryLuaScripts(std::vector<std::string> filenames) {
        enabledFactoryLuaScripts_ = std::move(filenames);
    }

    // Global bindings (serialized to/from config.json "globalBindings" key)
    juce::var getGlobalBindings() const {
        return globalBindings_;
    }
    void setGlobalBindings(const juce::var& b) {
        globalBindings_ = b;
    }

    // User keyboard-shortcut overrides (serialized to/from config.json
    // "keyboardBindings" key). Opaque blob: a string holding the XML produced
    // by juce::KeyPressMappingSet::createXml(); empty/void means "use the
    // code-defined defaults". Owned by the command registry (see #20).
    juce::var getKeyboardBindings() const {
        return keyboardBindings_;
    }
    void setKeyboardBindings(const juce::var& b) {
        keyboardBindings_ = b;
    }

    /** @brief The user's edit-tool keys, an EditToolKeyMap::toVar(); void means the defaults. */
    juce::var getEditToolKeys() const {
        return editToolKeys_;
    }
    void setEditToolKeys(const juce::var& keys) {
        editToolKeys_ = keys;
    }

    // User mouse-gesture overrides (serialized to/from config.json
    // "gestureBindings" key). Opaque blob owned by GestureRouter (see #21):
    // GestureRouter::toVar() produces it, loadFromVar() restores it. Void
    // means "use the code-defined defaults".
    juce::var getGestureBindings() const {
        return gestureBindings_;
    }
    void setGestureBindings(const juce::var& b) {
        gestureBindings_ = b;
    }

    // MIDI Learn default scope ("project" or "global"; default is Project).
    // Stored in config.json under "midiLearn" -> "defaultScope".
    // Returns 0 for Global, 1 for Project (mirrors BindingScope enum order).
    // Callers that need the typed enum: cast with static_cast<BindingScope>(raw).
    int getMidiLearnDefaultScopeRaw() const {
        return midiLearnDefaultScope_;
    }
    void setMidiLearnDefaultScopeRaw(int scope) {
        midiLearnDefaultScope_ = scope;
    }

    // MCP Server Configuration
    struct MCPServerConfig {
        std::string name;
        std::string command;
        std::vector<std::string> args;
        bool enabled = true;
    };

    std::vector<MCPServerConfig> getMCPServers() const {
        return mcpServers;
    }
    void setMCPServers(const std::vector<MCPServerConfig>& servers) {
        mcpServers = servers;
    }

    // Save/load to platform-appropriate location:
    //   macOS  ~/Library/Application Support/MAGDA/config.json
    //   Windows  %APPDATA%\MAGDA\config.json
    //   Linux  ~/.config/MAGDA/config.json
    void save();
    void load();

    /** @brief Every saved setting, as written to config.json. */
    juce::var toVar() const;
    /** @brief Read settings from a toVar() tree. */
    void fromVar(const juce::var& tree);

    /** @brief A default-valued instance with no listeners, never saved (#3162). */
    static std::unique_ptr<Config> createDetached();
    /** @brief A detached copy of these settings. */
    std::unique_ptr<Config> clone() const;

  private:
    Config() = default;

    // Timeline settings (in bars)
    int defaultTimelineLengthBars = 256;  // ~512 seconds at 120 BPM
    int defaultZoomViewBars = 32;         // ~64 seconds at 120 BPM

    // Zoom limits in pixels per beat, not persisted: they are the code's, not the user's (#3569).
    double minZoomLevel = 0.01;
    double maxZoomLevel = 1.0e6;  ///< Tens of pixels per sample at any tempo.

    // Transport display settings
    bool transportShowBothFormats = false;  // Show both bars/beats and seconds

    // Open a device's editor window automatically when it is dropped into a chain
    bool openPluginWindowOnDrop = false;
    // Freezing a track closes the plugins its file already holds (#2067)
    bool unloadPluginsOnFreeze = true;
    // The audio editor draws a spectrogram instead of the waveform (#3065)
    bool audioEditorSpectrogram = false;
    bool audioEditorTransients = true;
    bool skipFourOscConversionPrompt = false;
    bool transportDefaultBarsBeats = true;  // Default to bars/beats (false = seconds)

    // Panel visibility settings
    bool showLeftPanel = true;    // Show left panel by default
    bool showRightPanel = true;   // Show right panel by default
    bool showBottomPanel = true;  // Show bottom panel by default

    // Panel collapse state (persisted across sessions)
    bool leftPanelCollapsed = false;
    bool rightPanelCollapsed = false;
    bool bottomPanelCollapsed = false;

    // Panel sizes (0 = use LayoutConfig default)
    int leftPanelWidth = 0;
    int rightPanelWidth = 0;
    int bottomPanelHeight = 0;
    int auxSectionWidth = 0;   // 0 = automatic
    int auxSectionHeight = 0;  // 0 = automatic

    // Panel tab layout (empty = use getDefaultPanelStates())
    PanelTabsConfig leftPanelTabs;
    PanelTabsConfig rightPanelTabs;
    PanelTabsConfig bottomPanelTabs;

    AIConsoleMode aiConsoleMode = AIConsoleMode::Floating;
    std::string aiConsoleDock = "right";
    std::string aiConsoleBounds;
    int voiceInputChannel = -1;

    // Track deletion settings
    bool confirmTrackDelete = true;  // Show confirmation dialog before deleting a track

    // Duplicate Loop Range: grow the loop over the copy (true) or advance onto it (false)
    bool duplicateLoopGrows = true;

    // Tooltip settings
    bool showTooltips = false;  // Off by default: the info line shows the same text
    bool showInfoLine = true;

    // Auto-monitor settings
    bool autoMonitorSelectedTrack = false;  // Auto-enable input monitor on selected track

    bool captureEnabled = false;
    int captureSeconds = 300;
    int renderAheadMs = 20;
    int captureBars = 8;
    std::string captureDir;

    // Device chain behaviour

    // Mixer view-toggle rail (default all off; users opt in via the rail)
    bool mixerShowSends_ = false;
    bool mixerShowRouting_ = false;
    bool mixerShowMonitor_ = false;
    bool mixerShowOscilloscope_ = false;
    bool mixerShowSpectrum_ = false;
    bool mixerShowFxChain_ = false;
    bool sessionShowSends_ = false;
    bool sessionShowRouting_ = false;
    bool sessionShowMonitor_ = false;
    bool persistMixerAnalysis_ = false;

    // Analysis device last-used defaults (see getters above).
    OscilloscopeDefaults oscilloscopeDefaults_;
    SpectrumDefaults spectrumDefaults_;

    // Auto-save settings
    bool autoSaveEnabled = true;       // Auto-save enabled by default
    int autoSaveIntervalSeconds = 60;  // Save every 60 seconds

    // Preview output channel (stereo pair offset: 0 = outputs 1-2, 2 = outputs 3-4, etc.)
    int previewOutputChannel = 0;

    // Clip colour mode: 0 = inherit from parent track, 1 = cycle through default palette
    int clipColourMode = 0;

    // Custom colour palette (ARGB hex + display name, user-defined via Preferences)
    std::vector<TrackColourEntry> trackColourPalette;

    // Layout settings
    int compactTrackHeight = 34;  // under TrackHeadersPanel::COMPACT_TRACK_HEIGHT
    int mediumTrackHeight = 83;   // TrackHeadersPanel::DEFAULT_TRACK_HEIGHT
    int largeTrackHeight = 126;
    int narrowTrackWidth = 80;
    int mediumTrackWidth = 96;
    int wideTrackWidth = 140;
    bool scrollbarOnLeft = false;               // Scrollbar on right by default
    bool arrangementScrollbarsAutoHide = true;  // Hover-reveal scrollbars by default

    // UI scale: 0 = Auto (pick from display DPI), otherwise an explicit factor (1.0, 1.25, …)
    double uiScale = 0.0;

    // Runtime theme selection. "dark" is deliberately the compatibility
    // default for configurations written before themes existed.
    std::string theme = "dark";

    // UI spacing density multiplier (1.0 = normal). Clamped to [0.6, 1.4].
    double uiDensityScale = 1.0;

    std::string trackColourStyle = "spine";
    bool showTrackIORouting = true;
    std::string muteSoloStyle = "icons";

    // UI font scale: multiplier applied by FontManager to app-owned text fonts.
    double uiFontScale = 1.0;

    // UI font family: empty = bundled Inter default; else a system family name.
    std::string uiFontFamily;

    // Localized UI font scale: additional multiplier for non-English UI languages.
    double localizedUIFontScale = 1.0;
    bool localizedUIFontScaleExplicit = false;

    // Recent projects (most recent first, max 10)
    std::vector<std::string> recentProjects;

    // Custom plugin paths
    std::vector<std::string> customPluginPaths;

    // Ports auto-enabled by ExternalInsertDeviceEnablement (see accessors)
    std::vector<std::string> autoEnabledInsertInputs_;
    std::vector<std::string> autoEnabledInsertOutputs_;

    // Total plugin count from last scan
    int totalPluginCount = 0;

    // Auto-detect new plugins on startup (off by default)
    bool scanPluginsOnStartup = false;

    // Load AI model on startup (off by default)
    bool loadModelOnStartup = false;

    // See getStopUpdatesPlayhead — default keeps the playhead in place
    // across Stop/Play cycles (Bitwig-style "play from playhead").
    bool stopUpdatesPlayhead = false;

    // Auto-scroll the arrangement to follow the playhead during playback.
    bool followPlayhead = true;

    // Audition a new chord track's progression on playback by default.
    bool chordPreviewOnByDefault = false;
    bool separatorAfterChordTrack = true;

    // New audio clips get AUTO-XFADE enabled (see #1499).
    bool autoCrossfadeByDefault = true;
    bool assumeProjectTempo = true;

    // New clips play through their overlaps instead of the clip on top owning
    // the span it covers (see #2003).
    bool clipOverlapPlaysBoth = false;

    // New tracks run their post-FX stage after the track fader (see #2094).
    bool postFxPostFaderByDefault = true;

    // Browser filter settings (media explorer)
    bool browserFilterAudio = true;      // Show audio files by default
    bool browserFilterMidi = false;      // Hide MIDI files by default
    bool browserFilterPreset = false;    // Hide MAGDA presets by default
    bool browserTreeView = false;        // Sample browser: tree view instead of flat list (#1699)
    bool browserPreviewExpanded = true;  // Sample browser: name + waveform shown (#3115)

    // Browser favorites and default directory
    std::vector<std::string> browserFavorites;
    std::vector<std::string> hiddenInspectorSections;
    std::string browserDefaultDirectory;  // empty = user home

    // Which view the media explorer should restore on startup.
    // "filesystem" → file browser at browserDefaultDirectory.
    // "library"    → DB browser (sample library).
    std::string browserLastView = "filesystem";

    // Which grouping the plugin browser should restore on startup (see accessor).
    std::string pluginBrowserViewMode = "category";

    // Optional override for the Sample Tagger ONNX bundle location.
    // Empty = use the default dataDir/MediaDB/models.
    std::string sampleTaggerModelsDir;

    // Optional override for the command-model ONNX bundle location.
    // Empty = use the default dataDir/CommandModel/models.
    std::string commandModelModelsDir;
    std::string speechModelDir;

    // Eagerly load the Sample Tagger encoders + tokenizer at startup
    // (vs lazy on first query).
    bool loadSampleTaggerOnStartup = false;

    // Optional override for the media DB directory. Empty = default
    // (dataDir/MediaDB).
    std::string mediaDbDir;

    // External sample editor executable/application path.
    std::string externalAudioEditorPath;

    // Auto-update check
    bool autoCheckUpdates = true;          // Check GitHub for newer releases on startup
    int64_t lastUpdateCheckTimestamp = 0;  // ms since epoch; rate-limit at 24h

    // Remote API (#1856). The bearer token is deliberately absent: it is
    // generated per run and written to a file only the user can read, so it
    // never sits in a config file that gets copied around or pasted into a bug
    // report.
    bool remoteApiWebSocketEnabled = false;
    bool remoteApiMcpEnabled = false;
    int remoteApiPort = 0;     // 0 = ephemeral; the token file carries the real one
    int remoteApiMcpPort = 0;  // likewise, for the MCP endpoint (#1858)
    std::vector<std::string> remoteApiAllowedOrigins;
    /// Array of `{name, scopes, firstSeenMs, lastSeenMs}` — see #1860. Void
    /// until something writes one, which reads as "no client has been granted
    /// anything yet".
    juce::var remoteApiClients;

    // OSC control surfaces (#1757). Off, and reachable from the network when
    // switched on — see the accessors for why the bind default is not loopback.
    bool oscEnabled = false;
    int oscReceivePort = 9000;

    bool abletonLinkEnabled = false;
    bool abletonLinkStartStopSync = false;
    int abletonLinkLatencyOffsetMs = 0;
    std::vector<std::string> midiClockOutputs;
    std::string midiClockInput;
    std::string oscBindAddress = "0.0.0.0";
    int oscFeedbackPort = 9001;

    // Export audio settings
    std::string exportFormat = "WAV";   // WAV, FLAC, OPUS, MP3
    int exportBitrateKbps = 160;        // Opus
    int exportMp3QualityId = 1002;      // MP3: VBR V2
    double exportSampleRate = 48000.0;  // 44100, 48000, 96000, 192000

    // Configurable user-data path overrides (resolved by magda::paths).
    // Empty = OS default. Persisted in config.json.
    std::string dataDir;     // userApplicationDataDirectory/MAGDA/
    std::string presetsDir;  // userDocumentsDirectory/MAGDA/Presets/
    std::string agentsDir;   // userDocumentsDirectory/MAGDA/Agents/
    mutable std::mutex agentsDirMutex;

    // Render settings
    std::string renderFolder;  // Custom render output folder (empty = renders/ beside source)
    double renderSampleRate = 44100.0;  // 44100, 48000, 96000, 192000
    int renderBitDepth = 24;            // 16, 24, 32
    // File naming pattern tokens: <project-name>, <clip-name>, <track-name>, <date-time>
    std::map<std::string, std::string> projectMetadataDefaults;
    std::string renderFilePattern = "<project-name>_<date-time>";
    std::string bounceFilePattern = "<clip-name>_<date-time>";
    int bounceBitDepth = 32;  // 16, 24, 32 — default 32-bit for internal bounces

    // Audio device settings
    std::string preferredAudioDevice;   // Preferred audio interface (empty = system default)
    std::string preferredInputDevice;   // Preferred input device (empty = system default)
    std::string preferredOutputDevice;  // Preferred output device (empty = system default)
    int preferredInputChannels = 0;     // Preferred input channel count (0 = use device default)
    int preferredOutputChannels = 0;    // Preferred output channel count (0 = use device default)
    std::optional<AudioIOSettings> audioIO;
    std::vector<std::string> inactiveMidiInputs;            // Names, so a new port starts active
    std::map<std::string, ChannelNames> inputChannelNames;  // By interface name (#2259)
    std::map<std::string, ChannelNames> outputChannelNames;

    // Language
    std::string language = "en";  // Language code, matches lang/<code>.json

    // AI settings
    std::string aiPreset = "local_embedded";
    bool aiApplyEditsWithoutAsking = false;
    /// The chat model for settings saved before there was one (#3924).
    AgentInferenceConfig inheritedChatConfig() const;
    std::map<std::string, AgentInferenceConfig> agentInferenceConfigs = {
        {"command", {"llm", {"llama_local", "", "", ""}}},
        {"music", {"llm", {"llama_local", "", "", ""}}},
        {"faust", {"llm", {"llama_local", "", "", ""}}},
        {"chord", {"llm", {"llama_local", "", "", ""}}},
        {"controller", {"llm", {"llama_local", "", "", ""}}},
        {"theme", {"llm", {"llama_local", "", "", ""}}},
        {"custom", {"llm", {"llama_local", "", "", ""}}},
    };
    std::map<std::string, std::string> aiCredentials;  // provider → API key
    std::string localLlamaUrl = "http://127.0.0.1:8080/v1";
    // Generic local / OpenAI-compatible HTTP server settings.
    std::string localServerUrl = "http://localhost:11434/v1";
    std::string localServerApiKey;  // optional bearer token (GPUStack etc.)
    std::string localServerModel;   // opaque model id from /v1/models
    std::string localModelPath;
    std::string localLlamaBinary;  // empty = search PATH
    int localLlamaPort = 8080;
    int localLlamaGpuLayers = -1;  // -1 = auto
    int localLlamaContextSize = 4096;

    // MCP server configs
    std::vector<MCPServerConfig> mcpServers;

    std::vector<ConfigListener*> listeners_;

    // MIDI Learn default scope: 0 = Global, 1 = Project
    // Default is Project (1) to keep bindings per-song by default.
    int midiLearnDefaultScope_ = 1;

    // User-global parameter aliases (opaque JSON blob, managed by AliasRegistry)
    juce::var paramAliases_;

    // Controller devices (opaque JSON blob, managed by ControllerRegistry)
    juce::var controllers_;

    // Lua controller scripts (opaque JSON blob, managed by scripting_app)
    juce::var luaScripts_;
    std::string activeLuaScript_;
    std::vector<std::string> enabledFactoryLuaScripts_;

    // Global bindings (opaque JSON blob, managed by BindingRegistry)
    juce::var globalBindings_;

    // User keyboard-shortcut overrides (opaque KeyPressMappingSet XML string,
    // managed by the command registry; see #20)
    juce::var keyboardBindings_;

    /// Written by EditToolKeyMap (#3871).
    juce::var editToolKeys_;

    // User mouse-gesture overrides (opaque JSON blob, managed by GestureRouter;
    // see #21)
    juce::var gestureBindings_;
};

}  // namespace magda
