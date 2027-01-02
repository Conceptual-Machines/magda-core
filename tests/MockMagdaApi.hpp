// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Header-only test double for magda::MagdaApi. Provides minimal
// implementations of every sub-interface - Selection, Track, Clip,
// Session, Project, and Undo are functional enough for tests; Automation
// and Alias are inert stubs that abort on use (the binding tests don't touch them).
//
// The mock records writes (set_volume, set_muted, etc.) into vectors so
// tests can assert what the bindings invoked. Reads are seeded by
// populating the public state members directly.

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "magda/daw/api/alias_api.hpp"
#include "magda/daw/api/automation_api.hpp"
#include "magda/daw/api/clip_api.hpp"
#include "magda/daw/api/device_api.hpp"
#include "magda/daw/api/focused_api.hpp"
#include "magda/daw/api/groove_api.hpp"
#include "magda/daw/api/magda_api.hpp"
#include "magda/daw/api/midi_api.hpp"
#include "magda/daw/api/plugin_api.hpp"
#include "magda/daw/api/project_api.hpp"
#include "magda/daw/api/selection_api.hpp"
#include "magda/daw/api/session_api.hpp"
#include "magda/daw/api/track_api.hpp"
#include "magda/daw/api/transport_api.hpp"
#include "magda/daw/api/undo_api.hpp"
#include "magda/daw/api/view_api_live.hpp"
#include "magda/daw/core/ClipInfo.hpp"
#include "magda/daw/core/ClipTypes.hpp"
#include "magda/daw/core/ParameterUtils.hpp"
#include "magda/daw/core/RackChannels.hpp"
#include "magda/daw/core/TrackInfo.hpp"
#include "magda/daw/core/TrackTypes.hpp"
#include "magda/daw/core/TypeIds.hpp"
// UndoableCommand's full definition lives in UndoManager.hpp; undo_api.hpp
// only forward-declares it. We need the complete type because StubUndoApi
// takes std::unique_ptr<UndoableCommand> by value - MSVC instantiates
// ~unique_ptr eagerly when parsing the inline body, and the default
// deleter static_asserts on a complete type.
#include "magda/daw/api/remote_project_commands.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/ProjectInfo.hpp"

namespace magda::test {

// ---- inert stubs for sub-APIs the bindings don't exercise -------------

class StubAutomationApi : public AutomationApi {
  public:
    /// Seedable, unlike the rest of this stub. `automation.listLanes` backs the
    /// `automation` subscription topic, so enumerating lanes has to be a read a
    /// test can drive rather than an abort.
    std::vector<AutomationLaneInfo> lanes;

    AutomationLaneId createLane(const AutomationTarget&, AutomationLaneType) override {
        std::abort();
    }
    AutomationLaneId getLaneForTarget(const AutomationTarget&) const override {
        std::abort();
    }
    AutomationLaneInfo* getLane(AutomationLaneId) override {
        std::abort();
    }
    const AutomationLaneInfo* getLane(AutomationLaneId) const override {
        std::abort();
    }
    AutomationPointId addPoint(AutomationLaneId, double, double, AutomationCurveType) override {
        std::abort();
    }
    void clearLanePoints(AutomationLaneId) override {
        std::abort();
    }
    const std::vector<AutomationLaneInfo>& getLanes() const override {
        return lanes;
    }
    std::vector<AutomationLaneId> getLanesForTrack(TrackId) const override {
        std::abort();
    }
    std::vector<AutomationLaneId> getEditScopedLanes() const override {
        std::abort();
    }
    const std::vector<AutomationClipInfo>& getClips() const override {
        std::abort();
    }
    bool setLanePoints(AutomationLaneId, std::vector<AutomationPoint>) override {
        std::abort();
    }
    bool deleteLane(AutomationLaneId) override {
        std::abort();
    }
    bool retypeEmptyLane(AutomationLaneId, AutomationLaneType) override {
        std::abort();
    }
    AutomationClipId createClip(AutomationLaneId, double, double) override {
        std::abort();
    }
    AutomationClipInfo* getClip(AutomationClipId) override {
        std::abort();
    }
    const AutomationClipInfo* getClip(AutomationClipId) const override {
        std::abort();
    }
    void deleteClip(AutomationClipId) override {
        std::abort();
    }
    void moveClip(AutomationClipId, double) override {
        std::abort();
    }
    void resizeClip(AutomationClipId, double, bool) override {
        std::abort();
    }
    AutomationClipId duplicateClip(AutomationClipId) override {
        std::abort();
    }
    void setClipName(AutomationClipId, const juce::String&) override {
        std::abort();
    }
    void setClipColour(AutomationClipId, juce::Colour) override {
        std::abort();
    }
    void setClipLooping(AutomationClipId, bool) override {
        std::abort();
    }
    void setClipLoopLength(AutomationClipId, double) override {
        std::abort();
    }
    void setClipPoints(AutomationClipId, std::vector<AutomationPoint>) override {
        std::abort();
    }
    void beginNotificationBatch() override {
        std::abort();
    }
    void endNotificationBatch() override {
        std::abort();
    }

    std::vector<AutomationTarget> held;
    bool isUserHolding(const AutomationTarget& target) const override {
        return std::ranges::find(held, target) != held.end();
    }
};

class StubAliasApi : public AliasApi {
  public:
    AliasRegistry& aliasRegistry() override {
        std::abort();
    }
    ResolverRegistry& resolverRegistry() override {
        std::abort();
    }
};

class StubUndoApi : public UndoApi {
  public:
    int executeCalls = 0;
    int compoundDepth = 0;

    /// Descriptions of every compound opened, in order, and the depth reached.
    /// The remote dispatcher promises one named undo step per mutating request,
    /// which is only assertable if the names and the nesting are both visible.
    std::vector<juce::String> compoundDescriptions;
    int maxCompoundDepth = 0;

    /// Retained, not dropped: callers read ids off the raw pointer after this
    /// returns, so destroying the command here would dangle them. Deliberately
    /// not executed - commands act on the real singletons, which a mock-facade
    /// test is not driving.
    std::vector<std::unique_ptr<UndoableCommand>> commands;

    void executeCommand(std::unique_ptr<UndoableCommand> command) override {
        ++executeCalls;
        // The meter commands act on the mock's project facade alone, so they can run.
        if (dynamic_cast<remote::SetProjectMeterCommand*>(command.get()) != nullptr ||
            dynamic_cast<remote::SetTimeSignatureChangesCommand*>(command.get()) != nullptr)
            command->execute();
        commands.push_back(std::move(command));
    }
    std::vector<juce::String> compoundAuthors;
    void beginCompound(const juce::String& description, const juce::String& author) override {
        ++compoundDepth;
        maxCompoundDepth = std::max(maxCompoundDepth, compoundDepth);
        compoundDescriptions.push_back(description);
        compoundAuthors.push_back(author);
    }
    void endCompound() override {
        --compoundDepth;
    }
    int rollbacks = 0;
    void rollbackCompound() override {
        ++rollbacks;
    }
    void beginUnrecorded() override {
        ++compoundDepth;
    }
    std::optional<std::vector<EditOperation>> endUnrecorded() override {
        --compoundDepth;
        return std::vector<EditOperation>{};
    }

    /// Seeded by tests; undo() and redo() move the top step between them.
    std::vector<UndoStep> undoStack;  // oldest first
    std::vector<UndoStep> redoStack;  // next redo last
    std::uint64_t moveStamp = 0;
    std::vector<UndoStep> undoSteps() const override {
        return undoStack;
    }
    std::vector<UndoStep> redoSteps() const override {
        return {redoStack.rbegin(), redoStack.rend()};
    }
    bool undo() override {
        if (undoStack.empty())
            return false;
        redoStack.push_back(undoStack.back());
        redoStack.back().revision = moveStamp;
        undoStack.pop_back();
        return true;
    }
    bool redo() override {
        if (redoStack.empty())
            return false;
        undoStack.push_back(redoStack.back());
        undoStack.back().revision = moveStamp;
        redoStack.pop_back();
        return true;
    }
};

// ---- functional sub-APIs ---------------------------------------------

class MockSelectionApi : public SelectionApi {
  public:
    // State (writeable by tests to seed reads)
    TrackId selectedTrack = INVALID_TRACK_ID;
    ClipId selectedClip = INVALID_CLIP_ID;
    std::unordered_set<ClipId> selectedClips;
    ChainNodePath selectedChainNode;
    AutomationLaneId selectedAutomationLane = INVALID_AUTOMATION_LANE_ID;
    bool noteSelectionPresent = false;
    ClipId noteSelectionClipId = INVALID_CLIP_ID;
    std::vector<size_t> noteSelectionIndices;

    // Captured writes
    std::vector<TrackId> trackSelections;
    std::vector<std::unordered_set<TrackId>> tracksSelections;
    std::vector<ClipId> clipSelections;
    std::vector<std::unordered_set<ClipId>> clipsSelections;
    int clearNoteCalls = 0;
    int clearSelectionCalls = 0;

    TrackId getSelectedTrack() const override {
        return selectedTrack;
    }
    ClipId getSelectedClip() const override {
        return selectedClip;
    }
    const std::unordered_set<ClipId>& getSelectedClips() const override {
        return selectedClips;
    }
    ChainNodePath getSelectedChainNode() const override {
        return selectedChainNode;
    }
    AutomationLaneId getSelectedAutomationLaneId() const override {
        return selectedAutomationLane;
    }
    AutomationClipId getSelectedAutomationClipId() const override {
        return INVALID_AUTOMATION_CLIP_ID;
    }
    bool hasNoteSelection() const override {
        return noteSelectionPresent;
    }
    ClipId getNoteSelectionClipId() const override {
        return noteSelectionClipId;
    }
    const std::vector<size_t>& getNoteSelectionIndices() const override {
        return noteSelectionIndices;
    }
    void selectTrack(TrackId id) override {
        trackSelections.push_back(id);
    }
    void selectTracks(const std::unordered_set<TrackId>& ids) override {
        tracksSelections.push_back(ids);
    }
    void selectClip(ClipId id) override {
        clipSelections.push_back(id);
    }
    void selectClips(const std::unordered_set<ClipId>& ids) override {
        clipsSelections.push_back(ids);
    }
    void selectAutomationClip(AutomationClipId, AutomationLaneId) override {
        // not exercised by current DSL binding tests
    }
    void selectNotes(ClipId, const std::vector<size_t>&) override {
        // not exercised by current bindings
    }
    void clearNoteSelection() override {
        ++clearNoteCalls;
    }
    std::vector<AutomationLaneId> automationLaneSelections;

