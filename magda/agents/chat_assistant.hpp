// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_agents/juce_agents.h>

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../daw/core/ConsoleRouting.hpp"

namespace magda::agent {

/**
 * @brief The tools of the AI console's chat, and which of them the model is sent (#3925).
 *
 * All of them would be about 17,000 tokens in each request, so a request carries the reading
 * tools and those of one surface, and the model asks for another surface's with `load_tools`.
 */
class ChatToolset {
  public:
    /// The tool the model loads a surface's tools with. Not an operation.
    static constexpr const char* kLoadTools = "load_tools";

    /** @param onlySurface `/agent <surface>`: nothing outside @p surface can be loaded or called.
     */
    ChatToolset(AgentSurfaceId surface, bool onlySurface);

    /// Every tool the run may call, sent or not.
    const std::vector<llm::agents::Tool>& all() const {
        return tools_;
    }
    std::vector<std::string> operations() const;
    std::vector<llm::agents::Tool> sent() const;

    /** @brief Sends @p area's tools from now on; nullopt when there is no such area. */
    std::optional<std::vector<juce::String>> load(const juce::String& area);
    juce::StringArray areas() const;

  private:
    void include(const std::vector<std::string>& operations);

    bool onlySurface_;
    std::vector<llm::agents::Tool> tools_;
    std::set<juce::String> sent_;
};

/**
 * @brief A tool's input schema in the subset every provider takes.
 *
 * Unions become one object with the fields of each, and bounds and references to null go. The
 * Remote API still checks a call against the operation's own schema.
 */
juce::var simplifiedToolSchema(const juce::var& schema);

/** @brief Passes requests on with the toolset's sent tools in place of the agent's whole list. */
class ChatToolsModel : public llm::agents::Model {
  public:
    ChatToolsModel(llm::agents::Model& inner, const ChatToolset& toolset)
        : inner_(inner), toolset_(toolset) {}

    llm::agents::ModelResult generate(const llm::agents::ModelRequest& request,
                                      const llm::CancellationToken& cancellation) override;

  private:
    llm::agents::Model& inner_;
    const ChatToolset& toolset_;
};

/**
 * @brief Runs the chat's reads at once and collects its edits for one preview card (#3927).
 *
 * Playback, selection, views and measuring change nothing in the project's content, so they run
 * at once too. An edit answers with placeholder ids for what it creates, which a later edit may
 * use: they become references to the earlier step.
 */
class ChatEditCollector : public llm::agents::ToolExecutor {
  public:
    /// Why the steps so far can't be applied, or empty. Called on the run's thread.
    using CheckSteps = std::function<juce::String(const juce::var& steps)>;

    ChatEditCollector(llm::agents::ToolExecutor& remote, ChatToolset& toolset, CheckSteps check);

    llm::agents::ToolOutcome execute(const llm::agents::ToolCallRequest& request,
                                     const llm::CancellationToken& cancellation) override;

    /// The edits so far, as `{method, params}` steps.
    const juce::Array<juce::var>& steps() const {
        return steps_;
    }

    /** @brief Whether @p operation runs at once rather than waiting on the card. */
    static bool runsAtOnce(const juce::String& operation);

  private:
    llm::agents::ToolOutcome loadTools(const juce::var& arguments);
    llm::agents::ToolOutcome collect(const llm::agents::ToolCallRequest& request);
    /// @p outcome of a read with the collected edits named, which the project does not show yet.
    llm::agents::ToolOutcome withCollected(llm::agents::ToolOutcome outcome) const;
    juce::var createdBy(const juce::String& method, const juce::var& arguments);
    juce::var placeholder(const char* field);
    juce::var withReferences(const juce::var& value) const;
    bool namesPlaceholder(const juce::var& value) const;

    llm::agents::ToolExecutor& remote_;
    ChatToolset& toolset_;
    CheckSteps check_;
    juce::Array<juce::var> steps_;
    std::map<int, juce::String> placeholders_;
};

/** @brief What the chat is told about the app around a request. Empty parts are left out. */
struct ChatContext {
    AgentSurfaceId surface = AgentSurfaceId::Arrangement;
    bool onlySurface = false;
    bool appliesEdits = false;  ///< The user's setting: no card, edits are made at once.
    std::string view{};
    std::string selection{};
    std::string midi{};
    std::string drums{};
    std::string mixAnalysis{};
    std::string lastCard{};  ///< How the chat's last card ended, or what the waiting one holds.
};

juce::String chatSystemPrompt(const ChatContext& context);
llm::agents::AgentDefinition chatDefinition(const ChatContext& context, const ChatToolset& toolset,
                                            bool localServer);

/** @brief Why a run stopped short, for the user; empty when it completed. */
juce::String chatStopMessage(const llm::agents::RunResult& result, bool localServer);

/** @brief Whether a model error says the model can't take tool calls. */
bool refusesTools(const juce::String& error);

}  // namespace magda::agent
