// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../../../agents/conversation_store.hpp"
#include "../../../../agents/llama_model_manager.hpp"
#include "../../../../agents/mixing_agent.hpp"
#include "../../../../agents/user_agents.hpp"
#include "../../../core/Config.hpp"
#include "../../../core/ConsoleRouting.hpp"
#include "../../../core/MixAnalysisService.hpp"
#include "../../../core/PluginPreferences.hpp"
#include "../../../core/SelectionManager.hpp"
#include "../../../core/TrackMeasurementManager.hpp"
#include "../../../core/ViewModeController.hpp"
#include "../../../project/ProjectManager.hpp"
#include "../../code/ChatPromptTokeniser.hpp"
#include "../../components/common/ProposalControls.hpp"
#include "ChatSetupLine.hpp"
#include "ConsoleAgentRun.hpp"
#include "ConsoleTranscript.hpp"
#include "PanelContent.hpp"
#include "SlashCommands.hpp"
#include "VoiceInput.hpp"

namespace magda {
namespace agent {
class ConsoleAgentOrchestrator;
}
class AutomationAgent;
class CommandAgent;
class ControllerProfileAgent;
class ThemeAgent;
class DrummerAgent;
class MagdaApi;
class MagdaApiLive;
class MusicAgent;
class SvgButton;
}  // namespace magda

