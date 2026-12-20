// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/state/ModeContent.hpp"

// A view mode's corner above the track headers: the buttons it keeps and its own controls (#3610).

using magda::CornerButton;
using magda::ViewMode;

namespace {

class PlainContent final : public magda::ModeContentComponent {};

/** @brief Registers content for Master with the corner set up as given, and removes it. */
struct RegisteredMode {
    explicit RegisteredMode(std::set<CornerButton> hidden, bool hideShortcuts = false,
                            int controlsWidth = 0) {
        magda::ModeContent content;
        content.label = "Compare";
        content.create = [](magda::ModeContentContext&) {
            return std::unique_ptr<magda::ModeContentComponent>(std::make_unique<PlainContent>());
        };
        content.hiddenCornerButtons = std::move(hidden);
        content.hideCornerShortcuts = hideShortcuts;
        if (controlsWidth > 0)
            content.createCornerControls = [controlsWidth] {
                auto component = std::make_unique<juce::Component>();
                component->setSize(controlsWidth, 20);
                return component;
            };
        magda::ModeContentRegistry::getInstance().add(ViewMode::Master, std::move(content));
    }
    ~RegisteredMode() {
        magda::ModeContentRegistry::getInstance().remove(ViewMode::Master);
    }
};

}  // namespace

TEST_CASE("Every corner button shows when no mode hides it", "[view-modes][3610]") {
    RegisteredMode registered({});
    for (auto mode : {ViewMode::Arrange, ViewMode::Master})
        for (auto button : {CornerButton::AddTrack, CornerButton::IO, CornerButton::TrackHeights}) {
            CHECK(magda::cornerButtonShown(mode, button));
            CHECK(magda::cornerShortcutActive(mode, button));
        }
}

TEST_CASE("A mode hides the corner buttons it names while it is current", "[view-modes][3610]") {
    RegisteredMode registered({CornerButton::AddTrack, CornerButton::ShowMaster});
    CHECK_FALSE(magda::cornerButtonShown(ViewMode::Master, CornerButton::AddTrack));
    CHECK_FALSE(magda::cornerButtonShown(ViewMode::Master, CornerButton::ShowMaster));
    CHECK(magda::cornerButtonShown(ViewMode::Master, CornerButton::ZoomToFit));
    // They come back in a mode that keeps them.
    CHECK(magda::cornerButtonShown(ViewMode::Arrange, CornerButton::AddTrack));
}

TEST_CASE("A hidden button's shortcut stays active unless the mode hides it too",
          "[view-modes][3610]") {
    {
        RegisteredMode registered({CornerButton::AddTrack});
        CHECK(magda::cornerShortcutActive(ViewMode::Master, CornerButton::AddTrack));
    }
    RegisteredMode registered({CornerButton::AddTrack}, true);
    CHECK_FALSE(magda::cornerShortcutActive(ViewMode::Master, CornerButton::AddTrack));
    CHECK(magda::cornerShortcutActive(ViewMode::Master, CornerButton::ZoomToFit));
    CHECK(magda::cornerShortcutActive(ViewMode::Arrange, CornerButton::AddTrack));
}

TEST_CASE("A mode's corner controls are made while it is current", "[view-modes][3610]") {
    RegisteredMode registered({}, false, 90);
    magda::ModeCornerSlot slot;

    REQUIRE(slot.update(ViewMode::Master));
    REQUIRE(slot.get() != nullptr);
    CHECK(slot.preferredWidth() == 90);
    slot.get()->setSize(40, 20);  // laid out narrower than it asked for
    CHECK(slot.preferredWidth() == 90);
    CHECK_FALSE(slot.update(ViewMode::Master));

    CHECK(slot.update(ViewMode::Arrange));
    CHECK(slot.get() == nullptr);
    CHECK(slot.preferredWidth() == 0);
}

TEST_CASE("A mode without corner controls adds none", "[view-modes][3610]") {
    RegisteredMode registered({CornerButton::IO});
    magda::ModeCornerSlot slot;
    CHECK_FALSE(slot.update(ViewMode::Master));
    CHECK(slot.get() == nullptr);
}

TEST_CASE("Corner controls cleared on leaving are made again on return", "[view-modes][3610]") {
    RegisteredMode registered({}, false, 90);
    magda::ModeCornerSlot slot;
    REQUIRE(slot.update(ViewMode::Master));
    const juce::Component::SafePointer<juce::Component> first = slot.get();

    CHECK(slot.clear());
    CHECK(first == nullptr);
    CHECK_FALSE(slot.clear());
    CHECK(slot.update(ViewMode::Master));
    CHECK(slot.get() != nullptr);
}

TEST_CASE("Corner controls follow their mode's registration", "[view-modes][3610]") {
    magda::ModeCornerSlot slot;
    {
        RegisteredMode registered({}, false, 90);
        REQUIRE(slot.update(ViewMode::Master));
        RegisteredMode again({}, false, 60);
        CHECK(slot.update(ViewMode::Master));
        CHECK(slot.preferredWidth() == 60);
    }
    CHECK(slot.update(ViewMode::Master));
    CHECK(slot.get() == nullptr);
}
