// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file remote_mcp_prompts.hpp
 * @brief The agent folders the MCP endpoint serves as prompts (#3447).
 *
 * The app installs the source at startup: agent folders load in magda_agents, which depends on
 * this library.
 */

#pragma once

#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace magda::remote {

/** @brief One agent folder as an MCP prompt. */
struct McpPrompt {
    juce::String name;  ///< The agent's alias.
    juce::String title;
    juce::String description;
    juce::String text;  ///< prompt.md
    std::vector<juce::String> operations;
};

/// The agents that load now; called on server threads, so it must be thread-safe.
using McpPromptSource = std::function<std::vector<McpPrompt>()>;

/** @brief Install @p source before the remote API starts; an empty one removes it. */
void setMcpPromptSource(McpPromptSource source);

/** @brief The installed source, or an empty function. */
McpPromptSource mcpPromptSource();

/** @brief @p prompts serialized, so two lists compare equal only when a client sees no difference.
 */
juce::String promptsFingerprint(const std::vector<McpPrompt>& prompts);

/** @brief The `prompts/get` message text: the prompt, then the operations the agent lists. */
juce::String promptMessageText(const McpPrompt& prompt);

}  // namespace magda::remote