namespace magda::daw::ui {

/**
 * @brief AI Chat console panel content
 *
 * Chat interface for interacting with AI assistant.
 * Routes user messages to the per-view agents on a background thread.
 */
class AIChatConsoleContent : public PanelContent,
                             public juce::TooltipClient,
                             private juce::Timer,
                             private juce::KeyListener,
                             private juce::CodeDocument::Listener,
                             public magda::SelectionManagerListener,
                             public magda::ProjectManagerListener,
                             public magda::ConfigListener,
                             public magda::ViewModeListener,
                             public magda::MixAnalysisService::Listener,
                             public magda::PluginPreferences::Listener {
  public:
    AIChatConsoleContent();
    ~AIChatConsoleContent() override;

    PanelContentType getContentType() const override {
        return PanelContentType::AIChatConsole;
    }

    PanelContentInfo getContentInfo() const override {
        return {PanelContentType::AIChatConsole, "AI Chat", "AI assistant chat", "AIChat"};
    }

    void paint(juce::Graphics& g) override;
    void resized() final;
    void lookAndFeelChanged() override;

    void onActivated() override;
    void onDeactivated() override;

    /** @brief Start or stop listening to the microphone (#3944). */
    void toggleVoice();
    /** @brief Listen for as long as @p stillHeld says the push-to-talk key is down. */
    void listenWhile(std::function<bool()> stillHeld);

    // ProjectManagerListener
    void projectOpened(const magda::ProjectInfo& info) override;
    void projectClosed() override;

    // ConfigListener
    void configChanged() override;

    // ViewModeListener (#1402): swap the console's context glyph + scope routing.
    void viewModeChanged(magda::ViewMode mode, const magda::AudioEngineProfile& profile) override;

    // MixAnalysisService::Listener (#886): refresh the "mix analysis ready" chip.
    void mixAnalysisChanged() override;

    // PluginPreferences::Listener: keep @plugin autocomplete aligned with the
    // preferred AU/VST3 presentation list.
    void externalPluginFormatPreferenceChanged(
        std::optional<magda::PluginFormat> preference) override;

    // SelectionManagerListener
    void selectionTypeChanged(magda::SelectionType newType) override;
    void trackSelectionChanged(magda::TrackId trackId) final;
    void multiTrackSelectionChanged(const std::unordered_set<magda::TrackId>& trackIds) override;
    void clipSelectionChanged(magda::ClipId clipId) final;
    void multiClipSelectionChanged(const std::unordered_set<magda::ClipId>& clipIds) override;
    void chainNodeSelectionChanged(const magda::ChainNodePath& path) override;

  private:
    /** @brief One message, with what was read from the app when it was sent. */
    struct Request {
        juce::String message;
        magda::AgentSurfaceDecision surface;
        juce::String midiContext{};
        juce::String drummerContext{};
        std::optional<ChatRequest> chat{};  ///< Empty when the console takes commands only.
    };

    // Background thread for AI requests
    class RequestThread : public juce::Thread {
      public:
        RequestThread(AIChatConsoleContent& owner, Request request);
        void run() override;

      private:
        AIChatConsoleContent& owner_;
        Request request_;
    };

    void sendMessage(const juce::String& text);
    magda::AgentSurfaceDecision surfaceFor(const juce::String& message) const;
    void finishReply(int anchor, const juce::String& text);
    void finishChat(ChatReply reply, const juce::String& message, int anchor);
    void cancelRequest();
    void resetForProjectBoundary();
    void restoreSendIcon();
    void refocusInput();
    static void setThemedButtonIcon(juce::DrawableButton& button, const void* svgData,
                                    std::size_t svgDataSize);
    void appendToChat(const juce::String& text);
    void updateContextBar();
    void showMidiContextPicker();
    void useCurrentSelectionAsMidiContext();
    void clearMidiContext();
    void toggleMidiContextClip(magda::ClipId clipId);
    void toggleMidiContextTrack(magda::TrackId trackId);
    void pruneMidiContextSelection();
    juce::String getMidiContextSummary() const;
    bool isMidiContextClipSelected(magda::ClipId clipId) const;
    void paintKeyHints(juce::Graphics& g) const;
    void updateSendState();

    // Timer callback for "Thinking..." animation
    void timerCallback() override;

    ConsoleTranscript chatHistory_;

    // Input box: CodeEditorComponent + ChatPromptTokeniser so @plugin and
    // /command syntax pick up colour automatically. inputDocument_ holds the
    // text; inputBox_ is the visible editor; we listen on the document for
    // text changes (the autocomplete trigger) and intercept Enter / Esc via
    // the KeyListener mixin already on this class.
    juce::CodeDocument inputDocument_;
    ChatPromptTokeniser inputTokeniser_;
    std::unique_ptr<juce::CodeEditorComponent> inputBox_;

    // CodeDocument::Listener — autocomplete trigger replaces TextEditor::onTextChange.
    void codeDocumentTextInserted(const juce::String& text, int insertIndex) override;
    void codeDocumentTextDeleted(int startIndex, int endIndex) override;
    void onInputChanged();  // shared body for both insert / delete callbacks

    // Bottom bar: context icon + label + send button
    class MidiContextPopup;
    enum class ContextIcon { None, Track, Clip, Device, Drummer };
    ContextIcon contextIcon_ = ContextIcon::None;
    std::unique_ptr<juce::Drawable> trackIconDrawable_;
    std::unique_ptr<juce::Drawable> clipIconDrawable_;
    std::unique_ptr<juce::Drawable> drumIconDrawable_;
    // The active view scopes the console's agent (#1402).
    magda::ViewMode currentViewMode_ = magda::ViewMode::Arrange;
    // True when the selected track's primary instrument carries a kit with at
    // least one role-tagged row. Drives the drummer auto-route in
    // RequestThread::run and the drum context icon below the chat.
    bool drummerModeActive_ = false;
    /** @brief Target chip text: a dim lead-in ("on"), the target name, then a caret. */
    class ContextLabel : public juce::Label {
      public:
        juce::String prefix;
        int getIdealWidth() const;
        void paint(juce::Graphics& g) override;
    };
    ContextLabel contextLabel_;
    ProposalControls proposalControls_;  ///< the preview card, under the log (#3488, #3927)
    ChatSetupLine setupLine_;
    VoiceInput voice_;
    std::unique_ptr<magda::SvgButton> micButton_;
    void voiceChanged();
    void insertSpoken(const juce::String& text);
    juce::String expectedWords() const;
    void updateCard();

    /** @brief Edits of the chat that wait for their card while another client's one shows. */
    struct HeldCard {
        juce::String name;
        juce::var steps;
        magda::remote::RequestContext client;
    };
    std::optional<HeldCard> heldCard_;
    std::uint64_t chatCardId_ = 0;
    juce::String chatCardNote_;  ///< what the assistant is told about its last card
    ::llm::Conversation chatConversation_;
    void showChatCard(HeldCard card, bool applyNow);
    void cardSettled(const magda::remote::ProposalOutcome& outcome);
    void forgetChat();
    // Track whose colour fills the chip's square; invalid for multi-track targets.
    magda::TrackId contextTrackId_ = magda::INVALID_TRACK_ID;
    juce::DrawableButton sendButton_{"send", juce::DrawableButton::ImageFitted};
    juce::DrawableButton clearButton_{"clear", juce::DrawableButton::ImageFitted};
    juce::DrawableButton copyButton_{"copy", juce::DrawableButton::ImageFitted};
    std::unique_ptr<magda::SvgButton> dockButton_;  ///< docks or floats the console (#3837)
    std::optional<magda::AIConsoleMode> dockButtonMode_;
    void updateDockButton();
    // Painted chrome placed by resized().
    juce::Rectangle<int> headerBounds_;
    juce::Rectangle<int> modelChipBounds_;
    bool showWordmark_ = true;  // dropped on a narrow console, the diamond stays (#3117)
    juce::Rectangle<int> composerBounds_;
    juce::Rectangle<int> contextChipBounds_;
    juce::Rectangle<int> hintsBounds_;
    /// Send is lit once there is something to send, or while a request can be stopped.
    bool sendReady_ = false;
    juce::Rectangle<int> contextIconBounds_;
    juce::String contextText_;
    bool contextEnabled_ = true;
    // Explicit clip context chosen from the footer picker. This is deliberately
    // independent of the editor selection so users can move around the project
    // without silently changing what the next request will see.
    std::unordered_set<magda::ClipId> midiContextClipIds_;

    // Mix analysis is gathered by the mixer's Analyze button and held by
    // MixAnalysisService (#886). The console only surfaces a small "mix analysis
    // ready" chip in mixer view; sending a message in mixer view feeds the latest
    // measurement to the mixing agent as context (see RequestThread::run).
    juce::Label analysisChip_;
    void updateAnalysisChip();  // show/hide + label the chip from the service state

    // A user agent keeps the chat until another command or the chip's click (#3445).
    juce::String activeAgent_;
    magda::agent::AgentFollowUp agentFollowUp_;
    juce::Label agentChip_;
    void setActiveAgent(const juce::String& alias);

    void mouseUp(const juce::MouseEvent& event) override;
    juce::String getTooltip() override;

    // KeyListener — intercept arrow keys for autocomplete navigation
    using juce::Component::keyPressed;  // unhide 1-param overload
    bool keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent) override;