    void selectAutomationLane(AutomationLaneId laneId) override {
        automationLaneSelections.push_back(laneId);
        selectedAutomationLane = laneId;
    }
    void clearSelection() override {
        ++clearSelectionCalls;
        selectedTrack = INVALID_TRACK_ID;
        selectedClip = INVALID_CLIP_ID;
        selectedClips.clear();
        noteSelectionPresent = false;
        noteSelectionClipId = INVALID_CLIP_ID;
        noteSelectionIndices.clear();
    }
};

class MockTrackApi : public TrackApi {
  public:
    std::vector<TrackInfo> tracks;
    ApplyTrackPresetResult applyPresetResult{ApplyTrackPresetStatus::Applied, {}};
    std::vector<std::pair<TrackId, juce::String>> appliedPresets;
    std::vector<RoutingEndpoint> routingEndpoints;
    SetTrackRoutingResult routingResult{SetTrackRoutingStatus::Applied, {}};
    std::vector<std::pair<TrackId, TrackRoutingPatch>> routingWrites;
    std::optional<TrackSendMutationStatus> sendStatusOverride;
    int nextSendId = 1;

    struct VolumeWrite {
        TrackId id;
        float value;
    };
    struct PanWrite {
        TrackId id;
        float value;
    };
    struct MuteWrite {
        TrackId id;
        bool value;
    };
    struct SoloWrite {
        TrackId id;
        bool value;
    };
    struct RecordArmWrite {
        TrackId id;
        bool value;
    };
    struct NameWrite {
        TrackId id;
        juce::String value;
    };
    struct ColourWrite {
        TrackId id;
        juce::Colour value;
    };
    struct GroupWrite {
        std::vector<TrackId> ids;
        juce::String name;
        TrackId groupId;
    };
    struct MoveWrite {
        TrackId id;
        int position;
    };
    struct DeviceWrite {
        TrackId trackId;
        DeviceInfo device;
    };

    std::vector<TrackInfo> created;
    std::vector<TrackId> deleted;
    std::vector<NameWrite> nameWrites;
    std::vector<ColourWrite> colourWrites;
    std::vector<GroupWrite> groupWrites;
    std::vector<MoveWrite> moveWrites;
    std::vector<VolumeWrite> volumeWrites;
    std::vector<PanWrite> panWrites;
    std::vector<MuteWrite> muteWrites;
    std::vector<SoloWrite> soloWrites;
    std::vector<RecordArmWrite> recordArmWrites;
    std::vector<DeviceWrite> deviceWrites;

    TrackId nextId = 1;
    DeviceId nextDeviceId = 1;

    TrackId createTrack(const juce::String& name, TrackType type) override {
        TrackInfo t;
        t.id = nextId++;
        t.name = name;
        t.type = type;
        tracks.push_back(t);
        created.push_back(t);
        return t.id;
    }
    TrackId groupTracks(const std::vector<TrackId>& ids, const juce::String& name) override {
        TrackInfo group;
        group.id = nextId++;
        group.name = name;
        group.type = TrackType::Group;
        group.childIds = ids;
        tracks.push_back(group);
        groupWrites.push_back({ids, name, group.id});
        return group.id;
    }
    void deleteTrack(TrackId id) override {
        deleted.push_back(id);
    }
    void moveTrackToPosition(TrackId id, int oneBasedPosition) override {
        moveWrites.push_back({id, oneBasedPosition});
    }
    int getNumTracks() const override {
        return static_cast<int>(tracks.size());
    }
    /// Counted so a test can assert how often the model was read, not only what
    /// came back - the subscription hub promises one projection per flush no
    /// matter how many clients are watching.
    mutable int getTracksCalls = 0;

    const std::vector<TrackInfo>& getTracks() const override {
        ++getTracksCalls;
        return tracks;
    }
    TrackInfo* getTrack(TrackId id) override {
        for (auto& t : tracks)
            if (t.id == id)
                return &t;
        return nullptr;
    }
    const TrackInfo* getTrack(TrackId id) const override {
        for (auto& t : tracks)
            if (t.id == id)
                return &t;
        return nullptr;
    }
    ApplyTrackPresetResult applyPreset(TrackId id, const juce::String& presetId) override {
        appliedPresets.emplace_back(id, presetId);
        return applyPresetResult;
    }
    std::vector<RoutingEndpoint> getRoutingEndpoints() const override {
        return routingEndpoints;
    }
    std::optional<TrackRoutingView> getRouting(TrackId id) const override {
        const auto* track = getTrack(id);
        if (track == nullptr)
            return std::nullopt;
        juce::String midiOutput = track->midiOutputDevice;
        const auto source = "track:" + juce::String(id);
        if (!midiOutput.startsWith("track:"))
            for (const auto& candidate : tracks)
                if (candidate.midiInputDevice == source) {
                    midiOutput = "track:" + juce::String(candidate.id);
                    break;
                }
        const auto publicId = [](RoutingMedia media, RoutingDirection direction,
                                 const juce::String& internalId) {
            if (internalId.isNotEmpty())
                return routingEndpointId(media, direction, internalId);
            return "none:" + juce::String(media == RoutingMedia::Audio ? "audio" : "midi") + ":" +
                   (direction == RoutingDirection::Input ? "input" : "output");
        };
        return TrackRoutingView{
            id,
            publicId(RoutingMedia::Audio, RoutingDirection::Input, track->audioInputDevice),
            publicId(RoutingMedia::Midi, RoutingDirection::Input, track->midiInputDevice),
            publicId(RoutingMedia::Audio, RoutingDirection::Output, track->audioOutputDevice),
            publicId(RoutingMedia::Midi, RoutingDirection::Output, midiOutput),
            track->midiInputChannel,
            track->midiOutputChannel,
            track->recordArmed,
            track->inputMonitor};
    }
    SetTrackRoutingResult setRouting(TrackId id, const TrackRoutingPatch& patch) override {
        routingWrites.emplace_back(id, patch);
        if (routingResult.status != SetTrackRoutingStatus::Applied &&
            routingResult.status != SetTrackRoutingStatus::Unchanged)
            return routingResult;
        auto* track = getTrack(id);
        if (track == nullptr)
            return {SetTrackRoutingStatus::TrackNotFound, {}};
        const auto resolve = [&](const std::optional<juce::String>& endpointId, RoutingMedia media,
                                 RoutingDirection direction) -> std::optional<juce::String> {
            if (!endpointId)
                return std::nullopt;
            const auto found = std::ranges::find_if(routingEndpoints, [&](const auto& endpoint) {
                return endpoint.id == *endpointId && endpoint.media == media &&
                       endpoint.direction == direction;
            });
            return found == routingEndpoints.end() ? std::optional<juce::String>(*endpointId)
                                                   : std::optional<juce::String>(found->internalId);
        };
        if (const auto value =
                resolve(patch.audioInputEndpointId, RoutingMedia::Audio, RoutingDirection::Input))
            track->audioInputDevice = *value;
        if (const auto value =
                resolve(patch.midiInputEndpointId, RoutingMedia::Midi, RoutingDirection::Input))
            track->midiInputDevice = *value;
        if (const auto value =
                resolve(patch.audioOutputEndpointId, RoutingMedia::Audio, RoutingDirection::Output))
            track->audioOutputDevice = *value;
        if (const auto value =
                resolve(patch.midiOutputEndpointId, RoutingMedia::Midi, RoutingDirection::Output))
            track->midiOutputDevice = *value;
        return routingResult;
    }
    std::vector<TrackSendView> getSends(TrackId id) const override {
        const auto* track = getTrack(id);
        if (track == nullptr)
            return {};
        std::vector<TrackSendView> result;
        for (const auto& send : track->sends)
            result.push_back({trackSendId(id, send), id, "track:" + juce::String(send.destTrackId),
                              send.level, send.enabled, send.preFader});
        return result;
    }
    TrackSendMutationResult createSend(TrackId id, const TrackSendPatch& patch) override {
        if (sendStatusOverride && *sendStatusOverride != TrackSendMutationStatus::Applied)
            return {*sendStatusOverride, std::nullopt, {}};
        auto* track = getTrack(id);
        if (track == nullptr)
            return {TrackSendMutationStatus::TrackNotFound, std::nullopt, {}};
        if (!patch.destinationEndpointId)
            return {TrackSendMutationStatus::EndpointNotFound, std::nullopt, {}};
        const auto endpoint =
            std::ranges::find(routingEndpoints, *patch.destinationEndpointId, &RoutingEndpoint::id);
        if (endpoint == routingEndpoints.end() || !endpoint->trackId)
            return {TrackSendMutationStatus::EndpointNotFound, std::nullopt, {}};
        SendInfo send;
        send.busIndex = static_cast<int>(track->sends.size());
        send.level = patch.level.value_or(1.0f);
        send.preFader = patch.preFader.value_or(false);
        send.destTrackId = *endpoint->trackId;
        send.enabled = patch.enabled.value_or(true);
        send.id = "send:mock:" + juce::String(nextSendId++);
        track->sends.push_back(send);
        return {TrackSendMutationStatus::Applied,
                TrackSendView{send.id, id, *patch.destinationEndpointId, send.level, send.enabled,
                              send.preFader},
                {}};
    }
    TrackSendMutationResult updateSend(const juce::String& sendId,
                                       const TrackSendPatch& patch) override {
        if (sendStatusOverride && *sendStatusOverride != TrackSendMutationStatus::Applied &&
            *sendStatusOverride != TrackSendMutationStatus::Unchanged)
            return {*sendStatusOverride, std::nullopt, {}};
        for (auto& track : tracks) {
            const auto found = std::ranges::find_if(track.sends, [&](const auto& send) {
                return trackSendId(track.id, send) == sendId;
            });
            if (found == track.sends.end())
                continue;
            const auto oldDestination = "track:" + juce::String(found->destTrackId);
            std::vector<InvalidatedSendConnection> invalidated;
            if (patch.destinationEndpointId) {
                const auto endpoint = std::ranges::find(
                    routingEndpoints, *patch.destinationEndpointId, &RoutingEndpoint::id);
                if (endpoint == routingEndpoints.end() || !endpoint->trackId)
                    return {TrackSendMutationStatus::EndpointNotFound, std::nullopt, {}};
                if (found->destTrackId != *endpoint->trackId)
                    invalidated.push_back({sendId, oldDestination, "destination_replaced"});
                found->destTrackId = *endpoint->trackId;
            }
            if (patch.level)
                found->level = *patch.level;
            if (patch.enabled)
                found->enabled = *patch.enabled;
            if (patch.preFader)
                found->preFader = *patch.preFader;
            const auto status = sendStatusOverride.value_or(TrackSendMutationStatus::Applied);
            return {status,
                    TrackSendView{sendId, track.id, "track:" + juce::String(found->destTrackId),
                                  found->level, found->enabled, found->preFader},
                    std::move(invalidated)};
        }
        return {TrackSendMutationStatus::SendNotFound, std::nullopt, {}};
    }
    TrackSendMutationResult removeSend(const juce::String& sendId) override {
        if (sendStatusOverride && *sendStatusOverride != TrackSendMutationStatus::Applied)
            return {*sendStatusOverride, std::nullopt, {}};
        for (auto& track : tracks) {
            const auto found = std::ranges::find_if(track.sends, [&](const auto& send) {
                return trackSendId(track.id, send) == sendId;
            });
            if (found == track.sends.end())
                continue;
            const auto destination = "track:" + juce::String(found->destTrackId);
            track.sends.erase(found);
            return {TrackSendMutationStatus::Applied,
                    std::nullopt,
                    {{sendId, destination, "send_removed"}}};
        }
        return {TrackSendMutationStatus::SendNotFound, std::nullopt, {}};
    }
    void setTrackName(TrackId id, const juce::String& name) override {
        nameWrites.push_back({id, name});
    }
    void setTrackColour(TrackId id, juce::Colour colour) override {
        colourWrites.push_back({id, colour});
    }
    void setTrackVolume(TrackId id, float v, bool /*fromAuto*/) override {
        volumeWrites.push_back({id, v});
    }
    void setTrackPan(TrackId id, float v, bool /*fromAuto*/) override {
        panWrites.push_back({id, v});
    }
    void setTrackMuted(TrackId id, bool v) override {
        muteWrites.push_back({id, v});
    }
    void setTrackSoloed(TrackId id, bool v) override {
        soloWrites.push_back({id, v});
    }
    void setTrackRecordArmed(TrackId id, bool v) override {
        recordArmWrites.push_back({id, v});
    }
    DeviceId addDeviceToTrack(TrackId trackId, const DeviceInfo& device) override {
        deviceWrites.push_back({trackId, device});
        return nextDeviceId++;
    }
    // -----------------------------------------------------------------------
    // Racks and chains
    //
    // A real nested tree, held in `TrackInfo::chain.fxChainElements` exactly
    // as `TrackManager` holds it, resolved by walking `ChainNodePath` the same
    // way `getRackByPath` does.
    //
    // Every one of these used to return `INVALID_*_ID` or nullptr. That made
    // the mock agree with a facade that could not address nested racks (#1993)
    // - it had nothing to disagree with - so the gap was invisible from the
    // tests. Modelling it properly is what stops it coming back: a facade that
    // silently loses depth now fails here rather than in a bug report.
    // -----------------------------------------------------------------------

