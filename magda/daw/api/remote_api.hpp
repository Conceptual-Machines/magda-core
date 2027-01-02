// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "../core/ChainNodePath.hpp"
#include "../core/ChainZones.hpp"
#include "../core/ClipTypes.hpp"
#include "../core/ParameterInfo.hpp"
#include "../core/TypeIds.hpp"
#include "../project/ProjectInfo.hpp"
#include "remote_scopes.hpp"

namespace magda {

class MagdaApi;
class ClipApi;
struct AutomationLaneInfo;
struct AutomationClipInfo;
struct ClipInfo;
struct DeviceCatalogEntry;
struct DevicePresetEntry;
struct DeviceInfo;
struct ProjectInfo;
struct ReferenceImpactPlan;
struct RoutingEndpoint;
class TempoMap;
struct TrackRoutingView;
struct DroppedRoutingConnection;
struct TrackSendView;
struct InvalidatedSendConnection;
struct TrackInfo;

namespace remote {

inline constexpr int API_VERSION_MAJOR = 1;
inline constexpr int API_VERSION_MINOR = 0;
inline constexpr std::string_view API_VERSION = "1.0";

// Request dispatch and projections that read MagdaApi live state must run on
// JUCE's message thread. Transport adapters are responsible for hopping to it
// before validation, execution, or response projection.

enum class ErrorCode {
    InvalidRequest,
    UnknownOperation,
    /**
     * The operation is real and the request is well formed, but this client's
     * grant does not cover it (#1860).
     *
     * Distinct from `UnknownOperation` on purpose. Hiding an operation a client
     * may not call would be security through obscurity over a socket that
     * already required a bearer token to reach, and it would make the failure
     * indistinguishable from a typo — so a client that asks for something beyond
     * its grant is told exactly that, and which scope would have allowed it.
     */
    PermissionDenied,
    ValidationFailed,
    NotFound,
    Conflict,
    Timeout,
    Cancelled,
    InternalError,
};

/**
 * @brief Monotonically increasing counter over committed project mutations.
 *
 * Bumped once per successful write operation, never reused, never decremented.
 * Serves two roles: optimistic concurrency (`RequestContext::expectedRevision`)
 * and the coalescing key for change notifications — a subscriber that saw
 * revision N asks for everything since N rather than for a stream of individual
 * callbacks.
 *
 * The value is process-scoped, not persisted: it orders mutations within one
 * run of MAGDA and carries no meaning across restarts.
 */
using Revision = std::uint64_t;

inline constexpr Revision INITIAL_REVISION = 0;

struct ValidationIssue {
    juce::String path;
    juce::String code;
    juce::String message;

    bool operator==(const ValidationIssue&) const = default;
};

struct Error {
    ErrorCode code = ErrorCode::InternalError;
    juce::String message;
    std::vector<ValidationIssue> issues;
    /** Optional operation-specific, transport-safe structured diagnostics. */
    juce::var details;

    Error() = default;
    Error(ErrorCode codeIn, juce::String messageIn, std::vector<ValidationIssue> issuesIn = {},
          juce::var detailsIn = {})
        : code(codeIn),
          message(std::move(messageIn)),
          issues(std::move(issuesIn)),
          details(std::move(detailsIn)) {}

    bool operator==(const Error&) const = default;
};

struct MidiNoteDto {
    int note = 60;
    int velocity = 100;
    double startBeat = 0.0;
    double lengthBeats = 1.0;

    bool operator==(const MidiNoteDto&) const = default;
};

/** One point of a note's MPE lane; `value` is semitones for pitch and 0..1 otherwise. */
struct MidiExpressionPointDto {
    double beat = 0.0;
    double value = 0.0;
    double tension = 0.0;

    bool operator==(const MidiExpressionPointDto&) const = default;
};

using MidiExpressionLaneDto = std::optional<std::vector<MidiExpressionPointDto>>;

/** One typed MIDI event in the public Remote API representation. */
struct MidiEventDto {
    EventId id = INVALID_EVENT_ID;
    juce::String type;
    int note = 0;
    int velocity = 0;
    int controller = 0;
    int value = 0;
    double beat = 0.0;
    double lengthBeats = 0.0;
    bool keyswitch = false;
    // A note's MPE lanes (#3465). Absent on read means empty; absent on update keeps the note's.
    MidiExpressionLaneDto pitchExpression;
    MidiExpressionLaneDto timbreExpression;
    MidiExpressionLaneDto pressureExpression;
    // Absent on create means unmuted; absent on update keeps the note's (#3771).
    std::optional<bool> muted;
    // The rack channel of a note (#3938), 0 for none. Absent as for muted.
    std::optional<int> rackChannel;

    bool operator==(const MidiEventDto&) const = default;
};

struct ProjectDto {
    bool open = false;
    std::optional<juce::String> path;
    juce::String name;
    double tempo = 120.0;
    int timeSignatureNumerator = 4;
    int timeSignatureDenominator = 4;
    double sampleRate = 44100.0;
    int timelineLengthBars = 256;
    int keyRoot = -1;
    juce::String keyQuality = "major";
    bool loopEnabled = false;
    double loopStartBeats = 0.0;
    double loopEndBeats = 0.0;
    bool dirty = false;
    bool hasSaveTarget = false;
    /// After bar 1, in bar order (#3858).
    std::vector<ProjectTimeSignatureChange> timeSignatureChanges;

