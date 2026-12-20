// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "magda/daw/api/remote_edit_stream.hpp"
#include "magda/daw/core/UndoManager.hpp"

namespace {

using magda::EditForm;
using magda::UndoManager;
using magda::remote::EditStep;
using magda::remote::EditStream;

/// Sets one value; its form names the value it set and the one it replaced.
class SetValueCommand : public magda::UndoableCommand {
  public:
    SetValueCommand(int& target, int value, bool mergeable = false, bool hasForm = true)
        : target_(target),
          before_(target),
          after_(value),
          mergeable_(mergeable),
          hasForm_(hasForm) {}

    void execute() override {
        target_ = after_;
    }
    void undo() override {
        target_ = before_;
    }
    juce::String getDescription() const override {
        return "Set Value";
    }
    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* same = dynamic_cast<const SetValueCommand*>(other);
        return mergeable_ && same != nullptr && &same->target_ == &target_;
    }
    void mergeWith(const UndoableCommand* other) override {
        after_ = static_cast<const SetValueCommand*>(other)->after_;
    }
    std::optional<EditForm> editForm() const override {
        if (!hasForm_)
            return std::nullopt;
        return magda::setterForm("values.set", magda::editParams({{"value", after_}}),
                                 magda::editParams({{"value", before_}}));
    }

  private:
    int& target_;
    int before_;
    int after_;
    bool mergeable_;
    bool hasForm_;
};

/// Wires the stream to the real UndoManager with a counting stamp source.
struct StreamFixture {
    StreamFixture() {
        auto& undo = UndoManager::getInstance();
        undo.clearHistory();
        undo.setStampSource([this] { return ++clock; });
        undo.setHistoryObserver(
            [this](const UndoManager::HistoryEvent& event) { stream.record(event); });
    }
    ~StreamFixture() {
        auto& undo = UndoManager::getInstance();
        undo.setHistoryObserver({});
        undo.setStampSource({});
        undo.clearHistory();
    }

    static int valueOf(const EditStep& step) {
        return static_cast<int>(step.operations.front().params["value"]);
    }

    std::uint64_t clock = 0;
    EditStream stream;
};

}  // namespace

TEST_CASE("A committed step publishes its operations and undo publishes the inverse (#3511)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int value = 1;

    undo.executeCommand(std::make_unique<SetValueCommand>(value, 5));
    auto steps = fixture.stream.stepsSince(0);
    REQUIRE(steps.size() == 1);
    CHECK(steps[0].kind == EditStep::Kind::Do);
    CHECK(steps[0].reproducible);
    CHECK(steps[0].operations.front().method == "values.set");
    CHECK(fixture.valueOf(steps[0]) == 5);
    CHECK(static_cast<int>(steps[0].inverse.front().params["value"]) == 1);

    const auto doneAt = steps[0].revision;
    REQUIRE(undo.undo());
    steps = fixture.stream.stepsSince(doneAt);
    REQUIRE(steps.size() == 1);
    CHECK(steps[0].kind == EditStep::Kind::Undo);
    CHECK(fixture.valueOf(steps[0]) == 1);
    CHECK(steps[0].moves == doneAt);

    REQUIRE(undo.redo());
    steps = fixture.stream.stepsSince(steps[0].revision);
    REQUIRE(steps.size() == 1);
    CHECK(steps[0].kind == EditStep::Kind::Redo);
    CHECK(fixture.valueOf(steps[0]) == 5);
}

TEST_CASE("A drag publishes one step once it settles, and a later merge amends it (#3511)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int value = 0;
    std::vector<EditStep> heard;
    fixture.stream.addListener([&heard](const EditStep& step) { heard.push_back(step); });

    for (int moved = 1; moved <= 4; ++moved)
        undo.executeCommand(std::make_unique<SetValueCommand>(value, moved * 10, true));
    CHECK(fixture.stream.stepsSince(0).empty());
    REQUIRE(fixture.stream.openStep());
    CHECK(fixture.valueOf(*fixture.stream.openStep()) == 40);

    fixture.stream.settle();
    REQUIRE(heard.size() == 1);
    CHECK_FALSE(heard[0].open);
    CHECK(fixture.valueOf(heard[0]) == 40);
    CHECK(static_cast<int>(heard[0].inverse.front().params["value"]) == 0);

    undo.executeCommand(std::make_unique<SetValueCommand>(value, 50, true));
    fixture.stream.settle();
    REQUIRE(heard.size() == 2);
    CHECK(heard[1].amends == heard[0].revision);
    CHECK(fixture.valueOf(heard[1]) == 50);
    CHECK(static_cast<int>(heard[1].inverse.front().params["value"]) == 0);
    CHECK(undo.undoSteps().size() == 1);
}