    RackId nextRackId = 1;
    ChainId nextChainId = 1;

    RackInfo* resolveRack(const ChainNodePath& rackPath) {
        if (rackPath.steps.empty() || rackPath.steps.back().type != ChainStepType::Rack)
            return nullptr;
        return resolveEnclosingRack(rackPath);
    }

    RackInfo* resolveEnclosingRack(const ChainNodePath& rackPath) {
        auto* track = getTrack(rackPath.trackId);
        if (track == nullptr)
            return nullptr;
        if (rackPath.isTrackLevel || rackPath.topLevelDeviceId != INVALID_DEVICE_ID)
            return nullptr;

        // Mirrors the walk in `TrackManager::getRackByPath`: a route alternates
        // `Rack > Chain > Rack`, a Device is a leaf, and a Segment never resolves.
        RackInfo* rack = nullptr;
        ChainInfo* chain = nullptr;
        for (std::size_t index = 0; index < rackPath.steps.size(); ++index) {
            const auto& step = rackPath.steps[index];
            const bool isLast = index + 1 == rackPath.steps.size();

            if (step.type == ChainStepType::Rack) {
                if (rack != nullptr && chain == nullptr)
                    return nullptr;
                // A rack sits either directly in the track's FX list or inside
                // the chain reached by the previous step.
                auto& elements = chain != nullptr ? chain->elements : track->chain.fxChainElements;
                RackInfo* found = nullptr;
                for (auto& element : elements) {
                    if (magda::isRack(element) && magda::getRack(element).id == step.id) {
                        found = &magda::getRack(element);
                        break;
                    }
                }
                if (found == nullptr)
                    return nullptr;
                rack = found;
                chain = nullptr;
            } else if (step.type == ChainStepType::Chain) {
                if (rack == nullptr || chain != nullptr)
                    return nullptr;
                ChainInfo* found = nullptr;
                for (auto& candidate : rack->chains) {
                    if (candidate.id == step.id) {
                        found = &candidate;
                        break;
                    }
                }
                if (found == nullptr)
                    return nullptr;
                chain = found;
            } else if (step.type == ChainStepType::Device) {
                if (!isLast || chain == nullptr)
                    return nullptr;
                const auto found = std::find_if(chain->elements.begin(), chain->elements.end(),
                                                [&step](const ChainElement& element) {
                                                    return magda::isDevice(element) &&
                                                           magda::getDevice(element).id == step.id;
                                                });
                if (found == chain->elements.end())
                    return nullptr;
            } else if (step.type == ChainStepType::Segment) {
                return nullptr;
            }
        }
        // The innermost rack traversed; resolveRack() adds the last-step rule.
        return rack;
    }

    ChainInfo* resolveChain(const ChainNodePath& chainPath) {
        if (chainPath.steps.empty() || chainPath.steps.back().type != ChainStepType::Chain)
            return nullptr;
        // A chain hangs directly off a rack. Resolving the prefix is not enough
        // by itself - for `rack > chain1 > chain2` the prefix is legal, and the
        // search below would find `chain2` beside `chain1` in the same rack.
        // Mirrors the same guard in `TrackManager::getChainByPath`.
        if (chainPath.steps.size() < 2 ||
            chainPath.steps[chainPath.steps.size() - 2].type != ChainStepType::Rack)
            return nullptr;
        auto* rack = resolveRack(chainPath.parent());
        if (rack == nullptr)
            return nullptr;
        for (auto& chain : rack->chains) {
            if (chain.id == chainPath.steps.back().id)
                return &chain;
        }
        return nullptr;
    }

    RackId addRackToChainByPath(const ChainNodePath& chainPath, const juce::String& name) override {
        auto* chain = resolveChain(chainPath);
        if (chain == nullptr)
            return INVALID_RACK_ID;
        RackInfo rack;
        rack.id = nextRackId++;
        rack.name = name;
        // A new rack comes with one chain, like the real thing - otherwise a
        // test that nests two racks has nowhere to put the second.
        ChainInfo defaultChain;
        defaultChain.id = nextChainId++;
        defaultChain.name = "Chain 1";
        rack.chains.push_back(std::move(defaultChain));
        const auto id = rack.id;
        chain->elements.push_back(makeRackElement(std::move(rack)));
        return id;
    }

    void removeRackFromChainByPath(const ChainNodePath& rackPath) override {
        if (rackPath.steps.empty() || rackPath.steps.back().type != ChainStepType::Rack)
            return;
        const auto rackId = rackPath.steps.back().id;
        const auto parent = rackPath.parent();

        std::vector<ChainElement>* elements = nullptr;
        if (parent.steps.empty()) {
            if (auto* track = getTrack(parent.trackId))
                elements = &track->chain.fxChainElements;
        } else if (auto* chain = resolveChain(parent)) {
            elements = &chain->elements;
        }
        if (elements == nullptr)
            return;

        elements->erase(std::remove_if(elements->begin(), elements->end(),
                                       [rackId](const ChainElement& element) {
                                           return magda::isRack(element) &&
                                                  magda::getRack(element).id == rackId;
                                       }),
                        elements->end());
    }

    const RackInfo* getRackByPath(const ChainNodePath& rackPath) const override {
        return const_cast<MockTrackApi*>(this)->resolveRack(rackPath);
    }

    void setRackBypassedByPath(const ChainNodePath& rackPath, bool bypassed) override {
        if (auto* rack = resolveRack(rackPath))
            rack->bypassed = bypassed;
    }

    void setRackVolume(const ChainNodePath& rackPath, float volumeDb) override {
        if (auto* rack = resolveRack(rackPath))
            rack->volume = volumeDb;
    }
    void setRackChainSelector(const ChainNodePath& rackPath, float value) override {
        if (auto* rack = resolveRack(rackPath))
            rack->chainSelector = value;
    }
    void setRackVariationOrder(const ChainNodePath& rackPath, VariationOrder order) override {
        if (auto* rack = resolveRack(rackPath))
            rack->variationOrder = order;
    }
    void setRackCutRepeats(const ChainNodePath& rackPath, bool cutRepeats) override {
        if (auto* rack = resolveRack(rackPath))
            rack->cutRepeats = cutRepeats;
    }
    void setRackVariationKeys(const ChainNodePath& rackPath, bool on, int firstKey) override {
        if (auto* rack = resolveRack(rackPath)) {
            rack->variationKeys = on;
            rack->variationKey = firstKey;
        }
    }
    bool setRackMultichannel(const ChainNodePath& rackPath, bool multichannel) override {
        auto* rack = resolveRack(rackPath);
        if (rack == nullptr || (multichannel && rack->multiband))
            return false;
        rack->multichannel = multichannel;
        magda::numberChannels(*rack);
        return true;
    }
    void setRackLiveChannel(const ChainNodePath& rackPath, int channel) override {
        if (auto* rack = resolveRack(rackPath))
            rack->liveChannel = channel;
    }
    void setRackLiveByMidiChannel(const ChainNodePath& rackPath, bool byMidiChannel) override {
        if (auto* rack = resolveRack(rackPath))
            rack->liveByMidiChannel = byMidiChannel;
    }