    // Live MagdaApi backing the agent layer. Normally borrowed from
    // application audio engine (which outlives this panel). When the
    // engine is unreachable (headless tests, init failure), we fall back
    // to owning a fresh MagdaApiLive in ownedApi_ so the pointer is never
    // null and downstream agents / executors can dereference unconditionally.
    std::unique_ptr<magda::MagdaApiLive> ownedApi_;
    magda::MagdaApi* magdaApi_ = nullptr;

    // Centralised rolling conversation memory, one thread per view (#1402).
    // RequestThread renders the active view's thread into each agent prompt and
    // records the exchange when the turn completes. See conversationChannel().
    magda::ConversationStore conversation_;
    static magda::ConversationStore::Channel conversationChannel(magda::ViewMode mode);

    std::unique_ptr<magda::CommandAgent> commandAgent_;
    std::unique_ptr<magda::MusicAgent> musicAgent_;
    std::unique_ptr<magda::DrummerAgent> drummerAgent_;
    std::unique_ptr<magda::AutomationAgent> automationAgent_;
    std::unique_ptr<magda::agent::ConsoleAgentOrchestrator> agentOrchestrator_;
    std::unique_ptr<magda::ControllerProfileAgent> controllerAgent_;
    std::unique_ptr<magda::ThemeAgent> themeAgent_;
    std::unique_ptr<RequestThread> requestThread_;

    // Dedicated thread for the controller profile agent (kept separate from
    // the main RequestThread so the two flows don't interfere).
    class ControllerRequestThread : public juce::Thread {
      public:
        ControllerRequestThread(AIChatConsoleContent& owner, juce::String description,
                                std::vector<std::string> livePortNames);
        void run() override;

      private:
        AIChatConsoleContent& owner_;
        juce::String description_;
        std::vector<std::string> livePortNames_;
    };
    std::unique_ptr<ControllerRequestThread> controllerThread_;

    void startControllerGeneration(const juce::String& description);
    void finishControllerGeneration(bool success, const juce::String& errorOrJson,
                                    juce::String profileId, juce::String profileName);

