// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_edit_operations.hpp"

#include "../core/AutomationCommands.hpp"
#include "../core/ClipManager.hpp"
#include "../core/DeviceStateCommands.hpp"
#include "../core/GainStagingManager.hpp"
#include "../core/PadCommands.hpp"
#include "../core/RackInfo.hpp"
#include "../core/RestoreCommands.hpp"
#include "../core/SourceRestore.hpp"
#include "../core/TrackCommands.hpp"
#include "../core/TrackLayoutCapture.hpp"
#include "../core/TrackPropertyCommands.hpp"
#include "../project/serialization/ProjectSerializer.hpp"
#include "automation_api.hpp"
#include "device_api.hpp"
#include "magda_api.hpp"
#include "remote_content_commands.hpp"
#include "remote_handlers.hpp"
#include "session_api.hpp"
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
        "tracks":{"type":"array","items":{"type":"integer","minimum":0}},
        "projectWide":{"type":"boolean"},
        "moves":{"type":["integer","null"],"minimum":0},
        "open":{"type":"boolean"}
    },
    "required":["revision","kind","name","author","mine","reproducible","operations","inverse",
                "tracks","projectWide","amends","moves","open"],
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

/// The device and chain edits that history.edits gives exactly, with their ids (#3525).
constexpr const char* kRacksRestoreInputSchema = R"json({
    "type":"object","properties":{
        "rackPath":{"type":"object"},"index":{"type":"integer","minimum":0},
        "rack":{"type":"object"}
    },
    "required":["rackPath","index","rack"],"additionalProperties":false
})json";

constexpr const char* kChainsRestoreInputSchema = R"json({
    "type":"object","properties":{
        "chainPath":{"type":"object"},"index":{"type":"integer","minimum":0},
        "chain":{"type":"object"},
        "crossovers":{"type":"array","maxItems":7,"items":{"type":"object"}}
    },
    "required":["chainPath","index","chain"],"additionalProperties":false
})json";

constexpr const char* kRacksWrapInputSchema = R"json({
    "type":"object","properties":{
        "elementPaths":{"type":"array","minItems":1,"maxItems":1024,"items":{"type":"object"}},
        "name":{"type":"string"},
        "rackId":{"type":"integer","minimum":0},"chainId":{"type":"integer","minimum":0}
    },
    "required":["elementPaths","name","rackId","chainId"],"additionalProperties":false
})json";

constexpr const char* kChainsPlaceElementInputSchema = R"json({
    "type":"object","properties":{
        "elementPath":{"type":"object"},"chainPath":{"type":"object"},
        "index":{"type":"integer","minimum":0}
    },
    "required":["elementPath","chainPath","index"],"additionalProperties":false
})json";

constexpr const char* kDevicesSetBypassStateInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},"bypassed":{"type":"boolean"},"deltaSolo":{"type":"boolean"}
    },
    "required":["devicePath","bypassed","deltaSolo"],"additionalProperties":false
})json";

constexpr const char* kRacksSetStateInputSchema = R"json({
    "type":"object","properties":{
        "rackPath":{"type":"object"},"bypassed":{"type":"boolean"},
        "deltaSolo":{"type":"boolean"},"volumeDb":{"type":"number"},
        "chainSelector":{"type":"number","minimum":0,"maximum":127},
        "crossovers":{"type":"array","maxItems":7,"items":{"type":"object"}},
        "variationOrder":{"type":"string","enum":["forward","backward","random"]},
        "cutRepeats":{"type":"boolean"},
        "variationKeys":{"type":"boolean"},
        "variationKey":{"type":"integer","minimum":0,"maximum":127}
    },
    "required":["rackPath"],"additionalProperties":false
})json";

constexpr const char* kDevicesApplyStateInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},"device":{"type":"object"},
        "parameterRemaps":{"type":"array","maxItems":16384,"items":{"type":"array",
            "items":{"type":"integer","minimum":0},"minItems":2,"maxItems":2}}
    },
    "required":["devicePath","device","parameterRemaps"],"additionalProperties":false
})json";

constexpr const char* kDevicesSetInsertStateInputSchema = R"json({
    "type":"object","properties":{"devicePath":{"type":"object"},"device":{"type":"object"}},
    "required":["devicePath","device"],"additionalProperties":false
})json";

constexpr const char* kDevicesReplaceWithInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},"replacementPath":{"type":"object"},
        "index":{"type":"integer","minimum":0},"device":{"type":"object"},
        "referenceRemaps":{"type":"array","maxItems":16384,"items":{"type":"object"}}
    },
    "required":["devicePath","replacementPath","index","device","referenceRemaps"],
    "additionalProperties":false
})json";

constexpr const char* kTracksApplyChainStateInputSchema = R"json({
    "type":"object","properties":{
        "trackId":{"type":"integer","minimum":0},"track":{"type":"object"},
        "referenceRemaps":{"type":"array","maxItems":16384,"items":{"type":"object"}}
    },
    "required":["trackId","track","referenceRemaps"],"additionalProperties":false
})json";

constexpr const char* kModsSetNameInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},"modIndex":{"type":"integer","minimum":0},
        "name":{"type":"string"}
    },
    "required":["devicePath","modIndex","name"],"additionalProperties":false
})json";

constexpr const char* kMacrosSetNameInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},"macroIndex":{"type":"integer","minimum":0},
        "name":{"type":"string"}
    },
    "required":["devicePath","macroIndex","name"],"additionalProperties":false
})json";

constexpr const char* kModsSetCurveInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},"modIndex":{"type":"integer","minimum":0},
        "preset":{"type":"integer","minimum":0},
        "points":{"type":"array","maxItems":4096,"items":{"type":"object"}}
    },
    "required":["devicePath","modIndex","preset","points"],"additionalProperties":false
})json";

constexpr const char* kSidechainsSetConfigInputSchema = R"json({
    "type":"object","properties":{"ownerPath":{"type":"object"},"config":{"type":"object"}},
    "required":["ownerPath","config"],"additionalProperties":false
})json";