    ChainId addChainToRack(const ChainNodePath& rackPath, const juce::String& name) override {
        auto* rack = resolveRack(rackPath);
        if (rack == nullptr)
            return INVALID_CHAIN_ID;
        ChainInfo chain;
        chain.id = nextChainId++;
        chain.name = name;
        const auto id = chain.id;
        rack->chains.push_back(std::move(chain));
        return id;
    }

    void removeChainByPath(const ChainNodePath& chainPath) override {
        if (chainPath.steps.empty() || chainPath.steps.back().type != ChainStepType::Chain)
            return;
        const auto chainId = chainPath.steps.back().id;
        if (auto* rack = resolveRack(chainPath.parent())) {
            auto& chains = rack->chains;
            chains.erase(std::remove_if(chains.begin(), chains.end(),
                                        [chainId](const ChainInfo& c) { return c.id == chainId; }),
                         chains.end());
        }
    }

    const ChainInfo* getChainByPath(const ChainNodePath& chainPath) const override {
        return const_cast<MockTrackApi*>(this)->resolveChain(chainPath);
    }

    void setChainOutput(const ChainNodePath& chainPath, int outputIndex) override {
        if (auto* chain = resolveChain(chainPath))
            chain->outputIndex = outputIndex;
    }
    void setChainMuted(const ChainNodePath& chainPath, bool muted) override {
        if (auto* chain = resolveChain(chainPath))
            chain->muted = muted;
    }
    void setChainBypassed(const ChainNodePath& chainPath, bool bypassed) override {
        if (auto* chain = resolveChain(chainPath))
            chain->bypassed = bypassed;
    }
    void setChainSolo(const ChainNodePath& chainPath, bool solo) override {
        if (auto* chain = resolveChain(chainPath))
            chain->solo = solo;
    }
    void setChainVolume(const ChainNodePath& chainPath, float volumeDb) override {
        if (auto* chain = resolveChain(chainPath))
            chain->volume = volumeDb;
    }
    void setChainPan(const ChainNodePath& chainPath, float pan) override {
        if (auto* chain = resolveChain(chainPath))
            chain->pan = pan;
    }
    void setChainName(const ChainNodePath& chainPath, const juce::String& name) override {
        if (auto* chain = resolveChain(chainPath))
            chain->name = name;
    }
    void setChainZones(const ChainNodePath& chainPath, const ChainZones& zones) override {
        if (auto* chain = resolveChain(chainPath))
            chain->zones = zones.clamped();
    }
    void setChainVariation(const ChainNodePath& chainPath, int variation) override {
        if (auto* chain = resolveChain(chainPath))
            chain->variation = variation;
    }
    void setChainColour(const ChainNodePath& chainPath, std::uint32_t colour) override {
        if (auto* chain = resolveChain(chainPath))
            chain->colour = colour;
    }

    DeviceId addDeviceToChainByPath(const ChainNodePath& chainPath,
                                    const DeviceInfo& device) override {
        auto* chain = resolveChain(chainPath);
        if (chain == nullptr)
            return INVALID_DEVICE_ID;
        DeviceInfo copy = device;
        copy.id = nextDeviceId++;
        const auto id = copy.id;
        chain->elements.push_back(ChainElement{std::move(copy)});
        return id;
    }

    RackId addRackToTrack(TrackId trackId, const juce::String& name) override {
        auto* track = getTrack(trackId);
        if (track == nullptr)
            return INVALID_RACK_ID;
        RackInfo rack;
        rack.id = nextRackId++;
        rack.name = name;
        ChainInfo defaultChain;
        defaultChain.id = nextChainId++;
        defaultChain.name = "Chain 1";
        rack.chains.push_back(std::move(defaultChain));
        const auto id = rack.id;
        track->chain.fxChainElements.push_back(makeRackElement(std::move(rack)));
        return id;
    }

    // The triple-based surface, as shims - the same shape `TrackApiLive` uses,
    // so a test driving either form exercises one model.
    DeviceId addDeviceToChain(TrackId trackId, RackId rackId, ChainId chainId,
                              const DeviceInfo& device) override {
        return addDeviceToChainByPath(ChainNodePath::chain(trackId, rackId, chainId), device);
    }
    void removeRackFromTrack(TrackId trackId, RackId rackId) override {
        removeRackFromChainByPath(ChainNodePath::rack(trackId, rackId));
    }
    const RackInfo* getRack(TrackId trackId, RackId rackId) const override {
        return getRackByPath(ChainNodePath::rack(trackId, rackId));
    }
    void setRackBypassed(TrackId trackId, RackId rackId, bool bypassed) override {
        setRackBypassedByPath(ChainNodePath::rack(trackId, rackId), bypassed);
    }
    void setRackVolume(TrackId trackId, RackId rackId, float volumeDb) override {
        setRackVolume(ChainNodePath::rack(trackId, rackId), volumeDb);
    }
    ChainId addChainToRack(TrackId trackId, RackId rackId, const juce::String& name) override {
        return addChainToRack(ChainNodePath::rack(trackId, rackId), name);
    }
    void removeChainFromRack(TrackId trackId, RackId rackId, ChainId chainId) override {
        removeChainByPath(ChainNodePath::chain(trackId, rackId, chainId));
    }
    const ChainInfo* getChain(TrackId trackId, RackId rackId, ChainId chainId) const override {
        return getChainByPath(ChainNodePath::chain(trackId, rackId, chainId));
    }
    void setChainOutput(TrackId trackId, RackId rackId, ChainId chainId, int outputIndex) override {
        setChainOutput(ChainNodePath::chain(trackId, rackId, chainId), outputIndex);
    }
    void setChainMuted(TrackId trackId, RackId rackId, ChainId chainId, bool muted) override {
        setChainMuted(ChainNodePath::chain(trackId, rackId, chainId), muted);
    }
    void setChainBypassed(TrackId trackId, RackId rackId, ChainId chainId, bool bypassed) override {
        setChainBypassed(ChainNodePath::chain(trackId, rackId, chainId), bypassed);
    }
    void setChainSolo(TrackId trackId, RackId rackId, ChainId chainId, bool solo) override {
        setChainSolo(ChainNodePath::chain(trackId, rackId, chainId), solo);
    }
    void setChainVolume(TrackId trackId, RackId rackId, ChainId chainId, float volumeDb) override {
        setChainVolume(ChainNodePath::chain(trackId, rackId, chainId), volumeDb);
    }
    void setChainPan(TrackId trackId, RackId rackId, ChainId chainId, float pan) override {
        setChainPan(ChainNodePath::chain(trackId, rackId, chainId), pan);
    }
    void setChainName(TrackId trackId, RackId rackId, ChainId chainId,
                      const juce::String& name) override {
        setChainName(ChainNodePath::chain(trackId, rackId, chainId), name);
    }

    const DeviceInfo* getPrimaryInstrument(TrackId) const override {
        return nullptr;
    }
};

class MockClipApi : public ClipApi {
  public:
    std::unordered_map<ClipId, ClipInfo> clips;
    std::vector<ClipInfo> arrangement;
    std::unordered_map<TrackId, std::vector<ClipId>> clipsOnTrack;

    struct CreateMidi {
        TrackId trackId;
        double startBeats;
        double lengthBeats;
        ClipView view;
    };
    std::vector<CreateMidi> midiCreations;
    std::vector<ClipId> deleted;
    std::vector<std::pair<ClipId, juce::String>> nameWrites;
    std::vector<std::pair<ClipId, bool>> enabledWrites;
    std::vector<std::pair<ClipId, sdk::sequencer::TimeBend>> timeBendWrites;
    std::vector<std::pair<ClipId, MidiNote>> noteAdds;

    struct QuantizeCall {
        ClipId clipId;
        std::vector<size_t> noteIndices;
        double gridResolution;
        MidiNoteQuantizeMode mode;
    };
    std::vector<QuantizeCall> quantizeCalls;

    struct SliceCall {
        ClipId clipId;
        std::vector<size_t> noteIndices;
        int subdivisions;
    };
    std::vector<SliceCall> sliceCalls;

    std::vector<std::pair<ClipId, int>> transposeCalls;

    ClipId nextId = 100;

    ClipInfo* getClip(ClipId id) override {
        auto it = clips.find(id);
        return it != clips.end() ? &it->second : nullptr;
    }
    std::vector<ClipInfo> getArrangementClips() const override {
        return arrangement;
    }
    std::vector<ClipId> getClipsOnTrack(TrackId trackId) const override {
        auto it = clipsOnTrack.find(trackId);
        return it != clipsOnTrack.end() ? it->second : std::vector<ClipId>{};
    }
    ClipId createMidiClipBeats(TrackId trackId, double start, double length,
                               ClipView view) override {
        midiCreations.push_back({trackId, start, length, view});
        return nextId++;
    }
    void deleteClip(ClipId id) override {
        deleted.push_back(id);
    }
    void setClipName(ClipId id, const juce::String& name) override {
        nameWrites.push_back({id, name});
    }
    void setClipEnabled(ClipId id, bool enabled) override {
        enabledWrites.push_back({id, enabled});
    }
    void setTimeBend(ClipId id, const sdk::sequencer::TimeBend& bend) override {
        timeBendWrites.push_back({id, bend});
    }
    using ClipApi::addMidiNote;
    bool addMidiNote(ClipId id, const MidiNote& added) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi() || added.lengthBeats <= 0.0 ||
            !expressionWithinNote(added))
            return false;