TEST_CASE("A different step closes the open one before it is published (#3511)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int dragged = 0;
    int other = 0;

    undo.executeCommand(std::make_unique<SetValueCommand>(dragged, 7, true));
    undo.executeCommand(std::make_unique<SetValueCommand>(other, 3));
    const auto steps = fixture.stream.stepsSince(0);
    REQUIRE(steps.size() == 2);
    CHECK(fixture.valueOf(steps[0]) == 7);
    CHECK(fixture.valueOf(steps[1]) == 3);
    CHECK(steps[0].revision < steps[1].revision);
}

TEST_CASE("A compound step runs its parts in order and reverses them backwards (#3511)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int value = 0;

    undo.beginCompoundOperation("Two Moves", "agent-a");
    undo.executeCommand(std::make_unique<SetValueCommand>(value, 1));
    undo.executeCommand(std::make_unique<SetValueCommand>(value, 2));
    undo.endCompoundOperation();

    const auto steps = fixture.stream.stepsSince(0);
    REQUIRE(steps.size() == 1);
    CHECK(steps[0].name == "Two Moves");
    CHECK(steps[0].author == "agent-a");
    REQUIRE(steps[0].operations.size() == 2);
    CHECK(static_cast<int>(steps[0].operations[0].params["value"]) == 1);
    CHECK(static_cast<int>(steps[0].operations[1].params["value"]) == 2);
    REQUIRE(steps[0].inverse.size() == 2);
    CHECK(static_cast<int>(steps[0].inverse[0].params["value"]) == 1);
    CHECK(static_cast<int>(steps[0].inverse[1].params["value"]) == 0);
}

TEST_CASE("A step with a command that has no form is published as not reproducible (#3511)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int value = 0;

    undo.beginCompoundOperation("Mixed", {});
    undo.executeCommand(std::make_unique<SetValueCommand>(value, 1));
    undo.executeCommand(std::make_unique<SetValueCommand>(value, 2, false, false));
    undo.endCompoundOperation();

    const auto steps = fixture.stream.stepsSince(0);
    REQUIRE(steps.size() == 1);
    CHECK_FALSE(steps[0].reproducible);
    CHECK(steps[0].operations.empty());
    CHECK(steps[0].inverse.empty());
}

TEST_CASE("A rolled-back compound publishes nothing (#3511)", "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int value = 0;

    undo.beginCompoundOperation("Refused", {});
    undo.executeCommand(std::make_unique<SetValueCommand>(value, 1));
    undo.rollbackCompoundOperation();
    undo.endCompoundOperation();

    CHECK(value == 0);
    CHECK(fixture.stream.stepsSince(0).empty());
    CHECK_FALSE(fixture.stream.openStep());
}

TEST_CASE("An unrecorded step leaves both stacks alone and publishes nothing (#3559)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int mine = 1;
    int theirs = 1;
    undo.executeCommand(std::make_unique<SetValueCommand>(mine, 2));
    undo.executeCommand(std::make_unique<SetValueCommand>(mine, 3));
    REQUIRE(undo.undo());
    fixture.stream.settle();
    const auto published = fixture.stream.stepsSince(0).size();

    undo.beginUnrecordedOperation();
    undo.executeCommand(std::make_unique<SetValueCommand>(theirs, 5));
    const auto inverse = undo.endUnrecordedOperation();
    fixture.stream.settle();

    CHECK(theirs == 5);
    CHECK(undo.undoSteps().size() == 1);
    CHECK(undo.redoSteps().size() == 1);
    CHECK(fixture.stream.stepsSince(0).size() == published);
    REQUIRE(inverse.has_value());
    REQUIRE(inverse->size() == 1);
    CHECK(static_cast<int>(inverse->front().params["value"]) == 1);

    REQUIRE(undo.undo());
    CHECK(mine == 1);
    CHECK(theirs == 5);
}

TEST_CASE("A command after an unrecorded step does not merge into the step before it (#3559)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int mine = 1;
    int theirs = 1;
    undo.executeCommand(std::make_unique<SetValueCommand>(mine, 2, true));
    undo.beginUnrecordedOperation();
    undo.executeCommand(std::make_unique<SetValueCommand>(theirs, 5));
    undo.endUnrecordedOperation();
    undo.executeCommand(std::make_unique<SetValueCommand>(mine, 3, true));
    undo.executeCommand(std::make_unique<SetValueCommand>(mine, 4, true));

    CHECK(undo.undoSteps().size() == 2);
    REQUIRE(undo.undo());
    CHECK(mine == 2);
}

TEST_CASE("An unrecorded step with a command that has no form returns no inverse (#3559)",
          "[remote][edits]") {
    StreamFixture fixture;
    auto& undo = UndoManager::getInstance();
    int theirs = 1;
    undo.beginUnrecordedOperation();
    undo.executeCommand(std::make_unique<SetValueCommand>(theirs, 5, false, false));
    CHECK_FALSE(undo.endUnrecordedOperation().has_value());
    CHECK(theirs == 5);
}
