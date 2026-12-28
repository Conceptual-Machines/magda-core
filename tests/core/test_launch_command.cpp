// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/LaunchCommand.hpp"

using namespace magda;

TEST_CASE("A command line's link is found, quoted or not", "[launch]") {
    CHECK(linkFromCommandLine("magda://share/1") == "magda://share/1");
    CHECK(linkFromCommandLine("\"magda://share/1\" ") == "magda://share/1");
    CHECK(linkFromCommandLine("MAGDA://share/1") == "MAGDA://share/1");
    CHECK(linkFromCommandLine("").isEmpty());
    CHECK(linkFromCommandLine("/tmp/song.mgd").isEmpty());
    CHECK(linkFromCommandLine("https://example.com/?u=magda://share").isEmpty());
}

TEST_CASE("A command line's project is a path or a file URL", "[launch]") {
    const juce::TemporaryFile temp("launch command.mgd");
    const auto file = temp.getFile();
    REQUIRE(file.create());

    CHECK(projectFileFromCommandLine(file.getFullPathName().quoted()) == file);
    CHECK(projectFileFromCommandLine(juce::URL(file).toString(false)) == file);
    CHECK(projectFileFromCommandLine("magda://share/song.mgd") == juce::File());
    CHECK(projectFileFromCommandLine("") == juce::File());

    REQUIRE(file.deleteFile());
    CHECK(projectFileFromCommandLine(file.getFullPathName().quoted()) == juce::File());
}

TEST_CASE("The log keeps a link's path name and nothing after it", "[launch]") {
    CHECK(commandLineForLog("\"magda://account/callback?code=secret\"") == "magda://account/...");
    CHECK(commandLineForLog("magda://account?code=secret") == "magda://account/...");
    CHECK(commandLineForLog("magda://account#secret") == "magda://account/...");
    CHECK(commandLineForLog("magda://me:secret@account/x") == "magda://me/...");
    CHECK(commandLineForLog("magda://account") == "magda://account");
    CHECK(commandLineForLog("/tmp/song.mgd") == "/tmp/song.mgd");
}
