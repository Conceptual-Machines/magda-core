// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RestoreCommands.hpp"

#include <algorithm>
#include <functional>

#include "../project/serialization/ProjectSerializer.hpp"
#include "ClipManager.hpp"
#include "RackInfo.hpp"

namespace magda {

namespace {

std::function<juce::var(const ChainNodePath&)>& devicePathWriter() {
    static std::function<juce::var(const ChainNodePath&)> writer;
    return writer;
}

juce::var routingToVar(const ExternalTrackRouting& routing) {
    juce::Array<juce::var> tracks;
    for (const auto& track : routing.tracks) {
        juce::Array<juce::var> sends;
        for (const auto& send : track.sends)
            sends.add(ProjectSerializer::serializeSendInfo(send));
        tracks.add(editParams({{"trackId", track.trackId},
                               {"sends", sends},
                               {"audioInputDevice", track.audioInputDevice},
                               {"midiInputDevice", track.midiInputDevice},
                               {"midiOutputDevice", track.midiOutputDevice},
                               {"midiInputBeforeAudio", track.midiInputBeforeAudio}}));
    }
    juce::Array<juce::var> sidechains;
    for (const auto& sidechain : routing.sidechains)
        sidechains.add(editParams(
            {{"nodePath", toVar(sidechain.nodePath)},
             {"config", ProjectSerializer::serializeSidechainConfig(sidechain.config)}}));
    return editParams({{"tracks", tracks}, {"sidechains", sidechains}});
}

const juce::Array<juce::var>& listAt(const juce::var& object, const char* key) {
    static const juce::Array<juce::var> empty;
    const auto* list = object[key].getArray();
    return list != nullptr ? *list : empty;
}

bool routingFromVar(const juce::var& json, ExternalTrackRouting& routing, juce::String& error) {
    for (const auto& entry : listAt(json, "tracks")) {
        ExternalTrackRouting::Routing track;
        track.trackId = static_cast<TrackId>(static_cast<int>(entry["trackId"]));
        for (const auto& sendJson : listAt(entry, "sends")) {
            SendInfo send;
            if (!ProjectSerializer::deserializeSendInfo(sendJson, send)) {
                error = "routing send: " + ProjectSerializer::getLastError();
                return false;
            }
            track.sends.push_back(send);
        }
        track.audioInputDevice = entry["audioInputDevice"].toString();
        track.midiInputDevice = entry["midiInputDevice"].toString();
        track.midiOutputDevice = entry["midiOutputDevice"].toString();
        track.midiInputBeforeAudio = entry["midiInputBeforeAudio"].toString();
        routing.tracks.push_back(std::move(track));
    }
    for (const auto& entry : listAt(json, "sidechains")) {
        ExternalTrackRouting::Sidechain sidechain;
        if (!fromVar(entry["nodePath"], sidechain.nodePath)) {
            error = "routing sidechain: nodePath does not decode";
            return false;
        }
        if (!ProjectSerializer::deserializeSidechainConfig(entry["config"], sidechain.config)) {
            error = "routing sidechain: " + ProjectSerializer::getLastError();
            return false;
        }
        routing.sidechains.push_back(std::move(sidechain));
    }
    return true;
}

}  // namespace

void setDevicePathWriter(std::function<juce::var(const ChainNodePath&)> writer) {
    devicePathWriter() = std::move(writer);
}

juce::var devicePathParam(const ChainNodePath& path) {
    const auto& writer = devicePathWriter();
    return writer ? writer(path) : juce::var();
}

std::vector<RestoredTrack> collectTrackSubtree(TrackId trackId) {
    auto& tm = TrackManager::getInstance();
    auto& clipManager = ClipManager::getInstance();
    std::vector<RestoredTrack> records;

    const std::function<void(TrackId)> descend = [&](TrackId id) {
        const auto* track = tm.getTrack(id);
        if (track == nullptr)
            return;

        RestoredTrack record;
        record.track = *track;
        record.position = tm.restorePositionOf(id);
        for (auto clipId : clipManager.getClipsOnTrack(id))
            if (const auto* clip = clipManager.getClip(clipId))
                record.clips.push_back(*clip);
        records.push_back(std::move(record));

        for (auto childId : track->childIds)
            descend(childId);
    };
    descend(trackId);

    // By where each stood, so refilling the list left to right lands every one
    // of them on its own index.
    std::stable_sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
        return a.position.trackIndex < b.position.trackIndex;
    });
    return records;
}

