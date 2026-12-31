// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <vector>

#include "core/Config.hpp"
#include "core/InspectorSections.hpp"

namespace magda::daw::ui {

/**
 * @brief The tick list of an inspector's sections, on a right-click of a section title or of
 * empty space (#3890).
 *
 * Declare it after the owner's other members and construct it once they are its children.
 */
class InspectorSectionMenu : private juce::MouseListener, private magda::ConfigListener {
  public:
    using Inspector = magda::inspector_sections::Inspector;

    /// @p backgrounds: descendants whose bare area counts as empty space, besides the owner's.
    InspectorSectionMenu(juce::Component& owner, Inspector inspector,
                         std::vector<const juce::Component*> backgrounds);
    ~InspectorSectionMenu() override;

    void setInspector(Inspector inspector);

    /// Fires after a section of the inspector was shown or hidden, here or in another panel.
    std::function<void()> onSectionsChanged;

    juce::PopupMenu build() const;

  private:
    void mouseDown(const juce::MouseEvent& e) override;
    void configChanged() override;
    bool opensOn(const juce::Component& target) const;

    juce::Component& owner_;
    Inspector inspector_;
    std::vector<const juce::Component*> backgrounds_;
    std::vector<magda::inspector_sections::Section> hidden_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(InspectorSectionMenu)
};

}  // namespace magda::daw::ui
