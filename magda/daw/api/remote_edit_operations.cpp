// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_edit_operations.hpp"

#include "../core/ClipManager.hpp"
#include "../core/RestoreCommands.hpp"
#include "../project/serialization/ProjectSerializer.hpp"
#include "device_api.hpp"
#include "magda_api.hpp"
#include "remote_handlers.hpp"
#include "track_api.hpp"
#include "undo_api.hpp"

namespace magda::remote {
namespace {

/// The edit stream's schemas (#3511); an operation is a batch.apply step.
constexpr const char* kEditStepSchema = R"json({
    "type":"object","properties":{
        "revision":{"type":"integer","minimum":0},
        "kind":{"type":"string","enum":["do","undo","redo"]},
        "name":{"type":"string"},
        "author":{"type":["string","null"]},
        "mine":{"type":"boolean"},
        "reproducible":{"type":"boolean"},
        "operations":{"type":"array","items":{"type":"object",
            "properties":{"method":{"type":"string"},"params":{"type":"object"}},
            "required":["method","params"],"additionalProperties":false}},
        "inverse":{"type":"array","items":{"type":"object",
            "properties":{"method":{"type":"string"},"params":{"type":"object"}},
            "required":["method","params"],"additionalProperties":false}},
        "amends":{"type":["integer","null"],"minimum":0},
        "moves":{"type":["integer","null"],"minimum":0},
        "open":{"type":"boolean"}
    },
    "required":["revision","kind","name","author","mine","reproducible","operations","inverse",
                "amends","moves","open"],
    "additionalProperties":false
})json";

constexpr const char* kHistoryEditsInputSchema = R"json({
    "type":"object","properties":{"sinceRevision":{"type":"integer","minimum":0}},
    "additionalProperties":false
})json";

constexpr const char* kHistoryApplyStepInputSchema = R"json({
    "type":"object","properties":{
        "name":{"type":"string","minLength":1,"maxLength":120},
        "operations":{"type":"array","minItems":1,"maxItems":1024,"items":{"type":"object",
            "properties":{"method":{"type":"string","minLength":1,"maxLength":64},
                          "params":{"type":"object"}},
            "required":["method","params"],"additionalProperties":false}}
    },
    "required":["name","operations"],"additionalProperties":false
})json";

constexpr const char* kHistoryApplyStepOutputSchema = R"json({
    "type":"object",
    "properties":{
        "revision":{"type":"integer","minimum":0},
        "results":{"type":"array","items":{"type":"object"}}
    },
    "required":["revision","results"],"additionalProperties":false
})json";

/// Clip states as a project file writes them (#3522).
constexpr const char* kClipsApplyStatesInputSchema = R"json({
    "type":"object","properties":{
        "states":{"type":"array","maxItems":4096,"items":{"type":"object"}},
        "remove":{"type":"array","maxItems":4096,"items":{"type":"integer","minimum":0}}
    },
    "required":["states","remove"],"additionalProperties":false
})json";

constexpr const char* kClipsApplyStatesOutputSchema = R"json({
    "type":"object","properties":{
        "clipIds":{"type":"array","items":{"type":"integer","minimum":0}},
        "removed":{"type":"array","items":{"type":"integer","minimum":0}}
    },
    "required":["clipIds","removed"],"additionalProperties":false
})json";

/// A clip's MIDI events as a take writes them, with ids and nextEventId (#3523).
constexpr const char* kClipsSetMidiEventsInputSchema = R"json({
    "type":"object","properties":{
        "clipId":{"type":"integer","minimum":0},
        "events":{"type":"object","properties":{
            "notes":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "cc":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "pitchBend":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "channelPressure":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "polyAftertouch":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "programChanges":{"type":"array","maxItems":16384,"items":{"type":"object"}},
            "nextEventId":{"type":"integer","minimum":1}
        },"required":["nextEventId"]}
    },
    "required":["clipId","events"],"additionalProperties":false
})json";

