// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/ui/state/ModeContent.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"

using magda::ViewMode;

namespace {

class RowContent final : public magda::ModeContentComponent {
  public:
    void setRowHeight(int height) override {
        heights.push_back(height);
    }
    std::vector<int> heights;
};

class PlainContent final : public magda::ModeContentComponent {};

/** @brief Registers content for Master and takes it away again. */
struct RegisteredContent {
    RowContent* made = nullptr;

    RegisteredContent() {
        magda::ModeContent content;
        content.label = "Test";
        content.create = [this](magda::ModeContentContext&) {
            auto component = std::make_unique<RowContent>();
            made = component.get();
            return std::unique_ptr<magda::ModeContentComponent>(std::move(component));
        };
        magda::ModeContentRegistry::getInstance().add(ViewMode::Master, std::move(content));
    }
    ~RegisteredContent() {
        magda::ModeContentRegistry::getInstance().remove(ViewMode::Master);
    }
};

}  // namespace

TEST_CASE("A track height preset reaches the mode content", "[view-modes][3567]") {
    RegisteredContent registered;
    magda::TimelineController timeline;
    magda::ModeContentContext context{timeline};
    magda::ModeContentSlot slot;

    REQUIRE(slot.update(ViewMode::Master, context));
    REQUIRE(slot.get() == registered.made);

    const auto& config = magda::Config::getInstance();
    for (int height : {config.getCompactTrackHeight(), config.getMediumTrackHeight(),
                       config.getLargeTrackHeight()})
        slot.setRowHeight(height);

    CHECK(registered.made->heights == std::vector<int>{config.getCompactTrackHeight(),
                                                       config.getMediumTrackHeight(),
                                                       config.getLargeTrackHeight()});
}

TEST_CASE("A mode without content takes no row height", "[view-modes][3567]") {
    RegisteredContent registered;
    magda::TimelineController timeline;
    magda::ModeContentContext context{timeline};
    magda::ModeContentSlot slot;

    REQUIRE(slot.update(ViewMode::Master, context));
    CHECK_FALSE(slot.update(ViewMode::Arrange, context));
    CHECK(slot.get() == nullptr);
    slot.setRowHeight(80);
}

TEST_CASE("Content that keeps no rows ignores a row height", "[view-modes][3567]") {
    magda::ModeContent content;
    content.label = "Plain";
    content.create = [](magda::ModeContentContext&) {
        return std::unique_ptr<magda::ModeContentComponent>(std::make_unique<PlainContent>());
    };
    magda::ModeContentRegistry::getInstance().add(ViewMode::Master, std::move(content));

    magda::TimelineController timeline;
    magda::ModeContentContext context{timeline};
    magda::ModeContentSlot slot;
    REQUIRE(slot.update(ViewMode::Master, context));
    slot.setRowHeight(80);
    CHECK(slot.get() != nullptr);

    magda::ModeContentRegistry::getInstance().remove(ViewMode::Master);
    CHECK_FALSE(slot.update(ViewMode::Master, context));
    CHECK(slot.get() == nullptr);
}
