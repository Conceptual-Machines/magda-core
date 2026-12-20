// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <optional>
#include <set>

#include "../core/ClipManager.hpp"
#include "../core/ClipPlacementPolicy.hpp"
#include "../core/ClipStateCapture.hpp"
#include "../core/MidiNoteCommands.hpp"
#include "../core/SourcePool.hpp"
#include "../project/serialization/ProjectSerializer.hpp"
#include "clip_api.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_edit_stream.hpp"
#include "remote_handlers.hpp"
#include "track_api.hpp"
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

HandlerResult invalidState(int index, const juce::String& message) {
    return HandlerResult::fail(ErrorCode::ValidationFailed,
                               "states[" + juce::String(index) + "]: " + message);
}

/// Refuses a state the project cannot hold, before anything changes.
std::optional<HandlerResult> refuseState(MagdaApi& api, const ClipInfo& clip, int index,
                                         const std::set<ClipId>& rewritten) {
    const auto* track = api.tracks().getTrack(clip.trackId);
    if (track == nullptr)
        return invalidState(index, "track " + juce::String(clip.trackId) + " not found");
    if (!trackAcceptsClip(*track, clip))
        return invalidState(index, "track " + juce::String(clip.trackId) + " does not take it");
    if (clip.isAudio())
        for (const auto& event : clip.audio().events)
            if (event.sourceId != INVALID_SOURCE_ID &&
                SourcePool::getInstance().get(event.sourceId) == nullptr)
                return invalidState(index,
                                    "source " + juce::String(event.sourceId) + " is not pooled");
    if (clip.view == ClipView::Session && clip.sceneIndex >= 0) {
        const auto occupant =
            ClipManager::getInstance().getClipInSlot(clip.trackId, clip.sceneIndex);
        if (occupant != INVALID_CLIP_ID && !rewritten.contains(occupant))
            return invalidState(index, "its slot holds clip " + juce::String(occupant));
    }
    return std::nullopt;
}

}  // namespace

HandlerResult clipsApplyStates(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto tempo = api.project().getCurrentProjectInfo().tempo;
    std::vector<ClipInfo> states;
    std::set<ClipId> rewritten;
    std::set<std::pair<TrackId, int>> slots;
    const auto* stateList = input["states"].getArray();
    for (int index = 0; stateList != nullptr && index < stateList->size(); ++index) {
        ClipInfo clip;
        if (!ProjectSerializer::deserializeClipInfo(stateList->getReference(index), clip, tempo))
            return invalidState(index, ProjectSerializer::getLastError());
        if (!rewritten.insert(clip.id).second)
            return invalidState(index, "clip " + juce::String(clip.id) + " appears twice");
        if (clip.view == ClipView::Session && clip.sceneIndex >= 0 &&
            !slots.insert({clip.trackId, clip.sceneIndex}).second)
            return invalidState(index, "another state takes the same slot");
        states.push_back(std::move(clip));
    }

    std::vector<ClipId> remove;
    if (const auto* removeList = input["remove"].getArray()) {
        for (const auto& value : *removeList) {
            const auto id = static_cast<ClipId>(static_cast<int>(value));
            if (rewritten.contains(id) || std::ranges::contains(remove, id))
                return HandlerResult::fail(ErrorCode::ValidationFailed,
                                           "clip " + juce::String(id) +
                                               " is both set and removed, or removed twice");
            if (api.clips().getClip(id) == nullptr)
                return HandlerResult::fail(ErrorCode::NotFound,
                                           "clip " + juce::String(id) + " not found");
            remove.push_back(id);
        }
    }

    auto freed = rewritten;
    freed.insert(remove.begin(), remove.end());
    for (int index = 0; index < static_cast<int>(states.size()); ++index)
        if (auto refusal = refuseState(api, states[static_cast<std::size_t>(index)], index, freed))
            return std::move(*refusal);

    juce::Array<juce::var> clipIds;
    for (const auto& clip : states)
        clipIds.add(clip.id);
    juce::Array<juce::var> removed;
    for (const auto id : remove)
        removed.add(id);
    api.undo().executeCommand(
        std::make_unique<ApplyClipStatesCommand>(std::move(states), std::move(remove)));

    auto* object = new juce::DynamicObject();
    object->setProperty("clipIds", clipIds);
    object->setProperty("removed", removed);
    return HandlerResult::ok(juce::var(object));
}

HandlerResult clipsSetMidiEvents(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto clipId = static_cast<ClipId>(static_cast<int>(input["clipId"]));
    const auto* clip = api.clips().getClip(clipId);
    if (clip == nullptr)
        return HandlerResult::fail(ErrorCode::NotFound,
                                   "clip " + juce::String(clipId) + " not found");
    if (!clip->isMidi())
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "clip " + juce::String(clipId) + " is not a MIDI clip");

    MidiEventState state;
    if (!ProjectSerializer::deserializeMidiEventState(input["events"], state))
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "events: " + ProjectSerializer::getLastError());
    // Ids are what later steps name events by, so each must be set, unique and allocated.
    std::set<EventId> ids;
    const auto refuseId = [&](EventId id) -> std::optional<HandlerResult> {
        if (id == INVALID_EVENT_ID || id >= state.nextEventId || !ids.insert(id).second)
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       "events: id " + juce::String(id) +
                                           " is missing, repeated or not below nextEventId");
        return std::nullopt;
    };
    const auto checkAll = [&](const auto& events) -> std::optional<HandlerResult> {
        for (const auto& event : events)
            if (auto refusal = refuseId(event.id))
                return refusal;
        return std::nullopt;
    };
    for (auto refusal : {checkAll(state.notes), checkAll(state.cc), checkAll(state.pitchBend),
                         checkAll(state.channelPressure), checkAll(state.polyAftertouch),
                         checkAll(state.programChanges)})
        if (refusal)
            return std::move(*refusal);

    api.undo().executeCommand(std::make_unique<SetMidiEventStateCommand>(
        clipId, clip->midiEventState(), std::move(state), "Set MIDI Events"));
    auto* object = new juce::DynamicObject();
    object->setProperty("clipId", clipId);
    return HandlerResult::ok(juce::var(object));
}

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