        auto note = added;
        sortExpression(note);
        noteAdds.push_back({id, note});
        clip->midiNotes.push_back(note);
        return true;
    }
    bool quantizeMidiNotes(ClipId id, const std::vector<size_t>& noteIndices, double gridResolution,
                           MidiNoteQuantizeMode mode) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi() || noteIndices.empty() || gridResolution <= 0.0)
            return false;

        quantizeCalls.push_back({id, noteIndices, gridResolution, mode});
        for (auto index : noteIndices) {
            if (index >= clip->midiNotes.size())
                continue;

            auto& note = clip->midiNotes[index];
            if (mode == MidiNoteQuantizeMode::StartOnly ||
                mode == MidiNoteQuantizeMode::StartAndLength)
                note.startBeat = std::round(note.startBeat / gridResolution) * gridResolution;
            if (mode == MidiNoteQuantizeMode::LengthOnly ||
                mode == MidiNoteQuantizeMode::StartAndLength)
                note.lengthBeats = std::max(
                    gridResolution, std::round(note.lengthBeats / gridResolution) * gridResolution);
        }
        return true;
    }
    bool sliceMidiNotes(ClipId id, const std::vector<size_t>& noteIndices,
                        int subdivisions) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi() || noteIndices.empty() || subdivisions < 2)
            return false;

        sliceCalls.push_back({id, noteIndices, subdivisions});
        auto original = clip->midiNotes;
        std::vector<MidiNote> sliced;
        for (size_t index = 0; index < original.size(); ++index) {
            const bool shouldSlice =
                std::find(noteIndices.begin(), noteIndices.end(), index) != noteIndices.end();
            if (!shouldSlice || original[index].lengthBeats <= 0.0) {
                sliced.push_back(original[index]);
                continue;
            }

            const double sliceLength = original[index].lengthBeats / subdivisions;
            for (int slice = 0; slice < subdivisions; ++slice) {
                auto note = original[index];
                note.startBeat += sliceLength * slice;
                note.lengthBeats = sliceLength;
                sliced.push_back(note);
            }
        }
        clip->midiNotes = std::move(sliced);
        return true;
    }
    bool transposeMidiClip(ClipId id, int semitones) override {
        auto* clip = getClip(id);
        if (clip == nullptr || !clip->isMidi())
            return false;

        transposeCalls.push_back({id, semitones});
        for (auto& note : clip->midiNotes)
            note.noteNumber += semitones;
        return true;
    }
    const juce::Array<double>* getCachedTransients(const juce::String&) const override {
        return nullptr;
    }
};

class MockSessionApi : public SessionApi {
  public:
    std::vector<ClipId> launchedClips;
    std::vector<ClipId> stoppedClips;
    std::vector<TrackId> stoppedTracks;
    std::vector<int> launchedScenes;
    int stopAllCalls = 0;
    std::vector<std::optional<TrackId>> arrangementReturns;
    std::unordered_map<TrackId, ClipId> activeOnTrack;

    void launchClip(ClipId id) override {
        launchedClips.push_back(id);
    }
    void stopClip(ClipId id) override {
        stoppedClips.push_back(id);
    }
    void stopTrack(TrackId id) override {
        stoppedTracks.push_back(id);
    }
    void stopAll() override {
        ++stopAllCalls;
    }
    void launchScene(int sceneIndex) override {
        launchedScenes.push_back(sceneIndex);
    }
    ClipId getActiveClipOnTrack(TrackId id) const override {
        auto it = activeOnTrack.find(id);
        return it != activeOnTrack.end() ? it->second : INVALID_CLIP_ID;
    }

    // Tests can populate slots[(trackId, sceneIndex)] = clipId.
    std::map<std::pair<TrackId, int>, ClipId> slots;
    ClipId getClipInSlot(TrackId trackId, int sceneIndex) const override {
        auto it = slots.find({trackId, sceneIndex});
        return it != slots.end() ? it->second : INVALID_CLIP_ID;
    }

    // Tests can populate clipStates[clipId].
    std::unordered_map<ClipId, SessionClipPlayState> clipStates;
    SessionClipPlayState getClipPlayState(ClipId clipId) const override {
        auto it = clipStates.find(clipId);
        return it != clipStates.end() ? it->second : SessionClipPlayState::Stopped;
    }

    std::set<std::pair<TrackId, int>> armedSlots;
    std::set<std::pair<TrackId, int>> recordingSlots;
    SessionRecordingCapabilities recordingSupport{true, true, true, false, false};
    SessionSceneState sceneState;
    bool isSlotRecordArmed(TrackId trackId, int sceneIndex) const override {
        return armedSlots.contains({trackId, sceneIndex});
    }
    bool isSlotRecording(TrackId trackId, int sceneIndex) const override {
        return recordingSlots.contains({trackId, sceneIndex});
    }
    SessionRecordingCapabilities recordingCapabilities() const override {
        return recordingSupport;
    }
    bool setSlotRecordArmed(TrackId trackId, int sceneIndex, bool armed) override {
        const auto key = std::pair{trackId, sceneIndex};
        if (armed)
            armedSlots.insert(key);
        else
            armedSlots.erase(key);
        return true;
    }
    bool beginSlotRecording(TrackId trackId, int sceneIndex) override {
        const auto key = std::pair{trackId, sceneIndex};
        if (!armedSlots.contains(key))
            return false;
        recordingSlots.insert(key);
        return true;
    }
    bool stopSlotRecording(TrackId trackId, int sceneIndex, bool commit) override {
        const auto key = std::pair{trackId, sceneIndex};
        if (!armedSlots.contains(key))
            return false;
        armedSlots.erase(key);
        recordingSlots.erase(key);
        if (commit && !slots.contains(key))
            slots[key] = nextRecordedClipId++;
        return true;
    }
    ClipId nextRecordedClipId = 10000;
    bool setClipLaunchSettings(ClipId clipId, const SessionClipLaunchSettings& settings) override {
        launchSettings[clipId] = settings;
        return true;
    }
    bool returnToArrangement(std::optional<TrackId> trackId) override {
        arrangementReturns.push_back(trackId);
        return true;
    }
    std::unordered_map<ClipId, SessionClipLaunchSettings> launchSettings;
    SessionSceneState captureSceneState() const override {
        return sceneState;
    }
    void restoreSceneState(const SessionSceneState& state) override {
        sceneState = state;
    }
    SceneId createScene(int index, const juce::String& name, std::uint32_t colourArgb) override {
        if (index < 0 || index > static_cast<int>(sceneState.scenes.size()))
            return INVALID_SCENE_ID;
        const auto id = sceneState.nextSceneId++;
        sceneState.scenes.insert(sceneState.scenes.begin() + index, {id, name, colourArgb});
        return id;
    }
    bool updateScene(SceneId id, const juce::String& name, std::uint32_t colourArgb) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end() || (it->name == name && it->colourArgb == colourArgb))
            return false;
        it->name = name;
        it->colourArgb = colourArgb;
        return true;
    }
    bool moveScene(SceneId id, int toIndex) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end() || toIndex < 0 ||
            toIndex >= static_cast<int>(sceneState.scenes.size()))
            return false;
        const auto from = static_cast<int>(it - sceneState.scenes.begin());
        if (from == toIndex)
            return false;
        auto scene = *it;
        sceneState.scenes.erase(it);
        sceneState.scenes.insert(sceneState.scenes.begin() + toIndex, std::move(scene));
        return true;
    }
    SceneId duplicateScene(SceneId id, bool) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end())
            return INVALID_SCENE_ID;
        const auto index = static_cast<int>(it - sceneState.scenes.begin());
        auto copy = *it;
        copy.id = sceneState.nextSceneId++;
        copy.name += " Copy";
        sceneState.scenes.insert(sceneState.scenes.begin() + index + 1, copy);
        return copy.id;
    }
    bool deleteScene(SceneId id, PopulatedScenePolicy, SceneId) override {
        auto it = std::ranges::find(sceneState.scenes, id, &ProjectScene::id);
        if (it == sceneState.scenes.end() || sceneState.scenes.size() <= 1)
            return false;
        sceneState.scenes.erase(it);
        return true;
    }
};