    bool operator==(const ProjectDto&) const = default;
};

struct TrackDto {
    TrackId id = INVALID_TRACK_ID;
    juce::String type;
    juce::String name;
    std::uint32_t colourArgb = 0;
    std::optional<TrackId> parentId;
    std::vector<TrackId> childIds;
    double volume = 1.0;
    std::optional<double> volumeDb = 0.0;  // null when the track is silent (#3493)
    double pan = 0.0;
    bool muted = false;
    bool soloed = false;
    bool recordArmed = false;
    juce::String inputMonitor = "off";
    bool frozen = false;
    juce::String audioInputDevice;
    juce::String midiInputDevice;
    juce::String audioOutputDevice;
    juce::String midiOutputDevice;
    juce::String role = "none";  // A TrackRole id (#3504)

    bool operator==(const TrackDto&) const = default;
};

struct RoutingEndpointDto {
    juce::String id;
    juce::String name;
    juce::String media;
    juce::String direction;
    juce::String kind;
    bool available = true;
    int channelCount = 0;
    std::optional<TrackId> trackId;

    bool operator==(const RoutingEndpointDto&) const = default;
};

struct TrackRoutingDto {
    TrackId trackId = INVALID_TRACK_ID;
    juce::String audioInputEndpointId;
    juce::String midiInputEndpointId;
    juce::String audioOutputEndpointId;
    juce::String midiOutputEndpointId;
    int midiInputChannel = 0;
    int midiOutputChannel = 0;
    bool recordArmed = false;
    juce::String inputMonitor = "off";

    bool operator==(const TrackRoutingDto&) const = default;
};

struct DroppedRoutingConnectionDto {
    TrackId trackId = INVALID_TRACK_ID;
    juce::String field;
    juce::String endpointId;
    juce::String reason;

    bool operator==(const DroppedRoutingConnectionDto&) const = default;
};

struct TrackSendDto {
    juce::String id;
    TrackId sourceTrackId = INVALID_TRACK_ID;
    juce::String destinationEndpointId;
    double level = 1.0;
    bool enabled = true;
    juce::String position = "post_fader";

    bool operator==(const TrackSendDto&) const = default;
};

struct InvalidatedSendConnectionDto {
    juce::String sendId;
    juce::String destinationEndpointId;
    juce::String reason;

    bool operator==(const InvalidatedSendConnectionDto&) const = default;
};

struct ChordEntryDto {
    ClipId clipId = INVALID_CLIP_ID;
    double clipBeat = 0.0;
    double startBeat = 0.0;
    double lengthBeats = 0.0;
    juce::String name;

    bool operator==(const ChordEntryDto&) const = default;
};

/** Safe snapshot of the singleton chord track and its ordered progression. */
struct ChordTrackDto {
    std::optional<TrackDto> track;
    std::vector<ChordEntryDto> chords;

    bool operator==(const ChordTrackDto&) const = default;
};

/** The file an audio clip reads (#3338). */
struct ClipSourceDto {
    juce::String path;
    double sampleRate = 0.0;
    double lengthSeconds = 0.0;  // 0 when the file could not be read

    bool operator==(const ClipSourceDto&) const = default;
};

/** A point on an audio clip's gain envelope (#3064), pinned to a position in its file. */
struct ClipGainPointDto {
    double sourceSeconds = 0.0;
    double gainDb = 0.0;  // -60 is silence
    juce::String curve = "linear";

    bool operator==(const ClipGainPointDto&) const = default;
};

/** How an audio clip plays: its tempo (#3060), level, fades and source (#3338). */
struct ClipAudioDto {
    juce::String playback;  // "free" | "beat"
    bool looping = false;
    double tempo = 0.0;      // 0 when the clip has none
    juce::String tempoFrom;  // "none" | "fileMetadata" | "analysis" | "user" | "project"
    double speedRatio = 1.0;
    double volumeDb = 0.0;
    double gainDb = 0.0;
    std::optional<ClipSourceDto> source;  // null when the clip has no pooled source
    /// The stretch of the file the clip plays: its loop region when looping.
    double sourceStartSeconds = 0.0;
    double sourceLengthSeconds = 0.0;
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    juce::String fadeInCurve = "linear";  // "linear" | "convex" | "concave" | "s_curve"
    juce::String fadeOutCurve = "linear";
    bool autoCrossfade = false;
    std::vector<ClipGainPointDto> gainEnvelope;

    bool operator==(const ClipAudioDto&) const = default;
};

struct ClipDto {
    ClipId id = INVALID_CLIP_ID;
    TrackId trackId = INVALID_TRACK_ID;
    juce::String type;
    juce::String view;
    juce::String name;
    std::uint32_t colourArgb = 0;
    double startBeat = 0.0;
    double lengthBeats = 0.0;
    bool enabled = true;
    std::optional<int> sceneIndex;
    juce::String launchMode;
    juce::String launchQuantize;
    juce::String followAction;
    double followActionDelayBeats = 0.0;
    int followActionLoopCount = 1;
    std::vector<MidiNoteDto> notes;
    std::vector<MidiEventDto> midiEvents;
    std::optional<ClipAudioDto> audio;  // null for MIDI