constexpr const char* kSendsSetAllInputSchema = R"json({
    "type":"object","properties":{
        "trackId":{"type":"integer","minimum":0},
        "sends":{"type":"array","maxItems":64,"items":{"type":"object"}}
    },
    "required":["trackId","sends"],"additionalProperties":false
})json";

constexpr const char* kRoutingSetStatesInputSchema = R"json({
    "type":"object","properties":{
        "states":{"type":"array","minItems":1,"maxItems":1024,"items":{"type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "audioInput":{"type":"string"},"midiInput":{"type":"string"},
                "audioOutput":{"type":"string"},"midiOutput":{"type":"string"},
                "midiInputChannel":{"type":"integer","minimum":0,"maximum":16},
                "midiOutputChannel":{"type":"integer","minimum":0,"maximum":16}
            },
            "required":["trackId","audioInput","midiInput","audioOutput","midiOutput",
                        "midiInputChannel","midiOutputChannel"],
            "additionalProperties":false}}
    },
    "required":["states"],"additionalProperties":false
})json";

constexpr const char* kAutomationApplyStatesInputSchema = R"json({
    "type":"object","properties":{
        "lanes":{"type":"array","maxItems":4096,"items":{"type":"object",
            "properties":{
                "index":{"type":"integer","minimum":0},
                "lane":{"type":"object"},
                "clips":{"type":"array","maxItems":4096,"items":{"type":"object"}}
            },
            "required":["index","lane","clips"],"additionalProperties":false}},
        "remove":{"type":"array","maxItems":4096,"items":{"type":"integer","minimum":1}}
    },
    "required":["lanes","remove"],"additionalProperties":false
})json";

constexpr const char* kModsSetLinksEnabledInputSchema = R"json({
    "type":"object","properties":{
        "links":{"type":"array","minItems":1,"maxItems":1024,"items":{"type":"object",
            "properties":{
                "ownerPath":{"type":"object"},
                "modIndex":{"type":"integer","minimum":0},
                "target":{"type":"object"}
            },
            "required":["ownerPath","modIndex","target"],"additionalProperties":false}},
        "enabled":{"type":"boolean"}
    },
    "required":["links","enabled"],"additionalProperties":false
})json";

constexpr const char* kMarkersSetAllInputSchema = R"json({
    "type":"object","properties":{
        "markers":{"type":"array","maxItems":4096,"items":{"type":"object",
            "properties":{
                "id":{"type":"integer","minimum":1},
                "name":{"type":"string"},
                "beat":{"type":"number","minimum":0},
                "colourArgb":{"type":"integer","minimum":0,"maximum":4294967295}
            },
            "required":["id","name","beat","colourArgb"],"additionalProperties":false}}
    },
    "required":["markers"],"additionalProperties":false
})json";

constexpr const char* kProjectSetTimeSignatureChangesInputSchema = R"json({
    "type":"object","properties":{
        "changes":{"type":"array","maxItems":4096,"items":{"type":"object",
            "properties":{
                "bar":{"type":"integer","minimum":2,"maximum":1000000},
                "numerator":{"type":"integer","minimum":1,"maximum":16},
                "denominator":{"type":"integer","enum":[1,2,4,8,16]}
            },
            "required":["bar","numerator","denominator"],"additionalProperties":false}}
    },
    "required":["changes"],"additionalProperties":false
})json";

constexpr const char* kTracksSetLayoutInputSchema = R"json({
    "type":"object","properties":{
        "tracks":{"type":"array","maxItems":4096,"items":{"type":"object",
            "properties":{
                "trackId":{"type":"integer","minimum":0},
                "parentId":{"type":"integer","minimum":-1},
                "childIds":{"type":"array","maxItems":4096,"items":{"type":"integer","minimum":0}},
                "audioOutput":{"type":"string"}
            },
            "required":["trackId","parentId","childIds","audioOutput"],
            "additionalProperties":false}}
    },
    "required":["tracks"],"additionalProperties":false
})json";

constexpr const char* kTracksSetEnabledInputSchema = R"json({
    "type":"object","properties":{
        "trackId":{"type":"integer","minimum":0},"enabled":{"type":"boolean"}
    },
    "required":["trackId","enabled"],"additionalProperties":false
})json";

constexpr const char* kTracksSetMixerStripInputSchema = R"json({
    "type":"object","properties":{
        "trackId":{"type":"integer","minimum":0},
        "channelWidth":{"type":"integer","minimum":0,"maximum":4096},
        "faderTopInset":{"type":"integer","minimum":0,"maximum":4096}
    },
    "required":["trackId"],"additionalProperties":false
})json";

constexpr const char* kMasterUpdateInputSchema = R"json({
    "type":"object","properties":{
        "volume":{"type":"number","minimum":0},
        "pan":{"type":"number","minimum":-1,"maximum":1},
        "muted":{"type":"boolean"}
    },
    "additionalProperties":false
})json";

constexpr const char* kDevicesSetAuthoredStateInputSchema = R"json({
    "type":"object","properties":{"devicePath":{"type":"object"},"state":{"type":"string"}},
    "required":["devicePath","state"],"additionalProperties":false
})json";

constexpr const char* kDevicesSetPadsInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},
        "pads":{"type":["object","null"]},
        "channels":{"type":"array","maxItems":1024,"items":{"type":"object","properties":{
            "trackId":{"type":"integer","minimum":0},"volume":{"type":"number","minimum":0},
            "pan":{"type":"number","minimum":-1,"maximum":1},"muted":{"type":"boolean"},
            "soloed":{"type":"boolean"}},
            "required":["trackId","volume","pan","muted","soloed"],"additionalProperties":false}}
    },
    "required":["devicePath","pads","channels"],"additionalProperties":false
})json";

constexpr const char* kPadsSetFaderInputSchema = R"json({
    "type":"object","properties":{
        "devicePath":{"type":"object"},"padIndex":{"type":"integer","minimum":0},
        "target":{"type":"string","enum":["volume","pan"]},"value":{"type":"number"}
    },
    "required":["devicePath","padIndex","target","value"],"additionalProperties":false
})json";