class MockProjectApi : public ProjectApi {
  public:
    ProjectInfo info;
    bool open = true;
    bool dirty = false;
    bool saveTarget = false;
    bool saveSucceeds = true;
    int saveCalls = 0;
    int newCalls = 0;
    int closeCalls = 0;
    int openAsyncCalls = 0;
    int saveAsAsyncCalls = 0;
    bool deferOpenAsync = false;
    bool deferSaveAsAsync = false;
    ProjectFileOperationResult openAsyncResult = succeededFileOperation();
    ProjectFileOperationResult saveAsAsyncResult = succeededFileOperation();
    ProjectOpenOptions lastOpenOptions;
    ProjectSaveAsOptions lastSaveAsOptions;
    ProjectFileOperationCallback pendingOpenCallback;
    ProjectFileOperationCallback pendingSaveAsCallback;
    juce::File lastOpenSource;
    juce::File lastSaveAsDestination;
    juce::String currentPath;
    const TempoMap* map = nullptr;
    static ProjectFileOperationResult succeededFileOperation() {
        ProjectFileOperationResult result;
        result.status = ProjectFileOperationStatus::Succeeded;
        return result;
    }
    const TempoMap* tempoMap() const override {
        return map;
    }
    const ProjectInfo& getCurrentProjectInfo() const override {
        return info;
    }
    bool hasOpenProject() const override {
        return open;
    }
    bool isDirty() const override {
        return dirty;
    }
    bool hasSaveTarget() const override {
        return saveTarget;
    }
    juce::String getCurrentProjectPath() const override {
        return currentPath;
    }
    juce::File saveTargetFor(const juce::File& requested) const override {
        const auto projectName = requested.getFileNameWithoutExtension();
        const auto parent = requested.getParentDirectory();
        return parent.getFileName() == projectName
                   ? requested
                   : parent.getChildFile(projectName).getChildFile(requested.getFileName());
    }
    bool saveProject() override {
        ++saveCalls;
        if (!saveSucceeds)
            return false;
        dirty = false;
        return true;
    }
    bool newProject(bool discardUnsavedChanges) override {
        ++newCalls;
        if (dirty && !discardUnsavedChanges)
            return false;
        info = ProjectInfo{};
        info.name = "Untitled";
        open = true;
        dirty = false;
        saveTarget = false;
        currentPath.clear();
        return true;
    }
    bool closeProject(bool discardUnsavedChanges) override {
        ++closeCalls;
        if (dirty && !discardUnsavedChanges)
            return false;
        info = ProjectInfo{};
        open = false;
        dirty = false;
        saveTarget = false;
        currentPath.clear();
        return true;
    }
    void openProjectAsync(const juce::File& source, ProjectOpenOptions options,
                          ProjectFileOperationCallback onComplete) override {
        ++openAsyncCalls;
        lastOpenSource = source;
        lastOpenOptions = std::move(options);
        if (deferOpenAsync) {
            pendingOpenCallback = std::move(onComplete);
            return;
        }
        if (openAsyncResult.status == ProjectFileOperationStatus::Succeeded) {
            open = true;
            dirty = openAsyncResult.recoveredAutosave;
            saveTarget = true;
            currentPath = source.getFullPathName();
            openAsyncResult.project = info;
            openAsyncResult.projectOpen = open;
            openAsyncResult.projectDirty = dirty;
            openAsyncResult.hasSaveTarget = saveTarget;
            openAsyncResult.path = currentPath;
        }
        onComplete(openAsyncResult);
    }
    void saveProjectAsAsync(const juce::File& destination, ProjectSaveAsOptions options,
                            ProjectFileOperationCallback onComplete) override {
        ++saveAsAsyncCalls;
        lastSaveAsDestination = destination;
        lastSaveAsOptions = std::move(options);
        if (deferSaveAsAsync) {
            pendingSaveAsCallback = std::move(onComplete);
            return;
        }
        if (saveAsAsyncResult.status == ProjectFileOperationStatus::Succeeded) {
            dirty = false;
            saveTarget = true;
            currentPath = destination.getFullPathName();
            saveAsAsyncResult.project = info;
            saveAsAsyncResult.projectOpen = open;
            saveAsAsyncResult.projectDirty = dirty;
            saveAsAsyncResult.hasSaveTarget = saveTarget;
            saveAsAsyncResult.path = currentPath;
        }
        onComplete(saveAsAsyncResult);
    }
    void setTempo(double bpm) override {
        info.tempo = bpm;
    }
    void setTimeSignature(int numerator, int denominator) override {
        info.timeSignatureNumerator = numerator;
        info.timeSignatureDenominator = denominator;
    }
    void setTimeSignatureChanges(std::vector<ProjectTimeSignatureChange> changes) override {
        info.timeSignatureChanges = normalizedTimeSignatureChanges(std::move(changes));
    }
    void setLoopRange(double startBeats, double endBeats) override {
        info.loopStartBeats = startBeats;
        info.loopEndBeats = endBeats;
    }
    std::vector<ProjectTimelineMarker> getMarkers() const override {
        return info.markers;
    }
    void setMarkers(std::vector<ProjectTimelineMarker> markers) override {
        std::ranges::sort(markers, {}, &ProjectTimelineMarker::positionBeats);
        info.markers = std::move(markers);
    }
};

class MockFocusedApi : public FocusedApi {
  public:
    bool focused = false;
    juce::String focusedName;
    std::vector<juce::String> macroNames;  // index → name
    std::vector<float> macroValues;        // index → value

    struct MacroWrite {
        int idx;
        float value;
    };
    std::vector<MacroWrite> macroWrites;

    bool hasFocus() const override {
        return focused;
    }
    juce::String getFocusedName() const override {
        return focusedName;
    }
    juce::String getMacroName(int idx) const override {
        if (idx < 0 || idx >= static_cast<int>(macroNames.size()))
            return {};
        return macroNames[static_cast<size_t>(idx)];
    }
    float getMacroValue(int idx) const override {
        if (idx < 0 || idx >= static_cast<int>(macroValues.size()))
            return 0.0f;
        return macroValues[static_cast<size_t>(idx)];
    }
    void setMacroValue(int idx, float value) override {
        macroWrites.push_back({idx, value});
    }

    int engageAutoMapCalls = 0;
    int clearAutoMapCalls = 0;
    void engageAutoMap() override {
        ++engageAutoMapCalls;
    }
    void clearAutoMap() override {
        ++clearAutoMapCalls;
    }

    std::vector<int> cycleDeviceCalls;
    void cycleDevice(int direction) override {
        cycleDeviceCalls.push_back(direction);
    }
};

class MockTransportApi : public TransportApi {
  public:
    bool playing = false;
    bool recording = false;
    bool loopEnabled = false;
    double positionBeats = 0.0;

    int playCalls = 0;
    int stopCalls = 0;
    int refreshStateSourceCalls = 0;
    std::function<void(bool)> recordingChanged;

    void play() override {
        ++playCalls;
        playing = true;
    }
    void stop() override {
        ++stopCalls;
        playing = false;
        recording = false;
    }
    /// Why Record is refused; empty lets it start.
    std::string blocker;

    void setRecording(bool r) override {
        recording = r && blocker.empty();
        if (recordingChanged)
            recordingChanged(r);
    }
    bool isPlaying() const override {
        return playing;
    }
    bool isRecording() const override {
        return recording;
    }
    std::string recordingBlocker() const override {
        return blocker;
    }
    bool isLoopEnabled() const override {
        return loopEnabled;
    }
    void setLoopEnabled(bool e) override {
        loopEnabled = e;
    }
    bool metronomeEnabled = false;
    bool isMetronomeEnabled() const override {
        return metronomeEnabled;
    }
    void setMetronomeEnabled(bool e) override {
        metronomeEnabled = e;
    }
    double getPositionBeats() const override {
        return positionBeats;
    }
    void setPositionBeats(double b) override {
        positionBeats = b;
    }

    /// A fixed meter, so a test that seeks by bars gets an arithmetic answer.
    /// Set it to something else to check that seeking follows the meter rather
    /// than assuming four.
    double beatsPerBar = 4.0;

    /// The last offset seekBars passed down, so a test can see what the
    /// facade's clamp did to an out-of-range one.
    mutable int lastBarOffset = 0;

    double beatsAtBarOffset(double beats, int deltaBars) const override {
        lastBarOffset = deltaBars;
        return beats + (beatsPerBar * deltaBars);
    }

    int addStateListener(StateListener listener) override {
        const auto token = nextStateListenerToken++;
        stateListeners.emplace_back(token, std::move(listener));
        return token;
    }

    void removeStateListener(int token) override {
        stateListeners.erase(
            std::remove_if(stateListeners.begin(), stateListeners.end(),
                           [token](const auto& entry) { return entry.first == token; }),
            stateListeners.end());
    }

    void refreshStateSource() override {
        ++refreshStateSourceCalls;
    }

    void notifyStateChanged() {
        const auto listeners = stateListeners;
        for (const auto& [_, listener] : listeners)
            listener();
    }

    int stateListenerCount() const {
        return static_cast<int>(stateListeners.size());
    }

  private:
    int nextStateListenerToken = 1;
    std::vector<std::pair<int, StateListener>> stateListeners;
};

class MockMidiApi : public MidiApi {
  public:
    struct Send {
        juce::String port;
        juce::MidiMessage msg;
    };
    std::vector<Send> sends;
    struct Injection {
        TrackId trackId;
        juce::MidiMessage msg;
    };
    std::vector<Injection> injections;
    std::vector<juce::String> outputPortNames;
    juce::String defaultOutputPort;

    bool sendMidi(const juce::String& port, const juce::MidiMessage& msg) override {
        sends.push_back({port, msg});
        return true;
    }
    bool sendSysEx(const juce::String& port, const juce::uint8* data, size_t numBytes) override {
        sends.push_back(
            {port, juce::MidiMessage::createSysExMessage(data, static_cast<int>(numBytes))});
        return true;
    }
    std::vector<juce::String> getOutputPortNames() const override {
        return outputPortNames;
    }
    juce::String getDefaultOutputPort() const override {
        return defaultOutputPort;
    }
    bool injectTrackMidi(TrackId trackId, const juce::MidiMessage& msg) override {
        injections.push_back({trackId, msg});
        return true;
    }
};

class MockPluginApi : public PluginApi {
  public:
    std::vector<DeviceInfo> preferred;
    std::vector<DeviceInfo> all;

    std::vector<DeviceInfo> getExternalPlugins() const override {
        return preferred;
    }
    std::vector<DeviceInfo> getAllExternalPlugins() const override {
        return all.empty() ? preferred : all;
    }
    std::optional<SequencerRuntimeContext> getStepSequencerContext(
        const ChainNodePath&) const override {
        return std::nullopt;
    }
    std::optional<SequencerRuntimeContext> getPolySequencerContext(
        const ChainNodePath&) const override {
        return std::nullopt;
    }
    juce::String applyStepSequencerPattern(const ChainNodePath&,
                                           const StepSequencerPattern&) override {
        return {};
    }
    juce::String applyPolySequencerPattern(const ChainNodePath&,
                                           const PolySequencerPattern&) override {
        return {};
    }
    juce::String applyFaustSource(const ChainNodePath&, const juce::String&, const juce::String&,
                                  bool) override {
        return {};
    }
};

