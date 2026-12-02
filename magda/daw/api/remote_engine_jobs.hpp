// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <functional>
#include <memory>

#include "../audio/analysis/OfflineMixAnalysis.hpp"
#include "../engine/AudioEngine.hpp"

namespace magda::remote {

enum class EngineJobStartStatus { Started, Busy, Unsupported, Unavailable, Failed };
enum class EngineJobResultStatus { Succeeded, Cancelled, Failed };

struct EngineJobResult {
    EngineJobResultStatus status = EngineJobResultStatus::Failed;
};

/** @brief What a mix measurement left: the data, or why there is none. */
struct MixMeasureOutcome {
    EngineJobResultStatus status = EngineJobResultStatus::Failed;
    MixAnalysisData data;
    juce::String error;
};

struct MasterCaptureSnapshot {
    bool supported = false;
    bool active = false;
    bool failed = false;
    juce::String jobId;
    juce::String ownerClientId;
    OfflineRenderFormat format = OfflineRenderFormat::Wav;
};

class EngineJobSource {
  public:
    using ProgressCallback = std::function<void(double)>;
    using CompletionCallback = std::function<void(EngineJobResult)>;

    virtual ~EngineJobSource() = default;

    virtual EngineJobStartStatus renderRange(OfflineRenderRequest request,
                                             std::shared_ptr<std::atomic_bool> cancelled,
                                             ProgressCallback onProgress,
                                             CompletionCallback onComplete) = 0;
    /// Render @p trackId's freeze off the message thread and adopt it on success;
    /// @p refusal says why when the engine will not freeze it.
    virtual EngineJobStartStatus freezeTrack(TrackId trackId,
                                             std::shared_ptr<std::atomic_bool> cancelled,
                                             ProgressCallback onProgress,
                                             CompletionCallback onComplete,
                                             juce::String& refusal) = 0;
    /// Render and measure the mix off the message thread; @p onComplete runs on it.
    virtual EngineJobStartStatus measureMix(
        daw::audio::OfflineMixAnalysis::Request /*request*/,
        std::shared_ptr<std::atomic_bool> /*cancelled*/,
        std::function<void(double, const juce::String&)> /*onProgress*/,
        std::function<void(MixMeasureOutcome)> /*onComplete*/) {
        return EngineJobStartStatus::Unsupported;
    }
    virtual EngineJobStartStatus startMasterCapture(const juce::String& jobId,
                                                    const juce::String& ownerClientId,
                                                    const MasterCaptureRequest& request) = 0;
    virtual MasterCaptureResult stopMasterCapture(const juce::String& jobId) = 0;
    virtual void cancelMasterCapture(const juce::String& jobId) = 0;
    virtual MasterCaptureSnapshot masterCaptureStatus() const = 0;
    /// The master's last @p bars bars on a new track, where they were heard (#2311).
    virtual RecentCaptureResult captureRecentMaster(int /*bars*/) {
        return RecentCaptureResult::failed("Capturing recent audio is unsupported");
    }
    /// The finished passes the recent-audio buffer holds, and a read of its frames (#3487).
    virtual RecentPasses recentPasses() const {
        return {};
    }
    virtual bool readRecent(std::int64_t /*first*/, std::int64_t /*frames*/,
                            juce::AudioBuffer<float>& /*out*/) const {
        return false;
    }
    /// Run @p work on a worker thread, then @p onComplete on the message thread. Shutdown sets
    /// @p cancelled, joins the worker and drops @p onComplete.
    virtual EngineJobStartStatus runFileTask(std::function<void()> /*work*/,
                                             std::shared_ptr<std::atomic_bool> /*cancelled*/,
                                             std::function<void()> /*onComplete*/) {
        return EngineJobStartStatus::Unsupported;
    }
    /// The rate the open audio device runs at, or 0 when none is open (#3496).
    virtual double deviceSampleRate() const {
        return 0.0;
    }
    virtual void shutdown() = 0;
};

std::shared_ptr<EngineJobSource> makeLiveEngineJobSource(AudioEngine& engine);

}  // namespace magda::remote