    // /theme <description> - kick the ThemeAgent on a background thread. On
    // success the generated JSON is written into paths::themesDir() and
    // selected via Config, so the app's existing apply + hot-reload path
    // renders it. Its own thread so it cannot block requestThread_.
    class ThemeRequestThread : public juce::Thread {
      public:
        ThemeRequestThread(AIChatConsoleContent& owner, juce::String description);
        void run() override;

      private:
        AIChatConsoleContent& owner_;
        juce::String description_;
    };
    std::unique_ptr<ThemeRequestThread> themeThread_;
    void startThemeGeneration(const juce::String& description);
    // streamAnchor is the text position where the streamed JSON began (or -1 if
    // nothing streamed); the streamed region is collapsed to the summary here.
    void finishThemeGeneration(bool success, const juce::String& jsonOrError, juce::String name,
                               juce::String base, int colourCount, int syntaxCount,
                               int streamAnchor);

    // Clear the input box's text AND force a repaint. Document mutations
    // alone don't always invalidate the CodeEditorComponent's glyph
    // cache (especially on macOS with our custom fonts), leaving stale
    // pixels under where the previous text rendered.
    void clearInput();
    std::atomic<bool> shouldStop_{false};
    std::atomic<bool> processing_{false};
    int dotCount_{0};

    // Config status bar
    juce::Label configStatusLabel_;
    std::unique_ptr<magda::SvgButton> serverToggleButton_;
    void updateConfigStatus();
    static bool isLocalPreset();

    // Plugin alias autocomplete
    struct AliasEntry {
        juce::String alias;       // e.g. "serum_2"
        juce::String pluginName;  // e.g. "Serum 2"
    };

    // Parameter alias entry shown after the user types '@plugin.' in the input.
    // Sourced from AliasRegistry across all layers (UserProject, UserGlobal,
    // Curated, AutoGen). The autocomplete pivots from plugin mode → param mode
    // when a '.' is typed inside an @-token, and back to plugin mode when the
    // '.' is deleted.
    struct ParamAliasEntry {
        juce::String pluginAlias;  // e.g. "eq" / "equaliser" — the bit before the dot
        juce::String paramAlias;   // e.g. "low_shelf_freq"   — the bit after the dot
        juce::String paramName;    // Display string from paramNameAtSetTime (may be empty)
    };

    class AutocompletePopup;
    std::unique_ptr<AutocompletePopup> autocompletePopup_;
    // Accepting a completion rewrites the document, which fires BOTH document
    // listeners (delete + insert) and so queues two deferred onInputChanged()
    // calls, each with the caret parked just after the freshly-inserted
    // @alias — matching it again and re-opening the popup we just closed.
    // Holds the exact text inserted, so every callback for that content is
    // absorbed and completion resumes as soon as the user types.
    juce::String suppressAutocompleteForContent_;
    std::vector<AliasEntry> allAliases_;

    void buildAliasList();
    static std::vector<ParamAliasEntry> collectParamAliases(const juce::String& pluginAlias);
    juce::String resolveAliases(const juce::String& text);
    static juce::String rewriteSlashCommand(const juce::String& text);

    // Slash commands live in their own module (SlashCommands.{hpp,cpp})
    // so they can be tested without standing up the full chat panel. The
    // autocomplete reads commands via slashRegistry_->all().
    using SlashCommand = magda::daw::ui::SlashCommand;
    std::unique_ptr<magda::daw::ui::SlashCommandRegistry> slashRegistry_;
    void buildSlashCommands();
    void syncUserAgentCommands();
    juce::StringArray userAgentCommands_;        // loaded agents, run as /alias <request>
    juce::StringArray userAgentFolderCommands_;  // every command the folder added
    juce::String userAgentCommandsKey_;
    void showSlashAutocomplete(const juce::String& filter);
    void insertSlashCommand(const juce::String& command);
    void showAutocomplete(const juce::String& filter);
    void showParamAutocomplete(const juce::String& pluginAlias, const juce::String& filter);
    void placeAutocomplete();
    void hideAutocomplete();
    void insertAlias(const juce::String& alias);
    void insertParamAlias(const juce::String& pluginAlias, const juce::String& paramAlias);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AIChatConsoleContent)
};

}  // namespace magda::daw::ui