constexpr const char* kDevicesSetOutputGainInputSchema = R"json({
    "type":"object","properties":{"devicePath":{"type":"object"},"gainDb":{"type":"number"}},
    "required":["devicePath","gainDb"],"additionalProperties":false
})json";

constexpr const char* kSessionSetScenesInputSchema = R"json({
    "type":"object","properties":{
        "scenes":{"type":"array","maxItems":4096,"items":{"type":"object","properties":{
            "id":{"type":"integer","minimum":1},"name":{"type":"string"},
            "colour":{"type":"integer","minimum":0,"maximum":4294967295}},
            "required":["id","name","colour"],"additionalProperties":false}},
        "nextSceneId":{"type":"integer","minimum":1}
    },
    "required":["scenes","nextSceneId"],"additionalProperties":false
})json";

constexpr const char* kSourcesRestoreInputSchema = R"json({
    "type":"object","properties":{
        "sources":{"type":"array","minItems":1,"maxItems":4096,"items":{"type":"object",
            "properties":{
                "id":{"type":"integer","minimum":0},"filePath":{"type":"string","minLength":1},
                "durationSeconds":{"type":"number","minimum":0},
                "sampleRate":{"type":"number","minimum":0},
                "detectedBpm":{"type":"number","minimum":0},
                "detectedKeyRoot":{"type":"string"},"detectedKeyScale":{"type":"string"}
            },
            "required":["id","filePath","durationSeconds","sampleRate","detectedBpm",
                        "detectedKeyRoot","detectedKeyScale"],
            "additionalProperties":false}}
    },
    "required":["sources"],"additionalProperties":false
})json";

HandlerResult fail(ErrorCode code, const juce::String& message) {
    return HandlerResult::fail(code, message);
}

HandlerResult accepted() {
    auto* object = new juce::DynamicObject();
    object->setProperty("accepted", true);
    return HandlerResult::ok(juce::var(object));
}

std::optional<ChainNodePath> pathAt(const juce::var& input, const char* name) {
    return toChainNodePath(devicePathFromJson(input[name]));
}

/// The chain @p chainPath names exists: a track's main chain or a rack chain.
bool chainExists(MagdaApi& api, const ChainNodePath& chainPath) {
    if (api.tracks().getTrack(chainPath.trackId) == nullptr)
        return false;
    return chainPath.steps.empty() || api.tracks().getChainByPath(chainPath) != nullptr;
}

bool elementExists(MagdaApi& api, const ChainNodePath& path) {
    return path.getType() == ChainNodeType::Rack ? api.tracks().getRackByPath(path) != nullptr
                                                 : api.devices().getDevice(path) != nullptr;
}

std::optional<ReferenceAddress> readReferenceAddress(const juce::var& json) {
    if (json.getDynamicObject() == nullptr)
        return std::nullopt;
    ReferenceAddress address;
    address.kind = static_cast<ReferenceAddressKind>(static_cast<int>(json["kind"]));
    if (json.hasProperty("devicePath")) {
        auto path = pathAt(json, "devicePath");
        if (!path)
            return std::nullopt;
        address.devicePath = *path;
    }
    if (json.hasProperty("parameterIndex"))
        address.parameterIndex = static_cast<int>(json["parameterIndex"]);
    if (json.hasProperty("macroId"))
        address.macroId = static_cast<MacroId>(static_cast<int>(json["macroId"]));
    if (json.hasProperty("modId"))
        address.modId = static_cast<ModId>(static_cast<int>(json["modId"]));
    return address;
}

std::optional<std::vector<ReferenceTargetMapping>> readReferenceRemaps(const juce::var& json) {
    std::vector<ReferenceTargetMapping> mappings;
    const auto* items = json.getArray();
    if (items == nullptr)
        return std::nullopt;
    for (const auto& item : *items) {
        auto from = readReferenceAddress(item["from"]);
        auto to = readReferenceAddress(item["to"]);
        if (!from || !to)
            return std::nullopt;
        mappings.push_back({std::move(*from), std::move(*to),
                            item["sourceStableIdentity"].toString(),
                            item["targetStableIdentity"].toString()});
    }
    return mappings;
}

/// A device in project-file form, or the failure that names what did not decode.
std::optional<DeviceInfo> readDevice(const juce::var& json, juce::String& error) {
    DeviceInfo device;
    if (ProjectSerializer::deserializeDeviceInfo(json, device))
        return device;
    error = "device: " + ProjectSerializer::getLastError();
    return std::nullopt;
}

HandlerResult racksRestore(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "rackPath");
    if (!path || path->getType() != ChainNodeType::Rack || path->isPadOwned())
        return fail(ErrorCode::ValidationFailed, "rackPath must address a rack");
    RackInfo rack;
    if (!ProjectSerializer::deserializeRackInfo(input["rack"], rack))
        return fail(ErrorCode::ValidationFailed, "rack: " + ProjectSerializer::getLastError());
    if (rack.id != path->steps.back().id)
        return fail(ErrorCode::ValidationFailed, "rack id does not match rackPath");
    if (!chainExists(api, path->parentChain()))
        return fail(ErrorCode::NotFound, "rackPath's chain does not exist");
    if (api.tracks().getRackByPath(*path) != nullptr)
        return fail(ErrorCode::Conflict, "a rack is already at rackPath");
    api.undo().executeCommand(std::make_unique<RestoreRackCommand>(
        *path, std::move(rack), static_cast<int>(input["index"])));
    if (api.tracks().getRackByPath(*path) == nullptr)
        return fail(ErrorCode::InternalError, "the rack was not restored");
    return accepted();
}

