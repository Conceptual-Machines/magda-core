// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "Config.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>

#include "AppPaths.hpp"
#include "LLMClientProvider.hpp"

// ---------------------------------------------------------------------------
// Path helper
// ---------------------------------------------------------------------------
// config.json itself is anchored to the OS default location (paths::configFile
// returns alwaysOSDefault() / "config.json"). It cannot move with the
// configurable data dir override — Config has to be loaded BEFORE the
// override is known.

namespace {
const char* aiConsoleModeId(magda::AIConsoleMode mode) {
    switch (mode) {
        case magda::AIConsoleMode::Floating:
            return "floating";
        case magda::AIConsoleMode::Docked:
            return "docked";
        case magda::AIConsoleMode::Off:
            return "off";
    }
    return "floating";
}

magda::AIConsoleMode aiConsoleModeFrom(const std::string& id) {
    for (const auto mode : {magda::AIConsoleMode::Docked, magda::AIConsoleMode::Off})
        if (id == aiConsoleModeId(mode))
            return mode;
    return magda::AIConsoleMode::Floating;
}

// Use fromUTF8 to avoid juce_String.cpp:327 assertion when std::string contains non-ASCII bytes
juce::String toJuceString(const std::string& s) {
    return juce::String::fromUTF8(s.c_str(), static_cast<int>(s.size()));
}

juce::var channelList(const std::vector<int>& channels) {
    juce::Array<juce::var> list;
    for (const auto channel : channels)
        list.add(channel);
    return list;
}

std::vector<int> channelsFrom(const juce::var& list) {
    std::vector<int> channels;
    if (const auto* array = list.getArray())
        for (const auto& channel : *array)
            channels.push_back(static_cast<int>(channel));
    return channels;
}

juce::var audioIOObject(const magda::AudioIOSettings& settings) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("backend", toJuceString(settings.backend));
    obj->setProperty("inputInterface", toJuceString(settings.inputInterface));
    obj->setProperty("outputInterface", toJuceString(settings.outputInterface));
    obj->setProperty("sampleRate", settings.sampleRate);
    obj->setProperty("bufferSize", settings.bufferSize);
    obj->setProperty("inputChannels", channelList(settings.inputChannels));
    obj->setProperty("outputChannels", channelList(settings.outputChannels));
    obj->setProperty("inputMonoChannels", channelList(settings.inputMonoChannels));
    obj->setProperty("outputMonoChannels", channelList(settings.outputMonoChannels));
    return juce::var(obj);
}

magda::AudioIOSettings audioIOFrom(const juce::DynamicObject& obj) {
    return {.backend = obj.getProperty("backend").toString().toStdString(),
            .inputInterface = obj.getProperty("inputInterface").toString().toStdString(),
            .outputInterface = obj.getProperty("outputInterface").toString().toStdString(),
            .sampleRate = static_cast<double>(obj.getProperty("sampleRate")),
            .bufferSize = static_cast<int>(obj.getProperty("bufferSize")),
            .inputChannels = channelsFrom(obj.getProperty("inputChannels")),
            .outputChannels = channelsFrom(obj.getProperty("outputChannels")),
            .inputMonoChannels = channelsFrom(obj.getProperty("inputMonoChannels")),
            .outputMonoChannels = channelsFrom(obj.getProperty("outputMonoChannels"))};
}

// Channels one-based, as the user sees them: "3" names a mono channel, "3-4" a pair.
juce::var channelNamesObject(const std::map<std::string, magda::ChannelNames>& byInterface) {
    auto* obj = new juce::DynamicObject();
    for (const auto& [interfaceName, names] : byInterface) {
        auto* channels = new juce::DynamicObject();
        for (const auto& [channel, name] : names.mono)
            channels->setProperty(juce::String(channel + 1), toJuceString(name));
        for (const auto& [channel, name] : names.pairs)
            channels->setProperty(juce::String(channel + 1) + "-" + juce::String(channel + 2),
                                  toJuceString(name));
        obj->setProperty(toJuceString(interfaceName), juce::var(channels));
    }
    return juce::var(obj);
}

std::map<std::string, magda::ChannelNames> channelNamesFrom(const juce::var& value) {
    std::map<std::string, magda::ChannelNames> byInterface;
    const auto* obj = value.getDynamicObject();
    if (obj == nullptr)
        return byInterface;
    for (const auto& device : obj->getProperties()) {
        const auto* channels = device.value.getDynamicObject();
        if (channels == nullptr)
            continue;
        magda::ChannelNames names;
        for (const auto& entry : channels->getProperties()) {
            const auto key = entry.name.toString();
            const auto first = key.upToFirstOccurrenceOf("-", false, false).getIntValue() - 1;
            const auto name = entry.value.toString().toStdString();
            if (first >= 0 && !name.empty())
                names.setName(first, key.containsChar('-'), name);
        }
        if (!names.empty())
            byInterface[device.name.toString().toStdString()] = std::move(names);
    }
    return byInterface;
}
}  // namespace

