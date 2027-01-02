// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/agents/llm_presets.hpp"
#include "magda/daw/core/LLMClientProvider.hpp"

using magda::Config;

namespace {

Config::AgentLLMConfig anthropic(const std::string& model) {
    Config::AgentLLMConfig config;
    config.provider = magda::provider::ANTHROPIC;
    config.model = model;
    config.apiKey = "test";
    return config;
}

}  // namespace

TEST_CASE("Claude Haiku 5.5 is asked for by its own id", "[agents][llm-provider]") {
    CHECK(magda::toLLMProviderConfig(anthropic("claude-haiku-5-5")).model == "claude-haiku-5-5");
    CHECK(magda::toLLMProviderConfig(anthropic("claude-haiku-4-5")).model ==
          "claude-haiku-4-5-20251001");
}

TEST_CASE("A GPT-6 model is called as a reasoning model, with grammars", "[agents][llm-provider]") {
    Config::AgentLLMConfig config;
    config.provider = magda::provider::OPENAI_RESPONSES;
    config.model = "gpt-6.3-astra";
    config.apiKey = "test";
    const auto request = magda::toLLMProviderConfig(config);
    CHECK(request.noTemperature);
    CHECK(request.reasoningEffort == "low");
    CHECK(magda::supportsOpenAICFG(config));
}

TEST_CASE("OpenAI and Anthropic presets name current models", "[agents][llm-provider]") {
    for (const auto& preset : magda::getBuiltInPresets())
        for (const auto& [role, config] : preset.agents) {
            if (config.provider != magda::provider::OPENAI_RESPONSES &&
                config.provider != magda::provider::ANTHROPIC)
                continue;
            INFO(preset.id << " " << role << " " << config.model);
            const auto* found = llm::findModel(config.model);
            REQUIRE(found != nullptr);
            CHECK_FALSE(found->legacy);
        }
}

TEST_CASE("Saved settings move off a model that OpenAI shut down", "[config][llm-provider]") {
    auto& config = Config::getInstance();
    const auto before = config.getAgentLLMConfig(magda::role::MUSIC);
    const auto reloaded = [&](const char* provider, const char* baseUrl, const char* model) {
        config.setAgentLLMConfig(
            magda::role::MUSIC,
            {.provider = provider, .baseUrl = baseUrl, .apiKey = {}, .model = model});
        config.save();
        config.load();
        return config.getAgentLLMConfig(magda::role::MUSIC).model;
    };
    const auto* openai = magda::provider::OPENAI_RESPONSES;
    CHECK(reloaded(openai, "", "gpt-5") == "gpt-6.2-sol");
    CHECK(reloaded(magda::provider::OPENAI_CHAT, "", "gpt-5") == "gpt-6.2-sol");
    CHECK(reloaded(openai, "", "gpt-5-mini") == "gpt-6.1-terra");
    CHECK(reloaded(openai, "", "gpt-5-nano") == "gpt-6-luna");
    CHECK(reloaded(openai, "", "o3") == "gpt-6.2-sol");
    CHECK(reloaded(openai, "", "gpt-5.4") == "gpt-5.4");
    CHECK(reloaded(openai, "https://models.example.com/v1", "gpt-5") == "gpt-5");
    CHECK(reloaded(magda::provider::OPENROUTER, "", "gpt-5") == "gpt-5");

    config.setAgentLLMConfig(magda::role::MUSIC, before);
    config.save();
}

TEST_CASE("The tool loop asks a model that always thinks for its thinking summary",
          "[agents][llm-provider]") {
    CHECK(magda::toLLMProviderConfig(anthropic("claude-fable-5"), "tool-loop").thinkingDisplay ==
          "summarized");
    CHECK(magda::toLLMProviderConfig(anthropic("claude-opus-5-5"), "tool-loop").thinkingDisplay ==
          "summarized");
    CHECK(magda::toLLMProviderConfig(anthropic("claude-opus-4-8"), "tool-loop")
              .thinkingDisplay.isEmpty());
    CHECK(
        magda::toLLMProviderConfig(anthropic("claude-fable-5"), "chord").thinkingDisplay.isEmpty());
}