HandlerResult chainsRestore(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "chainPath");
    if (!path || path->getType() != ChainNodeType::Chain || path->isPadOwned())
        return fail(ErrorCode::ValidationFailed, "chainPath must address a rack chain");
    ChainInfo chain;
    if (!ProjectSerializer::deserializeChainInfo(input["chain"], chain))
        return fail(ErrorCode::ValidationFailed, "chain: " + ProjectSerializer::getLastError());
    if (chain.id != path->steps.back().id)
        return fail(ErrorCode::ValidationFailed, "chain id does not match chainPath");
    std::optional<std::vector<Crossover>> crossovers;
    if (input.hasProperty("crossovers") &&
        !ProjectSerializer::deserializeCrossovers(input["crossovers"], crossovers.emplace()))
        return fail(ErrorCode::ValidationFailed, ProjectSerializer::getLastError());
    if (api.tracks().getRackByPath(path->parent()) == nullptr)
        return fail(ErrorCode::NotFound, "chainPath's rack does not exist");
    if (api.tracks().getChainByPath(*path) != nullptr)
        return fail(ErrorCode::Conflict, "a chain is already at chainPath");
    api.undo().executeCommand(std::make_unique<RestoreChainCommand>(
        *path, std::move(chain), static_cast<int>(input["index"]), std::move(crossovers)));
    if (api.tracks().getChainByPath(*path) == nullptr)
        return fail(ErrorCode::InternalError, "the chain was not restored");
    return accepted();
}

HandlerResult racksWrap(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::vector<ChainNodePath> paths;
    for (const auto& json : *input["elementPaths"].getArray()) {
        auto path = toChainNodePath(devicePathFromJson(json));
        if (!path || path->isPadOwned())
            return fail(ErrorCode::ValidationFailed, "an element path does not resolve");
        if (!elementExists(api, *path))
            return fail(ErrorCode::NotFound, "no device or rack at an element path");
        if (!paths.empty() && path->parentChain() != paths.front().parentChain())
            return fail(ErrorCode::ValidationFailed, "the elements are not in one chain");
        paths.push_back(std::move(*path));
    }
    const auto rackId = static_cast<RackId>(static_cast<int>(input["rackId"]));
    const auto rackPath = paths.front().parentChain().withRack(rackId);
    if (api.tracks().getRackByPath(rackPath) != nullptr)
        return fail(ErrorCode::Conflict, "rack id " + juce::String(rackId) + " is in use");
    api.undo().executeCommand(std::make_unique<WrapChainElementsInRackCommand>(
        std::move(paths), input["name"].toString(), rackId,
        static_cast<ChainId>(static_cast<int>(input["chainId"]))));
    if (api.tracks().getRackByPath(rackPath) == nullptr)
        return fail(ErrorCode::Conflict, "the elements could not be wrapped");
    return accepted();
}

HandlerResult chainsPlaceElement(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto element = pathAt(input, "elementPath");
    const auto chain = pathAt(input, "chainPath");
    if (!element || !chain || element->isPadOwned() || chain->isPadOwned())
        return fail(ErrorCode::ValidationFailed, "elementPath and chainPath must resolve");
    if (!elementExists(api, *element))
        return fail(ErrorCode::NotFound, "no device or rack at elementPath");
    if (!chainExists(api, *chain))
        return fail(ErrorCode::NotFound, "chainPath's chain does not exist");
    auto command = std::make_unique<MoveChainElementCommand>(*element, *chain,
                                                             static_cast<int>(input["index"]));
    const auto* raw = command.get();
    api.undo().executeCommand(std::move(command));
    if (!raw->didMove())
        return fail(ErrorCode::Conflict, "the element could not be moved");
    return accepted();
}

HandlerResult devicesSetBypassState(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "no device at devicePath");
    api.undo().executeCommand(std::make_unique<SetDeviceBypassedCommand>(
        *path, static_cast<bool>(input["bypassed"]), static_cast<bool>(input["deltaSolo"])));
    return accepted();
}

HandlerResult racksSetState(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "rackPath");
    if (!path || path->getType() != ChainNodeType::Rack)
        return fail(ErrorCode::ValidationFailed, "rackPath must address a rack");
    if (api.tracks().getRackByPath(*path) == nullptr)
        return fail(ErrorCode::NotFound, "rack not found");
    RackPropertyPatch patch;
    if (input.hasProperty("bypassed"))
        patch.bypassed = static_cast<bool>(input["bypassed"]);
    if (input.hasProperty("deltaSolo"))
        patch.deltaSolo = static_cast<bool>(input["deltaSolo"]);
    if (input.hasProperty("volumeDb"))
        patch.volumeDb = static_cast<float>(static_cast<double>(input["volumeDb"]));
    if (input.hasProperty("chainSelector"))
        patch.chainSelector = static_cast<float>(static_cast<double>(input["chainSelector"]));
    if (input.hasProperty("crossovers") &&
        !ProjectSerializer::deserializeCrossovers(input["crossovers"], patch.crossovers.emplace()))
        return fail(ErrorCode::ValidationFailed, ProjectSerializer::getLastError());
    if (input.hasProperty("variationOrder"))
        patch.variationOrder = variationOrderFromName(input["variationOrder"].toString());
    if (input.hasProperty("cutRepeats"))
        patch.cutRepeats = static_cast<bool>(input["cutRepeats"]);
    if (input.hasProperty("variationKeys"))
        patch.variationKeys = static_cast<bool>(input["variationKeys"]);
    if (input.hasProperty("variationKey"))
        patch.variationKey = static_cast<int>(input["variationKey"]);
    api.undo().executeCommand(
        std::make_unique<SetRackPropertiesByPathCommand>(*path, std::move(patch)));
    return accepted();
}

HandlerResult devicesApplyState(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "no device at devicePath");
    juce::String error;
    auto device = readDevice(input["device"], error);
    if (!device)
        return fail(ErrorCode::ValidationFailed, error);
    std::vector<std::pair<int, int>> remaps;
    for (const auto& pair : *input["parameterRemaps"].getArray())
        remaps.emplace_back(static_cast<int>(pair[0]), static_cast<int>(pair[1]));
    auto command =
        std::make_unique<ApplyDevicePresetCommand>(*path, std::move(*device), std::move(remaps));
    const auto* raw = command.get();
    api.undo().executeCommand(std::move(command));
    if (!raw->didApply())
        return fail(ErrorCode::Conflict, "the device state was not applied");
    return accepted();
}

