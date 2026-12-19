// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <functional>
#include <map>
#include <memory>

#include "core/ClipTypes.hpp"

namespace magda {

/**
 * @brief Native comping for loop-record takes.
 *
 * Recorded takes are direct file references, so MAGDA assembles the comp
 * itself - it edits the per-clip comp section list, renders
 * a stitched composite WAV from the take files (equal-power crossfades at the
 * section boundaries) on a background thread, and points the clip's source at
 * the render. The comp section list lives on the clip (AudioClipModel::comp)
 * and is persisted; the render is regenerated on demand.
 */
class CompService {
  public:
    static CompService& getInstance();

    /**
     * @brief Assign the comp region [startSeconds, endSeconds) to a take, then
     * re-render. Seeds a full-length base section from the active take on first
     * use. No-op for non-audio clips or clips with fewer than two takes.
     */
    void setSection(ClipId clipId, double startSeconds, double endSeconds, int takeIndex);

    /** Drop the comp and revert the clip to its active take. */
    static void clearComp(ClipId clipId);

    /** Re-render the clip's existing comp (e.g. after project load). */
    void renderComp(ClipId clipId);

    /** @brief Render again every clip with a render still running, after its media moved. */
    void rerenderPending();

    /** @brief Call @p fn on the message thread once every render queued before it has landed. */
    void afterQueuedRenders(std::function<void()> fn);

  private:
    CompService();
    ~CompService();

    std::unique_ptr<juce::ThreadPool> pool_;
    std::map<ClipId, int> pending_;  ///< Renders queued per clip; message thread only.

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompService)
};

}  // namespace magda
