// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_agents/juce_agents.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "../../../../agents/chat_assistant.hpp"
#include "../../../../agents/user_agents.hpp"
#include "../../../api/remote_api.hpp"
#include "../../../core/ClipTypes.hpp"
#include "../../../core/ViewModeState.hpp"

namespace magda {
class MagdaApi;
}

namespace magda::daw::ui {

/// Text for the console as it arrives; false stops the model's reply.
using AgentStream = std::function<bool(const juce::String&)>;
/// What a run is doing now, shown beside the console's spinner; empty when it is done.
using AgentActivity = std::function<void(const juce::String&)>;

/// The chat's identity on the proposal board, which its new card replaces its old one by.
inline constexpr const char* kChatClientId = "agent:chat";

/**
 * @brief Runs the user agent @p message is addressed to (#3443).
 * @return Its reply, or nullopt when no agent folder claims the alias.
 */
std::optional<std::string> runUserAgent(const std::string& message,
                                        const std::string& priorConversation,
                                        const ::llm::CancellationToken& cancellation,
                                        const AgentStream& stream, const AgentActivity& activity,
                                        magda::agent::AgentFollowUp& followUp);

/** @brief One message to the chat, with what it is told about the app (#3925). */
struct ChatRequest {
    magda::agent::ChatContext context;
    juce::String message;
    ::llm::Conversation conversation;  ///< The chat so far, as text.
};

/** @brief The chat's answer, and the edits that wait for the user (#3927). */
struct ChatReply {
    juce::String text;
    bool failed = false;     ///< The model gave no usable answer.
    bool completed = false;  ///< False when a limit stopped the run, so steps may be partial.
    juce::Array<juce::var> steps{};
    magda::remote::RequestContext client{};  ///< Whom the steps are proposed and applied as.
};

/** @brief Whether the chat has a model that can answer. Otherwise the console takes commands. */
bool chatIsReady();

/** @brief Reads the app around a message. Message thread. */
magda::agent::ChatContext gatherChatContext(magda::MagdaApi& api, magda::AgentSurfaceId surface,
                                            bool onlySurface, magda::ViewMode view,
                                            bool includeSelection,
                                            const std::vector<magda::ClipId>& midiClips);

/** @brief Runs one chat message to its end. Off the message thread. */
ChatReply runChat(const ChatRequest& request, const ::llm::CancellationToken& cancellation,
                  const AgentStream& stream, const AgentActivity& activity);

}  // namespace magda::daw::ui