HandlerResult devicesSetInsertState(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "no device at devicePath");
    juce::String error;
    auto device = readDevice(input["device"], error);
    if (!device)
        return fail(ErrorCode::ValidationFailed, error);
    api.undo().executeCommand(std::make_unique<EditInsertCommand>(
        *path, "Edit Insert", [state = std::move(*device)](DeviceInfo& live) {
            live.parameters = state.parameters;
            live.insert = state.insert;
        }));
    return accepted();
}

HandlerResult devicesReplaceWith(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    const auto replacementPath = pathAt(input, "replacementPath");
    if (!path || !replacementPath || path->isPadOwned() || replacementPath->isPadOwned())
        return fail(ErrorCode::ValidationFailed, "devicePath and replacementPath must resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "no device at devicePath");
    if (api.devices().getDevice(*replacementPath) != nullptr)
        return fail(ErrorCode::Conflict, "a device is already at replacementPath");
    juce::String error;
    auto device = readDevice(input["device"], error);
    if (!device)
        return fail(ErrorCode::ValidationFailed, error);
    if (device->id != replacementPath->getDeviceId())
        return fail(ErrorCode::ValidationFailed, "device id does not match replacementPath");
    auto remaps = readReferenceRemaps(input["referenceRemaps"]);
    if (!remaps)
        return fail(ErrorCode::ValidationFailed, "referenceRemaps do not decode");
    api.undo().executeCommand(ReplaceDeviceByPathCommand::replaying(
        *path, *replacementPath, std::move(*device), static_cast<int>(input["index"]),
        std::move(*remaps)));
    if (api.devices().getDevice(*replacementPath) == nullptr ||
        api.devices().getDevice(*path) != nullptr)
        return fail(ErrorCode::Conflict, "the device could not be replaced");
    return accepted();
}

HandlerResult tracksApplyChainState(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto trackId = static_cast<TrackId>(static_cast<int>(input["trackId"]));
    if (api.tracks().getTrack(trackId) == nullptr)
        return fail(ErrorCode::NotFound, "track " + juce::String(trackId) + " not found");
    TrackInfo track;
    if (!ProjectSerializer::deserializeTrackInfo(input["track"], track))
        return fail(ErrorCode::ValidationFailed, "track: " + ProjectSerializer::getLastError());
    auto remaps = readReferenceRemaps(input["referenceRemaps"]);
    if (!remaps)
        return fail(ErrorCode::ValidationFailed, "referenceRemaps do not decode");
    auto command =
        std::make_unique<ApplyTrackPresetCommand>(trackId, std::move(track), std::move(*remaps));
    const auto* raw = command.get();
    api.undo().executeCommand(std::move(command));
    if (!raw->didApply())
        return fail(ErrorCode::Conflict, "the chain state was not applied");
    return accepted();
}

/// The macros or mods at @p input's devicePath, or the failure.
std::optional<ConstChainNode> modulationNode(const juce::var& input, HandlerResult& failure) {
    const auto path = pathAt(input, "devicePath");
    if (!path) {
        failure = fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
        return std::nullopt;
    }
    const auto& tracks = TrackManager::getInstance();
    auto node = tracks.resolveChainNode(*path);
    if (!node.valid()) {
        failure = fail(ErrorCode::NotFound, "nothing with modulation at devicePath");
        return std::nullopt;
    }
    return node;
}

HandlerResult modsSetName(MagdaApi& api, const juce::var& input, const RequestContext&) {
    HandlerResult failure = accepted();
    const auto node = modulationNode(input, failure);
    if (!node)
        return failure;
    const auto index = static_cast<int>(input["modIndex"]);
    if (index >= static_cast<int>(node->mods->size()))
        return fail(ErrorCode::NotFound, "mod " + juce::String(index) + " not found");
    api.undo().executeCommand(std::make_unique<SetModNameCommand>(*pathAt(input, "devicePath"),
                                                                  index, input["name"].toString()));
    return accepted();
}

HandlerResult macrosSetName(MagdaApi& api, const juce::var& input, const RequestContext&) {
    HandlerResult failure = accepted();
    const auto node = modulationNode(input, failure);
    if (!node)
        return failure;
    const auto index = static_cast<int>(input["macroIndex"]);
    if (index >= static_cast<int>(node->macros->size()))
        return fail(ErrorCode::NotFound, "macro " + juce::String(index) + " not found");
    api.undo().executeCommand(std::make_unique<SetMacroNameCommand>(
        *pathAt(input, "devicePath"), index, input["name"].toString()));
    return accepted();
}

HandlerResult modsSetCurve(MagdaApi& api, const juce::var& input, const RequestContext&) {
    HandlerResult failure = accepted();
    const auto node = modulationNode(input, failure);
    if (!node)
        return failure;
    const auto index = static_cast<int>(input["modIndex"]);
    if (index >= static_cast<int>(node->mods->size()))
        return fail(ErrorCode::NotFound, "mod " + juce::String(index) + " not found");
    std::vector<CurvePointData> points;
    for (const auto& json : *input["points"].getArray())
        if (!ProjectSerializer::deserializeCurvePointData(json, points.emplace_back()))
            return fail(ErrorCode::ValidationFailed, "point: " + ProjectSerializer::getLastError());
    const auto& mod = (*node->mods)[static_cast<std::size_t>(index)];
    api.undo().executeCommand(std::make_unique<SetModCurveCommand>(
        *pathAt(input, "devicePath"), index, mod.curvePreset, mod.curvePoints,
        static_cast<CurvePreset>(static_cast<int>(input["preset"])), std::move(points),
        "Set Curve"));
    return accepted();
}

HandlerResult sidechainsSetConfig(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "ownerPath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "ownerPath does not resolve");
    if (!elementExists(api, *path))
        return fail(ErrorCode::NotFound, "no device or rack at ownerPath");
    SidechainConfig config;
    if (!ProjectSerializer::deserializeSidechainConfig(input["config"], config))
        return fail(ErrorCode::ValidationFailed, "config: " + ProjectSerializer::getLastError());
    if (config.sourceTrackId != INVALID_TRACK_ID &&
        api.tracks().getTrack(config.sourceTrackId) == nullptr)
        return fail(ErrorCode::NotFound,
                    "source track " + juce::String(config.sourceTrackId) + " not found");
    api.undo().executeCommand(std::make_unique<SetSidechainConfigCommand>(*path, config));
    return accepted();
}

HandlerResult sendsSetAll(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto trackId = static_cast<TrackId>(static_cast<int>(input["trackId"]));
    const auto* track = api.tracks().getTrack(trackId);
    if (track == nullptr)
        return fail(ErrorCode::NotFound, "track " + juce::String(trackId) + " not found");
    std::vector<SendInfo> sends;
    for (const auto& json : *input["sends"].getArray())
        if (!ProjectSerializer::deserializeSendInfo(json, sends.emplace_back()))
            return fail(ErrorCode::ValidationFailed, "send: " + ProjectSerializer::getLastError());
    auto command = std::make_unique<SetTrackSendsCommand>(trackId, track->sends, std::move(sends));
    const auto* raw = command.get();
    api.undo().executeCommand(std::move(command));
    if (!raw->didApply())
        return fail(ErrorCode::ValidationFailed,
                    "the sends name a missing or repeated destination");
    return accepted();
}

HandlerResult routingSetStates(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::vector<TrackRoutingState> before;
    std::vector<TrackRoutingState> after;
    for (const auto& json : *input["states"].getArray()) {
        TrackRoutingState state;
        state.trackId = static_cast<TrackId>(static_cast<int>(json["trackId"]));
        const auto* track = api.tracks().getTrack(state.trackId);
        if (track == nullptr)
            return fail(ErrorCode::NotFound, "track " + juce::String(state.trackId) + " not found");
        state.audioInput = json["audioInput"].toString();
        state.midiInput = json["midiInput"].toString();
        state.audioOutput = json["audioOutput"].toString();
        state.midiOutput = json["midiOutput"].toString();
        state.midiInputChannel = static_cast<int>(json["midiInputChannel"]);
        state.midiOutputChannel = static_cast<int>(json["midiOutputChannel"]);
        before.push_back(track->routingState());
        after.push_back(std::move(state));
    }
    auto command = std::make_unique<SetTrackRoutingCommand>(std::move(before), std::move(after));
    const auto* raw = command.get();
    api.undo().executeCommand(std::move(command));
    if (!raw->didApply())
        return fail(ErrorCode::Conflict, "the routing could not be applied");
    return accepted();
}

HandlerResult tracksSetLayout(MagdaApi& api, const juce::var& input, const RequestContext&) {
    juce::String error;
    auto layout = readTrackLayout(input, error);
    if (layout && (error = trackLayoutError(*layout)).isEmpty()) {
        api.undo().executeCommand(std::make_unique<SetTrackLayoutCommand>(std::move(*layout)));
        return accepted();
    }
    return fail(ErrorCode::ValidationFailed, error);
}

HandlerResult tracksSetEnabled(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto trackId = static_cast<TrackId>(static_cast<int>(input["trackId"]));
    const bool enabled = input["enabled"];
    if (api.tracks().getTrack(trackId) == nullptr)
        return fail(ErrorCode::NotFound, "track " + juce::String(trackId) + " not found");
    if (enabled && !TrackManager::getInstance().getUnavailableDeviceNames(trackId).isEmpty())
        return fail(ErrorCode::Conflict, "the track holds a device this build cannot load");
    api.undo().executeCommand(std::make_unique<SetTrackEnabledCommand>(trackId, enabled));
    return accepted();
}

HandlerResult tracksSetMixerStrip(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto trackId = static_cast<TrackId>(static_cast<int>(input["trackId"]));
    if (api.tracks().getTrack(trackId) == nullptr)
        return fail(ErrorCode::NotFound, "track " + juce::String(trackId) + " not found");
    if (!input.hasProperty("channelWidth") && !input.hasProperty("faderTopInset"))
        return fail(ErrorCode::ValidationFailed, "give channelWidth or faderTopInset");
    if (input.hasProperty("channelWidth"))
        api.undo().executeCommand(std::make_unique<SetTrackMixerChannelWidthCommand>(
            trackId, static_cast<int>(input["channelWidth"])));
    if (input.hasProperty("faderTopInset"))
        api.undo().executeCommand(std::make_unique<SetTrackMixerFaderTopInsetCommand>(
            trackId, static_cast<int>(input["faderTopInset"])));
    return accepted();
}

HandlerResult masterUpdate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    if (input.getDynamicObject() == nullptr || input.getDynamicObject()->getProperties().isEmpty())
        return fail(ErrorCode::ValidationFailed, "give volume, pan or muted");
    if (input.hasProperty("volume"))
        api.undo().executeCommand(
            std::make_unique<SetMasterVolumeCommand>(static_cast<float>(input["volume"])));
    if (input.hasProperty("pan"))
        api.undo().executeCommand(
            std::make_unique<SetMasterPanCommand>(static_cast<float>(input["pan"])));
    if (input.hasProperty("muted"))
        api.undo().executeCommand(std::make_unique<SetMasterMuteCommand>(bool(input["muted"])));
    return accepted();
}

