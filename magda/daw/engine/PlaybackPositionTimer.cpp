// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PlaybackPositionTimer.hpp"

#include <juce_audio_devices/juce_audio_devices.h>

#include <algorithm>

#include "../audio/io/AudioIOControl.hpp"
#include "AudioEngine.hpp"
#include "core/ClipManager.hpp"
#include "core/Config.hpp"
#include "exec/RenderProbe.hpp"
#include "ui/state/TimelineController.hpp"
#include "ui/state/TimelineEvents.hpp"

namespace magda {

PlaybackPositionTimer::PlaybackPositionTimer(AudioEngine& engine, TimelineController& timeline)
    : engine_(engine), timeline_(timeline) {}

PlaybackPositionTimer::~PlaybackPositionTimer() {
    stopTimer();
}

void PlaybackPositionTimer::start() {
    startTimer(UPDATE_INTERVAL_MS);
}

void PlaybackPositionTimer::stop() {
    stopTimer();
}

bool PlaybackPositionTimer::isRunning() const {
    return isTimerRunning();
}

void PlaybackPositionTimer::timerCallback() {
    // Update trigger state for transport-synced devices (tone generator, etc.)
    engine_.updateTriggerState();

    // Drain audio-thread session clip state events before querying playhead
    engine_.processSessionStateEvents();

    const bool isPlaying = engine_.isPlaying();

    if (const bool waiting = engine_.isWaitingForPhase(); waiting != wasWaitingForPhase_) {
        wasWaitingForPhase_ = waiting;
        if (onPhaseWaitChanged)
            onPhaseWaitChanged(waiting);
    }

    // Establish the per-clip half of this tick before dispatching any timeline event. Timeline
    // listeners update synchronous UI such as the ruler, while grids may repaint later; both must
    // observe the same Session positions rather than opposite sides of this timer callback.
    auto clipPositions =
        isPlaying ? engine_.getActiveClipPlayheadBeats() : std::unordered_map<ClipId, double>{};
    if (!clipPositions.empty()) {
        auto& cm = ClipManager::getInstance();
        for (const auto& [clipId, beats] : clipPositions) {
            if (auto* clip = cm.getClip(clipId))
                clip->sessionPlayheadBeats = beats;
        }
    }

    // Detect engine play/stop transitions that happened outside the UI
    // (e.g. SessionClipScheduler starting transport for clip playback)
    const bool isRecording = engine_.isRecording();
    const bool playStateChanged = isPlaying != wasPlaying_;
    const bool recordStateChanged = isRecording != wasRecording_;
    const auto& timelinePlayhead = timeline_.getState().playhead;
    const bool modelWasPlaying = timelinePlayhead.isPlaying;
    const bool modelWasRecording = timelinePlayhead.isRecording;
    const bool punchArmed = timeline_.isPunchArmed() && !engine_.hasSampleAccuratePunch();

    // Record requests update the timeline optimistically. The native host may
    // reject one synchronously when no armed MIDI input can record, leaving the
    // engine false without an engine transition for the old edge-only polling
    // to notice. Reconcile that mismatch on the next tick. A punch-in waiting
    // for its boundary deliberately shows Record before the engine records, so
    // it is the one mismatch that must survive.
    const bool recordModelMismatch = !punchArmed && modelWasRecording != isRecording;
    if (playStateChanged || recordStateChanged || recordModelMismatch) {
        // Ordinary Play remains edge-driven because starting the host can be
        // asynchronous. A Record mismatch reconciles both flags because a
        // record request can also own the optimistic Play state.
        const bool reconciledRecording = punchArmed && isPlaying ? modelWasRecording : isRecording;
        timeline_.dispatch(SetPlaybackStateEvent{isPlaying, reconciledRecording});
        const bool playModelChanged = modelWasPlaying != isPlaying;
        const bool recordModelChanged = modelWasRecording != reconciledRecording;
        if ((playStateChanged || playModelChanged) && onPlayStateChanged)
            onPlayStateChanged(isPlaying);
        if ((recordStateChanged || recordModelChanged) && onRecordStateChanged)
            onRecordStateChanged(reconciledRecording);
        wasPlaying_ = isPlaying;
        wasRecording_ = isRecording;
    }

    if (isPlaying) {
        double transportPos = engine_.getCurrentPosition();
        timeline_.dispatch(SetPlaybackPositionEvent{transportPos});

        if (!clipPositions.empty() && onSessionPlayheadUpdate)
            onSessionPlayheadUpdate(clipPositions);
    }

    if (onMemoryUpdate && ++memoryUpdateCounter_ >= MEMORY_UPDATE_TICKS) {
        memoryUpdateCounter_ = 0;
        onMemoryUpdate(
            engine_.recentCaptureMeter(MEMORY_SLICES, Config::getInstance().getCaptureBars()));
    }

    if (++probeReportCounter_ >= PROBE_REPORT_TICKS) {
        probeReportCounter_ = 0;
        engine::render_probe::report();
    }

    // CPU usage + xrun update (throttled)
    if (onCpuUsageUpdate && ++cpuUpdateCounter_ >= CPU_UPDATE_TICKS) {
        cpuUpdateCounter_ = 0;
        if (auto* audioIO = engine_.getAudioIO()) {
            const auto status = audioIO->status();
            const auto worstBlock =
                std::max(status.cpuWindow.worstCallback, status.cpuWindow.worstAhead);
            onCpuUsageUpdate(static_cast<float>(cpu_.sample()), static_cast<float>(worstBlock),
                             status.xruns, status.interfaceName, status.sampleRate,
                             status.bufferSize);
        }
    }
}

}  // namespace magda