class MockDeviceApi : public DeviceApi {
  public:
    std::vector<DeviceCatalogEntry> catalog;
    /// Scanned formats the Prefer format setting leaves out of `catalog`.
    std::vector<DeviceCatalogEntry> hiddenFormats;
    std::map<ChainNodePath, std::vector<DevicePresetEntry>> presets;
    std::vector<std::pair<ChainNodePath, juce::String>> appliedPresets;
    ApplyDevicePresetResult applyPresetResult{ApplyDevicePresetStatus::Applied, {}};
    struct SaveCall {
        ChainNodePath devicePath;
        juce::String name;
        juce::String category;
        bool overwrite = false;
    };
    std::vector<SaveCall> savedPresets;
    std::vector<std::pair<ChainNodePath, juce::File>> savedStates;
    std::vector<std::pair<ChainNodePath, juce::File>> loadedStates;
    ApplyDevicePresetResult loadStateResult{ApplyDevicePresetStatus::Applied, {}};
    SaveDevicePresetResult savePresetResult{
        SaveDevicePresetStatus::Saved, {"device-preset:saved", "Saved", "", "magda"}, {}};
    struct ReplaceCall {
        ChainNodePath devicePath;
        juce::String catalogId;
        std::optional<juce::String> presetId;
    };
    std::vector<ReplaceCall> replacements;
    ReplaceDeviceResult replaceDeviceResult{ReplaceDeviceStatus::Replaced, {}, {}};
    // Live devices, keyed by the path that addresses them.
    std::map<ChainNodePath, DeviceInfo> devices;
    std::map<ChainNodePath, SidechainView> sidechains;
    std::vector<std::pair<ChainNodePath, SidechainPatch>> sidechainWrites;
    SetSidechainResult setSidechainResult{SetSidechainStatus::Applied, std::nullopt, {}};

    using DeviceApi::getCatalog;
    std::vector<DeviceCatalogEntry> getCatalog(CatalogFormats formats) const override {
        auto entries = catalog;
        if (formats == CatalogFormats::Every)
            entries.insert(entries.end(), hiddenFormats.begin(), hiddenFormats.end());
        return entries;
    }
    std::optional<DeviceCatalogEntry> findCatalogEntry(
        const juce::String& catalogId) const override {
        for (const auto& entry : getCatalog(CatalogFormats::Every)) {
            if (entry.catalogId == catalogId)
                return entry;
        }
        return std::nullopt;
    }
    const DeviceInfo* getDevice(const ChainNodePath& devicePath) const override {
        const auto it = devices.find(devicePath);
        return it != devices.end() ? &it->second : nullptr;
    }
    ChainId createPad(const ChainNodePath&, int) override {
        return INVALID_CHAIN_ID;
    }
    DeviceId setPadVoice(const ChainNodePath&, int, const juce::String&) override {
        return INVALID_DEVICE_ID;
    }
    DeviceId setPadSample(const ChainNodePath&, int, const juce::String&) override {
        return INVALID_DEVICE_ID;
    }
    bool clearPad(const ChainNodePath&, int) override {
        return false;
    }
    bool swapPads(const ChainNodePath&, int, int) override {
        return false;
    }
    bool updatePad(const ChainNodePath&, int, const PadUpdate&) override {
        return false;
    }
    std::vector<DeviceParameter> getDeviceParameters(
        const ChainNodePath& devicePath) const override {
        const auto* device = getDevice(devicePath);
        if (device == nullptr)
            return {};
        std::vector<DeviceParameter> parameters;
        for (const auto& info : device->parameters) {
            parameters.push_back({info.paramIndex, info.stableId, info.name, info.unit,
                                  info.minValue, info.maxValue,
                                  ParameterUtils::modelToRealValue({info.defaultValue}, info),
                                  ParameterUtils::modelToRealValue({info.currentValue}, info)});
        }
        return parameters;
    }
    std::vector<DevicePresetEntry> getDevicePresets(
        const ChainNodePath& devicePath) const override {
        const auto it = presets.find(devicePath);
        return it != presets.end() ? it->second : std::vector<DevicePresetEntry>{};
    }
    ApplyDevicePresetResult applyPreset(const ChainNodePath& devicePath,
                                        const juce::String& presetId) override {
        if (!devices.contains(devicePath))
            return {ApplyDevicePresetStatus::DeviceNotFound, {}};
        appliedPresets.emplace_back(devicePath, presetId);
        return applyPresetResult;
    }
    SaveDevicePresetResult savePreset(const ChainNodePath& devicePath, const juce::String& name,
                                      const juce::String& category, bool overwrite) override {
        if (!devices.contains(devicePath))
            return {SaveDevicePresetStatus::DeviceNotFound, {}, {}};
        savedPresets.push_back({devicePath, name, category, overwrite});
        return savePresetResult;
    }
    SaveDevicePresetResult saveStateToFile(const ChainNodePath& devicePath,
                                           const juce::File& file) override {
        if (!devices.contains(devicePath))
            return {SaveDevicePresetStatus::DeviceNotFound, {}, {}};
        savedStates.emplace_back(devicePath, file);
        return {SaveDevicePresetStatus::Saved, {}, {}};
    }
    ApplyDevicePresetResult loadStateFromFile(const ChainNodePath& devicePath,
                                              const juce::File& file) override {
        if (!devices.contains(devicePath))
            return {ApplyDevicePresetStatus::DeviceNotFound, {}};
        loadedStates.emplace_back(devicePath, file);
        return loadStateResult;
    }
    ReplaceDeviceResult replaceDevice(
        const ChainNodePath& devicePath, const juce::String& catalogId,
        const std::optional<juce::String>& presetId = std::nullopt) override {
        if (!devices.contains(devicePath))
            return {ReplaceDeviceStatus::DeviceNotFound, {}, {}};
        replacements.push_back({devicePath, catalogId, presetId});
        return replaceDeviceResult;
    }