constexpr const char* kClipsSetMidiEventsOutputSchema = R"json({
    "type":"object","properties":{"clipId":{"type":"integer","minimum":0}},
    "required":["clipId"],"additionalProperties":false
})json";

/// A deleted track subtree, its clips and the routing its deletion cleared (#3524).
constexpr const char* kTracksRestoreInputSchema = R"json({
    "type":"object","properties":{
        "trackId":{"type":"integer","minimum":0},
        "tracks":{"type":"array","minItems":1,"maxItems":1024,"items":{"type":"object",
            "properties":{
                "track":{"type":"object"},
                "trackIndex":{"type":"integer","minimum":-1},
                "siblingIndex":{"type":"integer","minimum":-1},
                "clips":{"type":"array","maxItems":4096,"items":{"type":"object"}}
            },
            "required":["track","trackIndex","siblingIndex","clips"],"additionalProperties":false}},
        "routing":{"type":"object","properties":{
            "tracks":{"type":"array","maxItems":1024,"items":{"type":"object"}},
            "sidechains":{"type":"array","maxItems":1024,"items":{"type":"object"}}
        },"required":["tracks","sidechains"],"additionalProperties":false}
    },
    "required":["trackId","tracks","routing"],"additionalProperties":false
})json";

constexpr const char* kTrackIdOutputSchema = R"json({
    "type":"object","properties":{"trackId":{"type":"integer","minimum":0}},
    "required":["trackId"],"additionalProperties":false
})json";

/// A removed device as a project file writes it, and where it stood (#3524).
constexpr const char* kDevicesRestoreInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},
        "index":{"type":"integer","minimum":0},
        "device":{"type":"object"}
    },
    "required":["devicePath","index","device"],"additionalProperties":false
})json";

constexpr const char* kAcceptedOutputSchema = R"json({
    "type":"object","properties":{"accepted":{"type":"boolean"}},
    "required":["accepted"],"additionalProperties":false
})json";

HandlerResult fail(ErrorCode code, const juce::String& message) {
    return HandlerResult::fail(code, message);
}

}  // namespace

namespace handlers {

HandlerResult tracksRestore(MagdaApi& api, const juce::var& input, const RequestContext&) {
    juce::String error;
    auto restore = readTrackRestore(input, error);
    if (!restore)
        return fail(ErrorCode::ValidationFailed, error);
    if (restore->rootId == MASTER_TRACK_ID)
        return fail(ErrorCode::ValidationFailed, "the master track cannot be restored");
    if (!std::ranges::any_of(restore->tracks, [&](const auto& record) {
            return record.track.id == restore->rootId;
        }))
        return fail(ErrorCode::ValidationFailed, "trackId is not among the tracks");

    // Ids are what later steps name these by, so a taken one refuses the whole restore.
    auto& clips = ClipManager::getInstance();
    for (const auto& record : restore->tracks) {
        if (api.tracks().getTrack(record.track.id) != nullptr)
            return fail(ErrorCode::Conflict,
                        "track id " + juce::String(record.track.id) + " is in use");
        for (const auto& clip : record.clips)
            if (clips.getClip(clip.id) != nullptr)
                return fail(ErrorCode::Conflict, "clip id " + juce::String(clip.id) + " is in use");
    }
    for (const auto& routing : restore->routing.tracks)
        if (api.tracks().getTrack(routing.trackId) == nullptr)
            return fail(ErrorCode::NotFound,
                        "routing track " + juce::String(routing.trackId) + " not found");

    const auto rootId = restore->rootId;
    api.undo().executeCommand(std::make_unique<RestoreTracksCommand>(std::move(*restore)));
    if (api.tracks().getTrack(rootId) == nullptr)
        return fail(ErrorCode::InternalError, "the track was not restored");
    auto* object = new juce::DynamicObject();
    object->setProperty("trackId", rootId);
    return HandlerResult::ok(juce::var(object));
}

HandlerResult devicesRestore(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = toChainNodePath(devicePathFromJson(input["devicePath"]));
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (path->isPadOwned())
        return fail(ErrorCode::ValidationFailed, "a pad's device cannot be restored here");
    DeviceInfo device;
    if (!ProjectSerializer::deserializeDeviceInfo(input["device"], device))
        return fail(ErrorCode::ValidationFailed, "device: " + ProjectSerializer::getLastError());
    if (device.id != path->getDeviceId())
        return fail(ErrorCode::ValidationFailed, "device id does not match devicePath");
    if (api.tracks().getTrack(path->trackId) == nullptr)
        return fail(ErrorCode::NotFound, "track " + juce::String(path->trackId) + " not found");
    if (api.devices().getDevice(*path) != nullptr)
        return fail(ErrorCode::Conflict, "a device is already at devicePath");

    api.undo().executeCommand(std::make_unique<RestoreDeviceCommand>(
        *path, std::move(device), static_cast<int>(input["index"])));
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "devicePath's chain does not exist");
    auto* object = new juce::DynamicObject();
    object->setProperty("accepted", true);
    return HandlerResult::ok(juce::var(object));
}

}  // namespace handlers

