// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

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

    /**
     * @brief Hold while the project's media moves: no render has a file open, and none of their
     *        files is left to move. Renders them again when it goes. Message thread only.
     */
    class ScopedMediaMove {
      public:
        ScopedMediaMove();
        ~ScopedMediaMove();

      private:
        std::unique_lock<std::mutex> files_;
        JUCE_DECLARE_NON_COPYABLE(ScopedMediaMove)
    };

    /** @brief Call @p fn on the message thread once every render queued before it has landed. */
    void afterQueuedRenders(std::function<void()> fn);

  private:
    CompService();
    ~CompService();

    std::unique_ptr<juce::ThreadPool> pool_;
    /// Files of the renders that have not landed, per clip; message thread only.
    std::map<ClipId, std::vector<juce::File>> pending_;
    std::mutex filesMutex_;                ///< Held by a render while it has files open.
    std::atomic<std::uint64_t> epoch_{0};  ///< A render from an earlier epoch is dropped.

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompService)
};

}  // namespace magda
