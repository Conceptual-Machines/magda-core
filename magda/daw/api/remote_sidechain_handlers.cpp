// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <optional>
#include <vector>

#include "../core/DeviceInfo.hpp"
#include "device_api.hpp"
#include "magda_api.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"
#include "track_api.hpp"

namespace magda::remote::handlers {

namespace {
juce::var sidechainViewJson(const SidechainView& view) {
    auto* object = new juce::DynamicObject();
    object->setProperty("ownerPath", toJson(makeDevicePathDto(view.ownerPath)));
    object->setProperty("ownerType",
                        view.ownerKind == SidechainOwnerKind::Device ? "device" : "rack");
    juce::Array<juce::var> supportedTypes;
    if (view.capabilities.audio)
        supportedTypes.add("audio");
    if (view.capabilities.midi)
        supportedTypes.add("midi");
    object->setProperty("supportedTypes", supportedTypes);
    object->setProperty("audioChannels", view.capabilities.audioChannels);
    juce::Array<juce::var> tapPoints;
    for (const auto tapPoint : view.capabilities.tapPoints)
        tapPoints.add(modTapPointName(tapPoint));
    object->setProperty("supportedTapPoints", tapPoints);
    object->setProperty("supportsGain", view.capabilities.gain);
    object->setProperty("gainDbMin", -60.0);
    object->setProperty("gainDbMax", 24.0);
    object->setProperty("supportsListen", view.capabilities.listen);
    object->setProperty("supportsKeyFilter", view.capabilities.keyFilter);
    object->setProperty("supportsNoteRange", view.capabilities.noteRange);
    juce::Array<juce::var> mappings;
    for (const auto& mapping : view.capabilities.channelMappings)
        mappings.add(mapping);
    object->setProperty("supportedChannelMappings", mappings);
    object->setProperty("sourceEndpointId",
                        view.sourceEndpointId ? juce::var(*view.sourceEndpointId) : juce::var());
    object->setProperty("type", sidechainTypeName(view.type));
    object->setProperty("tapPoint", modTapPointName(view.tapPoint));
    object->setProperty("gainDb", view.gainDb);
    object->setProperty("enabled", view.enabled);
    object->setProperty("listen", view.listen);
    object->setProperty("highPassEnabled", view.highPassEnabled);
    object->setProperty("highPassHz", view.highPassHz);
    object->setProperty("lowPassEnabled", view.lowPassEnabled);
    object->setProperty("lowPassHz", view.lowPassHz);
    object->setProperty("noteLow", view.noteLow);
    object->setProperty("noteHigh", view.noteHigh);
    object->setProperty("channelMapping", view.channelMapping);
    return object;
}

/// The device or rack @p input's ownerPath addresses; nothing for any other node.
std::optional<ChainNodePath> sidechainOwnerPath(const juce::var& input) {
    auto path = toChainNodePath(devicePathFromJson(input["ownerPath"]));
    if (path && path->getType() != ChainNodeType::Device &&
        path->getType() != ChainNodeType::TopLevelDevice && path->getType() != ChainNodeType::Rack)
        path.reset();
    return path;
}
}  // namespace

HandlerResult sidechainsList(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::optional<TrackId> trackId;
    if (has(input, "trackId")) {
        trackId = static_cast<TrackId>(readInt(input, "trackId"));
        if (api.tracks().getTrack(*trackId) == nullptr)
            return notFound("track", *trackId);
    }
    std::vector<juce::var> items;
    for (const auto& sidechain : api.devices().getSidechains(trackId))
        items.push_back(sidechainViewJson(sidechain));
    return HandlerResult::ok(toJsonArray(items));
}

HandlerResult sidechainsGet(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = sidechainOwnerPath(input);
    if (!path)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "ownerPath must address a device or rack");
    const auto sidechain = api.devices().getSidechain(*path);
    if (!sidechain)
        return HandlerResult::fail(ErrorCode::NotFound, "no device or rack at ownerPath");
    return HandlerResult::ok(sidechainViewJson(*sidechain));
}

HandlerResult sidechainsSet(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto path = sidechainOwnerPath(input);
    if (!path)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "ownerPath must address a device or rack");

    SidechainPatch patch;
    if (const auto* object = input.getDynamicObject();
        object != nullptr && object->hasProperty("sourceEndpointId")) {
        if (input["sourceEndpointId"].isVoid())
            patch.sourceEndpointId.emplace(std::nullopt);
        else
            patch.sourceEndpointId.emplace(input["sourceEndpointId"].toString());
    }
    if (has(input, "type"))
        patch.type = input["type"].toString() == "audio" ? SidechainConfig::Type::Audio
                                                         : SidechainConfig::Type::MIDI;
    if (has(input, "tapPoint"))
        patch.tapPoint = modTapPointFromName(input["tapPoint"].toString());
    if (has(input, "gainDb"))
        patch.gainDb = static_cast<float>(readDouble(input, "gainDb"));
    if (has(input, "enabled"))
        patch.enabled = readBool(input, "enabled");
    if (has(input, "listen"))
        patch.listen = readBool(input, "listen");
    if (has(input, "highPassEnabled"))
        patch.highPassEnabled = readBool(input, "highPassEnabled");
    if (has(input, "highPassHz"))
        patch.highPassHz = static_cast<float>(readDouble(input, "highPassHz"));
    if (has(input, "lowPassEnabled"))
        patch.lowPassEnabled = readBool(input, "lowPassEnabled");
    if (has(input, "lowPassHz"))
        patch.lowPassHz = static_cast<float>(readDouble(input, "lowPassHz"));
    if (has(input, "noteLow"))
        patch.noteLow = readInt(input, "noteLow");
    if (has(input, "noteHigh"))
        patch.noteHigh = readInt(input, "noteHigh");
    if (has(input, "channelMapping"))
        patch.channelMapping = input["channelMapping"].toString();

    auto result = api.devices().setSidechain(*path, patch);
    switch (result.status) {
        case SetSidechainStatus::OwnerNotFound:
            return HandlerResult::fail(ErrorCode::NotFound, "no device or rack at ownerPath");
        case SetSidechainStatus::EndpointNotFound:
            return HandlerResult::fail(ErrorCode::NotFound,
                                       "sidechain source endpoint is unavailable");
        case SetSidechainStatus::Incompatible:
            return HandlerResult::fail(
                ErrorCode::Conflict, "sidechain fields are incompatible with the owner or source");
        case SetSidechainStatus::FeedbackCycle:
            return HandlerResult::fail(ErrorCode::Conflict,
                                       "sidechain change would create a feedback cycle");
        case SetSidechainStatus::ApplyFailed:
            return HandlerResult::fail(ErrorCode::InternalError,
                                       "sidechain change could not be committed");
        case SetSidechainStatus::Applied:
        case SetSidechainStatus::Unchanged:
            break;
    }
    if (!result.sidechain)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "updated sidechain state is unavailable");

    auto* payload = new juce::DynamicObject();
    payload->setProperty("sidechain", sidechainViewJson(*result.sidechain));
    payload->setProperty("referenceImpact",
                         toJson(makeReferenceImpactResultDto(result.referenceImpact)));
    return result.status == SetSidechainStatus::Unchanged ? HandlerResult::unchanged(payload)
                                                          : HandlerResult::ok(payload);
}

}  // namespace magda::remote::handlers
