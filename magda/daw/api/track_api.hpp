// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <vector>

#include "../core/ChainNodePath.hpp"
#include "../core/DeviceInfo.hpp"
#include "../core/RackInfo.hpp"
#include "../core/ReferenceImpact.hpp"
#include "../core/TrackInfo.hpp"
#include "../core/TrackTypes.hpp"
#include "../core/TypeIds.hpp"

namespace magda {

enum class ApplyTrackPresetStatus {
    Applied,
    Unchanged,
    TrackNotFound,
    PresetNotFound,
    Incompatible,
    ReferenceConflict,
    LoadFailed,
};

struct ApplyTrackPresetResult {
    ApplyTrackPresetStatus status = ApplyTrackPresetStatus::LoadFailed;
    ReferenceImpactPlan referenceImpact;
};

enum class RoutingMedia { Audio, Midi };
enum class RoutingDirection { Input, Output };
enum class RoutingEndpointKind { None, Hardware, Track, Master, AllMidiInputs };

/** A currently resolvable route. `internalId` never crosses the remote boundary. */
struct RoutingEndpoint {
    juce::String id;
    juce::String name;
    RoutingMedia media = RoutingMedia::Audio;
    RoutingDirection direction = RoutingDirection::Input;
    RoutingEndpointKind kind = RoutingEndpointKind::None;
    bool available = true;
    int channelCount = 0;
    std::optional<TrackId> trackId;
    juce::String internalId;
};

struct TrackRoutingPatch {
    std::optional<juce::String> audioInputEndpointId;
    std::optional<juce::String> midiInputEndpointId;
    std::optional<juce::String> audioOutputEndpointId;
    std::optional<juce::String> midiOutputEndpointId;
    std::optional<int> midiInputChannel;   ///< 1-16, or 0 for any (#2209)
    std::optional<int> midiOutputChannel;  ///< 1-16, or 0 to leave it as it is
};

struct DroppedRoutingConnection {
    TrackId trackId = INVALID_TRACK_ID;
    juce::String field;
    juce::String endpointId;
    juce::String reason;
};

enum class SetTrackRoutingStatus {
    Applied,
    Unchanged,
    TrackNotFound,
    EndpointNotFound,
    Incompatible,
    FeedbackCycle,
    ApplyFailed,
};

struct SetTrackRoutingResult {
    SetTrackRoutingStatus status = SetTrackRoutingStatus::ApplyFailed;
    std::vector<DroppedRoutingConnection> droppedConnections;
};

struct TrackRoutingView {
    TrackId trackId = INVALID_TRACK_ID;
    juce::String audioInputEndpointId;
    juce::String midiInputEndpointId;
    juce::String audioOutputEndpointId;
    juce::String midiOutputEndpointId;
    int midiInputChannel = 0;
    int midiOutputChannel = 0;
    bool recordArmed = false;
    InputMonitorMode inputMonitor = InputMonitorMode::Off;
};

struct TrackSendView {
    juce::String id;
    TrackId sourceTrackId = INVALID_TRACK_ID;
    juce::String destinationEndpointId;
    float level = 1.0f;
    bool enabled = true;
    bool preFader = false;

    bool operator==(const TrackSendView&) const = default;
};

struct TrackSendPatch {
    std::optional<juce::String> destinationEndpointId;
    std::optional<float> level;
    std::optional<bool> enabled;
    std::optional<bool> preFader;
};

struct InvalidatedSendConnection {
    juce::String sendId;
    juce::String destinationEndpointId;
    juce::String reason;
};

enum class TrackSendMutationStatus {
    Applied,
    Unchanged,
    TrackNotFound,
    SendNotFound,
    EndpointNotFound,
    Incompatible,
    Duplicate,
    LimitReached,
    FeedbackCycle,
    Referenced,
    ApplyFailed,
    Held,  ///< the user holds the send's level control (#3489)
};

struct TrackSendMutationResult {
    TrackSendMutationStatus status = TrackSendMutationStatus::ApplyFailed;
    std::optional<TrackSendView> send;
    std::vector<InvalidatedSendConnection> invalidatedConnections;
};

/** Public token for a stored route; hashes backend-specific identifiers. */
juce::String routingEndpointId(RoutingMedia media, RoutingDirection direction,
                               const juce::String& internalId);
juce::String trackSendId(TrackId sourceTrackId, const SendInfo& send);

/**
 * Abstract view onto TrackManager — the track-level surface the agent
 * layer needs.
 */
class TrackApi {
  public:
    virtual ~TrackApi() = default;