void restoreTracks(const TrackRestore& restore) {
    auto& trackManager = TrackManager::getInstance();
    auto& clipManager = ClipManager::getInstance();

    // In one batch, so a grid's pad channels are back before anything syncs
    // them against its pads (#3010).
    TrackManager::BatchScope batch;

    // Ascending by where each stood, so the list refills left to right. A child
    // restored before its parent finds no parent to rejoin, and needs none: the
    // parent's own stored childIds still names it.
    for (const auto& record : restore.tracks) {
        trackManager.restoreTrack(record.track, record.position);
        for (const auto& clip : record.clips)
            clipManager.restoreClip(clip);
    }

    // After the tracks are back, so a send, an input or a sidechain naming one
    // of them names something that exists again.
    trackManager.restoreExternalRouting(restore.routing);
}

EditOperation tracksRestoreOperation(const TrackRestore& restore) {
    juce::Array<juce::var> tracks;
    for (const auto& record : restore.tracks) {
        juce::Array<juce::var> clips;
        for (const auto& clip : record.clips)
            clips.add(ProjectSerializer::serializeClipInfo(clip));
        tracks.add(editParams({{"track", ProjectSerializer::serializeTrackInfo(record.track)},
                               {"trackIndex", record.position.trackIndex},
                               {"siblingIndex", record.position.siblingIndex},
                               {"clips", clips}}));
    }
    return {"tracks.restore", editParams({{"trackId", restore.rootId},
                                          {"tracks", tracks},
                                          {"routing", routingToVar(restore.routing)}})};
}

std::optional<TrackRestore> readTrackRestore(const juce::var& params, juce::String& error) {
    TrackRestore restore;
    restore.rootId = static_cast<TrackId>(static_cast<int>(params["trackId"]));
    for (const auto& entry : listAt(params, "tracks")) {
        RestoredTrack record;
        if (!ProjectSerializer::deserializeTrackInfo(entry["track"], record.track)) {
            error = "track: " + ProjectSerializer::getLastError();
            return std::nullopt;
        }
        record.position.trackIndex = static_cast<int>(entry.getProperty("trackIndex", -1));
        record.position.siblingIndex = static_cast<int>(entry.getProperty("siblingIndex", -1));
        for (const auto& clipJson : listAt(entry, "clips")) {
            ClipInfo clip;
            if (!ProjectSerializer::deserializeClipInfo(clipJson, clip)) {
                error = "clip: " + ProjectSerializer::getLastError();
                return std::nullopt;
            }
            record.clips.push_back(std::move(clip));
        }
        restore.tracks.push_back(std::move(record));
    }
    if (!routingFromVar(params["routing"], restore.routing, error))
        return std::nullopt;
    return restore;
}

RestoreTracksCommand::RestoreTracksCommand(TrackRestore restore) : restore_(std::move(restore)) {}

void RestoreTracksCommand::execute() {
    if (restore_.tracks.empty() || TrackManager::getInstance().getTrack(restore_.rootId) != nullptr)
        return;
    restoreTracks(restore_);
    executed_ = TrackManager::getInstance().getTrack(restore_.rootId) != nullptr;
}

void RestoreTracksCommand::undo() {
    if (!executed_)
        return;
    TrackManager::getInstance().deleteTrack(restore_.rootId);
    executed_ = false;
}

EditForm trackCreationForm(const TrackRestore& restore) {
    return EditForm{{tracksRestoreOperation(restore)},
                    {{"tracks.delete", editParams({{"trackId", restore.rootId}})}}};
}

std::optional<EditForm> RestoreTracksCommand::editForm() const {
    return trackCreationForm(restore_);
}

