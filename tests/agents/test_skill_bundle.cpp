// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/agents/skill_bundle.hpp"

/// @file Skills for MCP hosts, generated from agent folders (#3448).

using namespace magda::agent;

namespace {

/// A fresh temporary folder, deleted at the end of the test.
struct TempFolder {
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("magda_skill_bundle", "");

    TempFolder() {
        root.createDirectory();
    }
    ~TempFolder() {
        root.deleteRecursively();
    }

    juce::File agent(const juce::String& folder, const juce::String& manifest) const {
        auto dir = root.getChildFile("agents").getChildFile(folder);
        dir.createDirectory();
        dir.getChildFile("agent.json").replaceWithText(manifest);
        dir.getChildFile("prompt.md").replaceWithText("Split the clip.\n");
        return dir;
    }
};

}  // namespace

TEST_CASE("A skill names its tools as the MCP host sees them", "[agents][skills]") {
    CHECK(mcpToolName("clips.split") == "mcp__magda__clips_split");
    CHECK(mcpToolName("engine.masterCapture.start") == "mcp__magda__engine_masterCapture_start");
}

TEST_CASE("A skill's front matter comes from agent.json and its body from prompt.md",
          "[agents][skills]") {
    UserAgent agent;
    agent.alias = "split";
    agent.name = "Splitter";
    agent.description = "Splits a clip at \"every\" bar.";
    agent.tools = {"clips.get", "clips.split"};
    agent.prompt = "Split the clip.";

    CHECK(skillMarkdown(agent) ==
          "---\n"
          "name: magda-split\n"
          "description: \"Splitter for MAGDA. Splits a clip at \\\"every\\\" "
          "bar.\"\n"
          "allowed-tools: mcp__magda__clips_get mcp__magda__clips_split\n"
          "---\n\n"
          "Split the clip.\n");
}

TEST_CASE("Every agent folder MAGDA ships becomes a skill", "[agents][skills]") {
    TempFolder out;
    const auto bundle = out.root.getChildFile("bundle");
    const auto written =
        writeSkillBundle(juce::File(MAGDA_REPO_ROOT).getChildFile("resources/agents"), bundle);
    INFO(written.getErrorMessage());
    REQUIRE(written.wasOk());

    for (const auto* alias : {"vocal", "cleanup", "preset"}) {
        const auto skill =
            bundle.getChildFile("skills").getChildFile(juce::String("magda-") + alias);
        INFO(skill.getFullPathName());
        const auto text = skill.getChildFile("SKILL.md").loadFileAsString();
        CHECK(text.startsWith("---\nname: magda-" + juce::String(alias) + "\n"));
        CHECK(text.contains("allowed-tools: mcp__magda__"));
        CHECK_FALSE(skill.getChildFile("agent.json").exists());
    }
}

TEST_CASE("A skill carries the agent folder's other files, such as scripts", "[agents][skills]") {
    TempFolder temp;
    const auto folder =
        temp.agent("split", R"({"name":"Splitter","alias":"split","tools":["clips.get"]})");
    folder.getChildFile("scripts").createDirectory();
    folder.getChildFile("scripts/onsets.py").replaceWithText("print('onsets')\n");
    folder.getChildFile(".DS_Store").replaceWithText("x");

    const auto bundle = temp.root.getChildFile("bundle");
    REQUIRE(writeSkillBundle(temp.root.getChildFile("agents"), bundle).wasOk());
    const auto skill = bundle.getChildFile("skills/magda-split");
    CHECK(skill.getChildFile("scripts/onsets.py").loadFileAsString() ==
          folder.getChildFile("scripts/onsets.py").loadFileAsString());
    CHECK_FALSE(skill.getChildFile(".DS_Store").exists());
    CHECK_FALSE(skill.getChildFile("prompt.md").exists());
}

