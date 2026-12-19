// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <memory>

#include "magda/daw/core/UndoManager.hpp"

namespace {

class NamedCommand : public magda::UndoableCommand {
  public:
    explicit NamedCommand(juce::String name) : name_(std::move(name)) {}
    void execute() override {}
    void undo() override {}
    juce::String getDescription() const override {
        return name_;
    }

  private:
    juce::String name_;
};

struct HistoryGuard {
    HistoryGuard() {
        magda::UndoManager::getInstance().clearHistory();
    }
    ~HistoryGuard() {
        magda::UndoManager::getInstance().setStampSource({});
        magda::UndoManager::getInstance().clearHistory();
    }
};

}  // namespace

TEST_CASE("Undo steps carry their author and a stamp at each move (#3486)", "[undo][history]") {
    HistoryGuard guard;
    auto& undo = magda::UndoManager::getInstance();
    std::uint64_t clock = 10;
    undo.setStampSource([&clock] { return ++clock; });

    undo.executeCommand(std::make_unique<NamedCommand>("User edit"));
    undo.beginCompoundOperation("Update a track", "agent-a");
    undo.executeCommand(std::make_unique<NamedCommand>("inner"));
    undo.endCompoundOperation();

    auto steps = undo.undoSteps();
    REQUIRE(steps.size() == 2);
    CHECK(steps[0].description == "User edit");
    CHECK(steps[0].author.isEmpty());
    CHECK(steps[0].stamp == 11);
    CHECK(steps[1].description == "Update a track");
    CHECK(steps[1].author == "agent-a");
    CHECK(steps[1].stamp > steps[0].stamp);
    CHECK(undo.getUndoDescription() == "agent-a: Update a track");

    REQUIRE(undo.undo());
    const auto undone = undo.redoSteps();
    REQUIRE(undone.size() == 1);
    CHECK(undone[0].author == "agent-a");
    CHECK(undone[0].stamp > steps[1].stamp);
    CHECK(undo.getRedoDescription() == "agent-a: Update a track");
    CHECK(undo.getUndoDescription() == "User edit");

    REQUIRE(undo.undo());
    const auto both = undo.redoSteps();
    REQUIRE(both.size() == 2);
    CHECK(both[0].description == "User edit");  // the next redo comes first
    CHECK(both[1].description == "Update a track");
}