    bool operator==(const ClipDto&) const = default;
};

/**
 * @brief Public projection of a `ChainNodePath`.
 *
 * A device id alone does not identify a device: the main FX chain, the
 * post-fader list, and the mixer-analysis section each carry their own
 * `DeviceId` counter, so id 3 can exist in all three at once on one track.
 * `section` carries that discriminator and `steps` carries the route through
 * nested racks and chains, so this round-trips to exactly one device.
 *
 * Step types are strings rather than enum ordinals: this is a public wire
 * contract consumed by scripts and MCP clients, and it must not be coupled to
 * the internal `ChainStepType` ordering.
 */
struct DevicePathStepDto {
    juce::String type;  // "rack" | "chain" | "device"
    int id = -1;

    bool operator==(const DevicePathStepDto&) const = default;
};

struct DevicePathDto {
    TrackId trackId = INVALID_TRACK_ID;
    juce::String section{"fx"};  // "fx" | "post_fx" | "mixer_analysis"
    bool trackLevel = false;
    std::optional<DeviceId> topLevelDeviceId;
    std::vector<DevicePathStepDto> steps;

    bool operator==(const DevicePathDto&) const = default;
};

/** A reference endpoint projected without pointers, host paths, or plugin identity. */
struct ReferenceAddressDto {
    juce::String kind;
    std::optional<TrackId> trackId;
    std::optional<DevicePathDto> devicePath;
    std::optional<AutomationLaneId> automationLaneId;
    std::optional<MacroId> macroId;
    std::optional<ModId> modId;
    std::optional<int> linkIndex;
    std::optional<int> parameterIndex;
    juce::String parameterStableId;
    juce::String bindingId;
    std::optional<juce::String> route;
    std::optional<int> routeIndex;

    bool operator==(const ReferenceAddressDto&) const = default;
};

struct ReferenceImpactEntryDto {
    juce::String referenceKind;
    ReferenceAddressDto source;
    ReferenceAddressDto target;
    juce::String reason;

    bool operator==(const ReferenceImpactEntryDto&) const = default;
};

struct RemappedReferenceDto {
    juce::String referenceKind;
    ReferenceAddressDto source;
    ReferenceAddressDto target;
    ReferenceAddressDto newTarget;
    juce::String reason;

    bool operator==(const RemappedReferenceDto&) const = default;
};

/** Complete preflight decision returned by preset/replacement operations. */
struct ReferenceImpactResultDto {
    std::vector<ReferenceImpactEntryDto> preservedReferences;
    std::vector<RemappedReferenceDto> remappedReferences;
    std::vector<ReferenceImpactEntryDto> droppedReferences;
    std::vector<ReferenceImpactEntryDto> rejectedReferences;

    bool operator==(const ReferenceImpactResultDto&) const = default;
};

/**
 * @brief A device's sidechain: the slot it declares and the source feeding it.
 *
 * The declaration and the routing together, because neither is much use alone:
 * `port` says what the device will take, the rest says what it is being given
 * (#2329). A device that declares no port still reports one, as "none".
 */
struct DeviceSidechainDto {
    /// What the device declares on its slot: "none", "audio" or "midi".
    juce::String port = "none";
    /// Channels an audio key carries. Zero for every other port.
    int portChannels = 0;

    /// What is routed to it: "none", "audio" or "midi".
    juce::String type = "none";
    /// The track the key is taken from; absent when nothing is routed.
    std::optional<TrackId> sourceTrackId;
    /// Where on that track: "preFx", "postFx" or "postFader".
    juce::String tapPoint = "postFader";
    /// Trim on the key, on the edge feeding the device.
    double gainDb = 0.0;
    /// Monitor the key in place of the device's own output.
    bool listen = false;

    bool operator==(const DeviceSidechainDto&) const = default;
};

struct DeviceDto {
    DeviceId id = INVALID_DEVICE_ID;
    TrackId trackId = INVALID_TRACK_ID;
    // Immediate parents, for rendering the graph. `rackId`/`chainId` locate a
    // device one level up but cannot address it: `id` is unique only within a
    // section, and nesting can be arbitrarily deep. Use `devicePath` as the
    // address.
    std::optional<RackId> rackId;
    std::optional<ChainId> chainId;
    DevicePathDto devicePath;
    juce::String name;
    juce::String type;
    juce::String format;
    bool instrument = false;
    bool bypassed = false;
    double gainDb = 0.0;
    DeviceSidechainDto sidechain;

    bool operator==(const DeviceDto&) const = default;
};

/**
 * @brief One parameter of a live device, in real units (Hz, dB, %).
 *
 * `index` is the address `devices.setParameter` takes. The three booleans
 * mirror the user's Configure Parameters customization: shown in the device
 * UI, pinned to the mini mixer, and opted in to AI/agent control. Internal
 * devices carry no per-parameter opt-in, so `aiAgentEnabled` is always true
 * there; for external plugins it is exactly the subset the user ticked.
 */
struct DeviceParameterDto {
    int index = -1;
    juce::String stableId;
    juce::String name;
    juce::String unit;
    double minValue = 0.0;
    double maxValue = 1.0;
    double defaultValue = 0.0;
    double currentValue = 0.0;
    double normalizedValue = 0.0;
    juce::String text;  // what the device panel shows for currentValue (#3631)
    ParameterScale scale = ParameterScale::Linear;  // serialized as the store's wire strings
    std::vector<juce::String> choices;  // labels for discrete parameters; empty otherwise
    bool visible = false;
    bool miniMixer = false;
    bool aiAgentEnabled = false;
    /// On a write's reply only: the device has yet to report the value written (#3626).
    std::optional<bool> pending;