TEST_CASE("A folder that does not load stops the bundle before anything is written",
          "[agents][skills]") {
    TempFolder temp;
    temp.agent("good", R"({"name":"Good","alias":"good","tools":["clips.get"]})");
    temp.agent("bad", R"({"name":"Bad","alias":"bad","tools":["clips.nonsense"]})");

    const auto bundle = temp.root.getChildFile("bundle");
    const auto written = writeSkillBundle(temp.root.getChildFile("agents"), bundle);
    CHECK(written.failed());
    CHECK(written.getErrorMessage().startsWith("bad: "));
    CHECK(written.getErrorMessage().contains("clips.nonsense"));
    CHECK_FALSE(bundle.exists());
}

TEST_CASE("The bundle is written only into an empty folder", "[agents][skills]") {
    TempFolder temp;
    temp.agent("good", R"({"name":"Good","alias":"good","tools":["clips.get"]})");
    const auto bundle = temp.root.getChildFile("bundle");
    bundle.createDirectory();
    bundle.getChildFile("keep.txt").replaceWithText("mine");

    CHECK(writeSkillBundle(temp.root.getChildFile("agents"), bundle).failed());
    CHECK(bundle.getChildFile("keep.txt").loadFileAsString() == "mine");
    CHECK_FALSE(bundle.getChildFile("skills").exists());
}

TEST_CASE("An agent folder can't replace the generated SKILL.md", "[agents][skills]") {
    TempFolder temp;
    temp.agent("a-good", R"({"name":"Good","alias":"good","tools":["clips.get"]})");
    const auto folder =
        temp.agent("b-own", R"({"name":"Own","alias":"own","tools":["clips.get"]})");
    folder.getChildFile("skill.md").replaceWithText("mine");

    const auto bundle = temp.root.getChildFile("bundle");
    const auto written = writeSkillBundle(temp.root.getChildFile("agents"), bundle);
    CHECK(written.failed());
    CHECK(written.getErrorMessage().contains("SKILL.md is generated"));
    // The skill written before the failure is gone with the rest.
    CHECK_FALSE(bundle.exists());
    CHECK(temp.root.findChildFiles(juce::File::findDirectories, false, "bundle*").isEmpty());
}

TEST_CASE("Hidden folders stay out of a skill", "[agents][skills]") {
    TempFolder temp;
    const auto folder =
        temp.agent("split", R"({"name":"Splitter","alias":"split","tools":["clips.get"]})");
    folder.getChildFile(".private").createDirectory();
    folder.getChildFile(".private/notes.txt").replaceWithText("x");

    const auto bundle = temp.root.getChildFile("bundle");
    REQUIRE(writeSkillBundle(temp.root.getChildFile("agents"), bundle).wasOk());
    CHECK_FALSE(bundle.getChildFile("skills/magda-split/.private").exists());
}

TEST_CASE("A skill name over 64 characters or with a double hyphen is refused",
          "[agents][skills]") {
    for (const auto* alias :
         {"a-very-long-alias-that-makes-the-skill-name-longer-than-allowed-x", "split--clip"}) {
        INFO(alias);
        TempFolder temp;
        temp.agent("long", juce::String(R"({"name":"Long","alias":")") + alias +
                               R"(","tools":["clips.get"]})");
        const auto written =
            writeSkillBundle(temp.root.getChildFile("agents"), temp.root.getChildFile("bundle"));
        CHECK(written.failed());
        CHECK(written.getErrorMessage().contains("skill name"));
    }
}

TEST_CASE("Control characters in a description stay inside its YAML string", "[agents][skills]") {
    UserAgent agent;
    agent.alias = "bell";
    agent.name = "Bell";
    agent.description = juce::String("Rings\r\nthe") + juce::String::charToString(7) + "bell.";
    agent.tools = {"clips.get"};
    agent.prompt = "Ring.";
    CHECK(skillMarkdown(agent).contains("description: \"Bell for MAGDA. Rings  the\\x07bell.\"\n"));
}
