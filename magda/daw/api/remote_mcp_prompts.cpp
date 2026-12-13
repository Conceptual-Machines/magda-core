// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_mcp_prompts.hpp"

#include <mutex>

namespace magda::remote {
namespace {

std::mutex& lock() {
    static std::mutex mutex;
    return mutex;
}

McpPromptSource& installed() {
    static McpPromptSource source;
    return source;
}

}  // namespace

void setMcpPromptSource(McpPromptSource source) {
    const std::scoped_lock guard(lock());
    installed() = std::move(source);
}

McpPromptSource mcpPromptSource() {
    const std::scoped_lock guard(lock());
    return installed();
}

juce::String promptsFingerprint(const std::vector<McpPrompt>& prompts) {
    // Length-prefixed, so two different lists can't serialize the same way.
    juce::String out;
    for (const auto& prompt : prompts)
        for (const auto& field :
             {prompt.name, prompt.title, prompt.description, promptMessageText(prompt)})
            out << field.length() << ':' << field;
    return out;
}

juce::String promptMessageText(const McpPrompt& prompt) {
    auto text = prompt.text.trimEnd();
    if (prompt.operations.empty())
        return text;
    juce::StringArray tools;
    for (const auto& operation : prompt.operations)
        tools.add("- " + operation);
    return text + "\n\nMAGDA tools this recipe uses:\n" + tools.joinIntoString("\n");
}

}  // namespace magda::remote