    bool operator==(const DeviceParameterDto&) const = default;
};

struct ChainDto {
    ChainId id = INVALID_CHAIN_ID;
    RackId rackId = INVALID_RACK_ID;
    DevicePathDto nodePath;
    juce::String name;
    int outputIndex = 0;
    bool muted = false;
    bool solo = false;
    bool bypassed = false;
    double volumeDb = 0.0;
    double pan = 0.0;
    ChainZones zones;
    ChainNoteDelay noteDelay;
    int variation = 0;
    /// The number notes name in a multichannel rack, 0 before it has one (#3938).
    int channel = 0;
    /// The colour chosen for the channel, 0 while it follows the number.
    std::uint32_t colourArgb = 0;
    std::vector<DeviceId> deviceIds;
    std::vector<RackId> nestedRackIds;

    bool operator==(const ChainDto&) const = default;
};

struct RackDto {
    RackId id = INVALID_RACK_ID;
    TrackId trackId = INVALID_TRACK_ID;
    std::optional<RackId> parentRackId;
    std::optional<ChainId> parentChainId;
    DevicePathDto nodePath;
    juce::String name;
    bool bypassed = false;
    double volumeDb = 0.0;
    double pan = 0.0;
    double chainSelector = 0.0;
    juce::String variationOrder = "forward";
    bool cutRepeats = false;
    bool variationKeys = false;
    int variationKey = 0;
    bool multichannel = false;
    int liveChannel = 0;
    bool liveByMidiChannel = false;
    std::vector<ChainId> chainIds;

    bool operator==(const RackDto&) const = default;
};

/** One visible Drum Grid slot. Empty slots have no chain address. */
struct PadDto {
    DevicePathDto gridPath;
    int index = 0;
    int midiNote = 0;
    bool populated = false;
    std::optional<ChainId> chainId;
    std::optional<DevicePathDto> chainPath;
    int lowNote = 0;
    int highNote = 0;
    int rootNote = 0;
    juce::String name;
    double levelDb = 0.0;
    double pan = 0.0;
    bool muted = false;
    bool solo = false;
    bool bypassed = false;
    std::optional<TrackId> channelTrackId;  ///< The pad's mixer channel (#3010)
    std::vector<DevicePathDto> devicePaths;

    bool operator==(const PadDto&) const = default;
};

struct DeviceGraphDto {
    std::vector<DeviceDto> devices;
    std::vector<RackDto> racks;
    std::vector<ChainDto> chains;
    std::vector<PadDto> pads;

    bool operator==(const DeviceGraphDto&) const = default;
};

/**
 * @brief A device the user could add, as opposed to one already on a track.
 *
 * `DeviceDto` describes an instance — it has a track, a path, and a bypass
 * state. This describes a *kind*, and the two are not interchangeable: a client
 * needs the catalogue to know what `catalogId` to ask for, and the graph to know
 * what is already there.
 *
 * `catalogId` is the whole address. `DeviceCatalogEntry` was already built to
 * carry no `fileOrIdentifier`, so this projection has nothing to strip: naming a
 * plugin never teaches a remote caller the filesystem layout of the machine
 * hosting it.
 */
struct DeviceCatalogEntryDto {
    juce::String catalogId;
    juce::String name;
    juce::String manufacturer;
    juce::String category;
    juce::String description;
    juce::String format;  // "vst3" | "au" | "lv2" | "internal"
    juce::String type;    // "instrument" | "effect" | "midi" | "analysis"
    bool instrument = false;

    bool operator==(const DeviceCatalogEntryDto&) const = default;
};

struct DevicePresetDto {
    juce::String id;
    juce::String name;
    juce::String category;
    juce::String source;  // "magda" | "plugin"

    bool operator==(const DevicePresetDto&) const = default;
};

struct SelectionDto {
    std::optional<TrackId> trackId;
    std::optional<ClipId> clipId;
    std::vector<ClipId> clipIds;
    std::optional<AutomationLaneId> automationLaneId;
    std::optional<AutomationClipId> automationClipId;
    std::optional<ClipId> noteClipId;
    std::vector<std::int64_t> noteIndices;

    bool operator==(const SelectionDto&) const = default;
};

struct TransportDto {
    bool playing = false;
    bool recording = false;
    bool loopEnabled = false;
    double positionBeats = 0.0;
    bool metronomeEnabled = false;

    bool operator==(const TransportDto&) const = default;
};

struct FocusedMacroDto {
    int index = 0;
    juce::String name;
    double value = 0.0;

    bool operator==(const FocusedMacroDto&) const = default;
};

/** The focused device or rack and its macro page; no macros when nothing is focused. */
struct FocusedDto {
    bool hasFocus = false;
    juce::String name;
    std::vector<FocusedMacroDto> macros;

    bool operator==(const FocusedDto&) const = default;
};

struct SessionSceneDto {
    SceneId id = INVALID_SCENE_ID;
    int sceneIndex = -1;   // zero-based model/API position
    int displayIndex = 0;  // one-based label position
    juce::String name;
    std::uint32_t colourArgb = 0;

    bool operator==(const SessionSceneDto&) const = default;
};

struct SessionTrackDto {
    TrackId trackId = INVALID_TRACK_ID;
    std::optional<ClipId> activeClipId;
    juce::String playbackMode;

