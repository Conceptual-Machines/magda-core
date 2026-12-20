// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file remote_clip_audio.hpp
 * @brief Where an arrangement audio clip's source plays, for the analysis jobs that read it.
 */

#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <optional>
#include <vector>

#include "../core/ClipInfo.hpp"
#include "../core/ClipOperations.hpp"
#include "../core/TempoMap.hpp"
#include "clip_api.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_engine_jobs.hpp"
#include "remote_jobs.hpp"

namespace magda::remote::handlers {

/// The tempo a clip's audio meets the timeline by: @p map places free audio across tempo changes.
struct ClipTempo {
    double bpm = 0.0;
    const TempoMap* map = nullptr;
};

inline ClipTempo clipTempo(MagdaApi& api, const ClipInfo& clip) {
    const auto* tempo = api.project().tempoMap();
    return {tempo != nullptr ? tempo->bpmAt(clip.placement.startBeat) : 0.0, tempo};
}

inline std::size_t jsonBytes(const juce::var& value) {
    return juce::JSON::toString(value, true).getNumBytesAsUTF8();
}

/// Drops entries from the end of @p list until @p report fits @p maxBytes, and marks it truncated.
inline void fitReport(juce::var& report, const juce::Identifier& list, std::size_t maxBytes) {
    auto* entries = report[list].getArray();
    for (auto bytes = jsonBytes(report);
         bytes > maxBytes && entries != nullptr && !entries->isEmpty(); bytes = jsonBytes(report)) {
        const auto each = std::max<std::size_t>(1, jsonBytes(report[list]) /
                                                       static_cast<std::size_t>(entries->size()));
        const auto excess = static_cast<int>((bytes - maxBytes) / each) + 1;
        entries->removeRange(std::max(0, entries->size() - excess), excess);
        if (auto* object = report.getDynamicObject())
            object->setProperty("truncated", true);
    }
}

/// The clip as the API reports it; a job compares it before and after to catch an edit.
inline juce::var clipJson(MagdaApi& api, const ClipInfo& clip) {
    return toJson(makeClipDto(clip, api.project().tempoMap()));
}

/// The timeline beat that plays @p seconds of @p event in an unlooped clip.
inline double beatOf(const ClipInfo& clip, const AudioEvent& event, double seconds,
                     const ClipTempo& tempo) {
    return ClipOperations::unloopedTimelineBeat(clip, event, seconds, tempo.bpm, tempo.map);
}

/// The source second heard at @p beat; beatOf rises with the source, so bisection finds it.
inline double secondsAt(const ClipInfo& clip, const AudioEvent& event, double beat,
                        const ClipTempo& tempo, double duration) {
    double low = 0.0;
    double high = duration;
    if (beatOf(clip, event, low, tempo) >= beat)
        return low;
    if (beatOf(clip, event, high, tempo) <= beat)
        return high;
    for (int i = 0; i < 60; ++i) {
        const double middle = 0.5 * (low + high);
        (beatOf(clip, event, middle, tempo) < beat ? low : high) = middle;
    }
    return 0.5 * (low + high);
}

/// The part of one event a clip plays, as a stretch of its source file.
struct PlayedSegment {
    EventId eventId = INVALID_EVENT_ID;
    juce::File file;
    double sourceStart = 0.0;
    double sourceEnd = 0.0;
    double firstBeat = 0.0;
    double lastBeat = 0.0;
    bool left = true;
    bool right = true;
};

/// What each event of an unlooped clip plays between @p rangeStart and @p rangeEnd.
inline std::vector<PlayedSegment> playedSegments(const ClipInfo& clip, double rangeStart,
                                                 double rangeEnd, const ClipTempo& tempo) {
    std::vector<PlayedSegment> segments;
    for (const auto& event : clip.events()) {
        const double duration = event.sourceDurationSeconds();
        const double clipStart = clip.placement.startBeat;
        const double firstBeat = std::max(rangeStart, clipStart + event.startBeat);
        const double lastBeat =
            std::min({rangeEnd, clipStart + event.endBeat(), beatOf(clip, event, duration, tempo)});
        if (duration <= 0.0 || lastBeat <= firstBeat)
            continue;
        segments.push_back({
            .eventId = event.id,
            .file = juce::File(event.sourceFilePath()),
            .sourceStart = secondsAt(clip, event, firstBeat, tempo, duration),
            .sourceEnd = secondsAt(clip, event, lastBeat, tempo, duration),
            .firstBeat = firstBeat,
            .lastBeat = lastBeat,
            .left = event.leftChannelActive,
            .right = event.rightChannelActive,
        });
    }
    return segments;
}

/// The timeline beat of @p seconds into @p segment, clamped to the beats it plays; empty when its
/// event is gone.
inline std::optional<double> segmentBeat(const ClipInfo& clip, const PlayedSegment& segment,
                                         double seconds, const ClipTempo& tempo) {
    const auto& events = clip.events();
    const auto event = std::ranges::find(events, segment.eventId, &AudioEvent::id);
    if (event == events.end())
        return std::nullopt;
    return std::clamp(beatOf(clip, *event, segment.sourceStart + seconds, tempo), segment.firstBeat,
                      segment.lastBeat);
}

/// The file channels an event plays: both when it mutes neither or both.
inline std::vector<int> playedChannels(bool left, bool right,
                                       const juce::AudioFormatReader& reader) {
    if (reader.numChannels < 2)
        return {0};
    std::vector<int> channels;
    if (left)
        channels.push_back(0);
    if (right)
        channels.push_back(1);
    if (channels.empty())
        channels = {0, 1};
    return channels;
}

inline Error analysisStartError(EngineJobStartStatus status) {
    switch (status) {
        case EngineJobStartStatus::Busy:
            return {ErrorCode::Conflict, "too many analyses are running; try again shortly", {}};
        case EngineJobStartStatus::Unsupported:
            return {ErrorCode::ValidationFailed, "this engine does not analyse audio files", {}};
        case EngineJobStartStatus::Unavailable:
            return {ErrorCode::Conflict, "the audio engine is unavailable", {}};
        case EngineJobStartStatus::Failed:
        case EngineJobStartStatus::Started:
            break;
    }
    return {ErrorCode::InternalError, "the analysis could not start", {}};
}

}  // namespace magda::remote::handlers
