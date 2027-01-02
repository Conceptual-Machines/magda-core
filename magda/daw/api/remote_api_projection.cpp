// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <cmath>
#include <tuple>

#include "../audio/DeviceParameterList.hpp"
#include "../core/AutomationInfo.hpp"
#include "../core/ClipInfo.hpp"
#include "../core/ClipSourceMap.hpp"
#include "../core/DeviceInfo.hpp"
#include "../core/DrumGridPads.hpp"
#include "../core/PadChannels.hpp"
#include "../core/ParameterUtils.hpp"
#include "../core/PluginParameterConfigStore.hpp"
#include "../core/RackInfo.hpp"
#include "../core/RackVariations.hpp"
#include "../core/ReferenceImpact.hpp"
#include "../core/TempoMap.hpp"
#include "../core/TrackInfo.hpp"
#include "../project/ProjectInfo.hpp"
#include "automation_api.hpp"
#include "clip_api.hpp"
#include "device_api.hpp"
#include "focused_api.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_api.hpp"
#include "selection_api.hpp"
#include "session_api.hpp"
#include "track_api.hpp"
#include "transport_api.hpp"

namespace magda::remote {
namespace {

std::atomic<bool> messageThreadAssertionEnabled{true};

void assertMessageThread() {
    // Live-state projections must run on the JUCE message thread. Tests that
    // call them from the Catch2 runner thread (no MessageManager) suspend the
    // assertion at runtime; it stays live in every application build.
    if (isMessageThreadAssertionEnabled())
        JUCE_ASSERT_MESSAGE_THREAD;
}

juce::String trackTypeName(TrackType type) {
    switch (type) {
        case TrackType::Media:
            return "audio";
        case TrackType::Group:
            return "group";
        case TrackType::Aux:
            return "aux";
        case TrackType::Master:
            return "master";
        case TrackType::MultiOut:
            return "multi_out";
        case TrackType::Chord:
            return "chord";
        case TrackType::Pad:
            return "pad";
        case TrackType::Separator:
            return "separator";
    }
    return "audio";
}

juce::String inputMonitorModeName(InputMonitorMode mode) {
    switch (mode) {
        case InputMonitorMode::Off:
            return "off";
        case InputMonitorMode::In:
            return "in";
        case InputMonitorMode::Auto:
            return "auto";
    }
    return "off";
}

juce::String deviceTypeName(DeviceType type) {
    switch (type) {
        case DeviceType::Instrument:
            return "instrument";
        case DeviceType::Effect:
            return "effect";
        case DeviceType::MIDI:
            return "midi";
        case DeviceType::Analysis:
            return "analysis";
    }
    return "effect";
}

juce::String pluginFormatName(PluginFormat format) {
    switch (format) {
        case PluginFormat::VST3:
            return "vst3";
        case PluginFormat::AU:
            return "au";
        case PluginFormat::LV2:
            return "lv2";
        case PluginFormat::Internal:
            return "internal";
    }
    return "vst3";
}

juce::String launchModeName(LaunchMode mode) {
    return mode == LaunchMode::Toggle ? "toggle" : "trigger";
}

juce::String launchQuantizeName(LaunchQuantize quantize) {
    switch (quantize) {
        case LaunchQuantize::None:
            return "none";
        case LaunchQuantize::EightBars:
            return "8_bars";
        case LaunchQuantize::FourBars:
            return "4_bars";
        case LaunchQuantize::TwoBars:
            return "2_bars";
        case LaunchQuantize::OneBar:
            return "1_bar";
        case LaunchQuantize::HalfBar:
            return "1/2";
        case LaunchQuantize::QuarterBar:
            return "1/4";
        case LaunchQuantize::EighthBar:
            return "1/8";
        case LaunchQuantize::SixteenthBar:
            return "1/16";
    }
    return "none";
}

juce::String followActionName(FollowAction action) {
    switch (action) {
        case FollowAction::None:
            return "none";
        case FollowAction::PlayNext:
            return "next";
        case FollowAction::PlayPrevious:
            return "previous";
        case FollowAction::PlayRandom:
            return "random";
        case FollowAction::Stop:
            return "stop";
        case FollowAction::PlayAgain:
            return "again";
    }
    return "none";
}

juce::String sessionStateName(SessionClipPlayState state) {
    switch (state) {
        case SessionClipPlayState::Stopped:
            return "stopped";
        case SessionClipPlayState::Queued:
            return "queued";
        case SessionClipPlayState::Playing:
            return "playing";
    }
    return "stopped";
}

double realValueOf(double normalized, const ParameterInfo& target) {
    return ParameterUtils::normalizedToReal(static_cast<float>(normalized), target);
}

juce::String curveName(AutomationCurveType curve) {
    switch (curve) {
        case AutomationCurveType::Linear:
            return "linear";
        case AutomationCurveType::Bezier:
            return "bezier";
        case AutomationCurveType::Step:
            return "step";
        case AutomationCurveType::HardCorner:
            return "hard_corner";
    }
    return "linear";
}

const char* sidechainPortName(SidechainPort::Kind kind) {
    switch (kind) {
        case SidechainPort::Kind::Audio:
            return "audio";
        case SidechainPort::Kind::MIDI:
            return "midi";
        case SidechainPort::Kind::None:
            break;
    }
    return "none";
}

DeviceSidechainDto makeSidechainDto(const DeviceInfo& device) {
    DeviceSidechainDto dto;
    dto.port = sidechainPortName(device.sidechainPort.kind);
    dto.portChannels = device.sidechainPort.channels;
    dto.type = sidechainTypeName(device.sidechain.type);
    if (device.sidechain.isActive())
        dto.sourceTrackId = device.sidechain.sourceTrackId;
    dto.tapPoint = modTapPointName(device.sidechain.tapPoint);
    dto.gainDb = device.sidechain.gainDb;
    dto.listen = device.sidechain.listen;
    return dto;
}

DeviceDto makeDeviceDto(const DeviceInfo& device, TrackId trackId, std::optional<RackId> rackId,
                        std::optional<ChainId> chainId, const ChainNodePath& devicePath) {
    DeviceDto dto;
    dto.id = device.id;
    dto.trackId = trackId;
    dto.rackId = rackId;
    dto.chainId = chainId;
    dto.devicePath = makeDevicePathDto(devicePath);
    dto.name = device.name;
    dto.type = deviceTypeName(device.deviceType);
    dto.format = pluginFormatName(device.format);
    dto.instrument = device.isInstrument;
    dto.bypassed = device.bypassed;
    dto.gainDb = device.gainDb;
    dto.sidechain = makeSidechainDto(device);
    return dto;
}

/// A pad with a mixer channel is mixed there (#3010).
void readPadChannel(PadDto& pad, DeviceId gridId, const std::vector<TrackInfo>& tracks) {
    const auto* channel =
        pad.chainId ? pad_channels::findChannel(tracks, gridId, *pad.chainId) : nullptr;
    if (channel == nullptr)
        return;
    pad.channelTrackId = channel->id;
    pad.levelDb = juce::Decibels::gainToDecibels(channel->volume, -60.0f);
    pad.pan = channel->pan;
    pad.muted = channel->muted;
    pad.solo = channel->soloed;
}

void appendPadDevices(const DeviceInfo& grid, const ChainNodePath& gridPath, DeviceGraphDto& graph);

void appendPadElements(const std::vector<ChainElement>& elements, const ChainNodePath& parentPath,
                       TrackId trackId, std::optional<RackId> rackId, ChainId chainId,
                       DeviceGraphDto& graph) {
    for (const auto& element : elements) {
        if (isDevice(element)) {
            const auto& child = getDevice(element);
            const auto childPath = parentPath.withDevice(child.id);
            graph.devices.push_back(makeDeviceDto(child, trackId, rackId, chainId, childPath));
            appendPadDevices(child, childPath, graph);
        } else if (isRack(element)) {
            const auto& rack = getRack(element);
            const auto rackPath = parentPath.withRack(rack.id);
            for (const auto& chain : rack.chains)
                appendPadElements(chain.elements, rackPath.withChain(chain.id), trackId, rack.id,
                                  chain.id, graph);
        }
    }
}

void appendPadDevices(const DeviceInfo& grid, const ChainNodePath& gridPath,
                      DeviceGraphDto& graph) {
    if (!grid.pads)
        return;

    for (auto& pad : makePadDtos(grid, gridPath))
        graph.pads.push_back(std::move(pad));

    for (const auto& pad : grid.pads->chains) {
        const auto chainPath = ChainNodePath::padChain(gridPath.trackId, grid.id, pad.id);
        appendPadElements(pad.elements, chainPath, gridPath.trackId, std::nullopt, pad.id, graph);
    }
}

// `rackPath` addresses this rack; each chain and device extends it, so nesting
// depth is carried exactly rather than flattened to an immediate parent.
void appendRack(const RackInfo& rack, TrackId trackId, std::optional<RackId> parentRackId,
                std::optional<ChainId> parentChainId, const ChainNodePath& rackPath,
                DeviceGraphDto& graph) {
    RackDto rackDto;
    rackDto.id = rack.id;
    rackDto.trackId = trackId;
    rackDto.parentRackId = parentRackId;
    rackDto.parentChainId = parentChainId;
    rackDto.nodePath = makeDevicePathDto(rackPath);
    rackDto.name = rack.name;
    rackDto.bypassed = rack.bypassed;
    rackDto.volumeDb = rack.volume;
    rackDto.pan = rack.pan;
    rackDto.chainSelector = rack.chainSelector;
    rackDto.variationOrder = variationOrderName(rack.variationOrder);
    rackDto.cutRepeats = rack.cutRepeats;
    rackDto.variationKeys = rack.variationKeys;
    rackDto.variationKey = rack.variationKey;
    rackDto.multichannel = rack.multichannel;
    rackDto.liveChannel = rack.liveChannel;
    rackDto.liveByMidiChannel = rack.liveByMidiChannel;
    for (const auto& chain : rack.chains)
        rackDto.chainIds.push_back(chain.id);
    graph.racks.push_back(std::move(rackDto));

    for (const auto& chain : rack.chains) {
        ChainDto chainDto;
        chainDto.id = chain.id;
        chainDto.rackId = rack.id;
        const auto chainPath = rackPath.withChain(chain.id);
        chainDto.nodePath = makeDevicePathDto(chainPath);
        chainDto.name = chain.name;
        chainDto.outputIndex = chain.outputIndex;
        chainDto.muted = chain.muted;
        chainDto.solo = chain.solo;
        chainDto.bypassed = chain.bypassed;
        chainDto.volumeDb = chain.volume;
        chainDto.pan = chain.pan;
        chainDto.zones = chain.zones;
        chainDto.noteDelay = chain.noteDelay;
        chainDto.variation = chain.variation;
        chainDto.channel = chain.channel;
        chainDto.colourArgb = chain.colour;

        for (const auto& element : chain.elements) {
            if (isDevice(element)) {
                const auto& device = getDevice(element);
                chainDto.deviceIds.push_back(device.id);
                const auto devicePath = chainPath.withDevice(device.id);
                graph.devices.push_back(
                    makeDeviceDto(device, trackId, rack.id, chain.id, devicePath));
                appendPadDevices(device, devicePath, graph);
            } else {
                const auto& nested = getRack(element);
                chainDto.nestedRackIds.push_back(nested.id);
                appendRack(nested, trackId, rack.id, chain.id, chainPath.withRack(nested.id),
                           graph);
            }
        }
        graph.chains.push_back(std::move(chainDto));
    }
}

}  // namespace

void setMessageThreadAssertionEnabled(bool enabled) {
    messageThreadAssertionEnabled.store(enabled, std::memory_order_relaxed);
}

bool isMessageThreadAssertionEnabled() {
    return messageThreadAssertionEnabled.load(std::memory_order_relaxed);
}

ScopedMessageThreadAssertionDisabler::ScopedMessageThreadAssertionDisabler()
    : previous_(isMessageThreadAssertionEnabled()) {
    setMessageThreadAssertionEnabled(false);
}

ScopedMessageThreadAssertionDisabler::~ScopedMessageThreadAssertionDisabler() {
    setMessageThreadAssertionEnabled(previous_);
}

ProjectDto makeProjectDto(const ProjectInfo& project, bool open, bool dirty, bool hasSaveTarget,
                          juce::String path) {
    ProjectDto dto;
    dto.open = open;
    if (path.isNotEmpty())
        dto.path = std::move(path);
    dto.name = project.name;
    dto.tempo = project.tempo;
    dto.timeSignatureNumerator = project.timeSignatureNumerator;
    dto.timeSignatureDenominator = project.timeSignatureDenominator;
    dto.sampleRate = project.sampleRate;
    dto.timelineLengthBars = project.timelineLengthBars;
    dto.keyRoot = project.keyRoot;
    dto.keyQuality = project.keyQuality == 1 ? "minor" : "major";
    dto.loopEnabled = project.loopEnabled;
    dto.loopStartBeats = project.loopStartBeats;
    dto.loopEndBeats = project.loopEndBeats;
    dto.dirty = dirty;
    dto.hasSaveTarget = hasSaveTarget;
    dto.timeSignatureChanges = project.timeSignatureChanges;
    return dto;
}

TrackDto makeTrackDto(const TrackInfo& track) {
    TrackDto dto;
    dto.id = track.id;
    dto.type = trackTypeName(track.type);
    dto.name = track.name;
    dto.colourArgb = track.colour.getARGB();
    dto.role = juce::String(std::string(trackRoleId(track.role)));
    if (track.parentId != INVALID_TRACK_ID)
        dto.parentId = track.parentId;
    dto.childIds = track.childIds;
    dto.volume = track.volume;
    if (track.volume > 0.0f)
        dto.volumeDb = 20.0 * std::log10(static_cast<double>(track.volume));
    else
        dto.volumeDb.reset();
    dto.pan = track.pan;
    dto.muted = track.muted;
    dto.soloed = track.soloed;
    dto.recordArmed = track.recordArmed;
    dto.inputMonitor = inputMonitorModeName(track.inputMonitor);
    dto.frozen = track.frozen;
    dto.audioInputDevice =
        routingEndpointId(RoutingMedia::Audio, RoutingDirection::Input, track.audioInputDevice);
    dto.midiInputDevice =
        routingEndpointId(RoutingMedia::Midi, RoutingDirection::Input, track.midiInputDevice);
    dto.audioOutputDevice =
        routingEndpointId(RoutingMedia::Audio, RoutingDirection::Output, track.audioOutputDevice);
    dto.midiOutputDevice =
        routingEndpointId(RoutingMedia::Midi, RoutingDirection::Output, track.midiOutputDevice);
    return dto;
}

RoutingEndpointDto makeRoutingEndpointDto(const RoutingEndpoint& endpoint) {
    const auto kind = [&] {
        switch (endpoint.kind) {
            case RoutingEndpointKind::None:
                return "none";
            case RoutingEndpointKind::Hardware:
                return "hardware";
            case RoutingEndpointKind::Track:
                return "track";
            case RoutingEndpointKind::Master:
                return "master";
            case RoutingEndpointKind::AllMidiInputs:
                return "all_midi_inputs";
        }
        return "none";
    }();
    return {endpoint.id,
            endpoint.name,
            endpoint.media == RoutingMedia::Audio ? "audio" : "midi",
            endpoint.direction == RoutingDirection::Input ? "input" : "output",
            kind,
            endpoint.available,
            endpoint.channelCount,
            endpoint.trackId};
}

TrackRoutingDto makeTrackRoutingDto(const TrackRoutingView& routing) {
    return {routing.trackId,
            routing.audioInputEndpointId,
            routing.midiInputEndpointId,
            routing.audioOutputEndpointId,
            routing.midiOutputEndpointId,
            routing.midiInputChannel,
            routing.midiOutputChannel,
            routing.recordArmed,
            inputMonitorModeName(routing.inputMonitor)};
}

DroppedRoutingConnectionDto makeDroppedRoutingConnectionDto(
    const DroppedRoutingConnection& connection) {
    return {connection.trackId, connection.field, connection.endpointId, connection.reason};
}

TrackSendDto makeTrackSendDto(const TrackSendView& send) {
    return {send.id,    send.sourceTrackId, send.destinationEndpointId,
            send.level, send.enabled,       send.preFader ? "pre_fader" : "post_fader"};
}

InvalidatedSendConnectionDto makeInvalidatedSendConnectionDto(
    const InvalidatedSendConnection& connection) {
    return {connection.sendId, connection.destinationEndpointId, connection.reason};
}

ChordTrackDto makeChordTrackDto(const TrackInfo* track, ClipApi& clips) {
    assertMessageThread();
    ChordTrackDto dto;
    if (track == nullptr)
        return dto;

    dto.track = makeTrackDto(*track);
    for (const auto clipId : clips.getClipsOnTrack(track->id)) {
        const auto* clip = clips.getClip(clipId);
        if (clip == nullptr)
            continue;
        for (const auto& chord : clip->chordAnnotations) {
            dto.chords.push_back({clip->id, chord.beatPosition,
                                  clip->placement.startBeat + chord.beatPosition, chord.lengthBeats,
                                  chord.chordName});
        }
    }

    std::ranges::sort(dto.chords, [](const auto& left, const auto& right) {
        return std::tie(left.startBeat, left.clipId, left.clipBeat) <
               std::tie(right.startBeat, right.clipId, right.clipBeat);
    });
    return dto;
}

namespace {

juce::String tempoFromName(Provenance from) {
    switch (from) {
        case Provenance::FileMetadata:
            return "fileMetadata";
        case Provenance::Analysis:
            return "analysis";
        case Provenance::User:
            return "user";
        case Provenance::Project:
            return "project";
        case Provenance::None:
            break;
    }
    return "none";
}

juce::String fadeCurveName(int type) {
    switch (static_cast<FadeCurve>(type)) {
        case FadeCurve::Convex:
            return "convex";
        case FadeCurve::Concave:
            return "concave";
        case FadeCurve::SCurve:
            return "s_curve";
        case FadeCurve::Linear:
            break;
    }
    return "linear";
}

/// The one tempo that times the clip's whole window, so a free clip reads right across a change.
double clipBpm(const ClipInfo& clip, const TempoMap* tempo) {
    if (tempo == nullptr)
        return 0.0;
    const auto start = clip.placement.startBeat;
    const auto seconds = tempo->beatToTime(clip.placement.endBeat()) - tempo->beatToTime(start);
    return seconds > 0.0 ? clip.placement.lengthBeats * 60.0 / seconds : tempo->bpmAt(start);
}

struct SourceRead {
    double start = 0.0;
    double length = 0.0;
};

/// The stretch of its file @p clip plays, in source seconds: the loop region when looping.
SourceRead sourceReadOf(const ClipInfo& clip, const AudioEvent& event, double bpm) {
    if (event.reversed) {
        // The same stretch, played backwards.
        auto forward = clip;
        forward.primaryEvent()->reversed = false;
        return sourceReadOf(forward, *forward.primaryEvent(), bpm);
    }
    const auto map = ClipSourceMap::of(clip, bpm, event.sourceSampleRate());
    if (!map)
        return {event.anchorSeconds(), 0.0};

    double start = event.loopStartSeconds();
    double end = start + map->loopSourceSeconds();
    if (map->loopSourceSeconds() <= 0.0) {
        const auto from = std::max(0.0, map->eventStartBeat());
        const auto to = std::min(clip.placement.lengthBeats, map->eventEndBeat());
        if (!(to > from))
            return {event.anchorSeconds(), 0.0};
        start = map->sourceSecondsAt(from);
        end = map->sourceSecondsAt(to);
    }
    start = std::max(0.0, start);
    if (const auto duration = event.sourceDurationSeconds(); duration > 0.0) {
        start = std::min(start, duration);
        end = std::min(end, duration);
    }
    return {start, std::max(0.0, end - start)};
}

}  // namespace

ClipDto makeClipDto(const ClipInfo& clip, const TempoMap* tempo) {
    ClipDto dto;
    dto.id = clip.id;
    dto.trackId = clip.trackId;
    dto.type = clip.isAudio() ? "audio" : "midi";
    dto.view = clip.view == ClipView::Session ? "session" : "arrangement";
    dto.name = clip.name;
    dto.colourArgb = clip.colour.getARGB();
    dto.startBeat = clip.placement.startBeat;
    dto.lengthBeats = clip.placement.lengthBeats;
    dto.enabled = clip.enabled;
    if (clip.sceneIndex >= 0)
        dto.sceneIndex = clip.sceneIndex;
    dto.launchMode = launchModeName(clip.launchMode);
    dto.launchQuantize = launchQuantizeName(clip.launchQuantize);
    dto.followAction = followActionName(clip.followAction);
    dto.followActionDelayBeats = clip.followActionDelayBeats;
    dto.followActionLoopCount = clip.followActionLoopCount;
    dto.notes.reserve(clip.midiNotes.size());
    for (const auto& note : clip.midiNotes)
        dto.notes.push_back({note.noteNumber, note.velocity, note.startBeat, note.lengthBeats});
    dto.midiEvents = makeMidiEventDtos(clip);
    if (const auto* event = clip.primaryEvent()) {
        ClipAudioDto audio;
        audio.playback = event->autoTempo ? "beat" : "free";
        audio.looping = clip.loopEnabled;
        audio.tempo = event->interpBpm;
        audio.tempoFrom = tempoFromName(event->bpmFrom);
        audio.speedRatio = event->speedRatio;
        audio.volumeDb = clip.volumeDB;
        audio.gainDb = clip.gainDB;
        if (const auto* source = event->source())
            audio.source =
                ClipSourceDto{source->filePath, source->sampleRate, source->durationSeconds};
        const auto read = sourceReadOf(clip, *event, clipBpm(clip, tempo));
        audio.sourceStartSeconds = read.start;
        audio.sourceLengthSeconds = read.length;
        audio.fadeInSeconds = event->fadeInSeconds;
        audio.fadeOutSeconds = event->fadeOutSeconds;
        audio.fadeInCurve = fadeCurveName(event->fadeInType);
        audio.fadeOutCurve = fadeCurveName(event->fadeOutType);
        audio.autoCrossfade = clip.autoCrossfade;
        for (const auto& point : event->gainEnvelope.points)
            audio.gainEnvelope.push_back(
                {point.beatPosition,
                 std::max(gain_envelope::kMinDb, gain_envelope::positionToDb(point.value)),
                 curveName(point.curveType)});
        dto.audio = std::move(audio);
    }
    return dto;
}

namespace {

template <typename Point, typename Value>
MidiExpressionLaneDto expressionLaneDto(const std::vector<Point>& lane, Value Point::*value) {
    if (lane.empty())
        return std::nullopt;
    std::vector<MidiExpressionPointDto> result;
    result.reserve(lane.size());
    for (const auto& point : lane)
        result.push_back({point.beat, point.*value, point.tension});
    return result;
}

MidiEventDto noteEventDto(const MidiNote& note) {
    MidiEventDto dto{note.id, "note",         note.noteNumber,  note.velocity, 0,
                     0,       note.startBeat, note.lengthBeats, note.keyswitch};
    dto.muted = note.muted;
    dto.rackChannel = note.rackChannel;
    dto.pitchExpression =
        expressionLaneDto(note.pitchExpression, &MidiPitchExpressionPoint::semitones);
    dto.timbreExpression =
        expressionLaneDto(note.timbreExpression, &MidiNoteExpressionPoint::value);
    dto.pressureExpression =
        expressionLaneDto(note.pressureExpression, &MidiNoteExpressionPoint::value);
    return dto;
}

}  // namespace

std::vector<MidiEventDto> makeMidiEventDtos(const ClipInfo& clip) {
    std::vector<MidiEventDto> result;
    result.reserve(clip.midiNotes.size() + clip.midiCCData.size() + clip.midiPitchBendData.size() +
                   clip.midiChannelPressureData.size() + clip.midiPolyAftertouchData.size());

    for (const auto& note : clip.midiNotes)
        result.push_back(noteEventDto(note));
    for (const auto& cc : clip.midiCCData)
        result.push_back({cc.id, "controlChange", 0, 0, cc.controller, cc.value, cc.beatPosition});
    for (const auto& bend : clip.midiPitchBendData)
        result.push_back({bend.id, "pitchBend", 0, 0, 0, bend.value, bend.beatPosition});
    for (const auto& pressure : clip.midiChannelPressureData)
        result.push_back(
            {pressure.id, "channelPressure", 0, 0, 0, pressure.value, pressure.beatPosition});
    for (const auto& aftertouch : clip.midiPolyAftertouchData)
        result.push_back({aftertouch.id, "polyAftertouch", aftertouch.noteNumber, 0, 0,
                          aftertouch.value, aftertouch.beatPosition});

    std::ranges::stable_sort(result, [](const MidiEventDto& lhs, const MidiEventDto& rhs) {
        return std::tie(lhs.beat, lhs.id) < std::tie(rhs.beat, rhs.id);
    });
    return result;
}

DeviceGraphDto makeDeviceGraphDto(const std::vector<TrackInfo>& tracks) {
    DeviceGraphDto graph;
    for (const auto& track : tracks) {
        for (const auto& element : track.chain.fxChainElements) {
            if (isDevice(element)) {
                const auto& device = getDevice(element);
                const auto devicePath = ChainNodePath::topLevelDevice(track.id, device.id);
                graph.devices.push_back(
                    makeDeviceDto(device, track.id, std::nullopt, std::nullopt, devicePath));
                appendPadDevices(device, devicePath, graph);
            } else {
                const auto& rack = getRack(element);
                appendRack(rack, track.id, std::nullopt, std::nullopt,
                           ChainNodePath::rack(track.id, rack.id), graph);
            }
        }
        // Post-fx devices allocate ids from their own counter, so they collide
        // with fx-chain ids; only the path tells the two apart.
        for (const auto& element : track.chain.postFxChainElements)
            graph.devices.push_back(
                makeDeviceDto(element.device, track.id, std::nullopt, std::nullopt,
                              ChainNodePath::postFxDevice(track.id, element.device.id)));
        // mixerAnalysisElements are session-only UI state and are deliberately excluded.
    }

    // A pad's mix is its channel's, found among the same tracks (#3010).
    for (auto& pad : graph.pads) {
        const auto& gridPath = pad.gridPath;
        const auto gridId = gridPath.topLevelDeviceId.value_or(
            gridPath.steps.empty() ? INVALID_DEVICE_ID : gridPath.steps.back().id);
        readPadChannel(pad, gridId, tracks);
    }
    return graph;
}

std::vector<PadDto> makePadDtos(const DeviceInfo& grid, const ChainNodePath& gridPath) {
    return makePadDtos(grid, gridPath, {});
}

std::vector<PadDto> makePadDtos(const DeviceInfo& grid, const ChainNodePath& gridPath,
                                const std::vector<TrackInfo>& tracks) {
    std::vector<PadDto> result;
    result.reserve(kPadCount);
    for (int index = 0; index < kPadCount; ++index) {
        PadDto dto;
        dto.gridPath = makeDevicePathDto(gridPath);
        dto.index = index;
        dto.midiNote = padNoteFor(index);
        dto.lowNote = dto.highNote = dto.midiNote;
        dto.rootNote = kPadRootNote;
        const auto* pad = grid.pads ? findPadChain(*grid.pads.get(), index) : nullptr;
        if (pad != nullptr) {
            dto.populated = true;
            dto.chainId = pad->id;
            const auto chainPath = ChainNodePath::padChain(gridPath.trackId, grid.id, pad->id);
            dto.chainPath = makeDevicePathDto(chainPath);
            dto.lowNote = pad->lowNote;
            dto.highNote = pad->highNote;
            dto.rootNote = pad->rootNote;
            dto.name = padHasDevices(*pad) ? padDisplayName(*pad) : pad->name;
            dto.levelDb = pad->volume;
            dto.pan = pad->pan;
            dto.muted = pad->muted;
            dto.solo = pad->solo;
            dto.bypassed = pad->bypassed;
            readPadChannel(dto, grid.id, tracks);
            for (const auto& element : pad->elements)
                if (isDevice(element))
                    dto.devicePaths.push_back(
                        makeDevicePathDto(chainPath.withDevice(getDevice(element).id)));
        }
        result.push_back(std::move(dto));
    }
    return result;
}

DeviceCatalogEntryDto makeDeviceCatalogEntryDto(const DeviceCatalogEntry& entry) {
    DeviceCatalogEntryDto dto;
    dto.catalogId = entry.catalogId;
    dto.name = entry.name;
    dto.manufacturer = entry.manufacturer;
    dto.category = entry.category;
    dto.description = entry.description;
    dto.format = pluginFormatName(entry.format);
    dto.type = deviceTypeName(entry.type);
    dto.instrument = entry.isInstrument;
    return dto;
}

DevicePresetDto makeDevicePresetDto(const DevicePresetEntry& entry) {
    return {entry.id, entry.name, entry.category, entry.source};
}

std::vector<DeviceParameterDto> makeDeviceParameterDtos(const DeviceInfo& device,
                                                        const ChainNodePath& devicePath) {
    const auto contains = [](const std::vector<int>& slots, int slot) {
        return std::ranges::contains(slots, slot);
    };
    // The selections and the wire `index` are both slots (#2638).
    const auto parameters = deviceParameterList(device, devicePath);
    std::vector<DeviceParameterDto> dtos;
    dtos.reserve(parameters.size());
    for (size_t i = 0; i < parameters.size(); ++i) {
        const auto& info = parameters[i];
        const auto position = static_cast<int>(i);
        DeviceParameterDto dto;
        dto.index = info.paramIndex >= 0 ? info.paramIndex : position;
        dto.stableId = info.stableId;
        dto.name = info.name;
        dto.unit = info.unit;
        dto.minValue = info.minValue;
        dto.maxValue = info.maxValue;
        // currentValue/defaultValue are model values: for an external plugin
        // whose saved config gave it a display range, they stay in the plugin's native
        // domain while min/max describe real units. Project through the
        // normalized domain so the wire always carries display units.
        const auto normalized = ParameterUtils::modelToNormalizedValue({info.currentValue}, info);
        dto.defaultValue = ParameterUtils::modelToRealValue({info.defaultValue}, info);
        dto.currentValue = ParameterUtils::normalizedToReal(normalized.value, info);
        dto.normalizedValue = normalized.value;
        dto.text = ParameterUtils::formatValue(static_cast<float>(dto.currentValue), info);
        dto.scale = info.scale;
        dto.choices = info.choices;
        dto.visible = contains(device.visibleParameters, dto.index);
        dto.miniMixer = contains(device.miniMixerParameters, dto.index);
        // Configure Parameters offers the AI opt-in only for external plugins;
        // internal devices accept agent writes on every parameter.
        dto.aiAgentEnabled = device.format == PluginFormat::Internal ||
                             contains(device.aiSoundDesignerParameters, dto.index);
        dtos.push_back(std::move(dto));
    }
    return dtos;
}

std::optional<DeviceParameterDto> makeWrittenParameterDto(const DeviceInfo& device,
                                                          const ChainNodePath& devicePath,
                                                          int index, double applied) {
    const auto parameters = deviceParameterList(device, devicePath);
    auto dtos = makeDeviceParameterDtos(device, devicePath);
    const auto found = std::ranges::find(dtos, index, &DeviceParameterDto::index);
    if (found == dtos.end())
        return std::nullopt;
    const auto info = std::ranges::find(parameters, index, &ParameterInfo::paramIndex);
    if (info == parameters.end())
        return *found;

    const auto real = static_cast<float>(applied);
    const auto normalized = static_cast<double>(ParameterUtils::realToNormalized(real, *info));
    constexpr double tolerance = 1.0e-6;
    found->pending = std::abs(found->normalizedValue - normalized) > tolerance;
    found->currentValue = applied;
    found->normalizedValue = normalized;
    found->text = ParameterUtils::formatValue(real, *info);
    return *found;
}

SelectionDto makeSelectionDto(MagdaApi& api) {
    assertMessageThread();

    auto& selection = api.selection();
    SelectionDto dto;
    if (selection.getSelectedTrack() != INVALID_TRACK_ID)
        dto.trackId = selection.getSelectedTrack();
    if (selection.getSelectedClip() != INVALID_CLIP_ID)
        dto.clipId = selection.getSelectedClip();
    dto.clipIds.assign(selection.getSelectedClips().begin(), selection.getSelectedClips().end());
    std::ranges::sort(dto.clipIds);
    if (selection.getSelectedAutomationLaneId() != INVALID_AUTOMATION_LANE_ID)
        dto.automationLaneId = selection.getSelectedAutomationLaneId();
    if (selection.getSelectedAutomationClipId() != INVALID_AUTOMATION_CLIP_ID)
        dto.automationClipId = selection.getSelectedAutomationClipId();
    if (selection.hasNoteSelection()) {
        dto.noteClipId = selection.getNoteSelectionClipId();
        dto.noteIndices.reserve(selection.getNoteSelectionIndices().size());
        for (const auto index : selection.getNoteSelectionIndices())
            dto.noteIndices.push_back(static_cast<std::int64_t>(index));
    }
    return dto;
}

TransportDto makeTransportDto(MagdaApi& api) {
    assertMessageThread();

    const auto& transport = api.transport();
    return {transport.isPlaying(), transport.isRecording(), transport.isLoopEnabled(),
            transport.getPositionBeats(), transport.isMetronomeEnabled()};
}

FocusedDto makeFocusedDto(MagdaApi& api) {
    assertMessageThread();

    constexpr int kMacroPageSize = 16;
    const auto& focused = api.focused();
    FocusedDto dto;
    dto.hasFocus = focused.hasFocus();
    dto.name = focused.getFocusedName();
    if (dto.hasFocus)
        for (int i = 0; i < kMacroPageSize; ++i)
            dto.macros.push_back({i, focused.getMacroName(i), focused.getMacroValue(i)});
    return dto;
}

SessionDto makeSessionDto(MagdaApi& api) {
    assertMessageThread();

    SessionDto dto;
    const auto& scenes = api.project().getCurrentProjectInfo().scenes;
    dto.scenes.reserve(scenes.size());
    for (std::size_t index = 0; index < scenes.size(); ++index) {
        const auto& scene = scenes[index];
        dto.scenes.push_back({scene.id, static_cast<int>(index), static_cast<int>(index) + 1,
                              scene.name, scene.colourArgb});
    }

    const auto& tracks = api.tracks().getTracks();
    dto.tracks.reserve(tracks.size());
    dto.slots.reserve(tracks.size() * scenes.size());
    for (const auto& track : tracks) {
        std::optional<ClipId> activeClipId;
        if (track.activeSessionClipId != INVALID_CLIP_ID)
            activeClipId = track.activeSessionClipId;
        dto.tracks.push_back(
            {track.id, activeClipId,
             track.playbackMode == TrackPlaybackMode::Session ? "session" : "arrangement"});
    }

    for (std::size_t sceneIndex = 0; sceneIndex < scenes.size(); ++sceneIndex) {
        for (const auto& track : tracks) {
            const auto index = static_cast<int>(sceneIndex);
            const auto clipId = api.session().getClipInSlot(track.id, index);
            std::optional<ClipId> occupiedClip;
            auto state = juce::String("empty");
            if (clipId != INVALID_CLIP_ID) {
                occupiedClip = clipId;
                state = sessionStateName(api.session().getClipPlayState(clipId));
            }
            std::optional<SessionClipLaunchSettingsDto> launchSettings;
            if (const auto* clip = api.clips().getClip(clipId)) {
                launchSettings = SessionClipLaunchSettingsDto{
                    launchModeName(clip->launchMode), launchQuantizeName(clip->launchQuantize),
                    followActionName(clip->followAction), clip->followActionDelayBeats,
                    clip->followActionLoopCount};
            }
            dto.slots.push_back({track.id, scenes[sceneIndex].id, index, occupiedClip, state,
                                 api.session().isSlotRecordArmed(track.id, index),
                                 api.session().isSlotRecording(track.id, index), launchSettings});
        }
    }
    return dto;
}

AutomationLaneDto makeAutomationLaneDto(const AutomationLaneInfo& lane) {
    AutomationLaneDto dto;
    dto.id = lane.id;
    dto.type = lane.type == AutomationLaneType::Absolute ? "absolute" : "clip_based";
    dto.name = lane.getDisplayName();
    dto.target.kind = juce::String(toString(lane.target.kind));
    if (!lane.target.isEditScoped() && lane.target.devicePath.isValid())
        dto.target.devicePath = makeDevicePathDto(lane.target.devicePath);
    dto.target.parameterIndex = lane.target.paramIndex;
    dto.target.modId = lane.target.modId;
    dto.target.modParameterIndex = lane.target.modParamIndex;
    dto.target.sendBusIndex = lane.target.sendBusIndex;
    const auto info = getParameterInfoForTarget(lane.target);
    for (const auto& point : lane.absolutePoints)
        dto.points.push_back({point.id, point.beatPosition, point.value, curveName(point.curveType),
                              realValueOf(point.value, info)});
    dto.clipIds = lane.clipIds;
    dto.unit = info.unit;
    dto.minValue = info.minValue;
    dto.maxValue = info.maxValue;
    dto.scale = info.scale;
    return dto;
}

AutomationClipDto makeAutomationClipDto(const AutomationClipInfo& clip,
                                        const ParameterInfo& target) {
    AutomationClipDto dto;
    dto.id = clip.id;
    dto.laneId = clip.laneId;
    dto.name = clip.name;
    dto.colourArgb = clip.colour.getARGB();
    dto.startBeat = clip.startBeats;
    dto.lengthBeats = clip.lengthBeats;
    dto.looping = clip.looping;
    dto.loopLengthBeats = clip.loopLengthBeats;
    for (const auto& point : clip.points)
        dto.points.push_back({point.id, point.beatPosition, point.value, curveName(point.curveType),
                              realValueOf(point.value, target)});
    return dto;
}

// ============================================================================
// ChainNodePath <-> DevicePathDto
// ============================================================================

DevicePathDto makeDevicePathDto(const ChainNodePath& path) {
    DevicePathDto dto;
    dto.trackId = path.trackId;
    dto.trackLevel = path.isTrackLevel;
    if (path.topLevelDeviceId != INVALID_DEVICE_ID)
        dto.topLevelDeviceId = path.topLevelDeviceId;

    // A Segment step is only ever leading (post-fx and mixer-analysis are flat
    // by construction), so lifting it out leaves a pure rack/chain/device route.
    size_t first = 0;
    if (!path.steps.empty() && path.steps.front().type == ChainStepType::Segment) {
        switch (static_cast<ChainSegment>(path.steps.front().id)) {
            case ChainSegment::PostFx:
                dto.section = "post_fx";
                break;
            case ChainSegment::MixerAnalysis:
                dto.section = "mixer_analysis";
                break;
            case ChainSegment::Fx:
                dto.section = "fx";
                break;
        }
        first = 1;
    }

    for (size_t i = first; i < path.steps.size(); ++i) {
        const auto& step = path.steps[i];
        switch (step.type) {
            case ChainStepType::Rack:
                dto.steps.push_back({"rack", step.id});
                break;
            case ChainStepType::Chain:
                dto.steps.push_back({"chain", step.id});
                break;
            case ChainStepType::Device:
                dto.steps.push_back({"device", step.id});
                break;
            case ChainStepType::PadRack:
                // The id is the owning Drum Grid's DeviceId, not a RackId; the
                // public step type says so rather than leaving a client to
                // guess from position (#2219).
                dto.steps.push_back({"pad_rack", step.id});
                break;
            case ChainStepType::PadChain:
                dto.steps.push_back({"pad_chain", step.id});
                break;
            case ChainStepType::Segment:
                // Non-leading segments are not produced by any factory; drop
                // rather than emit a step type the public contract lacks.
                break;
        }
    }

    return dto;
}

std::optional<ChainNodePath> toChainNodePath(const DevicePathDto& dto) {
    ChainNodePath path;
    path.trackId = dto.trackId;
    path.isTrackLevel = dto.trackLevel;
    path.topLevelDeviceId = dto.topLevelDeviceId.value_or(INVALID_DEVICE_ID);

    if (dto.section == "post_fx") {
        path.steps.push_back({ChainStepType::Segment, static_cast<int>(ChainSegment::PostFx)});
    } else if (dto.section == "mixer_analysis") {
        path.steps.push_back(
            {ChainStepType::Segment, static_cast<int>(ChainSegment::MixerAnalysis)});
    } else if (dto.section != "fx") {
        return std::nullopt;
    }

    for (const auto& step : dto.steps) {
        if (step.type == "rack")
            path.steps.push_back({ChainStepType::Rack, step.id});
        else if (step.type == "chain")
            path.steps.push_back({ChainStepType::Chain, step.id});
        else if (step.type == "device")
            path.steps.push_back({ChainStepType::Device, step.id});
        else if (step.type == "pad_rack")
            path.steps.push_back({ChainStepType::PadRack, step.id});
        else if (step.type == "pad_chain")
            path.steps.push_back({ChainStepType::PadChain, step.id});
        else
            return std::nullopt;
    }

    // The project loader refuses a path with two representations, so accepting
    // one here writes a project that cannot reopen (#3509).
    if (!path.hasSingleRepresentation())
        return std::nullopt;

    return path;
}

namespace {

ReferenceAddressDto makeReferenceAddressDto(const ReferenceAddress& address) {
    ReferenceAddressDto dto;
    dto.kind = magda::toString(address.kind);
    dto.trackId = address.trackId;
    if (address.devicePath)
        dto.devicePath = makeDevicePathDto(*address.devicePath);
    dto.automationLaneId = address.automationLaneId;
    dto.macroId = address.macroId;
    dto.modId = address.modId;
    dto.linkIndex = address.linkIndex;
    dto.parameterIndex = address.parameterIndex;
    dto.parameterStableId = address.parameterStableId;
    dto.bindingId = address.bindingId;
    if (address.route)
        dto.route = juce::String(magda::toString(*address.route));
    dto.routeIndex = address.routeIndex;
    return dto;
}

ReferenceImpactEntryDto makeReferenceImpactEntryDto(const PlannedReferenceImpact& impact) {
    return {magda::toString(impact.reference.kind),
            makeReferenceAddressDto(impact.reference.source),
            makeReferenceAddressDto(impact.reference.target), magda::toString(impact.reason)};
}

}  // namespace

ReferenceImpactResultDto makeReferenceImpactResultDto(const ReferenceImpactPlan& plan) {
    ReferenceImpactResultDto dto;
    for (const auto& impact : plan.preserved)
        dto.preservedReferences.push_back(makeReferenceImpactEntryDto(impact));
    for (const auto& impact : plan.remapped) {
        dto.remappedReferences.push_back({magda::toString(impact.reference.kind),
                                          makeReferenceAddressDto(impact.reference.source),
                                          makeReferenceAddressDto(impact.reference.target),
                                          makeReferenceAddressDto(impact.newTarget),
                                          magda::toString(impact.reason)});
    }
    for (const auto& impact : plan.dropped)
        dto.droppedReferences.push_back(makeReferenceImpactEntryDto(impact));
    for (const auto& impact : plan.rejected)
        dto.rejectedReferences.push_back(makeReferenceImpactEntryDto(impact));
    return dto;
}

}  // namespace magda::remote
