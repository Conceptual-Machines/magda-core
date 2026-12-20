// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_events/juce_events.h>

#include <functional>
#include <unordered_map>

#include "../core/ClipTypes.hpp"
#include "ProcessCpuMeter.hpp"

namespace magda {

class AudioEngine;
struct RecentCaptureMeter;
class TimelineController;

/**
 * @brief Timer that polls the audio engine for playhead position updates
 *
 * This class periodically polls the AudioEngine for the current
 * playback position and dispatches SetPlaybackPositionEvent to the
 * TimelineController, which then notifies all listeners.
 */
class PlaybackPositionTimer : private juce::Timer {
  public:
    PlaybackPositionTimer(AudioEngine& engine, TimelineController& timeline);
    ~PlaybackPositionTimer() override;

    void start();
    void stop();
    bool isRunning() const;

    /** Callback fired on the message thread when play state changes. */
    std::function<void(bool)> onPlayStateChanged;

    /** Callback fired on the message thread when record state changes. */
    std::function<void(bool)> onRecordStateChanged;

    /** Callback fired each tick with per-clip playheads (clip ID to clip-elapsed beats).
        Only called when at least one session clip has an active playhead. */
    std::function<void(const std::unordered_map<ClipId, double>&)> onSessionPlayheadUpdate;

    /** Callback fired periodically with MAGDA's share of the machine's CPU (0.0 to 1.0), the
        slowest block's share of its deadline, xrun count, and device info. */
    std::function<void(float, float, int, const juce::String&, double, int)> onCpuUsageUpdate;

    /** Callback fired when a start begins or ends waiting for Ableton Link's downbeat (#3188). */
    std::function<void(bool)> onPhaseWaitChanged;

    /** Callback fired a few times a second with the recent-audio buffer (#2311). */
    std::function<void(const RecentCaptureMeter&)> onMemoryUpdate;

  private:
    void timerCallback() override;

    AudioEngine& engine_;
    TimelineController& timeline_;

    bool wasPlaying_ = false;    // Track engine playing state for change detection
    bool wasRecording_ = false;  // Track engine recording state for change detection
    bool wasWaitingForPhase_ = false;
    int cpuUpdateCounter_ = 0;  // Throttle CPU updates
    ProcessCpuMeter cpu_;
    int memoryUpdateCounter_ = 0;
    int probeReportCounter_ = 0;

    static constexpr int UPDATE_INTERVAL_MS = 30;  // ~33fps for smooth playhead
    static constexpr int CPU_UPDATE_TICKS = 15;    // Every ~500ms
    static constexpr int MEMORY_UPDATE_TICKS = 4;  // Every ~120ms
    static constexpr int PROBE_REPORT_TICKS = 67;  // Every ~2 s, when built with the probe
    static constexpr int MEMORY_SLICES = 128;
};

}  // namespace magda