void addEditStreamOperations(const EditOperationRegistrar& registrar) {
    const auto& add = registrar.add;
    const auto& parseSchema = registrar.parseSchema;
    const auto& arraySchema = registrar.arraySchema;
    const auto editStep = parseSchema(kEditStepSchema);
    auto nullableEditStep = juce::var(new juce::DynamicObject());
    nullableEditStep.getDynamicObject()->setProperty(
        "oneOf", juce::Array<juce::var>{editStep, parseSchema(R"json({"type":"null"})json")});
    auto historyEditsOutput = parseSchema(R"json({
        "type":"object","properties":{"steps":{},"open":{}},
        "required":["steps","open"],"additionalProperties":false
    })json");
    historyEditsOutput["properties"].getDynamicObject()->setProperty("steps",
                                                                     arraySchema(editStep));
    historyEditsOutput["properties"].getDynamicObject()->setProperty("open", nullableEditStep);
    add("history.edits",
        "List steps made, undone or redone after sinceRevision as operations another copy of the "
        "project can apply with history.applyStep; open is a step a drag is still changing",
        OperationAccess::Read, &handlers::historyEdits, parseSchema(kHistoryEditsInputSchema),
        historyEditsOutput);
    add("history.applyStep",
        "Apply a step's operations from history.edits as one undo step under your name, or none "
        "of them if one fails",
        OperationAccess::Write, &handlers::historyApplyStep,
        parseSchema(kHistoryApplyStepInputSchema), parseSchema(kHistoryApplyStepOutputSchema));
    add("clips.applyStates",
        "Set clips to the states history.edits gives, creating missing ones, and remove others",
        OperationAccess::Write, &handlers::clipsApplyStates,
        parseSchema(kClipsApplyStatesInputSchema), parseSchema(kClipsApplyStatesOutputSchema));
    add("clips.setMidiEvents", "Set a MIDI clip's events with the ids history.edits gives them",
        OperationAccess::Write, &handlers::clipsSetMidiEvents,
        parseSchema(kClipsSetMidiEventsInputSchema), parseSchema(kClipsSetMidiEventsOutputSchema));
    add("tracks.restore",
        "Recreate deleted tracks with their ids, clips and the routing that named them, as "
        "history.edits gives them",
        OperationAccess::Write, &handlers::tracksRestore, parseSchema(kTracksRestoreInputSchema),
        parseSchema(kTrackIdOutputSchema));
    add("devices.restore", "Recreate a removed device with its id and state at its place",
        OperationAccess::Write, &handlers::devicesRestore, parseSchema(kDevicesRestoreInputSchema),
        parseSchema(kAcceptedOutputSchema));
}

}  // namespace magda::remote
