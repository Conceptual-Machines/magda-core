// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ConsoleAgentRun.hpp"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <memory>
#include <type_traits>
#include <utility>

#include "../../../../agents/agent_tool_bridge.hpp"
#include "../../../../agents/llm_presets.hpp"
#include "../../../../agents/midi_context.hpp"
#include "../../../../agents/mixing_agent.hpp"
#include "../../../api/magda_api.hpp"
#include "../../../api/remote_api_host.hpp"
#include "../../../api/remote_service.hpp"
#include "../../../core/AppPaths.hpp"
#include "../../../core/ClipManager.hpp"
#include "../../../core/Config.hpp"
#include "../../../core/LLMClientProvider.hpp"
#include "../../../core/MixAnalysisService.hpp"
#include "../../../core/SelectionManager.hpp"
#include "../../../core/StringTable.hpp"
#include "../../../core/TrackManager.hpp"
#include "../../state/TimelineController.hpp"
#include "ConsoleTranscript.hpp"

namespace magda::daw::ui {

namespace {
const juce::String kActivityDetail = ConsoleTranscript::activityDetailSeparator();

/// A client that can carry tool calls for @p role, or nullptr.
std::unique_ptr<::llm::LLMClient> toolCallingClient(const char* role) {
    const auto config = magda::Config::getInstance().getAgentLLMConfig(role);
    return magda::providerCallsTools(config.provider) ? magda::createLLMClient(config, "tool-loop")
                                                      : nullptr;
}

/// Streams a line as each tool call starts and how it ended.
class StreamingToolExecutor final : public ::llm::agents::ToolExecutor {
  public:
    /// @p namesErrors off leaves out why a call was refused, which the model alone can act on.
    StreamingToolExecutor(::llm::agents::ToolExecutor& inner, AgentStream stream,
                          AgentActivity activity, bool namesErrors)
        : inner_(inner),
          stream_(std::move(stream)),
          activity_(std::move(activity)),
          namesErrors_(namesErrors) {}

    ::llm::agents::ToolOutcome execute(const ::llm::agents::ToolCallRequest& request,
                                       const ::llm::CancellationToken& cancellation) override {
        stream_("\n> " + request.call.name);
        activity_("Running " + request.call.name);
        // A job the call starts reports each new stage as a line, and its percentage beside the
        // spinner.
        auto tracked = request;
        juce::String lastStage;
        tracked.onProgress = [&](double progress, const juce::String& stage) {
            if (stage.isNotEmpty() && stage != lastStage) {
                lastStage = stage;
                stream_("\n  " + stage);
            }
            const auto percent = juce::String(juce::roundToInt(progress * 100.0)) + "%";
            activity_((lastStage.isEmpty() ? "Running " + request.call.name : lastStage) +
                      kActivityDetail + percent);
        };
        auto outcome = inner_.execute(tracked, cancellation);
        activity_("Thinking");
        if (!outcome.result) {
            stream_(namesErrors_ ? " failed: " + describe(outcome.result.error()) + "\n"
                                 : juce::String(" (") + tr("ai_chat.trying_again") + ")\n");
            return outcome;
        }
        if (const auto* steps = (*outcome.result)["results"].getArray();
            steps != nullptr && request.call.name == "batch.apply")
            stream_("\n  " + juce::String(steps->size()) + " steps applied as one undo step");
        stream_("\n");
        return outcome;
    }

