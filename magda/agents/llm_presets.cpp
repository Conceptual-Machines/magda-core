// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "llm_presets.hpp"

namespace magda {

using AC = Config::AgentLLMConfig;

const std::vector<LLMPreset>& getBuiltInPresets() {
    static const std::vector<LLMPreset> presets = {
        {
            preset::LOCAL_EMBEDDED,
            "Local (Embedded)",
            {
                {role::CHAT, {provider::COMMANDS_ONLY, "", "", ""}},
                {role::COMMAND, {provider::LLAMA_LOCAL, "", "", ""}},
                {role::MUSIC, {provider::LLAMA_LOCAL, "", "", ""}},
                {role::FAUST, {provider::LLAMA_LOCAL, "", "", ""}},
                {role::CHORD, {provider::LLAMA_LOCAL, "", "", ""}},
                {role::CONTROLLER, {provider::LLAMA_LOCAL, "", "", ""}},
            },
        },
        {
            preset::LOCAL_SERVER,
            "Local Server (OpenAI-compatible)",
            {
                // Base URL / model / key are resolved from Config at request
                // time (one server, one model for all roles), so the preset
                // leaves them blank — same pattern as LOCAL_EMBEDDED.
                {role::CHAT, {provider::LOCAL_SERVER, "", "", ""}},
                {role::COMMAND, {provider::LOCAL_SERVER, "", "", ""}},
                {role::MUSIC, {provider::LOCAL_SERVER, "", "", ""}},
                {role::FAUST, {provider::LOCAL_SERVER, "", "", ""}},
                {role::CHORD, {provider::LOCAL_SERVER, "", "", ""}},
                {role::CONTROLLER, {provider::LOCAL_SERVER, "", "", ""}},
            },
        },
        {
            preset::CLOUD_OPENAI,
            "Cloud (OpenAI)",
            {
                {role::CHAT, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::COMMAND, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::MUSIC, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::FAUST, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::CHORD, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::CONTROLLER, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
            },
        },
        {
            preset::CLOUD_ANTHROPIC,
            "Cloud (Anthropic)",
            {
                {role::CHAT, {provider::ANTHROPIC, "", "", model::CLAUDE_SONNET}},
                {role::COMMAND, {provider::ANTHROPIC, "", "", model::CLAUDE_SONNET}},
                {role::MUSIC, {provider::ANTHROPIC, "", "", model::CLAUDE_OPUS}},
                {role::FAUST, {provider::ANTHROPIC, "", "", model::CLAUDE_OPUS}},
                {role::CHORD, {provider::ANTHROPIC, "", "", model::CLAUDE_OPUS}},
                {role::CONTROLLER, {provider::ANTHROPIC, "", "", model::CLAUDE_SONNET}},
            },
        },
        {
            preset::CLOUD_GEMINI,
            "Cloud (Gemini)",
            {
                {role::CHAT, {provider::GEMINI, "", "", model::GEMINI_FLASH}},
                {role::COMMAND, {provider::GEMINI, "", "", model::GEMINI_FLASH}},
                {role::MUSIC, {provider::GEMINI, "", "", model::GEMINI_PRO}},
                {role::FAUST, {provider::GEMINI, "", "", model::GEMINI_PRO}},
                {role::CHORD, {provider::GEMINI, "", "", model::GEMINI_PRO}},
                {role::CONTROLLER, {provider::GEMINI, "", "", model::GEMINI_PRO}},
            },
        },
        {
            preset::CLOUD_DEEPSEEK,
            "Cloud (DeepSeek)",
            {
                {role::CHAT, {provider::DEEPSEEK, "", "", model::DEEPSEEK_CHAT}},
                {role::COMMAND, {provider::DEEPSEEK, "", "", model::DEEPSEEK_CHAT}},
                {role::MUSIC, {provider::DEEPSEEK, "", "", model::DEEPSEEK_REASONER}},
                {role::FAUST, {provider::DEEPSEEK, "", "", model::DEEPSEEK_REASONER}},
                {role::CHORD, {provider::DEEPSEEK, "", "", model::DEEPSEEK_REASONER}},
                {role::CONTROLLER, {provider::DEEPSEEK, "", "", model::DEEPSEEK_CHAT}},
            },
        },
        {
            preset::CLOUD_OPENROUTER,
            "Cloud (OpenRouter)",
            {
                {role::CHAT, {provider::OPENROUTER, "", "", model::LLAMA_70B}},
                {role::COMMAND, {provider::OPENROUTER, "", "", model::LLAMA_70B}},
                {role::MUSIC, {provider::OPENROUTER, "", "", model::LLAMA_70B}},
                {role::FAUST, {provider::OPENROUTER, "", "", model::LLAMA_70B}},
                {role::CHORD, {provider::OPENROUTER, "", "", model::LLAMA_70B}},
                {role::CONTROLLER, {provider::OPENROUTER, "", "", model::LLAMA_70B}},
            },
        },
        {
            preset::HYBRID_SPEED,
            "Hybrid - Optimize for Speed",
            {
                {role::CHAT, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_1_TERRA}},
                {role::COMMAND, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_LUNA}},
                {role::MUSIC, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_1_TERRA}},
                {role::FAUST, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_1_TERRA}},
                {role::CHORD, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_1_TERRA}},
                {role::CONTROLLER, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_1_TERRA}},
            },
        },
        {
            preset::HYBRID_QUALITY,
            "Hybrid - Optimize for Quality",
            {
                {role::CHAT, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::COMMAND, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_1_TERRA}},
                {role::MUSIC, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::FAUST, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::CHORD, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_2_SOL}},
                {role::CONTROLLER, {provider::OPENAI_RESPONSES, "", "", model::GPT_6_1_TERRA}},
            },
        },
    };
    return presets;
}

const LLMPreset* findPreset(const std::string& id) {
    for (const auto& p : getBuiltInPresets())
        if (p.id == id)
            return &p;
    return nullptr;
}

}  // namespace magda