    bool operator==(const SessionTrackDto&) const = default;
};

struct SessionClipLaunchSettingsDto {
    juce::String launchMode;
    juce::String launchQuantize;
    juce::String followAction;
    double followActionDelayBeats = 0.0;
    int followActionLoopCount = 1;

    bool operator==(const SessionClipLaunchSettingsDto&) const = default;
};

struct SessionSlotDto {
    TrackId trackId = INVALID_TRACK_ID;
    SceneId sceneId = INVALID_SCENE_ID;
    int sceneIndex = -1;
    std::optional<ClipId> clipId;
    juce::String state;
    bool recordArmed = false;
    bool recording = false;
    std::optional<SessionClipLaunchSettingsDto> launchSettings;

    bool operator==(const SessionSlotDto&) const = default;
};

struct SessionDto {
    std::vector<SessionSceneDto> scenes;
    std::vector<SessionTrackDto> tracks;
    std::vector<SessionSlotDto> slots;

    bool operator==(const SessionDto&) const = default;
};

struct AutomationPointDto {
    AutomationPointId id = INVALID_AUTOMATION_POINT_ID;
    double beatPosition = 0.0;
    double value = 0.0;
    juce::String curve;
    double realValue = 0.0;  // value in the target's units (#3348)

    bool operator==(const AutomationPointDto&) const = default;
};

struct AutomationTargetDto {
    juce::String kind;
    // Absent for edit-scoped kinds (`tempo`), which address a global value.
    std::optional<DevicePathDto> devicePath;
    int parameterIndex = -1;
    int modId = -1;
    int modParameterIndex = -1;
    int sendBusIndex = -1;

    bool operator==(const AutomationTargetDto&) const = default;
};

struct AutomationLaneDto {
    AutomationLaneId id = INVALID_AUTOMATION_LANE_ID;
    juce::String type;
    juce::String name;
    AutomationTargetDto target;
    std::vector<AutomationPointDto> points;
    std::vector<AutomationClipId> clipIds;
    /// The target's units, as devices.listParameters reports a parameter's (#3348).
    juce::String unit = {};
    double minValue = 0.0;
    double maxValue = 1.0;
    ParameterScale scale = ParameterScale::Linear;

    bool operator==(const AutomationLaneDto&) const = default;
};

struct AutomationClipDto {
    AutomationClipId id = INVALID_AUTOMATION_CLIP_ID;
    AutomationLaneId laneId = INVALID_AUTOMATION_LANE_ID;
    juce::String name;
    std::uint32_t colourArgb = 0;
    double startBeat = 0.0;
    double lengthBeats = 0.0;
    bool looping = false;
    double loopLengthBeats = 0.0;
    std::vector<AutomationPointDto> points;

    bool operator==(const AutomationClipDto&) const = default;
};

enum class OperationAccess {
    Read,
    /// A synchronous, undoable project mutation that advances the revision.
    Write,
    /// Ephemeral control such as cancelling a job: idempotent, but not a project edit.
    Control,
};

/// How much of a write's result goes back to the caller (#3376).
enum class ReplyShape { Full, Summary };

/**
 * @brief Per-request identity, permission, limits, and concurrency expectations.
 *
 * Populated by the transport adapter and passed unchanged through dispatch to
 * the handler.
 */
struct RequestContext {
    // Installed by RemoteApiService immediately before invoking a handler.
    // Transport-provided values are overwritten; never client-controlled.
    class DiagnosticsSource* diagnostics = nullptr;
    // Installed by RemoteApiService. Job endpoints and future job-producing
    // operations share this one owner-scoped registry across both transports.
    class RemoteJobManager* jobs = nullptr;
    // Async completions retain the registry through this owner rather than
    // keeping the borrowed pointer above past service shutdown.
    std::shared_ptr<class RemoteJobManager> jobsOwner;
    class RemoteSessionRecordings* sessionRecordings = nullptr;
    std::shared_ptr<class RemoteSessionRecordings> sessionRecordingsOwner;
    class EngineJobSource* engineJobs = nullptr;
    std::shared_ptr<class EngineJobSource> engineJobsOwner;
    /// Installed by RemoteApiService for history.edits (#3511).
    class EditStream* edits = nullptr;
    // The validated project revision at handler entry. Future job-producing
    // handlers capture this as RemoteJobSpec::acceptedRevision; client values
    // are overwritten alongside the two service pointers above.
    Revision revision = INITIAL_REVISION;
    // Async completions use the live shared counter for their terminal
    // revision and optimistic-concurrency check.
    std::shared_ptr<std::atomic<Revision>> revisionOwner;
    /**
     * The transport's own handle for the caller — `ws:3:7`, `mcp:sess-…`.
     *
     * Unique per connection, issued by the transport, and never anything the
     * client asserted about itself. It scopes the idempotency cache, so two
     * clients that both number their requests from 1 cannot replay each other's
     * writes.
     */
    juce::String clientId;
    /**
     * What the client says it is: `cursor`, `claude-code`. Normalised, and the
     * key its grant is stored under (#1860).
     *
     * Self-declared, which is exactly as much as it sounds like. It records the
     * user's intent about a named client so a well-behaved one cannot exceed it
     * by accident; it is not proof of anything, because the bearer token that
     * admitted this request is readable by every process running as the user.
     * `clientId` is the transport's identifier and this is the client's claim,
     * and they are kept apart so nothing conflates the two.
     */
    juce::String clientName;
    /// `websocket` or `mcp`, for the audit record.
    juce::String transport;
    /// The transport's session limits, which `system.describe` reports (#3625).
    /// Zero when the transport keeps no sessions.
    int maxSessions = 0;
    int sessionIdleSeconds = 0;
    /// Idempotency key. Repeating a completed write with the same id returns
    /// the first response instead of applying the mutation twice.
    juce::String requestId;
    /// Optimistic concurrency: reject the write if the project has moved on.
    std::optional<Revision> expectedRevision;
    /// Summary answers a successful write with its id and the new revision only.
    ReplyShape reply = ReplyShape::Full;
    /**
     * What this caller may reach. Empty by default, which denies everything.
     *
     * Fail-closed is the point: a transport that forgot to fill this in refuses
     * every request loudly on its first test run, where one that defaulted to
     * full access would hand out the project silently and pass. Both adapters
     * populate it per request from `RemoteClientRegistry`, which is what makes
     * revoking a grant take effect on the next request rather than the next
     * restart.
     *
     * In-process callers that are not a remote client at all — the subscription
     * hub's snapshot projections, tests — set it explicitly.
     */
    ScopeSet scopes;
    /// Absolute deadline. Work still queued when it passes fails with Timeout
    /// rather than executing late.
    std::optional<std::chrono::steady_clock::time_point> deadline;
};

/// Who an undo step made by this caller is recorded under; empty means the user.
inline juce::String undoAuthor(const RequestContext& context) {
    return context.clientName.isNotEmpty() ? context.clientName : context.clientId;
}

/**
 * @brief What a handler returns: exactly one of a result value or an error.
 */
struct HandlerResult {
    std::optional<Error> error;
    juce::var value;
    /**
     * Whether this actually changed project state.
     *
     * A write operation can legitimately resolve to a no-op — clearing a lane
     * that is already empty, for instance. Reporting that as a committed
     * mutation would advance the revision and invalidate every other client's
     * `expectedRevision` for a request that changed nothing, so the handler
     * says so and the dispatcher leaves the revision alone. Ignored for reads.
     */
    bool mutated = true;

