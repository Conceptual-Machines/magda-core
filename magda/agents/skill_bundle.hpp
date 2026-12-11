// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file skill_bundle.hpp
 * @brief Skills for MCP hosts, generated from agent folders (#3448).
 */

#pragma once

#include <juce_core/juce_core.h>

#include "user_agents.hpp"

namespace magda::agent {

/** @brief The MCP host's name for @p operation, such as `mcp__magda__clips_split`. */
juce::String mcpToolName(const std::string& operation);

/** @brief The `SKILL.md` for @p agent: front matter, then its prompt. */
juce::String skillMarkdown(const UserAgent& agent);

/**
 * @brief Write `skills/magda-<alias>/` into @p outDir for every agent folder in @p agentsDir.
 *
 * Each skill holds its `SKILL.md` and every other file of the folder, such as scripts.
 * Fails without writing if any folder does not load, or if @p outDir is not empty.
 */
juce::Result writeSkillBundle(const juce::File& agentsDir, const juce::File& outDir);

}  // namespace magda::agent