bool restoreDeviceAt(const ChainNodePath& devicePath, const DeviceInfo& device, int index) {
    auto& tm = TrackManager::getInstance();
    // The two flat sections hold bare devices in their own list, which the
    // chain-element insert cannot address.
    if (devicePath.isPostFx() || devicePath.isMixerAnalysis())
        return tm.insertFlatSectionDeviceByPath(devicePath, device, index);

    // With ids preserved: the ordinary add path stamps a fresh DeviceId, leaving every
    // automation lane, macro link and alias that targeted the device pointing at nothing.
    std::vector<ChainElement> elements;
    elements.push_back(makeDeviceElement(device));
    return tm.insertChainElementsByPath(devicePath.parentChain(), std::move(elements), index,
                                        /*reassignIds=*/false);
}

std::optional<EditForm> deviceRemovalForm(const ChainNodePath& devicePath, int index,
                                          const DeviceInfo& device) {
    const auto path = devicePathParam(devicePath);
    if (path.isVoid() || devicePath.isPadOwned())
        return std::nullopt;
    return EditForm{{{"devices.remove", editParams({{"devicePath", path}})}},
                    {{"devices.restore",
                      editParams({{"devicePath", path},
                                  {"index", index},
                                  {"device", ProjectSerializer::serializeDeviceInfo(device)}})}}};
}

bool restoreRackAt(const ChainNodePath& rackPath, const RackInfo& rack, int index) {
    std::vector<ChainElement> elements;
    elements.push_back(makeRackElement(rack));
    return TrackManager::getInstance().insertChainElementsByPath(
        rackPath.parentChain(), std::move(elements), index, /*reassignIds=*/false);
}

std::optional<EditForm> reversedForm(std::optional<EditForm> form) {
    if (form)
        std::swap(form->forward, form->inverse);
    return form;
}

std::optional<EditForm> rackRemovalForm(const ChainNodePath& rackPath, int index,
                                        const RackInfo& rack) {
    const auto path = devicePathParam(rackPath);
    if (path.isVoid() || rackPath.isPadOwned())
        return std::nullopt;
    return EditForm{
        {{"racks.remove", editParams({{"rackPath", path}})}},
        {{"racks.restore", editParams({{"rackPath", path},
                                       {"index", index},
                                       {"rack", ProjectSerializer::serializeRackInfo(rack)}})}}};
}

std::optional<EditForm> chainRemovalForm(const ChainNodePath& chainPath, int index,
                                         const ChainInfo& chain,
                                         const std::vector<Crossover>& crossovers) {
    const auto path = devicePathParam(chainPath);
    if (path.isVoid() || chainPath.isPadOwned())
        return std::nullopt;
    return EditForm{
        {{"chains.remove", editParams({{"chainPath", path}})}},
        {{"chains.restore",
          editParams({{"chainPath", path},
                      {"index", index},
                      {"chain", ProjectSerializer::serializeChainInfo(chain)},
                      {"crossovers", ProjectSerializer::serializeCrossovers(crossovers)}})}}};
}

ChainNodePath elementPathIn(const ChainNodePath& chainPath, const ChainElement& element) {
    if (isRack(element))
        return chainPath.withRack(getRack(element).id);
    const auto deviceId = getDevice(element).id;
    return chainPath.steps.empty() ? ChainNodePath::topLevelDevice(chainPath.trackId, deviceId)
                                   : chainPath.withDevice(deviceId);
}

std::optional<EditOperation> elementRestoreOperation(const ChainNodePath& chainPath,
                                                     const ChainElement& element, int index) {
    const auto elementPath = elementPathIn(chainPath, element);
    const auto path = devicePathParam(elementPath);
    if (path.isVoid() || elementPath.isPadOwned())
        return std::nullopt;
    if (isRack(element))
        return EditOperation{
            "racks.restore",
            editParams({{"rackPath", path},
                        {"index", index},
                        {"rack", ProjectSerializer::serializeRackInfo(getRack(element))}})};
    return EditOperation{
        "devices.restore",
        editParams({{"devicePath", path},
                    {"index", index},
                    {"device", ProjectSerializer::serializeDeviceInfo(getDevice(element))}})};
}

std::optional<EditOperation> elementRemovalOperation(const ChainNodePath& elementPath) {
    const auto path = devicePathParam(elementPath);
    if (path.isVoid() || elementPath.isPadOwned())
        return std::nullopt;
    if (elementPath.getType() == ChainNodeType::Rack)
        return EditOperation{"racks.remove", editParams({{"rackPath", path}})};
    return EditOperation{"devices.remove", editParams({{"devicePath", path}})};
}