    static HandlerResult ok(juce::var value) {
        return {std::nullopt, std::move(value), true};
    }
    /// Succeeded, but nothing changed — see `mutated`.
    static HandlerResult unchanged(juce::var value) {
        return {std::nullopt, std::move(value), false};
    }
    static HandlerResult fail(ErrorCode code, const juce::String& message) {
        return {Error{code, message, {}}, {}, false};
    }
    static HandlerResult fail(Error error) {
        return {std::move(error), {}, false};
    }

    bool failed() const {
        return error.has_value();
    }
};

/**
 * @brief Executes one operation against the facade.
 *
 * Always invoked on the JUCE message thread, with input already validated
 * against the operation's `inputSchema`, so a handler can read its fields
 * without re-checking presence or type. A plain function pointer rather than
 * `std::function`: handlers are stateless free functions, and this keeps
 * `OperationDescriptor` trivially copyable.
 */
using OperationHandler = HandlerResult (*)(MagdaApi& api, const juce::var& input,
                                           const RequestContext& context);

struct OperationDescriptor {
    juce::String name;
    juce::String summary;
    OperationAccess access = OperationAccess::Read;
    /**
     * The one scope a client needs to call this (#1860).
     *
     * One rather than a set, because every operation this API has belongs to
     * exactly one thing the user would decide about, and a set would invite
     * combinations nobody can reason about from a settings checkbox. It sits on
     * the descriptor for the same reason `handler` does: a transport cannot
     * reach a different permission than the one declared, and there is one place
     * to look.
     *
     * Defaults to `Read`, which is the safe default only because it is paired
     * with a registry-wide assertion that every write declares something else —
     * a new write operation that forgets this is caught at startup rather than
     * by a client discovering it can edit.
     */
    Scope requiredScope = Scope::Read;
    juce::var inputSchema;
    juce::var outputSchema;
    /**
     * Implementation of this operation. Lives on the descriptor rather than in
     * a table keyed by name so a transport cannot reach a different
     * implementation than the one declared — there is only one place to look,
     * and the registry constructor asserts every declared operation has one.
     *
     * Null only for a `transportScoped` operation, which by definition has no
     * implementation that could run here.
     */
    OperationHandler handler = nullptr;

    /**
     * Executed by the transport adapter rather than by `RemoteApiService`.
     *
     * The subscription methods (#1857) are the reason this exists: subscribing
     * is per-connection state, and a connection is the one thing the dispatcher
     * deliberately knows nothing about. Their names, summaries, and schemas
     * still belong here — that is what stops the WebSocket and MCP adapters
     * declaring two different contracts for the same thing, and what keeps
     * `system.describe` a complete catalogue.
     *
     * Dispatching one through the service is an error, and says so, rather than
     * failing as an unknown operation: a client that reaches this has asked for
     * something real over a transport that cannot carry it.
     */
    bool transportScoped = false;
};

class OperationRegistry {
  public:
    static const OperationRegistry& instance();

    const std::vector<OperationDescriptor>& operations() const;
    const OperationDescriptor* find(const juce::String& name) const;
    juce::var describe() const;

  private:
    OperationRegistry();