HandlerResult devicesSetAuthoredState(MagdaApi& api, const juce::var& input,
                                      const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "no device at devicePath");
    const auto state = input["state"].toString();
    api.undo().executeCommand(std::make_unique<SetDeviceAuthoredStateCommand>(*path, state));
    if (TrackManager::getInstance().getDeviceInChainByPath(*path)->pluginState != state)
        return fail(ErrorCode::Conflict, "the device does not take this state");
    return accepted();
}

HandlerResult devicesSetPads(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "no device at devicePath");
    PadRack pads;
    if (input["pads"].isObject()) {
        auto rack = std::make_unique<RackInfo>();
        if (!ProjectSerializer::deserializeRackInfo(input["pads"], *rack))
            return fail(ErrorCode::ValidationFailed, "pads: " + ProjectSerializer::getLastError());
        pads.reset(std::move(rack));
    }
    std::vector<EditPadsCommand::ChannelMix> mixes;
    for (const auto& item : *input["channels"].getArray())
        mixes.push_back({static_cast<TrackId>(static_cast<int>(item["trackId"])),
                         static_cast<float>(item["volume"]), static_cast<float>(item["pan"]),
                         static_cast<bool>(item["muted"]), static_cast<bool>(item["soloed"])});
    editPads(*path, "Set Pads", [gridPath = *path, pads = std::move(pads), mixes]() {
        setPadsState(gridPath, pads, mixes);
    });
    return accepted();
}

