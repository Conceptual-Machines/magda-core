// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace magda::daw::ui {

/** @brief The menu item that calls choosePresetFile(). */
constexpr const char* kLoadPresetFileItem = "Load Preset File...";

/**
 * @brief Asks for a .mps file, starting in @p folder (#3794).
 *
 * @p onChosen can run after the component that asked is gone. A cancelled dialog never calls it.
 */
inline void choosePresetFile(const juce::String& title, const juce::File& folder,
                             std::function<void(const juce::File&)> onChosen) {
    auto chooser = std::make_shared<juce::FileChooser>(title, folder, "*.mps");
    // The callback holds the chooser: JUCE needs it alive until the dialog closes.
    chooser->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [chooser, onChosen = std::move(onChosen)](const juce::FileChooser& closed) {
            if (const auto file = closed.getResult(); file != juce::File())
                onChosen(file);
        });
}

}  // namespace magda::daw::ui
