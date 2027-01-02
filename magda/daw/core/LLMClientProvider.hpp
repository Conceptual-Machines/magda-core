// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_llm/juce_llm.h>

#include <functional>
#include <memory>
#include <string>

#include "Config.hpp"

namespace magda {

namespace provider {
inline constexpr const char* OPENAI_CHAT = "openai_chat";
inline constexpr const char* OPENAI_RESPONSES = "openai_responses";
inline constexpr const char* ANTHROPIC = "anthropic";
inline constexpr const char* GEMINI = "gemini";
inline constexpr const char* DEEPSEEK = "deepseek";
inline constexpr const char* OPENROUTER = "openrouter";
inline constexpr const char* LLAMA_LOCAL = "llama_local";
inline constexpr const char* LOCAL_SERVER = "local_server";
// On-device tiny command model (magda/agents/command_model.*). Offline, instant,
// free — no LLM call. Only meaningful for the COMMAND role.
inline constexpr const char* FAST_INFERENCE = "fast_inference";
// The chat has no model of its own: the console takes commands only (#3924). Only for role CHAT.
inline constexpr const char* COMMANDS_ONLY = "commands_only";
}  // namespace provider

inline constexpr const char* DEFAULT_LOCAL_SERVER_URL = "http://localhost:11434/v1";

namespace preset {
inline constexpr const char* LOCAL_EMBEDDED = "local_embedded";
inline constexpr const char* LOCAL_SERVER = "local_server";
inline constexpr const char* CLOUD_OPENAI = "cloud_openai";
inline constexpr const char* CLOUD_ANTHROPIC = "cloud_anthropic";
inline constexpr const char* CLOUD_GEMINI = "cloud_gemini";
inline constexpr const char* CLOUD_DEEPSEEK = "cloud_deepseek";
inline constexpr const char* CLOUD_OPENROUTER = "cloud_openrouter";
inline constexpr const char* HYBRID_SPEED = "hybrid_speed";
inline constexpr const char* HYBRID_QUALITY = "hybrid_quality";
// Sentinel: per-agent provider/model mapping set from the Advanced config
// panel. Not a built-in preset; agent configs are persisted directly.
inline constexpr const char* ADVANCED = "advanced";
}  // namespace preset

namespace model {
// The ids the presets and the key test name. Settings offers every OpenAI and Anthropic model in
// juce-llm's catalog.
inline constexpr const char* GPT_6_2_SOL = "gpt-6.2-sol";
inline constexpr const char* GPT_6_1_TERRA = "gpt-6.1-terra";
inline constexpr const char* GPT_6_LUNA = "gpt-6-luna";
inline constexpr const char* GPT_5_5 = "gpt-5.5";
inline constexpr const char* GPT_5_4 = "gpt-5.4";

inline constexpr const char* CLAUDE_OPUS = "claude-opus-4-8";      // preset default
inline constexpr const char* CLAUDE_SONNET = "claude-sonnet-4-6";  // preset default
inline constexpr const char* CLAUDE_HAIKU = "claude-haiku-4-5-20251001";

// Google Gemini. gemini-2.0-flash was shut down 2026-06-01, so GEMINI_FLASH
// now aliases the 2.5 flash baseline.
inline constexpr const char* GEMINI_3_5_FLASH = "gemini-3.5-flash";
inline constexpr const char* GEMINI_3_1_PRO = "gemini-3.1-pro";
inline constexpr const char* GEMINI_3_1_FLASH = "gemini-3.1-flash";
inline constexpr const char* GEMINI_3_1_FLASH_LITE = "gemini-3.1-flash-lite";
inline constexpr const char* GEMINI_2_5_PRO = "gemini-2.5-pro";
inline constexpr const char* GEMINI_2_5_FLASH = "gemini-2.5-flash";
inline constexpr const char* GEMINI_FLASH = GEMINI_2_5_FLASH;
inline constexpr const char* GEMINI_PRO = GEMINI_2_5_PRO;

// DeepSeek. The legacy deepseek-chat / deepseek-reasoner ids are deprecated
// (2026-07-24); DEEPSEEK_CHAT / DEEPSEEK_REASONER now alias the V4 ids.
inline constexpr const char* DEEPSEEK_V4_FLASH = "deepseek-v4-flash";
inline constexpr const char* DEEPSEEK_V4_PRO = "deepseek-v4-pro";
inline constexpr const char* DEEPSEEK_CHAT = DEEPSEEK_V4_FLASH;
inline constexpr const char* DEEPSEEK_REASONER = DEEPSEEK_V4_PRO;

// OpenRouter (routes to many hosted models; the model field is free-text).
inline constexpr const char* LLAMA_70B = "meta-llama/llama-3.3-70b-instruct";
}  // namespace model

namespace role {
// Agent workload roles. They select an inference configuration; they are not
// themselves tied to a particular model or inference implementation.
inline constexpr const char* CHAT = "chat";  // the AI console's assistant
inline constexpr const char* COMMAND = "command";
inline constexpr const char* MUSIC = "music";
inline constexpr const char* FAUST = "faust";
inline constexpr const char* CHORD = "chord";
inline constexpr const char* CONTROLLER = "controller";
inline constexpr const char* THEME = "theme";
inline constexpr const char* CUSTOM = "custom";  // user agents from the agents folder
}  // namespace role

/**
 * @brief The model to use in place of @p modelId, which is @p modelId itself unless OpenAI shut it
 * down on 2026-12-11. The replacements are the ones on OpenAI's deprecations page.
 */
std::string replacementForShutDownModel(const std::string& modelId);

std::string normalizeOpenAIBaseUrl(std::string url);
llm::Provider providerFromString(const std::string& s);
juce::String defaultBaseUrl(const std::string& providerStr);
llm::ProviderConfig toLLMProviderConfig(const Config::AgentLLMConfig& config,
                                        const std::string& agentName = {});

/** @brief Whether @p providerId reaches a model that can call tools. */
bool providerCallsTools(const std::string& providerId);

/** @brief What the AI console can do with the saved settings (#3924). */
enum class ChatModelState {
    Ready,         ///< A chat model is set up.
    CommandsOnly,  ///< No chat model, but the Command model takes commands.
    NotSetUp       ///< Neither: the console offers the ways to set one up.
};
ChatModelState chatModelState(const Config& config = Config::getInstance());

bool supportsOpenAICFG(const Config::AgentLLMConfig& config);

using LLMClientProvider = std::function<std::unique_ptr<llm::LLMClient>(
    const Config::AgentLLMConfig&, const std::string&)>;
using LLMProviderShutdownHandler = std::function<void()>;

void setLLMClientProvider(LLMClientProvider provider);
void setLLMProviderShutdownHandler(LLMProviderShutdownHandler handler);
std::unique_ptr<llm::LLMClient> createLLMClient(const Config::AgentLLMConfig& config,
                                                const std::string& agentName = {});
void shutdownLLMClientProvider();

}  // namespace magda