HandlerResult padsSetFader(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    const auto padIndex = static_cast<int>(input["padIndex"]);
    if (TrackManager::getInstance().getPad(*path, padIndex) == nullptr)
        return fail(ErrorCode::NotFound, "no pad " + juce::String(padIndex) + " at devicePath");
    const auto target = input["target"].toString() == "volume" ? SetPadFaderCommand::Target::Volume
                                                               : SetPadFaderCommand::Target::Pan;
    api.undo().executeCommand(std::make_unique<SetPadFaderCommand>(
        *path, padIndex, target, static_cast<float>(input["value"]), 0));
    return accepted();
}

HandlerResult devicesSetOutputGain(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = pathAt(input, "devicePath");
    if (!path)
        return fail(ErrorCode::ValidationFailed, "devicePath does not resolve");
    if (api.devices().getDevice(*path) == nullptr)
        return fail(ErrorCode::NotFound, "no device at devicePath");
    api.undo().executeCommand(makeSetOutputGainCommand(*path, static_cast<float>(input["gainDb"])));
    return accepted();
}

HandlerResult sourcesRestore(MagdaApi&, const juce::var& input, const RequestContext&) {
    juce::String error;
    const auto sources = readSourcesRestore(input, error);
    if (!sources)
        return fail(ErrorCode::ValidationFailed, error);
    if (const auto refusal = poolSources(*sources))
        return fail(ErrorCode::Conflict, *refusal);
    return accepted();
}

HandlerResult sessionSetScenes(MagdaApi& api, const juce::var& input, const RequestContext&) {
    juce::String error;
    auto scenes = readSessionScenes(input, error);
    if (!scenes)
        return fail(ErrorCode::ValidationFailed, error);
    api.undo().executeCommand(std::make_unique<SessionSceneCommand>(
        api.session(),
        [scenes = std::move(*scenes)](SessionApi& session) {
            auto state = session.captureSceneState();
            state.scenes = scenes.scenes;
            state.nextSceneId = scenes.nextSceneId;
            session.restoreSceneState(state);
            return true;
        },
        "Set Scenes"));
    return accepted();
}

/// One lane of automation.applyStates, checked against the lanes it does not replace.
std::optional<AutomationLaneState> readLaneState(const juce::var& item, juce::String& error) {
    AutomationLaneState state;
    state.index = static_cast<int>(item["index"]);
    if (!ProjectSerializer::deserializeAutomationLaneInfo(item["lane"], state.lane)) {
        error = "lane: " + ProjectSerializer::getLastError();
        return std::nullopt;
    }
    for (const auto& json : *item["clips"].getArray())
        if (!ProjectSerializer::deserializeAutomationClipInfo(json, state.clips.emplace_back())) {
            error = "clip: " + ProjectSerializer::getLastError();
            return std::nullopt;
        }
    auto listed = state.lane.clipIds;
    std::ranges::sort(listed);
    std::vector<AutomationClipId> given;
    for (const auto& clip : state.clips) {
        if (clip.laneId != state.lane.id) {
            error = "clip " + juce::String(clip.id) + " is on another lane";
            return std::nullopt;
        }
        given.push_back(clip.id);
    }
    std::ranges::sort(given);
    if (listed != given || std::ranges::adjacent_find(given) != given.end()) {
        error = "lane " + juce::String(state.lane.id) + " lists other clips than it carries";
        return std::nullopt;
    }
    return state;
}

HandlerResult automationApplyStates(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::vector<AutomationLaneId> remove;
    for (const auto& id : *input["remove"].getArray()) {
        remove.push_back(static_cast<AutomationLaneId>(static_cast<int>(id)));
        if (api.automation().getLane(remove.back()) == nullptr)
            return fail(ErrorCode::NotFound, "lane " + id.toString() + " not found");
    }
    std::vector<AutomationLaneState> lanes;
    juce::String error;
    for (const auto& item : *input["lanes"].getArray()) {
        auto state = readLaneState(item, error);
        if (!state)
            return fail(ErrorCode::ValidationFailed, error);
        const auto id = state->lane.id;
        if (std::ranges::contains(remove, id) ||
            std::ranges::contains(lanes, id, [](const auto& lane) { return lane.lane.id; }))
            return fail(ErrorCode::ValidationFailed,
                        "lane " + juce::String(id) + " is listed twice");
        lanes.push_back(std::move(*state));
    }
    // A lane keeps its target, and a clip its id, against every lane the call leaves alone.
    const auto replaced = [&](AutomationLaneId id) {
        return std::ranges::contains(remove, id) ||
               std::ranges::contains(lanes, id, [](const auto& lane) { return lane.lane.id; });
    };
    for (const auto& state : lanes) {
        if (const auto other = api.automation().getLaneForTarget(state.lane.target);
            other != INVALID_AUTOMATION_LANE_ID && other != state.lane.id && !replaced(other))
            return fail(ErrorCode::Conflict,
                        "lane " + juce::String(other) + " already automates that target");
        for (const auto& clip : state.clips)
            if (const auto* taken = api.automation().getClip(clip.id);
                taken != nullptr && taken->laneId != state.lane.id && !replaced(taken->laneId))
                return fail(ErrorCode::Conflict,
                            "automation clip " + juce::String(clip.id) + " is taken");
    }
    api.undo().executeCommand(
        std::make_unique<ApplyAutomationStatesCommand>(std::move(lanes), std::move(remove)));
    return accepted();
}

