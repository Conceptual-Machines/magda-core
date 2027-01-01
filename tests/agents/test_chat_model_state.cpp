// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/agents/llm_presets.hpp"
#include "magda/daw/core/LLMClientProvider.hpp"

using namespace magda;

namespace {

Config::AgentLLMConfig served(const char* provider, const char* name = "", const char* key = "") {
    return {.provider = provider, .baseUrl = {}, .apiKey = key, .model = name};
}

/** @brief Settings saved before the chat had a model of its own (#3924). */
struct SavedSettings {
    std::string preset;
    Config::AgentLLMConfig command;
    Config::AgentLLMConfig music;
    std::string modelFile{};
};

/** @brief Puts back the settings a case changes. */
struct RestoredConfig {
    Config& config = Config::getInstance();
    std::string preset = config.getAIPreset();
    Config::AgentLLMConfig command = config.getAgentLLMConfig(role::COMMAND);
    Config::AgentLLMConfig music = config.getAgentLLMConfig(role::MUSIC);
    std::string modelFile = config.getLocalModelPath();

    ~RestoredConfig() {
        config.setAIPreset(preset);
        config.setAgentLLMConfig(role::COMMAND, command);
        config.setAgentLLMConfig(role::MUSIC, music);
        config.setLocalModelPath(modelFile);
    }
};

}  // namespace

TEST_CASE("Saved settings without a chat model take one that is already chosen", "[config][chat]") {
    const RestoredConfig restored;
    auto& config = restored.config;
    const auto chatOf = [&](const SavedSettings& settings) {
        config.setAIPreset(settings.preset);
        config.setAgentLLMConfig(role::COMMAND, settings.command);
        config.setAgentLLMConfig(role::MUSIC, settings.music);
        config.setLocalModelPath(settings.modelFile);
        return config.getAgentLLMConfig(role::CHAT);
    };
    const auto embedded = served(provider::LLAMA_LOCAL);
    const auto cloud = served(provider::ANTHROPIC, "claude-sonnet-4-6", "key");

    SECTION("a cloud provider") {
        CHECK(chatOf({preset::CLOUD_ANTHROPIC, cloud, cloud}).provider == provider::ANTHROPIC);
        CHECK(chatModelState(config) == ChatModelState::Ready);
    }
    SECTION("Hybrid set to Cost chats on the cloud provider") {
        CHECK(chatOf({preset::HYBRID_SPEED, embedded, cloud}).provider == provider::ANTHROPIC);
        CHECK(chatModelState(config) == ChatModelState::Ready);
    }
    SECTION("an advanced setup never moves to a provider Command does not use") {
        CHECK(chatOf({preset::ADVANCED, embedded, cloud, "/models/magda.gguf"}).provider ==
              provider::COMMANDS_ONLY);
        CHECK(chatModelState(config) == ChatModelState::CommandsOnly);
    }
    SECTION("the embedded model keeps its commands") {
        CHECK(chatOf({preset::LOCAL_EMBEDDED, embedded, embedded, "/models/magda.gguf"}).provider ==
              provider::COMMANDS_ONLY);
        CHECK(chatModelState(config) == ChatModelState::CommandsOnly);
    }
    SECTION("the embedded model without a file is no model") {
        chatOf({preset::LOCAL_EMBEDDED, embedded, embedded});
        CHECK(chatModelState(config) == ChatModelState::NotSetUp);
    }
    SECTION("Fast Inference keeps its commands") {
        chatOf({preset::ADVANCED, served(provider::FAST_INFERENCE), embedded});
        CHECK(chatModelState(config) == ChatModelState::CommandsOnly);
    }
}

TEST_CASE("Each preset gives the chat a model that can call tools, or commands only",
          "[config][chat]") {
    for (const auto& preset : getBuiltInPresets()) {
        INFO(preset.id);
        const auto chat = preset.agents.find(role::CHAT);
        REQUIRE(chat != preset.agents.end());
        CHECK(providerCallsTools(chat->second.provider) == (preset.id != preset::LOCAL_EMBEDDED));
    }
}
