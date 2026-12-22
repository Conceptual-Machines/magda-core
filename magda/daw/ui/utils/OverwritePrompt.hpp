// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <utility>

#include "core/StringTable.hpp"

namespace magda::daw::ui {

/** @brief @p chosen, moved to @p extension unless it already has it. */
inline juce::File withSaveExtension(const juce::File& chosen, const juce::String& extension) {
    return chosen.hasFileExtension(extension) ? chosen : chosen.withFileExtension(extension);
}

/** @brief Whether writing @p target replaces a file the save dialog did not ask about: it only
 *  checked @p chosen, the path it returned (#3776). */
inline bool replacesUnasked(const juce::File& target, const juce::File& chosen) {
    return target != chosen && target.existsAsFile();
}

/** @brief Asks before a write that loses a file's contents, and runs @p write on a yes. */
inline void askToOverwrite(const juce::String& title, const juce::String& message,
                           std::function<void()> write) {
    juce::AlertWindow::showOkCancelBox(
        juce::AlertWindow::WarningIcon, title, message, tr("dialogs.overwrite"),
        tr("dialogs.cancel"), nullptr,
        juce::ModalCallbackFunction::create([write = std::move(write)](int result) {
            if (result != 0)
                write();
        }));
}

/**
 * @brief Writes to the path a save dialog returned, with @p extension put on it, asking first if
 * that lands on a file the dialog did not ask about.
 *
 * @p write may run after this returns, so it owns what it uses. A cancelled dialog writes nothing.
 */
inline void writeChosenFile(const juce::File& chosen, const juce::String& extension,
                            std::function<void(const juce::File&)> write) {
    if (chosen == juce::File())
        return;
    const auto target = withSaveExtension(chosen, extension);
    if (!replacesUnasked(target, chosen)) {
        write(target);
        return;
    }
    askToOverwrite(tr("dialogs.overwrite_file.title"),
                   tr("dialogs.overwrite_file.body").replace("{0}", target.getFullPathName()),
                   [write = std::move(write), target] { write(target); });
}

}  // namespace magda::daw::ui
