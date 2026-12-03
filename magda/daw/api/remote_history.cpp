// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <optional>

#include "magda_api.hpp"
#include "remote_edit_stream.hpp"
#include "remote_handlers.hpp"
#include "undo_api.hpp"

namespace magda::remote::handlers {
namespace {

juce::var stepJson(const UndoStep& step, const juce::String& caller) {
    auto* object = new juce::DynamicObject();
    object->setProperty("name", step.name);
    object->setProperty("author", step.author.isEmpty() ? juce::var() : juce::var(step.author));
    object->setProperty("mine", step.author.isNotEmpty() && step.author == caller);
    object->setProperty("revision", static_cast<juce::int64>(step.revision));
    return juce::var(object);
}

juce::var stepsAfter(const std::vector<UndoStep>& steps, std::optional<std::uint64_t> since,
                     const juce::String& caller) {
    juce::Array<juce::var> out;
    for (const auto& step : steps)
        if (!since || step.revision > *since)
            out.add(stepJson(step, caller));
    return out;
}

/// Undo or redo the top step, refusing another author's unless the caller asks for it.
HandlerResult moveTopStep(MagdaApi& api, const juce::var& input, const RequestContext& context,
                          bool undoing) {
    auto& undo = api.undo();
    const auto from = undoing ? undo.undoSteps() : undo.redoSteps();
    const auto* verb = undoing ? "undo" : "redo";
    if (from.empty())
        return HandlerResult::fail(ErrorCode::NotFound, juce::String("nothing to ") + verb);

    const auto& top = undoing ? from.back() : from.front();
    const auto caller = undoAuthor(context);
    const bool anyAuthor = static_cast<bool>(input.getProperty("anyAuthor", false));
    if (!anyAuthor && (top.author.isEmpty() || top.author != caller)) {
        const auto who = top.author.isEmpty() ? juce::String("the user") : top.author;
        return HandlerResult::fail(ErrorCode::Conflict, "the next step to " + juce::String(verb) +
                                                            ", '" + top.name + "', was made by " +
                                                            who + "; pass anyAuthor to " + verb +
                                                            " it anyway");
    }

    if (!(undoing ? undo.undo() : undo.redo()))
        return HandlerResult::fail(ErrorCode::NotFound, juce::String("nothing to ") + verb);

    const auto to = undoing ? undo.redoSteps() : undo.undoSteps();
    const auto& moved = undoing ? to.front() : to.back();
    auto* object = new juce::DynamicObject();
    object->setProperty("step", stepJson(moved, caller));
    return HandlerResult::ok(juce::var(object));
}

}  // namespace

HandlerResult historyList(MagdaApi& api, const juce::var& input, const RequestContext& context) {
    std::optional<std::uint64_t> since;
    if (input.hasProperty("sinceRevision"))
        since = static_cast<std::uint64_t>(static_cast<juce::int64>(input["sinceRevision"]));

    const auto caller = undoAuthor(context);
    const auto undoSteps = api.undo().undoSteps();
    const auto redoSteps = api.undo().redoSteps();

    auto* object = new juce::DynamicObject();
    object->setProperty("steps", stepsAfter(undoSteps, since, caller));
    object->setProperty("undone", stepsAfter(redoSteps, since, caller));
    object->setProperty("nextUndo",
                        undoSteps.empty() ? juce::var() : stepJson(undoSteps.back(), caller));
    object->setProperty("nextRedo",
                        redoSteps.empty() ? juce::var() : stepJson(redoSteps.front(), caller));
    return HandlerResult::ok(juce::var(object));
}

HandlerResult historyUndo(MagdaApi& api, const juce::var& input, const RequestContext& context) {
    return moveTopStep(api, input, context, true);
}

HandlerResult historyRedo(MagdaApi& api, const juce::var& input, const RequestContext& context) {
    return moveTopStep(api, input, context, false);
}

HandlerResult historyEdits(MagdaApi&, const juce::var& input, const RequestContext& context) {
    const auto since = input.hasProperty("sinceRevision")
                           ? static_cast<Revision>(static_cast<juce::int64>(input["sinceRevision"]))
                           : INITIAL_REVISION;
    const auto caller = undoAuthor(context);
    juce::Array<juce::var> steps;
    juce::var open;
    if (context.edits != nullptr) {
        for (const auto& step : context.edits->stepsSince(since))
            steps.add(toJson(step, caller));
        if (const auto step = context.edits->openStep())
            open = toJson(*step, caller);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("steps", steps);
    object->setProperty("open", open);
    return HandlerResult::ok(juce::var(object));
}

HandlerResult historyApplyStep(MagdaApi& api, const juce::var& input,
                               const RequestContext& context) {
    auto* batch = new juce::DynamicObject();
    batch->setProperty("steps", input["operations"]);
    api.undo().beginCompound(input["name"].toString(), undoAuthor(context));
    auto result = batchApply(api, juce::var(batch), context);
    api.undo().endCompound();
    // The batch names its steps; here they are the step's operations.
    if (result.error) {
        auto& error = *result.error;
        if (error.message.startsWith("step "))
            error.message = "operation " + error.message.substring(5);
        for (auto& issue : error.issues)
            issue.path = issue.path.replace("$.steps[", "$.operations[");
    }
    return result;
}

}  // namespace magda::remote::handlers