HandlerResult modsSetLinksEnabled(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::vector<SetModLinksEnabledCommand::ModLinkRef> links;
    const auto& tracks = TrackManager::getInstance();
    for (const auto& item : *input["links"].getArray()) {
        auto& link = links.emplace_back();
        const auto path = pathAt(item, "ownerPath");
        if (!path)
            return fail(ErrorCode::ValidationFailed, "ownerPath is not a device path");
        link.path = *path;
        link.modIndex = static_cast<int>(item["modIndex"]);
        if (!ProjectSerializer::deserializeAutomationTarget(item["target"], link.target))
            return fail(ErrorCode::ValidationFailed,
                        "target: " + ProjectSerializer::getLastError());
        const auto node = tracks.resolveChainNode(link.path);
        if (!node.valid() || link.modIndex >= static_cast<int>(node.mods->size()) ||
            (*node.mods)[static_cast<size_t>(link.modIndex)].getLink(link.target) == nullptr)
            return fail(ErrorCode::NotFound, "no such modulator link");
    }
    api.undo().executeCommand(
        std::make_unique<SetModLinksEnabledCommand>(std::move(links), bool(input["enabled"])));
    return accepted();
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

    const auto addEdit = [&](const char* name, const char* summary, OperationHandler handler,
                             const char* input) {
        add(name, summary, OperationAccess::Write, handler, parseSchema(input),
            parseSchema(kAcceptedOutputSchema));
    };
    addEdit("racks.restore", "Recreate a removed rack with its ids and contents at its place",
            &racksRestore, kRacksRestoreInputSchema);
    addEdit("chains.restore", "Recreate a removed rack chain with its ids, and the rack's bands",
            &chainsRestore, kChainsRestoreInputSchema);
    addEdit("racks.wrap", "Move devices and racks of one chain into a new rack with given ids",
            &racksWrap, kRacksWrapInputSchema);
    addEdit("chains.placeElement", "Move a device or rack to an index of any chain",
            &chainsPlaceElement, kChainsPlaceElementInputSchema);
    addEdit("devices.setBypassState", "Set a device's bypass and delta solo",
            &devicesSetBypassState, kDevicesSetBypassStateInputSchema);
    addEdit("racks.setState", "Set a rack's bypass, delta solo, volume, selector and bands",
            &racksSetState, kRacksSetStateInputSchema);
    addEdit("devices.applyState", "Apply a device state as history.edits gives it",
            &devicesApplyState, kDevicesApplyStateInputSchema);
    addEdit("devices.setInsertState", "Set an External Insert's routing and knobs from a state",
            &devicesSetInsertState, kDevicesSetInsertStateInputSchema);
    addEdit("devices.replaceWith", "Replace a device with a given one and retarget references",
            &devicesReplaceWith, kDevicesReplaceWithInputSchema);
    addEdit("tracks.applyChainState", "Apply a track chain state as history.edits gives it",
            &tracksApplyChainState, kTracksApplyChainStateInputSchema);
    addEdit("mods.setName", "Rename a modulator by index", &modsSetName, kModsSetNameInputSchema);
    addEdit("macros.setName", "Rename a macro by index", &macrosSetName, kMacrosSetNameInputSchema);
    addEdit("mods.setCurve", "Set a modulator's curve preset and points", &modsSetCurve,
            kModsSetCurveInputSchema);
    addEdit("sidechains.setConfig", "Set a device or rack sidechain as a project file writes it",
            &sidechainsSetConfig, kSidechainsSetConfigInputSchema);
    addEdit("sends.setAll", "Set a track's sends, with their ids, as a project file writes them",
            &sendsSetAll, kSendsSetAllInputSchema);
    addEdit("routing.setStates", "Set tracks' inputs, outputs and MIDI channels", &routingSetStates,
            kRoutingSetStatesInputSchema);
    addEdit("automation.applyStates",
            "Set automation lanes to the states history.edits gives, with their clips, points and "
            "ids, creating missing ones, and remove others",
            &automationApplyStates, kAutomationApplyStatesInputSchema);
    addEdit("mods.setLinksEnabled", "Turn modulator links on or off", &modsSetLinksEnabled,
            kModsSetLinksEnabledInputSchema);
    addEdit("tracks.setLayout",
            "Set the track order and tree: each track's parent, children and output",
            &tracksSetLayout, kTracksSetLayoutInputSchema);
    addEdit("tracks.setEnabled", "Switch a track on or off", &tracksSetEnabled,
            kTracksSetEnabledInputSchema);
    addEdit("tracks.setMixerStrip", "Set a track's mixer channel width or fader inset",
            &tracksSetMixerStrip, kTracksSetMixerStripInputSchema);
    addEdit("master.update", "Set the master track's volume, pan or mute", &masterUpdate,
            kMasterUpdateInputSchema);
    addEdit("devices.setAuthoredState", "Set a device's state document as history.edits gives it",
            &devicesSetAuthoredState, kDevicesSetAuthoredStateInputSchema);
    addEdit("devices.setPads", "Set a Drum Grid's pads and the mix of their channels",
            &devicesSetPads, kDevicesSetPadsInputSchema);
    addEdit("pads.setFader", "Set a pad's level in dB or its pan", &padsSetFader,
            kPadsSetFaderInputSchema);
    addEdit("devices.setOutputGain", "Set a device's output gain in dB", &devicesSetOutputGain,
            kDevicesSetOutputGainInputSchema);
    addEdit("sources.restore", "Pool media files under the source ids history.edits gives them",
            &sourcesRestore, kSourcesRestoreInputSchema);
    addEdit("session.setScenes", "Set the session scenes, with their ids", &sessionSetScenes,
            kSessionSetScenesInputSchema);
    addEdit("markers.setAll", "Set the timeline markers, with their ids", &handlers::markersSetAll,
            kMarkersSetAllInputSchema);
    addEdit("project.setTimeSignatureChanges",
            "Set the time signature changes after bar 1, each on a bar line, replacing all of them",
            &handlers::projectSetTimeSignatureChanges, kProjectSetTimeSignatureChangesInputSchema);
}

}  // namespace magda::remote