    std::vector<ModInfo> getDeviceMods(const ChainNodePath& path) const override {
        const auto* device = getDevice(path);
        return device && !path.isPostFx() ? device->mods : std::vector<ModInfo>{};
    }
    std::vector<MacroInfo> getDeviceMacros(const ChainNodePath& path) const override {
        const auto* device = getDevice(path);
        return device && !path.isPostFx() ? device->macros : std::vector<MacroInfo>{};
    }
    ModId createDeviceMod(const ChainNodePath& path, ModType type, LFOWaveform waveform,
                          const juce::String& extensionType) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx())
            return INVALID_MOD_ID;
        auto& mods = it->second.mods;
        const auto id = static_cast<ModId>(mods.size());
        mods.emplace_back(id);
        mods.back().setType(type);
        mods.back().waveform = waveform;
        mods.back().name = ModInfo::getDefaultName(id, type);
        mods.back().extensionType = extensionType;
        return id;
    }
    bool updateDeviceMod(const ChainNodePath& path, ModId id,
                         const DeviceModUpdate& update) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx() || id < 0 ||
            id >= static_cast<int>(it->second.mods.size()))
            return false;
        auto& mod = it->second.mods[static_cast<size_t>(id)];
        if (update.type)
            mod.setType(*update.type);
        if (update.name)
            mod.name = *update.name;
        if (update.waveform)
            mod.waveform = *update.waveform;
        if (update.rate)
            mod.rate = *update.rate;
        if (update.enabled)
            mod.enabled = *update.enabled;
        if (update.tempoSync)
            mod.tempoSync = *update.tempoSync;
        if (update.syncDivision)
            mod.syncDivision = *update.syncDivision;
        if (update.oneShot)
            mod.oneShot = *update.oneShot;
        if (update.attackMs)
            mod.envAttackMs = *update.attackMs;
        if (update.decayMs)
            mod.envDecayMs = *update.decayMs;
        if (update.sustain)
            mod.envSustain = *update.sustain;
        if (update.releaseMs)
            mod.envReleaseMs = *update.releaseMs;
        if (update.extensionState && mod.type == ModType::Extension)
            mod.extensionState = *update.extensionState;
        return true;
    }
    bool removeDeviceMod(const ChainNodePath& path, ModId id) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx() || id < 0 ||
            id >= static_cast<int>(it->second.mods.size()))
            return false;
        auto& mods = it->second.mods;
        mods.erase(mods.begin() + id);
        for (int i = id; i < static_cast<int>(mods.size()); ++i)
            mods[static_cast<size_t>(i)].id = i;
        return true;
    }
    bool mayLink(const ChainNodePath& path, int index, ParameterAccess access) const {
        const auto* device = getDevice(path);
        if (device == nullptr || path.isPostFx() ||
            !std::ranges::contains(device->parameters, index, &ParameterInfo::paramIndex))
            return false;
        return access == ParameterAccess::Any || device->format == PluginFormat::Internal ||
               std::ranges::contains(device->aiSoundDesignerParameters, index);
    }
    bool linkDeviceMod(const ChainNodePath& path, ModId id, int index, float amount, bool bipolar,
                       ParameterAccess access = ParameterAccess::SelectedForAgents) override {
        auto it = devices.find(path);
        if (it == devices.end() || id < 0 || id >= static_cast<int>(it->second.mods.size()) ||
            !mayLink(path, index, access) || !std::isfinite(amount) || amount < -1 || amount > 1)
            return false;
        auto& mod = it->second.mods[static_cast<size_t>(id)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (auto* link = mod.getLink(target)) {
            link->amount = amount;
            link->bipolar = bipolar;
        } else {
            mod.links.push_back({target, amount, bipolar, true});
        }
        return true;
    }
    bool unlinkDeviceMod(const ChainNodePath& path, ModId id, int index) override {
        auto it = devices.find(path);
        if (it == devices.end() || id < 0 || id >= static_cast<int>(it->second.mods.size()))
            return false;
        auto& mod = it->second.mods[static_cast<size_t>(id)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (mod.getLink(target) == nullptr)
            return false;
        mod.removeLink(target);
        return true;
    }
    bool setDeviceMacroValue(const ChainNodePath& path, int index, float value) override {
        auto it = devices.find(path);
        if (it == devices.end() || path.isPostFx() || index < 0 ||
            index >= static_cast<int>(it->second.macros.size()) || !std::isfinite(value) ||
            value < 0 || value > 1)
            return false;
        it->second.macros[static_cast<size_t>(index)].value = value;
        return true;
    }
    bool linkDeviceMacro(const ChainNodePath& path, int macroIndex, int index, float amount,
                         bool bipolar,
                         ParameterAccess access = ParameterAccess::SelectedForAgents) override {
        auto it = devices.find(path);
        if (it == devices.end() || macroIndex < 0 ||
            macroIndex >= static_cast<int>(it->second.macros.size()) ||
            !mayLink(path, index, access) || !std::isfinite(amount) || amount < -1 || amount > 1)
            return false;
        auto& macro = it->second.macros[static_cast<size_t>(macroIndex)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (auto* link = macro.getLink(target)) {
            link->amount = amount;
            link->bipolar = bipolar;
        } else {
            macro.links.push_back({target, amount, bipolar});
        }
        return true;
    }
    bool unlinkDeviceMacro(const ChainNodePath& path, int macroIndex, int index) override {
        auto it = devices.find(path);
        if (it == devices.end() || macroIndex < 0 ||
            macroIndex >= static_cast<int>(it->second.macros.size()))
            return false;
        auto& macro = it->second.macros[static_cast<size_t>(macroIndex)];
        const auto target = ControlTarget::pluginParam(path, index);
        if (macro.getLink(target) == nullptr)
            return false;
        macro.removeLink(target);
        return true;
    }

    // Recorded mutations, for asserting what a caller invoked.
    struct AddRecord {
        ChainNodePath parentPath;
        juce::String catalogId;
        int index = -1;
    };
    std::vector<AddRecord> added;
    std::vector<ChainNodePath> removed;
    std::vector<std::pair<ChainNodePath, int>> moved;
    std::vector<std::pair<ChainNodePath, bool>> bypassed;
    std::vector<std::tuple<ChainNodePath, int, float>> parameterWrites;
    DeviceId nextDeviceId = 1;

    DeviceId addDevice(const ChainNodePath& parentPath, const juce::String& catalogId,
                       int index) override {
        if (!findCatalogEntry(catalogId).has_value())
            return INVALID_DEVICE_ID;
        added.push_back({parentPath, catalogId, index});
        return nextDeviceId++;
    }
    bool removeDevice(const ChainNodePath& devicePath) override {
        if (getDevice(devicePath) == nullptr)
            return false;
        removed.push_back(devicePath);
        return true;
    }
    bool moveDevice(const ChainNodePath& devicePath, int toIndex) override {
        if (toIndex < 0 || getDevice(devicePath) == nullptr)
            return false;
        moved.emplace_back(devicePath, toIndex);
        return true;
    }
    bool setDeviceBypassed(const ChainNodePath& devicePath, bool value) override {
        const auto it = devices.find(devicePath);
        if (it == devices.end())
            return false;
        it->second.bypassed = value;
        if (value)
            it->second.deltaSolo = false;
        bypassed.emplace_back(devicePath, value);
        return true;
    }
    bool updateInsert(const ChainNodePath& devicePath, const InsertUpdate&) override {
        return devices.contains(devicePath);
    }
    std::optional<SidechainView> getSidechain(const ChainNodePath& ownerPath) const override {
        const auto found = sidechains.find(ownerPath);
        return found == sidechains.end() ? std::nullopt
                                         : std::optional<SidechainView>{found->second};
    }
    std::vector<SidechainView> getSidechains(
        std::optional<TrackId> trackId = std::nullopt) const override {
        std::vector<SidechainView> result;
        for (const auto& [path, sidechain] : sidechains)
            if (!trackId || path.trackId == *trackId)
                result.push_back(sidechain);
        return result;
    }
    SetSidechainResult setSidechain(const ChainNodePath& ownerPath,
                                    const SidechainPatch& patch) override {
        sidechainWrites.emplace_back(ownerPath, patch);
        return setSidechainResult;
    }
    bool deferParameterWrites = false;

    std::optional<float> parameterValueForText(const ChainNodePath& devicePath, int paramIndex,
                                               const juce::String& text) const override {
        const auto it = devices.find(devicePath);
        if (it == devices.end())
            return std::nullopt;
        for (const auto& info : it->second.parameters)
            if (info.paramIndex == paramIndex)
                return ParameterUtils::typedValueForText(text, info);
        return std::nullopt;
    }

    bool setDeviceParameter(
        const ChainNodePath& devicePath, int paramIndex, float value,
        ParameterAccess /*access*/ = ParameterAccess::SelectedForAgents) override {
        const auto it = devices.find(devicePath);
        if (it == devices.end())
            return false;
        for (auto& info : it->second.parameters) {
            if (info.paramIndex != paramIndex)
                continue;
            if (value < info.minValue || value > info.maxValue)
                return false;
            // The live manager updates the model synchronously - and stores the
            // model-domain value, which for a configured external parameter is
            // TE-native, not the display value the caller sent.
            const auto model = ParameterUtils::realToModelValue(value, info);
            // A hosted plugin reports a write back only at its next render (#3626).
            if (!deferParameterWrites)
                info.currentValue = model.value;
            parameterWrites.emplace_back(devicePath, paramIndex, model.value);
            return true;
        }
        return false;
    }

    // Mirrors the live semantics: each provided list replaces that selection
    // on the stored device, exactly what refreshLiveDevices would produce.
    std::vector<std::pair<ChainNodePath, DeviceParameterConfigUpdate>> configUpdates;

    bool setDeviceParameterConfig(const ChainNodePath& devicePath,
                                  const DeviceParameterConfigUpdate& update) override {
        const auto it = devices.find(devicePath);
        if (it == devices.end())
            return false;
        auto& device = it->second;
        if (device.format == PluginFormat::Internal)
            return false;
        const auto count = static_cast<int>(device.parameters.size());
        for (const auto* indices :
             {&update.visibleParameters, &update.miniMixerParameters, &update.aiAgentParameters}) {
            if (!indices->has_value())
                continue;
            for (const int index : **indices) {
                if (index < 0 || index >= count)
                    return false;
            }
        }
        if (update.parameterOverrides) {
            for (const auto& override_ : *update.parameterOverrides) {
                if (override_.index < 0 || override_.index >= count)
                    return false;
                const auto& info = device.parameters[static_cast<size_t>(override_.index)];
                if (override_.minValue.value_or(info.minValue) >=
                    override_.maxValue.value_or(info.maxValue))
                    return false;
            }
        }
        // The update names positions; a device's selections hold slots.
        const auto slotsAt = [&device](const std::vector<int>& positions) {
            std::vector<int> slots;
            for (const auto position : positions)
                slots.push_back(device.parameters[static_cast<size_t>(position)].paramIndex);
            return slots;
        };
        if (update.visibleParameters)
            device.visibleParameters = slotsAt(*update.visibleParameters);
        if (update.miniMixerParameters)
            device.miniMixerParameters = slotsAt(*update.miniMixerParameters);
        if (update.aiAgentParameters)
            device.aiSoundDesignerParameters = slotsAt(*update.aiAgentParameters);
        if (update.aiPrompt)
            device.aiSoundDesignerPrompt = *update.aiPrompt;
        if (update.parameterOverrides) {
            for (const auto& override_ : *update.parameterOverrides) {
                auto& info = device.parameters[static_cast<size_t>(override_.index)];
                if (override_.unit)
                    info.unit = *override_.unit;
                if (override_.scale)
                    info.scale = *override_.scale;
                if (override_.minValue)
                    info.minValue = *override_.minValue;
                if (override_.maxValue)
                    info.maxValue = *override_.maxValue;
                if (override_.choices)
                    info.choices = *override_.choices;
            }
        }
        configUpdates.emplace_back(devicePath, update);
        return true;
    }

    std::vector<ChainNodePath> openedEditors;

    bool openDeviceEditor(const ChainNodePath& devicePath) override {
        if (getDevice(devicePath) == nullptr)
            return false;
        openedEditors.push_back(devicePath);
        return true;
    }
    bool closeDeviceEditor(const ChainNodePath& devicePath) override {
        if (getDevice(devicePath) == nullptr)
            return false;
        std::erase(openedEditors, devicePath);
        return true;
    }
    bool isDeviceEditorOpen(const ChainNodePath& devicePath) const override {
        return std::ranges::contains(openedEditors, devicePath);
    }

    /// Absent means nothing renders at the path.
    std::map<ChainNodePath, std::vector<DeviceReading>> telemetry;

    std::optional<std::vector<DeviceReading>> readDeviceTelemetry(
        const ChainNodePath& devicePath) const override {
        const auto it = telemetry.find(devicePath);
        return it == telemetry.end() ? std::nullopt
                                     : std::optional<std::vector<DeviceReading>>(it->second);
    }
};

class MockGrooveApi : public GrooveApi {
  public:
    juce::StringArray names;

    bool upsertTemplate(const juce::String& name, int, bool, const std::vector<float>&) override {
        names.addIfNotAlreadyThere(name);
        return true;
    }
    juce::StringArray getTemplateNames() const override {
        return names;
    }
    std::optional<sdk::sequencer::TimeBend> timeBend(const juce::String& name,
                                                     float strength) const override {
        if (!names.contains(name))
            return std::nullopt;
        auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::Rush);
        bend.on = true;
        bend.amount = strength;
        return bend;
    }
};

// ---- composite -------------------------------------------------------

class MockMagdaApi : public MagdaApi {
  public:
    MockSelectionApi selection_;
    StubAutomationApi automation_;
    StubAliasApi aliases_;
    MockTrackApi tracks_;
    MockClipApi clips_;
    MockSessionApi session_;
    MockProjectApi project_;
    StubUndoApi undo_;
    MockMidiApi midi_;
    MockTransportApi transport_;
    MockFocusedApi focused_;
    MockPluginApi plugins_;
    MockDeviceApi devices_;
    MockGrooveApi grooves_;
    /// Empty unless a test installs hooks, as in an app without its UI.
    ViewApiLive view_;

    SelectionApi& selection() override {
        return selection_;
    }
    AutomationApi& automation() override {
        return automation_;
    }
    AliasApi& aliases() override {
        return aliases_;
    }
    TrackApi& tracks() override {
        return tracks_;
    }
    ClipApi& clips() override {
        return clips_;
    }
    SessionApi& session() override {
        return session_;
    }
    ProjectApi& project() override {
        return project_;
    }
    UndoApi& undo() override {
        return undo_;
    }
    MidiApi& midi() override {
        return midi_;
    }
    TransportApi& transport() override {
        return transport_;
    }
    FocusedApi& focused() override {
        return focused_;
    }
    PluginApi& plugins() override {
        return plugins_;
    }
    DeviceApi& devices() override {
        return devices_;
    }
    GrooveApi& grooves() override {
        return grooves_;
    }
    ViewApi& view() override {
        return view_;
    }
};

}  // namespace magda::test
