// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/state/ModeContent.hpp"

// A registered view mode's section of the inspector (#3592, #3602).

using magda::ViewMode;

namespace {

class PlainContent final : public magda::ModeContentComponent {};

/** @brief Registers content for Master, with an inspector section when asked, and removes it. */
struct RegisteredMode {
    explicit RegisteredMode(bool section, bool replaces = false,
                            magda::InspectorPlacement placement = {}) {
        magda::ModeContent content;
        content.label = "Compare";
        content.create = [](magda::ModeContentContext&) {
            return std::unique_ptr<magda::ModeContentComponent>(std::make_unique<PlainContent>());
        };
        if (section)
            content.createInspector = [] {
                auto component = std::make_unique<juce::Component>();
                component->setSize(10, 120);
                return component;
            };
        content.inspectorReplacesSelection = replaces;
        content.inspectorPlacement = placement;
        magda::ModeContentRegistry::getInstance().add(ViewMode::Master, std::move(content));
    }
    ~RegisteredMode() {
        magda::ModeContentRegistry::getInstance().remove(ViewMode::Master);
    }
};

}  // namespace

TEST_CASE("A mode's inspector section is made while the mode is current", "[view-modes][3592]") {
    RegisteredMode registered(true, true);
    magda::ModeInspectorSlot slot;

    REQUIRE(slot.update(ViewMode::Master));
    REQUIRE(slot.get() != nullptr);
    CHECK(slot.get()->getHeight() == 120);
    CHECK(slot.replacesSelection());
    CHECK_FALSE(slot.update(ViewMode::Master));

    CHECK(slot.update(ViewMode::Arrange));
    CHECK(slot.get() == nullptr);
    CHECK_FALSE(slot.replacesSelection());
}

TEST_CASE("A mode without an inspector section adds none", "[view-modes][3592]") {
    RegisteredMode registered(false);
    magda::ModeInspectorSlot slot;
    CHECK_FALSE(slot.update(ViewMode::Master));
    CHECK(slot.get() == nullptr);
}

TEST_CASE("A removed mode drops its inspector section", "[view-modes][3592]") {
    magda::ModeInspectorSlot slot;
    {
        RegisteredMode registered(true);
        REQUIRE(slot.update(ViewMode::Master));
    }
    CHECK(slot.update(ViewMode::Master));
    CHECK(slot.get() == nullptr);
}

TEST_CASE("A mode registered again under its own name rebuilds its section", "[view-modes][3592]") {
    RegisteredMode first(true);
    magda::ModeInspectorSlot slot;
    REQUIRE(slot.update(ViewMode::Master));
    const juce::Component::SafePointer<juce::Component> before = slot.get();

    RegisteredMode again(true, true);
    CHECK(slot.update(ViewMode::Master));
    CHECK(slot.get() != nullptr);
    CHECK(before == nullptr);
    CHECK(slot.replacesSelection());
}

TEST_CASE("A mode's section sits above the selection's inspector unless placed below",
          "[view-modes][3602]") {
    magda::ModeInspectorSlot slot;
    {
        RegisteredMode registered(true);
        REQUIRE(slot.update(ViewMode::Master));
        CHECK(slot.placement() == magda::InspectorPlacement::AboveSelection);
    }
    RegisteredMode below(true, false, magda::InspectorPlacement::BelowSelection);
    REQUIRE(slot.update(ViewMode::Master));
    CHECK(slot.placement() == magda::InspectorPlacement::BelowSelection);
    CHECK_FALSE(slot.replacesSelection());

    // Leaving the mode leaves the selection's inspector filling the view again.
    REQUIRE(slot.update(ViewMode::Arrange));
    CHECK(slot.placement() == magda::InspectorPlacement::AboveSelection);
}

TEST_CASE("Above, the inspector fills the view under the section", "[view-modes][3602]") {
    const auto stack =
        magda::stackInspector(magda::InspectorPlacement::AboveSelection, true, 200, 500, 120, 300);
    CHECK(stack.section == juce::Rectangle<int>(0, 0, 200, 120));
    CHECK(stack.inspector == juce::Rectangle<int>(0, 120, 200, 380));
    CHECK(stack.height == 500);
}

TEST_CASE("Below, the section follows the inspector at its preferred height",
          "[view-modes][3602]") {
    const auto stack =
        magda::stackInspector(magda::InspectorPlacement::BelowSelection, true, 200, 500, 120, 300);
    CHECK(stack.inspector == juce::Rectangle<int>(0, 0, 200, 300));
    CHECK(stack.section == juce::Rectangle<int>(0, 300, 200, 120));
    CHECK(stack.height == 500);

    // Taller than the view, the stack scrolls as one.
    const auto tall =
        magda::stackInspector(magda::InspectorPlacement::BelowSelection, true, 200, 350, 120, 300);
    CHECK(tall.height == 420);
    CHECK(tall.section.getBottom() == 420);
}

TEST_CASE("Below with no selection, the section sits at the top", "[view-modes][3602]") {
    const auto stack =
        magda::stackInspector(magda::InspectorPlacement::BelowSelection, false, 200, 500, 120, 300);
    CHECK(stack.section == juce::Rectangle<int>(0, 0, 200, 120));
    CHECK(stack.inspector.isEmpty());
}
