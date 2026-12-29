// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file LaunchCommand.hpp
 * @brief What the system asked the app to open, at launch or while running (#3849).
 */
#pragma once

#include <juce_core/juce_core.h>

namespace magda {

/** @brief The magda:// link in @p commandLine, or empty when it carries none. */
juce::String linkFromCommandLine(const juce::String& commandLine);

/**
 * @brief The existing .mgd file in @p commandLine, or an invalid File.
 *
 * Takes a path or a file:// URL: a Linux desktop entry that accepts links gets files as URLs.
 */
juce::File projectFileFromCommandLine(const juce::String& commandLine);

/** @brief @p link up to its path name; the rest may hold a sign-in code or a password. */
juce::String linkForLog(const juce::String& link);

/** @brief @p commandLine with any link cut by linkForLog(). */
juce::String commandLineForLog(const juce::String& commandLine);

/** @brief Lets the running instance raise its window for this second launch. Windows only. */
void allowRunningInstanceToTakeFocus();

}  // namespace magda
