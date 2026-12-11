// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "skill_bundle.hpp"

namespace magda::agent {

namespace {

constexpr const char* kSkillsFolder = "skills";
constexpr const char* kSkillFile = "SKILL.md";
// The Agent Skills limits on a skill's name and description.
constexpr int kMaxNameLength = 64;
constexpr int kMaxDescriptionLength = 1024;

/// A YAML double-quoted scalar on one line: line breaks become spaces, other control characters
/// escapes.
juce::String yamlQuoted(const juce::String& text) {
    juce::String out = "\"";
    for (auto it = text.getCharPointer(); !it.isEmpty();) {
        const auto c = it.getAndAdvance();
        if (c == '\\' || c == '"')
            out << '\\' << juce::String::charToString(c);
        else if (c == '\r' || c == '\n' || c == '\t')
            out << ' ';
        else if (c < 0x20 || c == 0x7f)
            out << "\\x" << juce::String::toHexString(static_cast<int>(c)).paddedLeft('0', 2);
        else
            out << juce::String::charToString(c);
    }
    return out + "\"";
}

juce::String skillName(const UserAgent& agent) {
    return "magda-" + agent.alias;
}

juce::String skillDescription(const UserAgent& agent) {
    const auto description =
        agent.description.isNotEmpty() ? agent.description : agent.name + " in MAGDA.";
    return agent.name + " for MAGDA. " + description;
}

juce::Result checkSkill(const UserAgent& agent) {
    const auto name = skillName(agent);
    if (name.length() > kMaxNameLength || name.contains("--") || name.endsWith("-"))
        return juce::Result::fail("alias: \"" + agent.alias + "\" makes the skill name \"" + name +
                                  "\", which must be at most 64 characters, without \"--\" or "
                                  "a trailing \"-\"");
    if (skillDescription(agent).length() > kMaxDescriptionLength)
        return juce::Result::fail("description: the skill's description is over 1024 characters");
    return juce::Result::ok();
}

/// Copies @p dir's visible files below @p target, refusing links and a SKILL.md of its own.
juce::Result copyFolder(const juce::File& dir, const juce::File& target, const juce::File& root) {
    for (const auto& child : dir.findChildFiles(
             juce::File::findFilesAndDirectories | juce::File::ignoreHiddenFiles, false)) {
        const auto relative = child.getRelativePathFrom(root);
        if (child.getFileName().startsWith("."))
            continue;
        if (child.isSymbolicLink())
            return juce::Result::fail(relative + ": links are not copied into a skill");
        if (relative == "agent.json" || relative == "prompt.md")
            continue;
        if (relative.equalsIgnoreCase(kSkillFile))
            return juce::Result::fail(relative + ": the skill's SKILL.md is generated");

        const auto destination = target.getChildFile(child.getFileName());
        if (child.isDirectory()) {
            if (!destination.createDirectory())
                return juce::Result::fail("could not create " + destination.getFullPathName());
            if (const auto copied = copyFolder(child, destination, root); copied.failed())
                return copied;
        } else if (!child.copyFileTo(destination)) {
            return juce::Result::fail("could not copy " + child.getFullPathName());
        }
    }
    return juce::Result::ok();
}

juce::Result writeSkills(const std::vector<UserAgentLoad>& loads, const juce::File& outDir) {
    for (const auto& load : loads) {
        const auto& agent = *load.agent;
        const auto skillDir = outDir.getChildFile(kSkillsFolder).getChildFile(skillName(agent));
        if (!skillDir.createDirectory() ||
            !skillDir.getChildFile(kSkillFile)
                 .replaceWithText(skillMarkdown(agent), false, false, "\n"))
            return juce::Result::fail("could not write " + skillDir.getFullPathName());
        if (const auto copied = copyFolder(agent.folder, skillDir, agent.folder); copied.failed())
            return juce::Result::fail(agent.folder.getFileName() + ": " + copied.getErrorMessage());
    }
    return juce::Result::ok();
}

}  // namespace

juce::String mcpToolName(const std::string& operation) {
    // Claude Code keeps only [A-Za-z0-9_-] in a tool's name and writes '_' for the rest.
    return "mcp__magda__" + juce::String(operation).replaceCharacter('.', '_');
}

juce::String skillMarkdown(const UserAgent& agent) {
    juce::StringArray tools;
    for (const auto& operation : agent.tools)
        tools.add(mcpToolName(operation));

    juce::String text;
    text << "---\n"
         << "name: " << skillName(agent) << "\n"
         << "description: " << yamlQuoted(skillDescription(agent)) << "\n"
         << "allowed-tools: " << tools.joinIntoString(" ") << "\n"
         << "---\n\n"
         << agent.prompt.replace("\r\n", "\n") << "\n";
    return text;
}

juce::Result writeSkillBundle(const juce::File& agentsDir, const juce::File& outDir) {
    if (!agentsDir.isDirectory())
        return juce::Result::fail("no agents folder at " + agentsDir.getFullPathName());
    if (outDir.exists() &&
        (!outDir.isDirectory() ||
         outDir.getNumberOfChildFiles(juce::File::findFilesAndDirectories, "*") > 0))
        return juce::Result::fail(outDir.getFullPathName() + " is not an empty folder");

    const auto loads = loadUserAgents(agentsDir);
    if (loads.empty())
        return juce::Result::fail("no agent folders in " + agentsDir.getFullPathName());
    for (const auto& load : loads) {
        if (!load.agent)
            return juce::Result::fail(load.folder.getFileName() + ": " + load.error);
        if (const auto checked = checkSkill(*load.agent); checked.failed())
            return juce::Result::fail(load.folder.getFileName() +
                                      ": agent.json: " + checked.getErrorMessage());
    }

    // Written beside @p outDir and moved in whole, so a failure leaves nothing behind.
    const auto staging =
        outDir.getSiblingFile(outDir.getFileName() + ".partial").getNonexistentSibling(false);
    if (!staging.createDirectory())
        return juce::Result::fail("could not create " + staging.getFullPathName());
    auto written = writeSkills(loads, staging);
    if (written.wasOk() &&
        ((outDir.exists() && !outDir.deleteFile()) || !staging.moveFileTo(outDir)))
        written = juce::Result::fail("could not move the skills into " + outDir.getFullPathName());
    if (written.failed())
        staging.deleteRecursively();
    return written;
}

}  // namespace magda::agent