    std::vector<OperationDescriptor> operations_;
};

juce::String toString(ErrorCode code);
juce::var toJson(const Error& error);
juce::var successEnvelope(const juce::var& result);
juce::var errorEnvelope(const Error& error);

std::vector<ValidationIssue> validateJson(const juce::var& value, const juce::var& schema,
                                          const juce::String& path = "$");

/**
 * @brief A JSON number as an exact integer in range, or nothing.
 *
 * JSON has one numeric type, so a field declared as a count arrives as a double
 * whenever it was written with a decimal point — and casting that to `int` or
 * `int64` truncates silently when it is fractional and is undefined behaviour
 * when it is out of range or not finite. Neither belongs on a path fed by
 * whatever a client chose to send, so the value has to be proved integral and
 * within bounds before it becomes one.
 *
 * Shared by every transport rather than reimplemented per adapter: getting the
 * `2^63` boundary wrong is silent, and one copy is one thing to get right.
 */
std::optional<juce::int64> jsonInteger(const juce::var& value, juce::int64 lowest,
                                       juce::int64 highest);
std::optional<Error> validateOperationInput(const OperationDescriptor& operation,
                                            const juce::var& input);

juce::var toJson(const MidiNoteDto& dto);
juce::var toJson(const MidiEventDto& dto);
juce::var toJson(const ProjectDto& dto);
juce::var toJson(const TrackDto& dto);
juce::var toJson(const RoutingEndpointDto& dto);
juce::var toJson(const TrackRoutingDto& dto);
juce::var toJson(const DroppedRoutingConnectionDto& dto);
juce::var toJson(const TrackSendDto& dto);
juce::var toJson(const InvalidatedSendConnectionDto& dto);
juce::var toJson(const ChordEntryDto& dto);
juce::var toJson(const ChordTrackDto& dto);
juce::var toJson(const ClipDto& dto);
juce::var toJson(const DeviceDto& dto);
juce::var toJson(const ChainZones& zones);
/// @p zones with whichever fields @p json carries written over it.
ChainZones zonesFromJson(const juce::var& json, ChainZones zones = {});
juce::var toJson(const ChainNoteDelay& delay);
/// @p delay with whichever fields @p json carries written over it, clamped.
ChainNoteDelay noteDelayFromJson(const juce::var& json, ChainNoteDelay delay = {});
juce::var toJson(const ChainDto& dto);
juce::var toJson(const RackDto& dto);
juce::var toJson(const DeviceGraphDto& dto);
juce::var toJson(const PadDto& dto);
juce::var toJson(const DeviceCatalogEntryDto& dto);
juce::var toJson(const DevicePresetDto& dto);
juce::var toJson(const DeviceParameterDto& dto);
juce::var toJson(const SelectionDto& dto);
juce::var toJson(const TransportDto& dto);
juce::var toJson(const FocusedDto& dto);
juce::var toJson(const SessionSceneDto& dto);
juce::var toJson(const SessionTrackDto& dto);
juce::var toJson(const SessionClipLaunchSettingsDto& dto);
juce::var toJson(const SessionSlotDto& dto);
juce::var toJson(const SessionDto& dto);
juce::var toJson(const AutomationPointDto& dto);
juce::var toJson(const DevicePathDto& dto);
juce::var toJson(const AutomationTargetDto& dto);
juce::var toJson(const AutomationLaneDto& dto);
juce::var toJson(const AutomationClipDto& dto);
juce::var toJson(const ReferenceAddressDto& dto);
juce::var toJson(const ReferenceImpactEntryDto& dto);
juce::var toJson(const RemappedReferenceDto& dto);
juce::var toJson(const ReferenceImpactResultDto& dto);

/** Shared closed schema embedded by every operation that reports reference impact. */
const juce::var& referenceImpactResultSchema();

/// `"full"` or `"summary"` from a request's metadata; nothing for anything else.
std::optional<ReplyShape> replyShapeFromJson(const juce::var& value);
/// What a Summary reply carries in place of @p result: the revision, plus `id`
/// of an object result or `ids` of an array one.
juce::var summaryReply(const juce::var& result, Revision revision);
/// summaryReply without the revision: `id` and `ids` only.
juce::var summaryIds(const juce::var& result);
const juce::var& summaryReplySchema();

/**
 * @brief Decode a device path from its wire form.
 *
 * Total rather than fallible: an unrecognised `section` or step `type` survives
 * as a string here and is rejected by `toChainNodePath`, which is the single
 * point where a path becomes an internal address.
 */
DevicePathDto devicePathFromJson(const juce::var& json);

std::optional<MidiNoteDto> midiNoteFromJson(const juce::var& json, Error& error);
std::optional<MidiEventDto> midiEventFromJson(const juce::var& json, Error& error);
std::optional<ProjectDto> projectFromJson(const juce::var& json, Error& error);
std::optional<TrackDto> trackFromJson(const juce::var& json, Error& error);
std::optional<RoutingEndpointDto> routingEndpointFromJson(const juce::var& json, Error& error);
std::optional<TrackRoutingDto> trackRoutingFromJson(const juce::var& json, Error& error);
std::optional<TrackSendDto> trackSendFromJson(const juce::var& json, Error& error);
std::optional<ClipDto> clipFromJson(const juce::var& json, Error& error);
std::optional<DeviceDto> deviceFromJson(const juce::var& json, Error& error);
std::optional<ChainDto> chainFromJson(const juce::var& json, Error& error);
std::optional<RackDto> rackFromJson(const juce::var& json, Error& error);
std::optional<DeviceGraphDto> deviceGraphFromJson(const juce::var& json, Error& error);
std::optional<DeviceCatalogEntryDto> deviceCatalogEntryFromJson(const juce::var& json,
                                                                Error& error);
std::optional<DevicePresetDto> devicePresetFromJson(const juce::var& json, Error& error);
std::optional<DeviceParameterDto> deviceParameterFromJson(const juce::var& json, Error& error);
std::optional<SelectionDto> selectionFromJson(const juce::var& json, Error& error);
std::optional<TransportDto> transportFromJson(const juce::var& json, Error& error);
std::optional<SessionDto> sessionFromJson(const juce::var& json, Error& error);
std::optional<AutomationLaneDto> automationLaneFromJson(const juce::var& json, Error& error);
std::optional<AutomationClipDto> automationClipFromJson(const juce::var& json, Error& error);
std::optional<ReferenceImpactResultDto> referenceImpactResultFromJson(const juce::var& json,
                                                                      Error& error);

ProjectDto makeProjectDto(const ProjectInfo& project, bool open, bool dirty, bool hasSaveTarget,
                          juce::String path = {});
TrackDto makeTrackDto(const TrackInfo& track);
RoutingEndpointDto makeRoutingEndpointDto(const RoutingEndpoint& endpoint);
TrackRoutingDto makeTrackRoutingDto(const TrackRoutingView& routing);
DroppedRoutingConnectionDto makeDroppedRoutingConnectionDto(
    const DroppedRoutingConnection& connection);
TrackSendDto makeTrackSendDto(const TrackSendView& send);
InvalidatedSendConnectionDto makeInvalidatedSendConnectionDto(
    const InvalidatedSendConnection& connection);
ChordTrackDto makeChordTrackDto(const TrackInfo* track, ClipApi& clips);
/// @p tempo places the clip's read in its file; null reports an empty read at the anchor.
ClipDto makeClipDto(const ClipInfo& clip, const TempoMap* tempo);
std::vector<MidiEventDto> makeMidiEventDtos(const ClipInfo& clip);
DeviceGraphDto makeDeviceGraphDto(const std::vector<TrackInfo>& tracks);
/// A pad with a mixer channel in @p tracks reads its level, pan and switches off it (#3010).
std::vector<PadDto> makePadDtos(const DeviceInfo& grid, const ChainNodePath& gridPath,
                                const std::vector<TrackInfo>& tracks);
std::vector<PadDto> makePadDtos(const DeviceInfo& grid, const ChainNodePath& gridPath);
DeviceCatalogEntryDto makeDeviceCatalogEntryDto(const DeviceCatalogEntry& entry);
DevicePresetDto makeDevicePresetDto(const DevicePresetEntry& entry);
/**
 * @brief One DTO per parameter of the device at @p devicePath.
 *
 * The list comes from DeviceParameterList.hpp, so a hosted plugin reports what
 * its instance has (#2634); the flags come from @p device's own selections.
 */
std::vector<DeviceParameterDto> makeDeviceParameterDtos(const DeviceInfo& device,
                                                        const ChainNodePath& devicePath);
/**
 * @brief The parameter at @p index after a write of @p applied, in real units (#3626).
 *
 * A hosted plugin takes a write at its next render, so until it reports the value back the DTO
 * carries @p applied with `pending` set.
 */
std::optional<DeviceParameterDto> makeWrittenParameterDto(const DeviceInfo& device,
                                                          const ChainNodePath& devicePath,
                                                          int index, double applied);
SelectionDto makeSelectionDto(MagdaApi& api);
/// @p target converts the clip's points into its lane target's units.
AutomationClipDto makeAutomationClipDto(const AutomationClipInfo& clip,
                                        const ParameterInfo& target);
TransportDto makeTransportDto(MagdaApi& api);
FocusedDto makeFocusedDto(MagdaApi& api);
SessionDto makeSessionDto(MagdaApi& api);
AutomationLaneDto makeAutomationLaneDto(const AutomationLaneInfo& lane);

/**
 * @brief Project an internal path to its public form.
 *
 * Lifts a leading `Segment` step out into `section` so the remaining steps are
 * a uniform rack/chain/device route, and maps step types to strings.
 */
DevicePathDto makeDevicePathDto(const ChainNodePath& path);

/**
 * @brief Rebuild an internal path from its public form.
 *
 * Returns nullopt on an unrecognised `section` or step `type`, or a DTO that
 * names more than one of track level, top-level device and steps. Round-trips
 * with `makeDevicePathDto` for every path the `ChainNodePath` factories
 * produce — including which of the three per-section `DeviceId` spaces the
 * leaf belongs to. An explicit leading `Segment(Fx)` step normalizes to the
 * implicit form, which is the same path by every accessor.
 */
std::optional<ChainNodePath> toChainNodePath(const DevicePathDto& dto);

ReferenceImpactResultDto makeReferenceImpactResultDto(const ReferenceImpactPlan& plan);

// makeSelectionDto, makeTransportDto, and makeSessionDto read MagdaApi live
// state and assert the JUCE message thread. Tests drive them from the Catch2
// runner thread with no MessageManager, so they suspend the assertion at
// runtime for their scope; application code never changes this.
void setMessageThreadAssertionEnabled(bool enabled);
bool isMessageThreadAssertionEnabled();

class ScopedMessageThreadAssertionDisabler {
  public:
    ScopedMessageThreadAssertionDisabler();
    ~ScopedMessageThreadAssertionDisabler();

  private:
    bool previous_ = true;
};

}  // namespace remote
}  // namespace magda
