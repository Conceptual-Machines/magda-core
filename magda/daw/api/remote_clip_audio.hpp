// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file remote_clip_audio.hpp
 * @brief Where an arrangement audio clip's source plays, for the analysis jobs that read it.
 */

#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <vector>

#include "../core/ClipInfo.hpp"
#include "../core/TempoMap.hpp"
#include "clip_api.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_engine_jobs.hpp"
#include "remote_jobs.hpp"

namespace magda::remote::handlers {

inline double bpmAt(MagdaApi& api, const ClipInfo& clip) {
    const auto* tempo = api.project().tempoMap();
    return tempo != nullptr ? tempo->bpmAt(clip.placement.startBeat) : 0.0;
}

/// The clip as the API reports it; a job compares it before and after to catch an edit.
inline juce::var clipJson(MagdaApi& api, const ClipInfo& clip) {
    return toJson(makeClipDto(clip, api.project().tempoMap()));
}

/// The timeline beat that plays @p seconds of @p event in an unlooped clip.
inline double beatOf(const ClipInfo& clip, const AudioEvent& event, double seconds, double bpm) {
    return clip.placement.startBeat + event.startBeat +
           event.sourceInstantToTimelineBeats(seconds, bpm) -
           event.sourceInstantToTimelineBeats(event.anchorSeconds(), bpm);
}

/// The source second heard at @p beat; beatOf rises with the source, so bisection finds it.
inline double secondsAt(const ClipInfo& clip, const AudioEvent& event, double beat, double bpm,
                        double duration) {
    double low = 0.0;
    double high = duration;
    if (beatOf(clip, event, low, bpm) >= beat)
        return low;
    if (beatOf(clip, event, high, bpm) <= beat)
        return high;
    for (int i = 0; i < 60; ++i) {
        const double middle = 0.5 * (low + high);
        (beatOf(clip, event, middle, bpm) < beat ? low : high) = middle;
    }
    return 0.5 * (low + high);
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
