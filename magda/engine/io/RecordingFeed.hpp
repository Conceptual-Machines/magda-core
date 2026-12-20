// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <farbot/RealtimeObject.hpp>
#include <memory>
#include <tuple>
#include <vector>

#include "core/TypeIds.hpp"
#include "exec/RenderContext.hpp"
#include "tap/RecordTap.hpp"
#include "transport/TransportState.hpp"

/**
 * @file RecordingFeed.hpp
 * @brief What the callback records into, whatever kind of material it is.
 *
 * A feed rather than part of a plan: arming a track compiles a plan, but
 * starting a recording is not a structural edit and must not cost one.
 */

namespace magda::engine {

class RecordStream;

/**
 * @brief Which take: whose input it records, and what kind (#2465).
 *
 * A track has one live audio input and one live MIDI input, so it has at most
 * two takes. That makes this the same identity the differ matches an input op
 * on, which is what lets a recompile carry the take it was already feeding.
 */
struct TakeKey {
    TrackId trackId = INVALID_TRACK_ID;
    RecordMaterial material = RecordMaterial::audio;

    bool operator==(const TakeKey&) const = default;

    bool operator<(const TakeKey& other) const {
        return std::tie(trackId, material) < std::tie(other.trackId, other.material);
    }
};

/**
 * @brief One take being fed, block by block, on the audio thread.
 *
 * Audio (io/TakeRecorder.hpp) and MIDI (io/MidiTakeRecorder.hpp) are one call,
 * so a track recording both is two takes rather than a special case.
 */
class TakeCapture {
  public:
    virtual ~TakeCapture() = default;

    /**
     * @brief Take what this block carried. On the audio thread, once a block.
     *
     * @p loop tells a wrap from a locate: a wrap opens the next pass, anything
     * else ends the take.
     */
    virtual void capture(const BlockInfo& block, bool countingIn, const LoopRange& loop) = 0;

    /// Where the take publishes the pass in flight (#2463). Read from any
    /// thread, for as long as whoever owns the take keeps it.
    virtual const RecordTap& tap() const = 0;

    /// The queue the record thread drains. On the base rather than on each
    /// kind of take, so whoever registered one can unregister it without
    /// knowing which kind it is (#2465).
    virtual RecordStream& stream() = 0;

    virtual bool followsArrangement() const = 0;
    virtual void punchOut() = 0;

    /**
     * @brief Ask a take to close after any input it still owes its timeline.
     *
     * Called on the publishing thread. Audio takes with a positive recording
     * adjustment return true and finish from later callbacks; other takes
     * return false and may be removed immediately.
     */
    virtual bool requestPostRoll() {
        return false;
    }

    /// Whether a take records what the plan makes this block, so it captures after the plan runs.
    virtual bool capturesAfterPlan() const {
        return false;
    }

    /// Whether a take must still see callbacks after its plan stopped naming it.
    virtual bool capturesPostRoll() const {
        return false;
    }

    /// Whether a deferred close has received all of its post-roll.
    virtual bool readyToClose() const {
        return false;
    }
};

/// One take in the callback's set, beside the key that says whether the epoch
/// being rendered still allows it to record (#2465).
struct RecordingTake {
    TakeKey key;
    TakeCapture* take = nullptr;
};

/// The takes a callback feeds. Not owned: whoever publishes them keeps them
/// alive until it has published something that does not name them.
using RecordingTakes = std::vector<RecordingTake>;

/**
 * @brief What the audio thread records into, replaced on the publishing thread.
 *
 * Publishing waits for the block the callback is in, so a take taken out of the
 * set is safe to finish once the call returns.
 */
class RecordingFeed {
    using Published = farbot::RealtimeObject<std::shared_ptr<const RecordingTakes>,
                                             farbot::RealtimeObjectOptions::nonRealtimeMutatable>;

  public:
    /// On the publishing thread.
    void publish(std::shared_ptr<const RecordingTakes> takes) {
        published_.nonRealtimeReplace(std::move(takes));
    }

    /// What is live, for as long as this exists. On the audio thread. Null
    /// until something is published, which is a session recording nothing.
    class Reader {
      public:
        explicit Reader(RecordingFeed& feed) : access_(feed.published_) {}

        const RecordingTakes* get() const noexcept {
            return (*access_).get();
        }
        explicit operator bool() const noexcept {
            return get() != nullptr;
        }

      private:
        Published::ScopedAccess<farbot::ThreadType::realtime> access_;
    };

  private:
    Published published_;
};

}  // namespace magda::engine