  private:
    ::llm::agents::ToolExecutor& inner_;
    AgentStream stream_;
    AgentActivity activity_;
    bool namesErrors_;
};

/** @brief Runs @p definition to the end, streaming its text and tool calls. */
::llm::agents::RunResult runStreamed(const ::llm::agents::AgentDefinition& definition,
                                     ::llm::agents::ToolExecutor& remoteExecutor,
                                     ::llm::LLMClient& client, const ::llm::agents::RunInput& input,
                                     const ::llm::CancellationToken& cancellation,
                                     const AgentStream& stream, const AgentActivity& activity,
                                     const magda::agent::ChatToolset* toolset = nullptr) {
    // A batch shows how many steps the model has written so far, counted on its "method" keys.
    juce::String writing;
    int stepsWritten = 0;
    juce::String carry;
    // The model's thinking summary streams as dim lines, closed by its next text or tool call.
    bool thinking = false;
    const auto endThinking = [&] {
        if (std::exchange(thinking, false))
            stream("\n");
    };
    const AgentStream text = [&](const juce::String& piece) {
        endThinking();
        return stream(piece);
    };
    const auto onToolCall = [&](const juce::String& name) {
        endThinking();
        writing = name;
        stepsWritten = 0;
        carry.clear();
        activity("Writing " + name);
    };
    const auto onToolArguments = [&](const juce::String& piece) {
        if (writing != "batch.apply")
            return;
        const auto text = carry + piece;
        const int before = stepsWritten;
        for (int at = text.indexOf("\"method\""); at >= 0; at = text.indexOf(at + 1, "\"method\""))
            ++stepsWritten;
        carry = text.getLastCharacters(7);  // too short to hold a whole "method"
        if (stepsWritten != before)
            activity("Writing batch.apply" + kActivityDetail + juce::String(stepsWritten) +
                     (stepsWritten == 1 ? " step" : " steps"));
    };
    const auto onThinking = [&](const juce::String& piece) {
        const auto mark = ConsoleTranscript::dimMark();
        stream((std::exchange(thinking, true) ? juce::String() : "\n" + mark) +
               piece.replace("\n", "\n" + mark));
    };
    ::llm::agents::LlmToolModel model(client, {.onText = text,
                                               .onThinking = onThinking,
                                               .onToolCall = onToolCall,
                                               .onToolArguments = onToolArguments});
    std::optional<magda::agent::ChatToolsModel> narrowed;
    if (toolset != nullptr)
        narrowed.emplace(model, *toolset);
    StreamingToolExecutor executor(remoteExecutor, stream, activity, toolset == nullptr);
    activity("Thinking");
    // The chat's edits wait on its card, and a user agent's own folder says what it may do.
    ::llm::agents::Hooks hooks;
    hooks.approve = [](const ::llm::agents::ApprovalRequest&) {
        return ::llm::agents::ApprovalDecision{};
    };
    ::llm::agents::AgentRuntime runtime(narrowed ? static_cast<::llm::agents::Model&>(*narrowed)
                                                 : model,
                                        executor, std::move(hooks));
    return runtime.run(definition, input, cancellation);
}

/** @brief A user agent's reply, with how its run ended. */
std::string agentReply(const ::llm::agents::RunResult& result) {
    std::string response = result.finalText.toStdString();
    if (!result.completed()) {
        if (!response.empty())
            response += "\n";
        response += "[agent stopped: " + std::string(::llm::agents::toString(result.reason));
        if (result.detail.isNotEmpty())
            response += ": " + result.detail.toStdString();
        response += "]";
        // The streamed lines are replaced by this reply, so the last refusal is restated here.
        for (auto step = result.trace.rbegin(); step != result.trace.rend(); ++step) {
            const auto failed = std::ranges::find_if(
                step->calls, [](const auto& trace) { return !trace.outcome.result; });
            if (failed == step->calls.end())
                continue;
            response += "\n[" + failed->call.name.toStdString() +
                        " failed: " + describe(failed->outcome.result.error()).toStdString() + "]";
            break;
        }
    }
    if (result.mutations > 0)
        response += "\n[" + std::to_string(result.mutations) +
                    (result.mutations == 1 ? " edit in " : " edits in ") +
                    std::to_string(result.steps) + (result.steps == 1 ? " turn]" : " turns]");
    return response;
}

/** @brief Runs @p work on the message thread and waits; nullopt when cancelled first. */
template <typename Work>
auto onMessageThread(Work work, const ::llm::CancellationToken& cancellation)
    -> std::optional<std::invoke_result_t<Work>> {
    struct Pending {
        juce::WaitableEvent done;
        std::optional<std::invoke_result_t<Work>> result;
    };
    if (juce::MessageManager::getInstance()->isThisTheMessageThread())
        return work();
    auto pending = std::make_shared<Pending>();
    juce::MessageManager::callAsync([pending, work = std::move(work)] {
        pending->result = work();
        pending->done.signal();
    });
    // Polled, so a console that stops this thread from the message thread is not waited on.
    while (!pending->done.wait(25))
        if (cancellation.isCancellationRequested())
            return std::nullopt;
    return std::move(pending->result);
}

juce::String viewName(magda::ViewMode view) {
    switch (view) {
        case magda::ViewMode::Live:
            return "Session";
        case magda::ViewMode::Mix:
            return "Mixer";
        case magda::ViewMode::Master:
            return "Master";
        case magda::ViewMode::Arrange:
            break;
    }
    return "Arrangement";
}

std::string describeView(magda::ViewMode view) {
    auto text = "The user is in the " + viewName(view) + " view.";
    if (const auto* timeline = magda::TimelineController::getCurrent()) {
        const auto& tempo = timeline->getState().tempo;
        text += " Tempo " + juce::String(tempo.bpm, 2) + " bpm, time signature " +
                juce::String(tempo.timeSignatureNumerator) + "/" +
                juce::String(tempo.timeSignatureDenominator) + ".";
    }
    return text.toStdString();
}

juce::String describeTrack(magda::TrackId id) {
    const auto* track = magda::TrackManager::getInstance().getTrack(id);
    return track == nullptr ? juce::String()
                            : "track " + juce::String(id) + " \"" + track->name + "\"";
}

juce::String describeClip(magda::ClipId id) {
    const auto* clip = magda::ClipManager::getInstance().getClip(id);
    if (clip == nullptr)
        return {};
    return juce::String(clip->isMidi() ? "MIDI" : "audio") + " clip " + juce::String(id) + " \"" +
           clip->name + "\" on " + describeTrack(clip->trackId) + ", " +
           juce::String(clip->getLengthInBeats(), 2) + " beats long";
}

std::string describeSelection() {
    constexpr std::size_t kMaxItems = 24;
    auto& selection = magda::SelectionManager::getInstance();
    juce::StringArray lines;
    for (const auto id : selection.getSelectedTracks())
        lines.add("Selected " + describeTrack(id));
    if (selection.getSelectedTracks().empty() &&
        selection.getSelectedTrack() != magda::INVALID_TRACK_ID)
        lines.add("Selected " + describeTrack(selection.getSelectedTrack()));

    for (const auto id : selection.getSelectedClips())
        lines.add("Selected " + describeClip(id));
    if (selection.getSelectedClips().empty() &&
        selection.getSelectedClip() != magda::INVALID_CLIP_ID)
        lines.add("Selected " + describeClip(selection.getSelectedClip()));
    const auto editing = selection.getClipInEditor();
    if (editing != magda::INVALID_CLIP_ID && !selection.getSelectedClips().contains(editing) &&
        editing != selection.getSelectedClip())
        lines.add("Open in the editor: " + describeClip(editing));

    if (const auto& notes = selection.getNoteSelection(); notes.isValid())
        if (const auto* clip = magda::ClipManager::getInstance().getClip(notes.clipId)) {
            juce::StringArray indices;
            for (const auto index : notes.noteIndices)
                if (index < clip->midiNotes.size() && indices.size() < 64)
                    indices.add(juce::String(static_cast<int>(index)) + " (note " +
                                juce::String(clip->midiNotes[index].noteNumber) + ")");
            lines.add("Selected notes in " + describeClip(notes.clipId) +
                      ", by index: " + indices.joinIntoString(", "));
        }

    auto devices = selection.getSelectedChainNodes();
    if (devices.empty() && selection.hasChainNodeSelection())
        devices.push_back(selection.getSelectedChainNode());
    for (const auto& path : devices)
        lines.add("Selected on " + describeTrack(path.trackId) + ": \"" +
                  selection.getChainNodeDisplayName() + "\", path " +
                  juce::JSON::toString(
                      magda::remote::toJson(magda::remote::makeDevicePathDto(path)), true));

    if (lines.size() > static_cast<int>(kMaxItems)) {
        const int more = lines.size() - static_cast<int>(kMaxItems);
        lines.removeRange(static_cast<int>(kMaxItems), more);
        lines.add("and " + juce::String(more) + " more");
    }
    return lines.joinIntoString("\n").toStdString();
}

/// Which note plays what on the selected track's drum kit, or empty.
std::string describeDrumKit() {
    auto& selection = magda::SelectionManager::getInstance();
    auto track = selection.getSelectedTrack();
    if (const auto* clip = magda::ClipManager::getInstance().getClip(selection.getSelectedClip()))
        track = clip->trackId;
    if (track == magda::INVALID_TRACK_ID)
        return {};
    const auto* device = magda::TrackManager::getInstance().getPrimaryInstrument(track);
    if (device == nullptr)
        return {};
    juce::StringArray rows;
    for (const auto& row : device->kitRows)
        if (row.role.isNotEmpty())
            rows.add("note " + juce::String(row.noteNumber) + ": " + row.role +
                     (row.label.isNotEmpty() ? " (" + row.label + ")" : juce::String()));
    return rows.joinIntoString("\n").toStdString();
}

std::string describeMixAnalysis() {
    auto latest = magda::MixAnalysisService::getInstance().latest();
    if (!latest)
        return {};
    return magda::MixAnalysisAgent::buildUserMessage(
               {.measurements = std::move(*latest), .question = {}, .priorContext = {}})
        .toStdString();
}
}  // namespace

/**
 * A message addressed to a user agent (#3443) runs it whatever the tool-loop setting, since it
 * has no DSL workflow to fall back to. nullopt when no agent folder claims the alias.
 */
std::optional<std::string> runUserAgent(const std::string& message,
                                        const std::string& priorConversation,
                                        const ::llm::CancellationToken& cancellation,
                                        const AgentStream& stream, const AgentActivity& activity,
                                        magda::agent::AgentFollowUp& followUp) {
    const auto alias =
        juce::String(magda::explicitAgentOverrideFromMessage(message)).toLowerCase().toStdString();
    if (alias.empty() || magda::agentSurfaceForAlias(alias) != nullptr)
        return std::nullopt;

    // Read on every request, so an edited folder takes effect without a restart.
    const auto loads =
        magda::agent::loadAgents(magda::paths::stockAgentsDir(), magda::paths::agentsDir());
    const auto* agent = magda::agent::findUserAgent(loads, alias);
    const auto handle = "@" + alias;
    if (agent == nullptr) {
        if (const auto* failed = magda::agent::findFailedUserAgent(loads, alias))
            return "Error: " + handle + " did not load. " + failed->error.toStdString();
        return std::nullopt;
    }
    auto* host = magda::remote::activeHost();
    if (host == nullptr)
        return "Error: " + handle + " cannot run: the remote API is not running.";
    auto client = toolCallingClient(magda::role::CUSTOM);
    if (client == nullptr)
        return "Error: " + handle +
               " needs a model that calls tools. Choose one for Custom agents in Settings > AI > "
               "Assistant.";

    magda::agent::RemoteAgentToolExecutor executor(host->service(), juce::String(handle),
                                                   agent->tools);
    // The prompt carries the task, so a bare call runs it as written.
    auto request = juce::String(magda::messageWithoutAgentOverride(message)).trim();
    if (request.isEmpty())
        request = "Do your task on the current project.";
    if (followUp.alias != juce::String(alias))
        followUp = {.alias = juce::String(alias), .conversation = {}};

    ::llm::agents::RunInput input;
    // A follow-up carries the run it continues, which already holds the chat before it.
    if (!followUp.conversation.messages.empty()) {
        input.conversation = std::move(followUp.conversation);
        input.userMessage = request;
    } else {
        input.userMessage = priorConversation.empty()
                                ? request
                                : juce::String(priorConversation) + "\nUser request: " + request;
    }
    input.revision = host->service().currentRevision();
    const auto runStart = input.conversation.messages.size();
    const auto result = runStreamed(magda::agent::toAgentDefinition(*agent), executor, *client,
                                    input, cancellation, stream, activity);
    followUp.conversation = magda::agent::followUpConversation(result.conversation, runStart);
    return agentReply(result);
}

bool chatIsReady() {
    return magda::remote::activeHost() != nullptr &&
           magda::chatModelState() == magda::ChatModelState::Ready;
}

magda::agent::ChatContext gatherChatContext(magda::MagdaApi& api, magda::AgentSurfaceId surface,
                                            bool onlySurface, magda::ViewMode view,
                                            bool includeSelection,
                                            const std::vector<magda::ClipId>& midiClips) {
    magda::agent::ChatContext context{
        .surface = surface,
        .onlySurface = onlySurface,
        .appliesEdits = magda::Config::getInstance().getAIApplyEditsWithoutAsking(),
        .view = describeView(view)};
    if (includeSelection) {
        context.selection = describeSelection();
        context.midi = magda::buildMidiContext(api, midiClips).toStdString();
        context.drums = describeDrumKit();
    }
    context.mixAnalysis = describeMixAnalysis();
    return context;
}

ChatReply runChat(const ChatRequest& request, const ::llm::CancellationToken& cancellation,
                  const AgentStream& stream, const AgentActivity& activity) {
    auto* host = magda::remote::activeHost();
    auto client = toolCallingClient(magda::role::CHAT);
    if (host == nullptr || client == nullptr)
        return {.text = tr("ai_chat.no_host"), .failed = true};

    const bool localServer =
        magda::Config::getInstance().getAgentLLMConfig(magda::role::CHAT).provider ==
        magda::provider::LOCAL_SERVER;
    magda::agent::ChatToolset toolset(request.context.surface, request.context.onlySurface);

    ChatReply reply;
    reply.client.clientId = kChatClientId;
    reply.client.clientName = "magda-agent";
    reply.client.transport = "in-app";
    reply.client.scopes = magda::agent::agentScopesForOperations(toolset.operations());

    magda::agent::RemoteAgentToolExecutor remote(host->service(), "chat", toolset.operations());
    const auto check = [client = reply.client, &cancellation](const juce::var& steps) {
        const auto problem = onMessageThread(
            [client, steps] {
                auto* active = magda::remote::activeHost();
                return active == nullptr ? tr("ai_chat.no_host")
                                         : active->service().checkEdits(steps, client);
            },
            cancellation);
        return problem.value_or("cancelled");
    };
    magda::agent::ChatEditCollector collector(remote, toolset, check);

    ::llm::agents::RunInput input;
    input.conversation = request.conversation;
    input.userMessage = request.message;
    const auto result =
        runStreamed(magda::agent::chatDefinition(request.context, toolset, localServer), collector,
                    *client, input, cancellation, stream, activity, &toolset);

    reply.completed = result.completed();
    reply.failed = result.reason == ::llm::agents::TerminalReason::ModelError ||
                   result.reason == ::llm::agents::TerminalReason::InvalidModelResponse;
    reply.steps = collector.steps();
    reply.text = result.finalText.trim();
    if (const auto stopped = magda::agent::chatStopMessage(result, localServer);
        stopped.isNotEmpty())
        reply.text = reply.text.isEmpty() ? stopped : reply.text + "\n\n" + stopped;
    return reply;
}

}  // namespace magda::daw::ui
