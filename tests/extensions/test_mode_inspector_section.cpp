// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/state/ModeContent.hpp"

// A registered view mode's section of the inspector (#3592).

using magda::ViewMode;

namespace {

class PlainContent final : public magda::ModeContentComponent {};

/** @brief Registers content for Master, with an inspector section when asked, and removes it. */
struct RegisteredMode {
    explicit RegisteredMode(bool section, bool replaces = false) {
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