    virtual TrackId createTrack(const juce::String& name, TrackType type) = 0;
    virtual TrackId groupTracks(const std::vector<TrackId>& trackIds, const juce::String& name) = 0;
    virtual void deleteTrack(TrackId trackId) = 0;
    // Move a track to a 1-based position among its siblings (top-level tracks,
    // or its parent group's children). Position is clamped to range.
    virtual void moveTrackToPosition(TrackId trackId, int oneBasedPosition) = 0;

    virtual int getNumTracks() const = 0;
    virtual const std::vector<TrackInfo>& getTracks() const = 0;
    virtual TrackInfo* getTrack(TrackId trackId) = 0;
    virtual const TrackInfo* getTrack(TrackId trackId) const = 0;

    virtual ApplyTrackPresetResult applyPreset(TrackId trackId, const juce::String& presetId) = 0;
    virtual std::vector<RoutingEndpoint> getRoutingEndpoints() const = 0;
    virtual std::optional<TrackRoutingView> getRouting(TrackId trackId) const = 0;
    virtual SetTrackRoutingResult setRouting(TrackId trackId, const TrackRoutingPatch& patch) = 0;
    virtual std::vector<TrackSendView> getSends(TrackId trackId) const = 0;
    virtual TrackSendMutationResult createSend(TrackId trackId, const TrackSendPatch& patch) = 0;
    virtual TrackSendMutationResult updateSend(const juce::String& sendId,
                                               const TrackSendPatch& patch) = 0;
    virtual TrackSendMutationResult removeSend(const juce::String& sendId) = 0;

    virtual void setTrackName(TrackId trackId, const juce::String& name) = 0;
    virtual void setTrackColour(TrackId trackId, juce::Colour colour) = 0;
    virtual void setTrackVolume(TrackId trackId, float volume, bool fromAutomation) = 0;
    void setTrackVolume(TrackId trackId, float volume) {
        setTrackVolume(trackId, volume, false);
    }
    virtual void setTrackPan(TrackId trackId, float pan, bool fromAutomation) = 0;
    void setTrackPan(TrackId trackId, float pan) {
        setTrackPan(trackId, pan, false);
    }
    virtual void setTrackMuted(TrackId trackId, bool muted) = 0;
    virtual void setTrackSoloed(TrackId trackId, bool soloed) = 0;
    virtual void setTrackRecordArmed(TrackId trackId, bool armed) = 0;

    virtual DeviceId addDeviceToTrack(TrackId trackId, const DeviceInfo& device) = 0;
    virtual DeviceId addDeviceToChain(TrackId trackId, RackId rackId, ChainId chainId,
                                      const DeviceInfo& device) = 0;

    // ------------------------------------------------------------------
    // Racks and chains, by path (#1993)
    //
    // A `(trackId, rackId, chainId)` triple names exactly one level of
    // nesting, and the model nests arbitrarily — `Track > Rack > Chain >
    // Rack > Chain > Device`. So the triple-based surface below cannot
    // address anything inside a nested rack: there is no triple that names
    // the inner chain. A remote or agent caller could reach a *device* at
    // depth (`DevicePathDto` has carried a full route since #1991) but not
    // the chain containing it, so "add a chain to this rack" stopped working
    // at depth two.
    //
    // These are the same operations addressed by `ChainNodePath`, which is
    // the route the UI has always used. The names deliberately mirror
    // `TrackManager`'s own — this facade is a view onto it, and inventing a
    // third vocabulary for the same calls would be one more mapping to hold
    // in your head.
    //
    // The triple-based methods below are kept as shims over these, so there
    // is one implementation rather than two that can drift, and the agent
    // DSL — whose grammar is inherently one-rack-at-a-time — keeps working
    // unchanged.
    // ------------------------------------------------------------------