namespace magda {

Config::AgentInferenceConfig Config::inheritedChatConfig() const {
    const auto toolCapable = [this](const char* agentRole) -> const AgentInferenceConfig* {
        const auto it = agentInferenceConfigs.find(agentRole);
        return it != agentInferenceConfigs.end() && it->second.usesLLM() &&
                       providerCallsTools(it->second.llm.provider)
                   ? &it->second
                   : nullptr;
    };
    // Hybrid may run Command on the embedded model; its cloud provider is on Music.
    if (aiPreset.starts_with("hybrid"))
        if (const auto* music = toolCapable(role::MUSIC))
            return *music;
    if (const auto* command = toolCapable(role::COMMAND))
        return *command;
    AgentInferenceConfig commandsOnly;
    commandsOnly.llm.provider = provider::COMMANDS_ONLY;
    return commandsOnly;
}

Config& Config::getInstance() {
    static Config instance;
    return instance;
}

RemoteApiSwitches remoteApiSwitchesFrom(const juce::var& remoteApiObject) {
    RemoteApiSwitches switches;
    auto* obj = remoteApiObject.getDynamicObject();
    if (obj == nullptr)
        return switches;

    const bool legacy = obj->hasProperty("enabled") && bool(obj->getProperty("enabled"));
    switches.websocket =
        obj->hasProperty("websocket") ? bool(obj->getProperty("websocket")) : legacy;
    switches.mcp = obj->hasProperty("mcp") ? bool(obj->getProperty("mcp")) : legacy;
    return switches;
}

bool Config::isMidiInputActive(const juce::String& name) const {
    return std::ranges::none_of(inactiveMidiInputs, [&name](const std::string& inactive) {
        return name.equalsIgnoreCase(toJuceString(inactive));
    });
}

void Config::addRecentProject(const std::string& path) {
    // Remove existing entry if present (dedup)
    recentProjects.erase(std::remove(recentProjects.begin(), recentProjects.end(), path),
                         recentProjects.end());
    // Prepend
    recentProjects.insert(recentProjects.begin(), path);
    // Cap at 10
    if (recentProjects.size() > 10)
        recentProjects.resize(10);
}

// ---------------------------------------------------------------------------
// Save
// ---------------------------------------------------------------------------

juce::var Config::toVar() const {
    auto root = juce::DynamicObject::Ptr(new juce::DynamicObject());

    // Timeline (bars)
    root->setProperty("defaultTimelineLengthBars", defaultTimelineLengthBars);
    root->setProperty("defaultZoomViewBars", defaultZoomViewBars);

    // Transport
    root->setProperty("openPluginWindowOnDrop", openPluginWindowOnDrop);
    root->setProperty("unloadPluginsOnFreeze", unloadPluginsOnFreeze);
    root->setProperty("audioEditorSpectrogram", audioEditorSpectrogram);
    root->setProperty("audioEditorTransients", audioEditorTransients);
    root->setProperty("skipFourOscConversionPrompt", skipFourOscConversionPrompt);
    root->setProperty("transportShowBothFormats", transportShowBothFormats);
    root->setProperty("transportDefaultBarsBeats", transportDefaultBarsBeats);

    // Panel visibility
    root->setProperty("showLeftPanel", showLeftPanel);
    root->setProperty("showRightPanel", showRightPanel);
    root->setProperty("showBottomPanel", showBottomPanel);

    // Panel collapse state
    root->setProperty("leftPanelCollapsed", leftPanelCollapsed);
    root->setProperty("rightPanelCollapsed", rightPanelCollapsed);
    root->setProperty("bottomPanelCollapsed", bottomPanelCollapsed);

    // Panel sizes
    root->setProperty("leftPanelWidth", leftPanelWidth);
    root->setProperty("rightPanelWidth", rightPanelWidth);
    root->setProperty("bottomPanelHeight", bottomPanelHeight);
    root->setProperty("auxSectionWidth", auxSectionWidth);
    root->setProperty("auxSectionHeight", auxSectionHeight);

    // Panel tab layout (front tab + left-to-right order, by content-type id)
    {
        auto writeTabs = [](const PanelTabsConfig& tabs) {
            auto* panelObj = new juce::DynamicObject();
            panelObj->setProperty("active", toJuceString(tabs.activeTab));
            juce::Array<juce::var> orderArray;
            for (const auto& id : tabs.tabOrder)
                orderArray.add(toJuceString(id));
            panelObj->setProperty("order", orderArray);
            return juce::var(panelObj);
        };

        auto* panelTabsObj = new juce::DynamicObject();
        panelTabsObj->setProperty("left", writeTabs(leftPanelTabs));
        panelTabsObj->setProperty("right", writeTabs(rightPanelTabs));
        panelTabsObj->setProperty("bottom", writeTabs(bottomPanelTabs));
        root->setProperty("panelTabs", juce::var(panelTabsObj));
    }

    root->setProperty("aiConsoleMode", aiConsoleModeId(aiConsoleMode));
    root->setProperty("aiConsoleDock", toJuceString(aiConsoleDock));
    root->setProperty("aiConsoleBounds", toJuceString(aiConsoleBounds));

    // Language
    root->setProperty("language", toJuceString(language));

    // UI / behaviour
    root->setProperty("compactTrackHeight", compactTrackHeight);
    root->setProperty("mediumTrackHeight", mediumTrackHeight);
    root->setProperty("largeTrackHeight", largeTrackHeight);
    root->setProperty("narrowTrackWidth", narrowTrackWidth);
    root->setProperty("mediumTrackWidth", mediumTrackWidth);
    root->setProperty("wideTrackWidth", wideTrackWidth);
    root->setProperty("scrollbarOnLeft", scrollbarOnLeft);
    root->setProperty("arrangementScrollbarsAutoHide", arrangementScrollbarsAutoHide);
    root->setProperty("uiScale", uiScale);
    root->setProperty("theme", toJuceString(theme));
    root->setProperty("uiDensityScale", uiDensityScale);
    root->setProperty("trackColourStyle", toJuceString(trackColourStyle));
    root->setProperty("showTrackIORouting", showTrackIORouting);
    root->setProperty("muteSoloStyle", toJuceString(muteSoloStyle));
    root->setProperty("uiFontScale", uiFontScale);
    root->setProperty("uiFontFamily", toJuceString(uiFontFamily));
    root->setProperty("localizedUIFontScale", localizedUIFontScale);
    root->setProperty("confirmTrackDelete", confirmTrackDelete);
    root->setProperty("duplicateLoopGrows", duplicateLoopGrows);
    root->setProperty("showTooltips", showTooltips);
    root->setProperty("showInfoLine", showInfoLine);
    root->setProperty("autoMonitorSelectedTrack", autoMonitorSelectedTrack);
    root->setProperty("captureBuffer", captureEnabled);
    root->setProperty("captureSeconds", captureSeconds);
    root->setProperty("renderAheadMs", renderAheadMs);
    root->setProperty("captureBars", captureBars);
    root->setProperty("captureDir", toJuceString(captureDir));

    // Mixer view-toggle rail
    root->setProperty("mixerShowSends", mixerShowSends_);
    root->setProperty("mixerShowRouting", mixerShowRouting_);
    root->setProperty("mixerShowMonitor", mixerShowMonitor_);
    root->setProperty("mixerShowOscilloscope", mixerShowOscilloscope_);
    root->setProperty("mixerShowSpectrum", mixerShowSpectrum_);
    root->setProperty("mixerShowFxChain", mixerShowFxChain_);
    root->setProperty("sessionShowSends", sessionShowSends_);
    root->setProperty("sessionShowRouting", sessionShowRouting_);
    root->setProperty("sessionShowMonitor", sessionShowMonitor_);
    root->setProperty("persistMixerAnalysis", persistMixerAnalysis_);
    root->setProperty("previewOutputChannel", previewOutputChannel);

    // Auto-save
    root->setProperty("autoSaveEnabled", autoSaveEnabled);
    root->setProperty("autoSaveIntervalSeconds", autoSaveIntervalSeconds);

    // Export audio
    root->setProperty("exportFormat", toJuceString(exportFormat));
    root->setProperty("exportSampleRate", exportSampleRate);
    root->setProperty("exportBitrateKbps", exportBitrateKbps);
    root->setProperty("exportMp3QualityId", exportMp3QualityId);

    // Configurable user-data paths (empty string = OS default; resolved by
    // magda::paths::resolve()). Render folder uses the same field as before.
    root->setProperty("dataDir", toJuceString(dataDir));
    root->setProperty("presetsDir", toJuceString(presetsDir));
    root->setProperty("agentsDir", toJuceString(getAgentsDir()));

    // Render
    root->setProperty("renderFolder", toJuceString(renderFolder));
    root->setProperty("renderSampleRate", renderSampleRate);
    root->setProperty("renderBitDepth", renderBitDepth);
    root->setProperty("renderFilePattern", toJuceString(renderFilePattern));
    root->setProperty("bounceFilePattern", toJuceString(bounceFilePattern));

    // Credit seeds for new projects. Empty entries are not written, so a config
    // nobody has filled in carries no object at all.
    {
        juce::DynamicObject::Ptr defaults(new juce::DynamicObject());
        for (const auto& [key, value] : projectMetadataDefaults)
            if (!value.empty())
                defaults->setProperty(juce::Identifier(toJuceString(key)), toJuceString(value));
        if (defaults->getProperties().size() > 0)
            root->setProperty("projectMetadataDefaults", juce::var(defaults.get()));
    }
    root->setProperty("bounceBitDepth", bounceBitDepth);

    // Audio devices
    root->setProperty("preferredAudioDevice", toJuceString(preferredAudioDevice));
    root->setProperty("preferredInputDevice", toJuceString(preferredInputDevice));
    root->setProperty("preferredOutputDevice", toJuceString(preferredOutputDevice));
    root->setProperty("preferredInputChannels", preferredInputChannels);
    root->setProperty("preferredOutputChannels", preferredOutputChannels);
    if (audioIO)
        root->setProperty("audioIO", audioIOObject(*audioIO));
    {
        juce::Array<juce::var> names;
        for (const auto& name : inactiveMidiInputs)
            names.add(toJuceString(name));
        root->setProperty("inactiveMidiInputs", names);
    }
    if (!inputChannelNames.empty() || !outputChannelNames.empty()) {
        auto* channelNames = new juce::DynamicObject();
        channelNames->setProperty("inputs", channelNamesObject(inputChannelNames));
        channelNames->setProperty("outputs", channelNamesObject(outputChannelNames));
        root->setProperty("channelNames", juce::var(channelNames));
    }

    // AI — nested "ai" object with per-agent inference profiles.
    {
        auto* aiObj = new juce::DynamicObject();
        aiObj->setProperty("preset", toJuceString(aiPreset));
        aiObj->setProperty("applyEditsWithoutAsking", aiApplyEditsWithoutAsking);

        auto* agentsObj = new juce::DynamicObject();
        for (const auto& [role, profile] : agentInferenceConfigs) {
            auto* agentObj = new juce::DynamicObject();
            agentObj->setProperty("backend", toJuceString(profile.backend));
            auto* llmObj = new juce::DynamicObject();
            llmObj->setProperty("provider", toJuceString(profile.llm.provider));
            llmObj->setProperty("baseUrl", toJuceString(profile.llm.baseUrl));
            llmObj->setProperty("apiKey", toJuceString(profile.llm.apiKey));
            llmObj->setProperty("model", toJuceString(profile.llm.model));
            agentObj->setProperty("llm", juce::var(llmObj));
            agentsObj->setProperty(juce::String(role), juce::var(agentObj));
        }
        aiObj->setProperty("agents", juce::var(agentsObj));

        auto* credsObj = new juce::DynamicObject();
        for (const auto& [provider, key] : aiCredentials) {
            credsObj->setProperty(juce::String(provider), toJuceString(key));
        }
        aiObj->setProperty("credentials", juce::var(credsObj));
        aiObj->setProperty("localLlamaUrl", toJuceString(localLlamaUrl));
        aiObj->setProperty("localServerUrl", toJuceString(localServerUrl));
        aiObj->setProperty("localServerApiKey", toJuceString(localServerApiKey));
        aiObj->setProperty("localServerModel", toJuceString(localServerModel));
        aiObj->setProperty("localModelPath", toJuceString(localModelPath));
        aiObj->setProperty("localLlamaBinary", toJuceString(localLlamaBinary));
        aiObj->setProperty("localLlamaPort", localLlamaPort);
        aiObj->setProperty("localLlamaGpuLayers", localLlamaGpuLayers);
        aiObj->setProperty("localLlamaContextSize", localLlamaContextSize);

        // MCP servers
        if (!mcpServers.empty()) {
            juce::Array<juce::var> mcpArray;
            for (const auto& srv : mcpServers) {
                auto* srvObj = new juce::DynamicObject();
                srvObj->setProperty("name", toJuceString(srv.name));
                srvObj->setProperty("command", toJuceString(srv.command));
                juce::Array<juce::var> argsArray;
                for (const auto& a : srv.args)
                    argsArray.add(toJuceString(a));
                srvObj->setProperty("args", argsArray);
                srvObj->setProperty("enabled", srv.enabled);
                mcpArray.add(juce::var(srvObj));
            }
            aiObj->setProperty("mcpServers", mcpArray);
        }

        root->setProperty("ai", juce::var(aiObj));
    }

    // Browser
    root->setProperty("browserFilterAudio", browserFilterAudio);
    root->setProperty("browserFilterMidi", browserFilterMidi);
    root->setProperty("browserFilterPreset", browserFilterPreset);
    root->setProperty("browserTreeView", browserTreeView);
    root->setProperty("browserPreviewExpanded", browserPreviewExpanded);
    root->setProperty("browserDefaultDirectory", toJuceString(browserDefaultDirectory));
    root->setProperty("browserLastView", toJuceString(browserLastView));
    root->setProperty("pluginBrowserViewMode", toJuceString(pluginBrowserViewMode));
    root->setProperty("sampleTaggerModelsDir", toJuceString(sampleTaggerModelsDir));
    root->setProperty("commandModelModelsDir", toJuceString(commandModelModelsDir));
    root->setProperty("speechModelDir", toJuceString(speechModelDir));
    root->setProperty("loadSampleTaggerOnStartup", loadSampleTaggerOnStartup);
    root->setProperty("mediaDbDir", toJuceString(mediaDbDir));
    root->setProperty("externalAudioEditorPath", toJuceString(externalAudioEditorPath));

    juce::Array<juce::var> favArray;
    for (const auto& f : browserFavorites)
        favArray.add(toJuceString(f));
    root->setProperty("browserFavorites", favArray);

    juce::Array<juce::var> hiddenSections;
    for (const auto& id : hiddenInspectorSections)
        hiddenSections.add(toJuceString(id));
    root->setProperty("hiddenInspectorSections", hiddenSections);

    // Auto-update check
    root->setProperty("autoCheckUpdates", autoCheckUpdates);
    root->setProperty("lastUpdateCheckTimestamp",
                      static_cast<juce::int64>(lastUpdateCheckTimestamp));

    // Remote API — nested "remoteApi" object. No token here by design; it is
    // generated per run into a file only the user can read.
    {
        auto* remoteObj = new juce::DynamicObject();
        remoteObj->setProperty("websocket", remoteApiWebSocketEnabled);
        remoteObj->setProperty("mcp", remoteApiMcpEnabled);
        // Still written, for a config that gets read by a build predating the
        // split (#2142). An older MAGDA starts both transports from it, which
        // is the same thing it did before there were two switches.
        remoteObj->setProperty("enabled", remoteApiWebSocketEnabled || remoteApiMcpEnabled);
        remoteObj->setProperty("port", remoteApiPort);
        remoteObj->setProperty("mcpPort", remoteApiMcpPort);
        juce::Array<juce::var> originArray;
        for (const auto& origin : remoteApiAllowedOrigins)
            originArray.add(toJuceString(origin));
        remoteObj->setProperty("allowedOrigins", originArray);
        // Per-client grants (#1860). Written only once something has been
        // granted, so an install that never used the remote API keeps a config
        // file without an empty array in it.
        if (remoteApiClients.isArray() && remoteApiClients.getArray()->size() > 0)
            remoteObj->setProperty("clients", remoteApiClients);
        root->setProperty("remoteApi", juce::var(remoteObj));
    }

    // OSC control surfaces — nested "osc" object (#1757).
    {
        auto* oscObj = new juce::DynamicObject();
        oscObj->setProperty("enabled", oscEnabled);
        oscObj->setProperty("receivePort", oscReceivePort);
        oscObj->setProperty("bindAddress", toJuceString(oscBindAddress));
        oscObj->setProperty("feedbackPort", oscFeedbackPort);
        root->setProperty("osc", juce::var(oscObj));
    }

    {
        auto* linkObj = new juce::DynamicObject();
        linkObj->setProperty("enabled", abletonLinkEnabled);
        linkObj->setProperty("startStopSync", abletonLinkStartStopSync);
        linkObj->setProperty("latencyOffsetMs", abletonLinkLatencyOffsetMs);
        root->setProperty("abletonLink", juce::var(linkObj));
    }
    {
        auto* clockObj = new juce::DynamicObject();
        juce::Array<juce::var> outputs;
        for (const auto& name : midiClockOutputs)
            outputs.add(toJuceString(name));
        clockObj->setProperty("outputs", outputs);
        clockObj->setProperty("input", toJuceString(midiClockInput));
        root->setProperty("midiClock", juce::var(clockObj));
    }

    // Recent projects
    juce::Array<juce::var> recentArray;
    for (const auto& r : recentProjects)
        recentArray.add(toJuceString(r));
    root->setProperty("recentProjects", recentArray);

    // Custom plugin paths
    juce::Array<juce::var> pluginPathArray;
    for (const auto& p : customPluginPaths)
        pluginPathArray.add(toJuceString(p));
    root->setProperty("customPluginPaths", pluginPathArray);

    // External-insert auto-enabled hardware ports
    juce::Array<juce::var> autoInsertInArray;
    for (const auto& n : autoEnabledInsertInputs_)
        autoInsertInArray.add(toJuceString(n));
    root->setProperty("autoEnabledInsertInputs", autoInsertInArray);
    juce::Array<juce::var> autoInsertOutArray;
    for (const auto& n : autoEnabledInsertOutputs_)
        autoInsertOutArray.add(toJuceString(n));
    root->setProperty("autoEnabledInsertOutputs", autoInsertOutArray);

    // Total plugin count
    root->setProperty("totalPluginCount", totalPluginCount);
    root->setProperty("scanPluginsOnStartup", scanPluginsOnStartup);
    root->setProperty("loadModelOnStartup", loadModelOnStartup);
    root->setProperty("stopUpdatesPlayhead", stopUpdatesPlayhead);
    root->setProperty("followPlayhead", followPlayhead);
    root->setProperty("chordPreviewOnByDefault", chordPreviewOnByDefault);
    root->setProperty("separatorAfterChordTrack", separatorAfterChordTrack);
    root->setProperty("autoCrossfadeByDefault", autoCrossfadeByDefault);
    root->setProperty("assumeProjectTempo", assumeProjectTempo);
    root->setProperty("clipOverlapPlaysBoth", clipOverlapPlaysBoth);
    root->setProperty("postFxPostFaderByDefault", postFxPostFaderByDefault);

    // Clip colour mode
    root->setProperty("clipColourMode", clipColourMode);

    // Track colour palette (stored as array of {colour, name} objects)
    juce::Array<juce::var> paletteArray;
    for (const auto& entry : trackColourPalette) {
        auto entryObj = juce::DynamicObject::Ptr(new juce::DynamicObject());
        entryObj->setProperty("colour", juce::String::toHexString(static_cast<int>(entry.colour))
                                            .paddedLeft('0', 8)
                                            .toUpperCase());
        entryObj->setProperty("name", toJuceString(entry.name));
        paletteArray.add(juce::var(entryObj.get()));
    }
    root->setProperty("trackColourPalette", paletteArray);

    // Parameter aliases (user-global layer)
    if (!paramAliases_.isVoid())
        root->setProperty("paramAliases", paramAliases_);

    // Controller devices
    if (!controllers_.isVoid())
        root->setProperty("controllers", controllers_);

    // Lua controller scripts
    if (!luaScripts_.isVoid())
        root->setProperty("luaScripts", luaScripts_);
    if (!activeLuaScript_.empty())
        root->setProperty("activeLuaScript", toJuceString(activeLuaScript_));
    if (!enabledFactoryLuaScripts_.empty()) {
        juce::Array<juce::var> arr;
        for (const auto& name : enabledFactoryLuaScripts_)
            arr.add(toJuceString(name));
        root->setProperty("enabledFactoryLuaScripts", arr);
    }

    // Global bindings
    if (!globalBindings_.isVoid())
        root->setProperty("globalBindings", globalBindings_);

    // Keyboard-shortcut overrides (#20) and mouse-gesture overrides (#21)
    if (!keyboardBindings_.isVoid())
        root->setProperty("keyboardBindings", keyboardBindings_);
    if (!editToolKeys_.isVoid())
        root->setProperty("editToolKeys", editToolKeys_);
    if (!gestureBindings_.isVoid())
        root->setProperty("gestureBindings", gestureBindings_);

    // MIDI Learn settings
    {
        auto* mlObj = new juce::DynamicObject();
        mlObj->setProperty("defaultScope", midiLearnDefaultScope_ == 0 ? juce::String("global")
                                                                       : juce::String("project"));
        root->setProperty("midiLearn", juce::var(mlObj));
    }

    // Analysis device defaults (last-used settings for new osc / spectrum)
    {
        auto* adObj = new juce::DynamicObject();

        auto* oscObj = new juce::DynamicObject();
        oscObj->setProperty("timebaseMs", oscilloscopeDefaults_.timebaseMs);
        oscObj->setProperty("traceColour", oscilloscopeDefaults_.traceColour);
        adObj->setProperty("oscilloscope", juce::var(oscObj));

        auto* specObj = new juce::DynamicObject();
        specObj->setProperty("fftOrder", spectrumDefaults_.fftOrder);
        specObj->setProperty("slopeDbPerOct", spectrumDefaults_.slopeDbPerOct);
        specObj->setProperty("smoothing", spectrumDefaults_.smoothing);
        specObj->setProperty("traceColour", spectrumDefaults_.traceColour);
        adObj->setProperty("spectrum", juce::var(specObj));

        root->setProperty("analysisDefaults", juce::var(adObj));
    }

    return juce::var(root.get());
}

void Config::save() {
    auto configFile = magda::paths::configFile();
    configFile.getParentDirectory().createDirectory();

    auto json = juce::JSON::toString(toVar());
    if (!configFile.replaceWithText(json))
        DBG("Config::save - failed to write " + configFile.getFullPathName());
    else
        DBG("Config::save - " + configFile.getFullPathName());

    // A listener can destroy others (e.g. a view rebuilding its buttons), so each is
    // checked against the live list before it is called.
    auto listenersCopy = listeners_;
    for (auto* l : listenersCopy)
        if (l != nullptr && std::ranges::find(listeners_, l) != listeners_.end())
            l->configChanged();
}

// ---------------------------------------------------------------------------
// Load
// ---------------------------------------------------------------------------

void Config::load() {
    auto configFile = magda::paths::configFile();
    if (!configFile.existsAsFile()) {
        DBG("Config::load - file not found, using defaults: " + configFile.getFullPathName());
        return;
    }

    juce::var parsed;
    auto result = juce::JSON::parse(configFile.loadFileAsString(), parsed);
    if (result.failed()) {
        DBG("Config::load - JSON parse error: " + result.getErrorMessage());
        return;
    }

    if (parsed.getDynamicObject() == nullptr) {
        DBG("Config::load - unexpected JSON root type");
        return;
    }
    fromVar(parsed);
    DBG("Config::load - " + configFile.getFullPathName());
}

void Config::fromVar(const juce::var& parsed) {
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
        return;

    auto getDouble = [&](const char* key, double fallback) -> double {
        if (!obj->hasProperty(key))
            return fallback;
        return static_cast<double>(obj->getProperty(key));
    };
    auto getBool = [&](const char* key, bool fallback) -> bool {
        if (!obj->hasProperty(key))
            return fallback;
        return static_cast<bool>(obj->getProperty(key));
    };
    auto getInt = [&](const char* key, int fallback) -> int {
        if (!obj->hasProperty(key))
            return fallback;
        return static_cast<int>(obj->getProperty(key));
    };
    auto getString = [&](const char* key, const std::string& fallback) -> std::string {
        if (!obj->hasProperty(key))
            return fallback;
        return obj->getProperty(key).toString().toStdString();
    };
    auto getStringArray = [&](const char* key) -> std::vector<std::string> {
        std::vector<std::string> out;
        if (!obj->hasProperty(key))
            return out;
        const auto& v = obj->getProperty(key);
        if (v.isArray()) {
            for (const auto& item : *v.getArray())
                out.push_back(item.toString().toStdString());
        }
        return out;
    };

    defaultTimelineLengthBars = getInt("defaultTimelineLengthBars", defaultTimelineLengthBars);
    defaultZoomViewBars = getInt("defaultZoomViewBars", defaultZoomViewBars);

    openPluginWindowOnDrop = getBool("openPluginWindowOnDrop", openPluginWindowOnDrop);
    unloadPluginsOnFreeze = getBool("unloadPluginsOnFreeze", unloadPluginsOnFreeze);
    audioEditorSpectrogram = getBool("audioEditorSpectrogram", audioEditorSpectrogram);
    audioEditorTransients = getBool("audioEditorTransients", audioEditorTransients);
    skipFourOscConversionPrompt =
        getBool("skipFourOscConversionPrompt", skipFourOscConversionPrompt);
    transportShowBothFormats = getBool("transportShowBothFormats", transportShowBothFormats);
    transportDefaultBarsBeats = getBool("transportDefaultBarsBeats", transportDefaultBarsBeats);

    showLeftPanel = getBool("showLeftPanel", showLeftPanel);
    showRightPanel = getBool("showRightPanel", showRightPanel);
    showBottomPanel = getBool("showBottomPanel", showBottomPanel);

    leftPanelCollapsed = getBool("leftPanelCollapsed", leftPanelCollapsed);
    rightPanelCollapsed = getBool("rightPanelCollapsed", rightPanelCollapsed);
    bottomPanelCollapsed = getBool("bottomPanelCollapsed", bottomPanelCollapsed);

    leftPanelWidth = getInt("leftPanelWidth", leftPanelWidth);
    rightPanelWidth = getInt("rightPanelWidth", rightPanelWidth);
    bottomPanelHeight = getInt("bottomPanelHeight", bottomPanelHeight);
    auxSectionWidth = getInt("auxSectionWidth", auxSectionWidth);
    auxSectionHeight = getInt("auxSectionHeight", auxSectionHeight);

    // Panel tab layout. Absent (a config written before this shipped) leaves
    // the members empty, which PanelController reads as "use the defaults".
    if (auto* panelTabsObj = obj->getProperty("panelTabs").getDynamicObject()) {
        auto readTabs = [panelTabsObj](const char* key, PanelTabsConfig& out) {
            auto* panelObj = panelTabsObj->getProperty(key).getDynamicObject();
            if (panelObj == nullptr)
                return;
            out.activeTab = panelObj->getProperty("active").toString().toStdString();
            out.tabOrder.clear();
            if (const auto* orderArray = panelObj->getProperty("order").getArray())
                for (const auto& id : *orderArray)
                    out.tabOrder.push_back(id.toString().toStdString());
        };
        readTabs("left", leftPanelTabs);
        readTabs("right", rightPanelTabs);
        readTabs("bottom", bottomPanelTabs);
    }

    aiConsoleMode = aiConsoleModeFrom(getString("aiConsoleMode", {}));
    setAIConsoleDock(getString("aiConsoleDock", aiConsoleDock));
    aiConsoleBounds = getString("aiConsoleBounds", aiConsoleBounds);

    language = getString("language", language);
    compactTrackHeight = getInt("compactTrackHeight", compactTrackHeight);
    // 61 was the old default, from before lanes could be compact; it reads as the new one.
    if (compactTrackHeight == 61)
        compactTrackHeight = 34;
    mediumTrackHeight = getInt("mediumTrackHeight", mediumTrackHeight);
    largeTrackHeight = getInt("largeTrackHeight", largeTrackHeight);
    narrowTrackWidth = getInt("narrowTrackWidth", narrowTrackWidth);
    mediumTrackWidth = getInt("mediumTrackWidth", mediumTrackWidth);
    wideTrackWidth = getInt("wideTrackWidth", wideTrackWidth);
    scrollbarOnLeft = getBool("scrollbarOnLeft", scrollbarOnLeft);
    arrangementScrollbarsAutoHide =
        getBool("arrangementScrollbarsAutoHide", arrangementScrollbarsAutoHide);
    uiScale = getDouble("uiScale", uiScale);
    setTheme(getString("theme", theme));
    setUIDensityScale(getDouble("uiDensityScale", uiDensityScale));
    setTrackColourStyle(getString("trackColourStyle", trackColourStyle));
    showTrackIORouting = getBool("showTrackIORouting", showTrackIORouting);
    setMuteSoloStyle(getString("muteSoloStyle", muteSoloStyle));
    setUIFontScale(getDouble("uiFontScale", uiFontScale));
    setUIFontFamily(getString("uiFontFamily", uiFontFamily));
    localizedUIFontScaleExplicit = obj->hasProperty("localizedUIFontScale");
    if (localizedUIFontScaleExplicit)
        setLocalizedUIFontScale(getDouble("localizedUIFontScale", localizedUIFontScale));
    else
        localizedUIFontScale = defaultLocalizedUIFontScaleForLanguage(juce::String(language));
    confirmTrackDelete = getBool("confirmTrackDelete", confirmTrackDelete);
    duplicateLoopGrows = getBool("duplicateLoopGrows", duplicateLoopGrows);
    showTooltips = getBool("showTooltips", showTooltips);
    showInfoLine = getBool("showInfoLine", showInfoLine);
    autoMonitorSelectedTrack = getBool("autoMonitorSelectedTrack", autoMonitorSelectedTrack);
    setCaptureEnabled(getBool("captureBuffer", captureEnabled));
    setCaptureSeconds(getInt("captureSeconds", captureSeconds));
    setRenderAheadMs(getInt("renderAheadMs", renderAheadMs));
    setCaptureBars(getInt("captureBars", captureBars));
    captureDir = getString("captureDir", captureDir);

    mixerShowSends_ = getBool("mixerShowSends", mixerShowSends_);
    mixerShowRouting_ = getBool("mixerShowRouting", mixerShowRouting_);
    mixerShowMonitor_ = getBool("mixerShowMonitor", mixerShowMonitor_);
    mixerShowOscilloscope_ = getBool("mixerShowOscilloscope", mixerShowOscilloscope_);
    mixerShowSpectrum_ = getBool("mixerShowSpectrum", mixerShowSpectrum_);
    mixerShowFxChain_ = getBool("mixerShowFxChain", mixerShowFxChain_);
    sessionShowSends_ = getBool("sessionShowSends", sessionShowSends_);
    sessionShowRouting_ = getBool("sessionShowRouting", sessionShowRouting_);
    sessionShowMonitor_ = getBool("sessionShowMonitor", sessionShowMonitor_);
    persistMixerAnalysis_ = getBool("persistMixerAnalysis", persistMixerAnalysis_);
    previewOutputChannel = getInt("previewOutputChannel", previewOutputChannel);

    autoSaveEnabled = getBool("autoSaveEnabled", autoSaveEnabled);
    autoSaveIntervalSeconds = getInt("autoSaveIntervalSeconds", autoSaveIntervalSeconds);

    exportFormat = getString("exportFormat", exportFormat);
    exportSampleRate = getDouble("exportSampleRate", exportSampleRate);
    exportBitrateKbps = getInt("exportBitrateKbps", exportBitrateKbps);
    exportMp3QualityId = getInt("exportMp3QualityId", exportMp3QualityId);

    dataDir = getString("dataDir", dataDir);
    presetsDir = getString("presetsDir", presetsDir);
    setAgentsDir(getString("agentsDir", getAgentsDir()));
    renderFolder = getString("renderFolder", renderFolder);
    renderSampleRate = getDouble("renderSampleRate", renderSampleRate);
    renderBitDepth = getInt("renderBitDepth", renderBitDepth);
    renderFilePattern = getString("renderFilePattern", renderFilePattern);
    bounceFilePattern = getString("bounceFilePattern", bounceFilePattern);

    projectMetadataDefaults.clear();
    if (auto* defaults = obj->getProperty("projectMetadataDefaults").getDynamicObject())
        for (const auto& property : defaults->getProperties())
            projectMetadataDefaults[property.name.toString().toStdString()] =
                property.value.toString().toStdString();
    bounceBitDepth = getInt("bounceBitDepth", bounceBitDepth);

    preferredAudioDevice = getString("preferredAudioDevice", preferredAudioDevice);
    preferredInputDevice = getString("preferredInputDevice", preferredInputDevice);
    preferredOutputDevice = getString("preferredOutputDevice", preferredOutputDevice);
    preferredInputChannels = getInt("preferredInputChannels", preferredInputChannels);
    preferredOutputChannels = getInt("preferredOutputChannels", preferredOutputChannels);
    if (auto* audioIOObj = obj->getProperty("audioIO").getDynamicObject())
        audioIO = audioIOFrom(*audioIOObj);
    if (auto* channelNamesObj = obj->getProperty("channelNames").getDynamicObject()) {
        inputChannelNames = channelNamesFrom(channelNamesObj->getProperty("inputs"));
        outputChannelNames = channelNamesFrom(channelNamesObj->getProperty("outputs"));
    }

    // AI — load nested "ai" object, or migrate from legacy flat fields
    if (obj->hasProperty("ai")) {
        auto aiVar = obj->getProperty("ai");
        if (auto* aiObj = aiVar.getDynamicObject()) {
            aiPreset = aiObj->getProperty("preset").toString().toStdString();
            if (aiObj->hasProperty("applyEditsWithoutAsking"))
                aiApplyEditsWithoutAsking =
                    static_cast<bool>(aiObj->getProperty("applyEditsWithoutAsking"));
            auto agentsVar = aiObj->getProperty("agents");
            if (auto* agentsObj = agentsVar.getDynamicObject()) {
                bool jsonHadController = false;
                bool jsonHadMusic = false;
                bool jsonHadFaust = false;
                bool jsonHadChord = false;
                bool jsonHadTheme = false;
                bool jsonHadCustom = false;

                for (const auto& prop : agentsObj->getProperties()) {
                    auto role = prop.name.toString().toStdString();
                    // The model-based intent router was retired in favour of
                    // deterministic context surfaces. Drop stale on-disk rows
                    // so the next save removes the obsolete configuration.
                    if (role == "router")
                        continue;
                    if (auto* agentObj = prop.value.getDynamicObject()) {
                        AgentInferenceConfig profile;
                        profile.backend =
                            agentObj->hasProperty("backend")
                                ? agentObj->getProperty("backend").toString().toStdString()
                                : "llm";
                        auto llmVar = agentObj->getProperty("llm");
                        auto* llmObj = llmVar.getDynamicObject();
                        // Flat provider/baseUrl/apiKey/model is the pre-profile
                        // on-disk shape. Read it as the LLM backend payload.
                        auto& cfg = profile.llm;
                        auto* const read = llmObj != nullptr ? llmObj : agentObj;
                        cfg.provider = read->getProperty("provider").toString().toStdString();
                        cfg.baseUrl = read->getProperty("baseUrl").toString().toStdString();
                        cfg.apiKey = read->getProperty("apiKey").toString().toStdString();
                        cfg.model = read->getProperty("model").toString().toStdString();
                        // Migrate: openai_chat + deepseek/openrouter baseUrl → own provider
                        if (cfg.provider == "openai_chat" && !cfg.baseUrl.empty()) {
                            if (cfg.baseUrl.find("deepseek") != std::string::npos) {
                                cfg.provider = "deepseek";
                                cfg.baseUrl.clear();
                            } else if (cfg.baseUrl.find("openrouter") != std::string::npos) {
                                cfg.provider = "openrouter";
                                cfg.baseUrl.clear();
                            }
                        }

                        agentInferenceConfigs[role] = profile;
                        if (role == "controller")
                            jsonHadController = true;
                        if (role == "music")
                            jsonHadMusic = true;
                        if (role == "faust")
                            jsonHadFaust = true;
                        if (role == "chord")
                            jsonHadChord = true;
                        if (role == "theme")
                            jsonHadTheme = true;
                        if (role == "custom")
                            jsonHadCustom = true;
                    }
                }

                // Saved configs that predate the "controller"/"theme" roles need
                // a live config. Clone music so the user's cloud setup carries
                // over instead of leaving the class-default llama_local in place.
                if (!jsonHadController && jsonHadMusic)
                    agentInferenceConfigs["controller"] = agentInferenceConfigs["music"];
                if (!jsonHadFaust && jsonHadMusic)
                    agentInferenceConfigs["faust"] = agentInferenceConfigs["music"];
                if (!jsonHadChord && jsonHadMusic)
                    agentInferenceConfigs["chord"] = agentInferenceConfigs["music"];
                if (!jsonHadTheme && jsonHadMusic)
                    agentInferenceConfigs["theme"] = agentInferenceConfigs["music"];
                if (!jsonHadCustom && jsonHadMusic)
                    agentInferenceConfigs["custom"] = agentInferenceConfigs["music"];
            }

            // Local llama settings
            if (aiObj->hasProperty("localLlamaUrl"))
                localLlamaUrl = aiObj->getProperty("localLlamaUrl").toString().toStdString();
            if (aiObj->hasProperty("localServerUrl"))
                localServerUrl = aiObj->getProperty("localServerUrl").toString().toStdString();
            if (aiObj->hasProperty("localServerApiKey"))
                localServerApiKey =
                    aiObj->getProperty("localServerApiKey").toString().toStdString();
            if (aiObj->hasProperty("localServerModel"))
                localServerModel = aiObj->getProperty("localServerModel").toString().toStdString();
            if (aiObj->hasProperty("localModelPath"))
                localModelPath = aiObj->getProperty("localModelPath").toString().toStdString();
            if (aiObj->hasProperty("localLlamaBinary"))
                localLlamaBinary = aiObj->getProperty("localLlamaBinary").toString().toStdString();
            if (aiObj->hasProperty("localLlamaPort"))
                localLlamaPort = static_cast<int>(aiObj->getProperty("localLlamaPort"));
            if (aiObj->hasProperty("localLlamaGpuLayers"))
                localLlamaGpuLayers = static_cast<int>(aiObj->getProperty("localLlamaGpuLayers"));
            if (aiObj->hasProperty("localLlamaContextSize"))
                localLlamaContextSize =
                    static_cast<int>(aiObj->getProperty("localLlamaContextSize"));

            // Migrate: openai_chat + a Responses-only model (gpt-5 on, o-series)
            // -> openai_responses (older configs used the wrong provider)
            for (auto& [role, profile] : agentInferenceConfigs) {
                if (!profile.usesLLM())
                    continue;
                auto& cfg = profile.llm;
                if (cfg.provider == "openai_chat" && cfg.baseUrl.empty()) {
                    if (llm::requiresOpenAIResponsesAPI(juce::String(cfg.model))) {
                        cfg.provider = "openai_responses";
                    } else if (role == "command" || role == "music") {
                        // Older configs had command/music on gpt-4.1-mini — upgrade
                        cfg.provider = "openai_responses";
                        cfg.model = model::GPT_6_2_SOL;
                    }
                }
                // A server of the user's own may still serve a model that OpenAI shut down.
                if (cfg.provider == provider::OPENAI_RESPONSES && cfg.baseUrl.empty())
                    cfg.model = replacementForShutDownModel(cfg.model);
            }

            // Load MCP server configs
            auto mcpVar = aiObj->getProperty("mcpServers");
            if (mcpVar.isArray()) {
                mcpServers.clear();
                for (const auto& item : *mcpVar.getArray()) {
                    if (auto* srvObj = item.getDynamicObject()) {
                        MCPServerConfig srv;
                        srv.name = srvObj->getProperty("name").toString().toStdString();
                        srv.command = srvObj->getProperty("command").toString().toStdString();
                        auto argsVar = srvObj->getProperty("args");
                        if (argsVar.isArray()) {
                            for (const auto& a : *argsVar.getArray())
                                srv.args.push_back(a.toString().toStdString());
                        }
                        srv.enabled = srvObj->hasProperty("enabled")
                                          ? static_cast<bool>(srvObj->getProperty("enabled"))
                                          : true;
                        if (!srv.name.empty() && !srv.command.empty())
                            mcpServers.push_back(std::move(srv));
                    }
                }
            }

            // Load per-provider credentials
            auto credsVar = aiObj->getProperty("credentials");
            if (auto* credsObj = credsVar.getDynamicObject()) {
                aiCredentials.clear();
                for (const auto& prop : credsObj->getProperties()) {
                    auto provider = prop.name.toString().toStdString();
                    auto key = prop.value.toString().toStdString();
                    if (!key.empty())
                        aiCredentials[provider] = key;
                }
            }
        }
    } else {
        // Migrate from legacy flat fields
        AgentLLMConfig musicCfg;
        musicCfg.provider = getString("llmProvider", "openai_chat");
        musicCfg.baseUrl = getString("llmBaseUrl", "");
        musicCfg.model = getString("llmModel", "gpt-4.1");
        musicCfg.apiKey = getString("llmApiKey", "");
        // Try legacy OpenAI key
        if (musicCfg.apiKey.empty())
            musicCfg.apiKey = getString("openaiApiKey", "");
        if (!musicCfg.model.empty() && musicCfg.model == "gpt-4.1")
            musicCfg.model = getString("openaiModel", musicCfg.model);

        // Only upgrade OpenAI-flavored legacy configs to the Responses API.
        // Non-OpenAI providers (anthropic, gemini, deepseek, openrouter, llama_local) are
        // preserved as-is so the user's prior provider, auth, and model continue to work.
        const bool isLegacyOpenAI = musicCfg.provider == "openai" ||
                                    musicCfg.provider == "openai_chat" ||
                                    musicCfg.provider == "openai_responses";

        if (isLegacyOpenAI && musicCfg.baseUrl.empty()) {
            musicCfg.provider = "openai_responses";
            musicCfg.model = juce::String(musicCfg.model).startsWith("gpt-5")
                                 ? replacementForShutDownModel(musicCfg.model)
                                 : model::GPT_6_2_SOL;
        }
        setAgentLLMConfig("music", musicCfg);
        setAgentLLMConfig("faust", musicCfg);
        setAgentLLMConfig("chord", musicCfg);

        AgentLLMConfig commandCfg = musicCfg;
        setAgentLLMConfig("command", commandCfg);

        AgentLLMConfig controllerCfg = musicCfg;
        setAgentLLMConfig("controller", controllerCfg);
    }

    browserFilterAudio = getBool("browserFilterAudio", browserFilterAudio);
    browserFilterMidi = getBool("browserFilterMidi", browserFilterMidi);
    browserFilterPreset = getBool("browserFilterPreset", browserFilterPreset);
    browserTreeView = getBool("browserTreeView", browserTreeView);
    browserPreviewExpanded = getBool("browserPreviewExpanded", browserPreviewExpanded);
    browserDefaultDirectory = getString("browserDefaultDirectory", browserDefaultDirectory);
    browserLastView = getString("browserLastView", browserLastView);
    pluginBrowserViewMode = getString("pluginBrowserViewMode", pluginBrowserViewMode);
    sampleTaggerModelsDir = getString("sampleTaggerModelsDir", sampleTaggerModelsDir);
    commandModelModelsDir = getString("commandModelModelsDir", commandModelModelsDir);
    speechModelDir = getString("speechModelDir", speechModelDir);
    loadSampleTaggerOnStartup = getBool("loadSampleTaggerOnStartup", loadSampleTaggerOnStartup);
    mediaDbDir = getString("mediaDbDir", mediaDbDir);
    externalAudioEditorPath = getString("externalAudioEditorPath", externalAudioEditorPath);
    browserFavorites = getStringArray("browserFavorites");
    hiddenInspectorSections = getStringArray("hiddenInspectorSections");

    // Auto-update check
    autoCheckUpdates = getBool("autoCheckUpdates", autoCheckUpdates);
    if (obj->hasProperty("lastUpdateCheckTimestamp"))
        lastUpdateCheckTimestamp = static_cast<int64_t>(
            static_cast<juce::int64>(obj->getProperty("lastUpdateCheckTimestamp")));

    // Remote API — absent means the defaults, which leave the listener off.
    if (obj->hasProperty("remoteApi")) {
        if (auto* remoteObj = obj->getProperty("remoteApi").getDynamicObject()) {
            const auto switches = remoteApiSwitchesFrom(obj->getProperty("remoteApi"));
            remoteApiWebSocketEnabled = switches.websocket;
            remoteApiMcpEnabled = switches.mcp;
            if (remoteObj->hasProperty("port"))
                remoteApiPort = remoteObj->getProperty("port");
            if (remoteObj->hasProperty("mcpPort"))
                remoteApiMcpPort = remoteObj->getProperty("mcpPort");
            remoteApiAllowedOrigins.clear();
            if (const auto* origins = remoteObj->getProperty("allowedOrigins").getArray())
                for (const auto& origin : *origins)
                    remoteApiAllowedOrigins.push_back(origin.toString().toStdString());
            // Passed through untouched; `RemoteClientRegistry` owns the shape
            // and drops anything it does not recognise.
            remoteApiClients = remoteObj->getProperty("clients");
        }
    }

    if (auto* linkObj = obj->getProperty("abletonLink").getDynamicObject()) {
        abletonLinkEnabled = linkObj->getProperty("enabled");
        abletonLinkStartStopSync = linkObj->getProperty("startStopSync");
        setAbletonLinkLatencyOffsetMs(linkObj->getProperty("latencyOffsetMs"));
    }
    if (auto* clockObj = obj->getProperty("midiClock").getDynamicObject()) {
        midiClockOutputs.clear();
        if (const auto* outputs = clockObj->getProperty("outputs").getArray())
            for (const auto& name : *outputs)
                midiClockOutputs.push_back(name.toString().toStdString());
        setMidiClockInput(clockObj->getProperty("input").toString().toStdString());
    }

    // OSC — absent means the defaults, which open no socket.
    if (obj->hasProperty("osc")) {
        if (auto* oscObj = obj->getProperty("osc").getDynamicObject()) {
            if (oscObj->hasProperty("enabled"))
                oscEnabled = oscObj->getProperty("enabled");
            if (oscObj->hasProperty("receivePort"))
                oscReceivePort = oscObj->getProperty("receivePort");
            // An empty stored address would bind nothing at all, so it falls
            // back to the default rather than silently disabling the listener.
            if (oscObj->hasProperty("bindAddress")) {
                auto address = oscObj->getProperty("bindAddress").toString();
                if (address.isNotEmpty())
                    oscBindAddress = address.toStdString();
            }
            if (oscObj->hasProperty("feedbackPort"))
                oscFeedbackPort = oscObj->getProperty("feedbackPort");
        }
    }
    recentProjects = getStringArray("recentProjects");
    customPluginPaths = getStringArray("customPluginPaths");
    inactiveMidiInputs = getStringArray("inactiveMidiInputs");
    autoEnabledInsertInputs_ = getStringArray("autoEnabledInsertInputs");
    autoEnabledInsertOutputs_ = getStringArray("autoEnabledInsertOutputs");
    totalPluginCount = getInt("totalPluginCount", totalPluginCount);
    scanPluginsOnStartup = getBool("scanPluginsOnStartup", scanPluginsOnStartup);
    loadModelOnStartup = getBool("loadModelOnStartup", loadModelOnStartup);
    stopUpdatesPlayhead = getBool("stopUpdatesPlayhead", stopUpdatesPlayhead);
    followPlayhead = getBool("followPlayhead", followPlayhead);
    chordPreviewOnByDefault = getBool("chordPreviewOnByDefault", chordPreviewOnByDefault);
    separatorAfterChordTrack = getBool("separatorAfterChordTrack", separatorAfterChordTrack);
    autoCrossfadeByDefault = getBool("autoCrossfadeByDefault", autoCrossfadeByDefault);
    assumeProjectTempo = getBool("assumeProjectTempo", assumeProjectTempo);
    clipOverlapPlaysBoth = getBool("clipOverlapPlaysBoth", clipOverlapPlaysBoth);
    postFxPostFaderByDefault = getBool("postFxPostFaderByDefault", postFxPostFaderByDefault);

    clipColourMode = getInt("clipColourMode", clipColourMode);

    // Track colour palette
    if (obj->hasProperty("trackColourPalette")) {
        const auto& v = obj->getProperty("trackColourPalette");
        if (v.isArray()) {
            trackColourPalette.clear();
            for (const auto& item : *v.getArray()) {
                if (auto* entryObj = item.getDynamicObject()) {
                    TrackColourEntry entry;
                    entry.colour = static_cast<uint32_t>(
                        entryObj->getProperty("colour").toString().getHexValue64());
                    entry.name = entryObj->getProperty("name").toString().toStdString();
                    trackColourPalette.push_back(entry);
                }
            }
        }
    }

    // Parameter aliases (user-global layer)
    if (obj->hasProperty("paramAliases"))
        paramAliases_ = obj->getProperty("paramAliases");

    // Controller devices
    if (obj->hasProperty("controllers"))
        controllers_ = obj->getProperty("controllers");

    // Lua controller scripts
    if (obj->hasProperty("luaScripts"))
        luaScripts_ = obj->getProperty("luaScripts");
    activeLuaScript_ = getString("activeLuaScript", activeLuaScript_);
    enabledFactoryLuaScripts_.clear();
    if (obj->hasProperty("enabledFactoryLuaScripts")) {
        auto v = obj->getProperty("enabledFactoryLuaScripts");
        if (v.isArray()) {
            for (const auto& item : *v.getArray())
                enabledFactoryLuaScripts_.push_back(item.toString().toStdString());
        }
    }

    // Global bindings
    if (obj->hasProperty("globalBindings"))
        globalBindings_ = obj->getProperty("globalBindings");

    // Keyboard-shortcut overrides (#20) and mouse-gesture overrides (#21)
    if (obj->hasProperty("keyboardBindings"))
        keyboardBindings_ = obj->getProperty("keyboardBindings");
    if (obj->hasProperty("editToolKeys"))
        editToolKeys_ = obj->getProperty("editToolKeys");
    if (obj->hasProperty("gestureBindings"))
        gestureBindings_ = obj->getProperty("gestureBindings");

    // MIDI Learn settings
    if (obj->hasProperty("midiLearn")) {
        auto mlVar = obj->getProperty("midiLearn");
        if (auto* mlObj = mlVar.getDynamicObject()) {
            auto scopeStr = mlObj->getProperty("defaultScope").toString();
            midiLearnDefaultScope_ = (scopeStr == "global") ? 0 : 1;
        }
    }

    if (obj->hasProperty("analysisDefaults")) {
        auto adVar = obj->getProperty("analysisDefaults");
        if (auto* adObj = adVar.getDynamicObject()) {
            auto oscVar = adObj->getProperty("oscilloscope");
            if (auto* oscObj = oscVar.getDynamicObject()) {
                if (oscObj->hasProperty("timebaseMs"))
                    oscilloscopeDefaults_.timebaseMs =
                        static_cast<float>(static_cast<double>(oscObj->getProperty("timebaseMs")));
                if (oscObj->hasProperty("traceColour"))
                    oscilloscopeDefaults_.traceColour =
                        static_cast<int>(oscObj->getProperty("traceColour"));
            }
            auto specVar = adObj->getProperty("spectrum");
            if (auto* specObj = specVar.getDynamicObject()) {
                if (specObj->hasProperty("fftOrder"))
                    spectrumDefaults_.fftOrder = static_cast<int>(specObj->getProperty("fftOrder"));
                if (specObj->hasProperty("slopeDbPerOct"))
                    spectrumDefaults_.slopeDbPerOct = static_cast<float>(
                        static_cast<double>(specObj->getProperty("slopeDbPerOct")));
                if (specObj->hasProperty("smoothing"))
                    spectrumDefaults_.smoothing =
                        static_cast<float>(static_cast<double>(specObj->getProperty("smoothing")));
                if (specObj->hasProperty("traceColour"))
                    spectrumDefaults_.traceColour =
                        static_cast<int>(specObj->getProperty("traceColour"));
            }
        }
    }
}

std::unique_ptr<Config> Config::createDetached() {
    return std::unique_ptr<Config>(new Config());
}

std::unique_ptr<Config> Config::clone() const {
    auto copy = createDetached();
    copy->fromVar(toVar());
    return copy;
}

}  // namespace magda
