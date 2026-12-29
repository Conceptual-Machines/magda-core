// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "LaunchCommand.hpp"

#if JUCE_WINDOWS
    #include <windows.h>
#endif

namespace magda {

namespace {

constexpr const char* kLinkPrefix = "magda://";

/** @brief The single argument the system passes, without quotes or padding. */
juce::String argumentOf(const juce::String& commandLine) {
    return commandLine.trim().unquoted().trim();
}

}  // namespace

juce::String linkFromCommandLine(const juce::String& commandLine) {
    const auto argument = argumentOf(commandLine);
    return argument.startsWithIgnoreCase(kLinkPrefix) ? argument : juce::String();
}

juce::File projectFileFromCommandLine(const juce::String& commandLine) {
    const auto argument = argumentOf(commandLine);
    if (argument.isEmpty() || linkFromCommandLine(commandLine).isNotEmpty())
        return {};
    const auto file = argument.startsWithIgnoreCase("file://") ? juce::URL(argument).getLocalFile()
                                                               : juce::File(argument);
    return file.existsAsFile() && file.hasFileExtension("mgd") ? file : juce::File();
}

juce::String linkForLog(const juce::String& link) {
    const auto rest = link.fromFirstOccurrenceOf("://", false, false);
    const auto path = rest.initialSectionNotContaining("/?#@:");
    return kLinkPrefix + path + (path.length() < rest.length() ? "/..." : "");
}

juce::String commandLineForLog(const juce::String& commandLine) {
    const auto link = linkFromCommandLine(commandLine);
    return link.isEmpty() ? commandLine : linkForLog(link);
}

void allowRunningInstanceToTakeFocus() {
#if JUCE_WINDOWS
    // Windows lets only the process the user just started hand over the foreground.
    AllowSetForegroundWindow(ASFW_ANY);
#endif
}

}  // namespace magda