    virtual RackId addRackToChainByPath(const ChainNodePath& chainPath,
                                        const juce::String& name) = 0;
    virtual void removeRackFromChainByPath(const ChainNodePath& rackPath) = 0;
    virtual const RackInfo* getRackByPath(const ChainNodePath& rackPath) const = 0;
    virtual void setRackBypassedByPath(const ChainNodePath& rackPath, bool bypassed) = 0;
    virtual void setRackVolume(const ChainNodePath& rackPath, float volumeDb) = 0;
    virtual void setRackChainSelector(const ChainNodePath& rackPath, float value) = 0;
    /// How a rack's variations take turns, one per hit (#3915).
    virtual void setRackVariationOrder(const ChainNodePath& rackPath, VariationOrder order) = 0;
    virtual void setRackCutRepeats(const ChainNodePath& rackPath, bool cutRepeats) = 0;
    /// Whether keys pick the variation instead, from @p firstKey up (#3918).
    virtual void setRackVariationKeys(const ChainNodePath& rackPath, bool on, int firstKey) = 0;
    /// Makes each chain a channel with its own notes (#3938). False where the rack cannot be one.
    virtual bool setRackMultichannel(const ChainNodePath& rackPath, bool multichannel) = 0;
    virtual void setRackLiveChannel(const ChainNodePath& rackPath, int channel) = 0;
    virtual void setRackLiveByMidiChannel(const ChainNodePath& rackPath, bool byMidiChannel) = 0;

    virtual ChainId addChainToRack(const ChainNodePath& rackPath, const juce::String& name) = 0;
    virtual void removeChainByPath(const ChainNodePath& chainPath) = 0;
    virtual const ChainInfo* getChainByPath(const ChainNodePath& chainPath) const = 0;
    virtual void setChainOutput(const ChainNodePath& chainPath, int outputIndex) = 0;
    virtual void setChainMuted(const ChainNodePath& chainPath, bool muted) = 0;
    virtual void setChainBypassed(const ChainNodePath& chainPath, bool bypassed) = 0;
    virtual void setChainSolo(const ChainNodePath& chainPath, bool solo) = 0;
    virtual void setChainVolume(const ChainNodePath& chainPath, float volumeDb) = 0;
    virtual void setChainPan(const ChainNodePath& chainPath, float pan) = 0;
    virtual void setChainName(const ChainNodePath& chainPath, const juce::String& name) = 0;
    virtual void setChainZones(const ChainNodePath& chainPath, const ChainZones& zones) = 0;
    virtual void setChainVariation(const ChainNodePath& chainPath, int variation) = 0;
    /// The chain's colour as ARGB, or 0 for one by its channel number.
    virtual void setChainColour(const ChainNodePath& chainPath, std::uint32_t colour) = 0;

    virtual DeviceId addDeviceToChainByPath(const ChainNodePath& chainPath,
                                            const DeviceInfo& device) = 0;

    // Focused top-level rack and chain management surface for command agents.
    // IDs are stable model IDs, surfaced in the command-state snapshot.
    //
    // Every one of these is a shim over the path form above, addressing depth
    // one: `(t, r, c)` is `ChainNodePath::chain(t, r, c)`.
    virtual RackId addRackToTrack(TrackId trackId, const juce::String& name) = 0;
    virtual void removeRackFromTrack(TrackId trackId, RackId rackId) = 0;
    virtual const RackInfo* getRack(TrackId trackId, RackId rackId) const = 0;
    virtual void setRackBypassed(TrackId trackId, RackId rackId, bool bypassed) = 0;
    virtual void setRackVolume(TrackId trackId, RackId rackId, float volumeDb) = 0;
    virtual ChainId addChainToRack(TrackId trackId, RackId rackId, const juce::String& name) = 0;
    virtual void removeChainFromRack(TrackId trackId, RackId rackId, ChainId chainId) = 0;
    virtual const ChainInfo* getChain(TrackId trackId, RackId rackId, ChainId chainId) const = 0;
    virtual void setChainOutput(TrackId trackId, RackId rackId, ChainId chainId,
                                int outputIndex) = 0;
    virtual void setChainMuted(TrackId trackId, RackId rackId, ChainId chainId, bool muted) = 0;
    virtual void setChainBypassed(TrackId trackId, RackId rackId, ChainId chainId,
                                  bool bypassed) = 0;
    virtual void setChainSolo(TrackId trackId, RackId rackId, ChainId chainId, bool solo) = 0;
    virtual void setChainVolume(TrackId trackId, RackId rackId, ChainId chainId,
                                float volumeDb) = 0;
    virtual void setChainPan(TrackId trackId, RackId rackId, ChainId chainId, float pan) = 0;
    virtual void setChainName(TrackId trackId, RackId rackId, ChainId chainId,
                              const juce::String& name) = 0;

    // First instrument plugin on the track, walking into racks. Returns nullptr
    // if the track has none. Used by the drummer executor to resolve role
    // tokens to the per-instance kit.
    virtual const DeviceInfo* getPrimaryInstrument(TrackId trackId) const = 0;
};

}  // namespace magda