std::optional<EditOperation> placeElementOperation(const ChainNodePath& elementPath,
                                                   const ChainNodePath& chainPath, int index) {
    const auto element = devicePathParam(elementPath);
    const auto chain = devicePathParam(chainPath);
    if (element.isVoid() || chain.isVoid() || elementPath.isPadOwned() || chainPath.isPadOwned())
        return std::nullopt;
    return EditOperation{
        "chains.placeElement",
        editParams({{"elementPath", element}, {"chainPath", chain}, {"index", index}})};
}

std::optional<EditOperation> crossoversOperation(const ChainNodePath& rackPath,
                                                 const std::vector<Crossover>& crossovers) {
    const auto path = devicePathParam(rackPath);
    if (path.isVoid())
        return std::nullopt;
    return EditOperation{
        "racks.setState",
        editParams({{"rackPath", path},
                    {"crossovers", ProjectSerializer::serializeCrossovers(crossovers)}})};
}

RestoreRackCommand::RestoreRackCommand(ChainNodePath rackPath, RackInfo rack, int index)
    : rackPath_(std::move(rackPath)), rack_(std::move(rack)), index_(index) {}

void RestoreRackCommand::execute() {
    executed_ = restoreRackAt(rackPath_, rack_, index_) &&
                TrackManager::getInstance().getRackByPath(rackPath_) != nullptr;
}

void RestoreRackCommand::undo() {
    if (!executed_)
        return;
    TrackManager::getInstance().removeRackFromChainByPath(rackPath_);
    executed_ = false;
}

std::optional<EditForm> RestoreRackCommand::editForm() const {
    return reversedForm(rackRemovalForm(rackPath_, index_, rack_));
}

RestoreChainCommand::RestoreChainCommand(ChainNodePath chainPath, ChainInfo chain, int index,
                                         std::optional<std::vector<Crossover>> crossovers)
    : chainPath_(std::move(chainPath)),
      chain_(std::move(chain)),
      index_(index),
      crossovers_(std::move(crossovers)) {}

void RestoreChainCommand::execute() {
    auto& tm = TrackManager::getInstance();
    const auto rackPath = chainPath_.parent();
    const auto* rack = tm.getRackByPath(rackPath);
    if (rack == nullptr || tm.getChainByPath(chainPath_) != nullptr)
        return;
    previousCrossovers_ = rack->crossovers;
    if (!tm.insertChainIntoRackByPath(rackPath, chain_, index_))
        return;
    if (crossovers_)
        tm.setRackCrossovers(rackPath, *crossovers_);
    executed_ = tm.getChainByPath(chainPath_) != nullptr;
}

void RestoreChainCommand::undo() {
    if (!executed_)
        return;
    auto& tm = TrackManager::getInstance();
    tm.removeChainByPath(chainPath_);
    tm.setRackCrossovers(chainPath_.parent(), previousCrossovers_);
    executed_ = false;
}

std::optional<EditForm> RestoreChainCommand::editForm() const {
    auto form = reversedForm(
        chainRemovalForm(chainPath_, index_, chain_, crossovers_.value_or(previousCrossovers_)));
    if (!form)
        return std::nullopt;
    if (!crossovers_)
        form->forward[0].params.getDynamicObject()->removeProperty("crossovers");
    if (auto bands = crossoversOperation(chainPath_.parent(), previousCrossovers_))
        form->inverse.push_back(std::move(*bands));
    return form;
}

RestoreDeviceCommand::RestoreDeviceCommand(ChainNodePath devicePath, DeviceInfo device, int index)
    : devicePath_(std::move(devicePath)), device_(std::move(device)), index_(index) {}

void RestoreDeviceCommand::execute() {
    executed_ = restoreDeviceAt(devicePath_, device_, index_);
}

void RestoreDeviceCommand::undo() {
    if (!executed_)
        return;
    TrackManager::getInstance().removeDeviceFromChainByPath(devicePath_);
    executed_ = false;
}

std::optional<EditForm> RestoreDeviceCommand::editForm() const {
    auto removal = deviceRemovalForm(devicePath_, index_, device_);
    if (!removal)
        return std::nullopt;
    std::swap(removal->forward, removal->inverse);
    return removal;
}

}  // namespace magda
