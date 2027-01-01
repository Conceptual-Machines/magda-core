// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "../audio/midi/RecordingPreview.hpp"
#include "../audio/plugin_manager/ExternalPluginState.hpp"
#include "../core/ChainNodePath.hpp"
#include "../core/ClipGainEnvelope.hpp"
#include "../core/ClipTypes.hpp"
#include "../core/HostedParameterEdit.hpp"
#include "../core/TempoMap.hpp"
#include "../core/TimeTypes.hpp"
#include "AudioEngineListener.hpp"

namespace juce {
class AudioDeviceManager;
}

namespace magda::engine {
class RenderLoad;
}

namespace magda::daw::audio {
class MagdaDevice;
class TrackMeasurementTap;
}  // namespace magda::daw::audio

namespace magda {

class PhaseSource;

struct SessionRecordingCapabilities {
    bool slotRecording = false;
    bool performanceCapture = false;
    bool slotCancellation = false;
    bool performanceCaptureCancellation = false;
    bool slotStopStopsTransport = false;

    bool operator==(const SessionRecordingCapabilities&) const = default;
};

class DeviceMeters;
class AudioIOControl;
class InsertRenderCapture;

class MagdaApi;
struct TrackMeters;
class UndoableCommand;

enum class OfflineRenderFormat {
    Wav,
    Flac,
    Opus,
    Mp3,
};

/** @brief What a fixed-point render is dithered with before it is rounded. */
enum class OfflineRenderDither {
    None,
    Tpdf,
    Shaped,
};

/** @brief TPDF for 16 and 24 bit, nothing for 32-bit float. */
inline OfflineRenderDither defaultOfflineRenderDither(int bitDepth) {
    return bitDepth >= 32 ? OfflineRenderDither::None : OfflineRenderDither::Tpdf;
}

struct OfflineRenderRequest {
    juce::File destination;
    OfflineRenderFormat format = OfflineRenderFormat::Wav;

    /// Ignored by a lossy format, which takes bitrateKbps instead.
    int bitDepth = 24;

    /// Lossy formats only; 0 lets the encoder choose.
    int bitrateKbps = 0;

    /// MP3 only: a LAME VBR level, 0 (best) to 9, in place of bitrateKbps.
    std::optional<int> vbrQuality;

    /// Unset lets the bit depth decide (defaultOfflineRenderDither).
    std::optional<OfflineRenderDither> dither;

    double sampleRate = 44100.0;
    int blockSize = 512;
    bool shouldNormalise = false;
    float normaliseToLevelDb = 0.0f;
    bool useMasterPlugins = true;
    bool usePlugins = true;

    /// False renders a track's instruments without the effects after them.
    bool useTrackEffects = true;

    bool realTimeRender = false;
    BeatRange range;

    /// Whether this file is intended as a one-shot rather than a loop.
    std::optional<bool> oneShot;

    /// Rendered past the range's end, for reverb and delay tails; none by default.
    /// Unset renders the longest tail the rendered devices declare.
    std::optional<double> tailSeconds = 0.0;

    /// Silence written ahead of the range.
    double leadInSeconds = 0.0;

    std::vector<TrackId> trackIds;
    std::vector<TrackId> excludedTrackIds;
    std::vector<ClipId> clipIds;

    /// The track a freeze renders: up to its fader, unmuted, with no track soloed.
    TrackId freezeTrackId = INVALID_TRACK_ID;

    /// The track a stem renders: its output alone, faders kept, with no track soloed (#54).
    /// trackIds holds it and its stemSources().
    TrackId stemTrackId = INVALID_TRACK_ID;
};

struct OfflineRenderResult {
    bool success = false;
    juce::String error;
};

struct MasterCaptureRequest {
    juce::File destination;
    OfflineRenderFormat format = OfflineRenderFormat::Wav;
    int bitDepth = 24;
    bool overwriteExisting = false;
};

enum class MasterCaptureStartStatus { Started, Unsupported, Busy, Unavailable, Failed };

struct MasterCaptureResult {
    bool success = false;
    juce::String error;
};

/** @brief What capturing the master's recent audio left on the timeline (#2311). */
struct RecentCaptureResult {
    bool success = false;
    juce::String error;
    TrackId trackId = INVALID_TRACK_ID;  ///< the audio, when there is any
    ClipId clipId = INVALID_CLIP_ID;
    TrackId midiTrackId = INVALID_TRACK_ID;  ///< the notes, when there are any
    ClipId midiClipId = INVALID_CLIP_ID;
    double startBeat = 0.0;
    double lengthBeats = 0.0;
    juce::String filePath;

    static RecentCaptureResult failed(juce::String why) {
        RecentCaptureResult result;
        result.error = std::move(why);
        return result;
    }
};

/** @brief The recent-audio buffer as the transport's memory meter shows it (#2311). */
struct RecentCaptureMeter {
    bool enabled = false;          ///< the buffer is there to read
    bool capturing = false;        ///< what is played is going into it
    double sampleRate = 0.0;       ///< what its frames are counted in
    bool available = false;        ///< a played pass is there to keep
    double recordedSeconds = 0.0;  ///< since the buffer started: it moves while it records
    double keepSeconds = 0.0;      ///< how much KEEP would take now
    double capacitySeconds = 0.0;
    float passFrom = 0.0f;  ///< what KEEP would take, as fractions of the buffer
    float passTo = 0.0f;
    std::vector<float> peaks;  ///< oldest first

    /// The window the fractions are of: frames up to this one, this many of them.
    std::int64_t windowEndFrame = 0;
    std::int64_t windowFrames = 0;

    /// Notes played on MIDI devices, as fractions of the window; asked for separately.
    struct Note {
        float from = 0.0f;
        float to = 0.0f;
        int note = 0;
        float velocity = 0.0f;
    };
    std::vector<Note> notes;
};

/** @brief The finished passes the recent-audio buffer still holds whole, for measuring (#3487). */
struct RecentPasses {
    struct Pass {
        std::int64_t first = 0;  ///< frames of the buffer, half open
        std::int64_t end = 0;
        double startBeat = 0.0;
        double endBeat = 0.0;
        double clock = 0.0;  ///< where it began on the block clock, as MeasureTap names it
    };
    double sampleRate = 0.0;
    std::int64_t writtenFrames = 0;  ///< frames written so far
    std::vector<Pass> passes;        ///< oldest first, at most two
};

struct MasterCaptureState {
    bool supported = false;
    bool active = false;
    bool failed = false;
};

class OfflineRenderTask {
  public:
    virtual ~OfflineRenderTask() = default;
    virtual OfflineRenderResult run(const std::function<bool()>& shouldCancel,
                                    const std::function<void(float)>& onProgress) = 0;
    OfflineRenderResult run() {
        return run({}, {});
    }
};

/**
 * Owns transport, playback-context, and plugin preparation for one logical
 * offline-render run. Multi-pass consumers create all their tasks from the
 * same session so state is restored only after the final pass.
 */
class OfflineRenderSession {
  public:
    virtual ~OfflineRenderSession() = default;
    virtual std::unique_ptr<OfflineRenderTask> createTask(const OfflineRenderRequest& request) = 0;
};

struct AudioEngineOptions {
    bool headless = false;
};

/**
 * @brief Abstract audio engine interface
 *
 * This provides a clean abstraction over the actual audio engine implementation.
 * MagdaAudioEngine implements this using the native engine.
 *
 * Also inherits from AudioEngineListener so the TimelineController can notify
 * the audio engine of state changes via the observer pattern.
 */
class AudioEngine : public AudioEngineListener {
  public:
    ~AudioEngine() override = default;

    /// Rendering engine name for the about box.
    virtual juce::String engineName() const {
        return "magda::engine";
    }

    // ===== Lifecycle =====
    virtual bool initialize() = 0;
    virtual void shutdown() = 0;
    virtual bool hasActiveEdit() const = 0;
    virtual BeatDuration getEditLengthBeats() const = 0;
    virtual juce::File getEditFile() const = 0;

    // ===== Transport =====
    virtual void play() = 0;
    virtual void stop() = 0;
    virtual void pause() = 0;
    virtual void record() = 0;
    virtual void locate(double positionSeconds) = 0;
    virtual double getCurrentPosition() const = 0;
    virtual bool isPlaying() const = 0;
    virtual bool isRecording() const = 0;

    /** Returns the looped playhead within the active session clip, in clip-elapsed beats.
        Returns -1.0 if no session clips are playing. Tracks the most recently launched clip. */
    virtual double getSessionPlayheadBeats() const = 0;

    /** Returns the clip ID the session playhead currently tracks, or INVALID_CLIP_ID. */
    virtual ClipId getSessionPlayheadClipId() const = 0;

    /** Returns per-clip playheads for all active session clips, in clip-elapsed beats. */
    virtual std::unordered_map<ClipId, double> getActiveClipPlayheadBeats() const = 0;

    /** Returns the play state of a session clip (Stopped/Queued/Playing). */
    virtual SessionClipPlayState getSessionClipPlayState(ClipId clipId) const = 0;

    /** Schedule a quantized stop for the active clip on a track (empty slot in scene). */
    virtual void stopSessionTrack(TrackId trackId) = 0;

    /** True while a quantized stop on this track is in flight (between
        `stopSessionTrack` and the LaunchHandle reporting Stopped). The UI
        uses this to blink the empty-slot stop affordance. */
    virtual bool isSessionTrackStopPending(TrackId trackId) const = 0;

    /** Latest transport position (seconds) sampled by the audio thread.
        Returns -1.0 if the audio thread has not run yet. Used by
        beat-aligned visuals (beat indicator, etc.) so they stay phase-locked
        with audio rather than drifting at the message-thread sampling rate. */
    virtual double getAudioThreadTransportSeconds() const = 0;

    /** Stop all session clips, clear active state, revert to arrangement. */
    virtual void deactivateAllSessionClips() = 0;

    /** Launch scene @p sceneIndex across @p trackIds: each track's slot, or a
        stop for a track whose slot is empty.

        One call rather than a loop of launches, because a scene is one event:
        the native engine puts every slot of it on the audio thread together,
        and slots launched one at a time can land on two sides of a boundary
        (#2552). */
    virtual void launchSessionScene(const std::vector<TrackId>& trackIds, int sceneIndex) = 0;

    /** Mark an empty session slot as the target for recording. */
    virtual void armSessionSlotRecording(TrackId /*trackId*/, int /*sceneIndex*/) {}

    /** Begin any armed session slot recordings. */
    virtual void beginArmedSessionSlotRecordings() {}

    /** True if the given empty session slot is armed as a recording target. */
    virtual bool isSessionSlotRecordArmed(TrackId /*trackId*/, int /*sceneIndex*/) const {
        return false;
    }

    /** True while the given session slot is actively recording. */
    virtual bool isSessionSlotRecording(TrackId /*trackId*/, int /*sceneIndex*/) const {
        return false;
    }

    /** Recording features implemented by this engine. */
    virtual SessionRecordingCapabilities sessionRecordingCapabilities() const {
        return {};
    }

    /** Stop one slot take, committing it when requested. */
    virtual bool stopSessionSlotRecording(TrackId /*trackId*/, bool /*commit*/) {
        return false;
    }

    // ===== Tempo =====
    virtual void setTempo(double bpm) = 0;
    virtual double getTempo() const = 0;
    virtual void setTimeSignature(int numerator, int denominator) = 0;
    virtual void getTimeSignature(int& numerator, int& denominator) const = 0;
    /** Whether tempo automation drives the tempo; off plays the project tempo flat. */
    virtual void setTempoLaneFollowed(bool /*followed*/) {}
    /** Follow an external session's phase (#3188); null stops. Returns once it is let go of. */
    virtual void setPhaseSource(PhaseSource* /*source*/) {}
    /** Whether a start is held for the phase source's downbeat. */
    virtual bool isWaitingForPhase() const {
        return false;
    }

    /** Position-aware beats<->seconds facade backed by the engine's tempo
        sequence (the single source of truth). */
    virtual const TempoMap* tempoMap() const = 0;

    // ===== Loop =====
    virtual void setLooping(bool enabled) = 0;
    virtual void setLoopRegionBeats(BeatRange range) = 0;
    virtual bool isLooping() const = 0;
    virtual BeatRange getLoopRegionBeats() const = 0;

    // ===== Metronome =====
    virtual void setMetronomeEnabled(bool enabled) = 0;
    virtual bool isMetronomeEnabled() const = 0;

    // Count-in / pre-roll (0=none, 1=1bar, 2=2bars, 3=2beats, 4=1beat)
    virtual void setCountInMode(int mode) = 0;
    virtual int getCountInMode() const = 0;

    // ===== Trigger State (for transport-synced devices) =====
    virtual void updateTriggerState() = 0;

    // ===== Session State Events (audio thread → message thread) =====
    virtual void processSessionStateEvents() = 0;

    /** @brief The audio interface: what the routing menus read and Audio Settings drives. */
    virtual AudioIOControl* getAudioIO() = 0;

    // ===== Startup hooks =====
    //
    // What the application asks of an engine while it is coming up. On the
    // interface rather than on one implementation's public fields, because the
    // app owns the startup sequence and must not have to know which engine it
    // was given -- naming a concrete type there is what made the choice
    // unreachable from the running app (#2551).

    /** Fires the first time MIDI devices become available, and on subsequent
        device-list changes. Work needing MIDI output ports open waits for this:
        a SysEx send issued before JUCE opens the port is dropped. */
    virtual void setMidiDevicesReadyCallback(std::function<void()> callback) = 0;

    // ===== Audio Management =====
    /// Track and master meters and MIDI activity, from an engine-neutral
    /// object the engine feeds (#2579).
    virtual TrackMeters& meters() = 0;
    virtual const TrackMeters& meters() const = 0;

    /// Per-slot device and rack meters, from the same kind of neutral object
    /// as the track meters above (#2570).
    virtual DeviceMeters& deviceMeters() = 0;
    virtual const DeviceMeters& deviceMeters() const = 0;

    /**
     * @brief The MAGDA device rendering at @p devicePath, or null (#2585).
     *
     * What a faceplate reads its telemetry off: the oscilloscope's ring, the
     * sequencer's playing step, a compiled device's own DSP figures. The
     * instance is the one filling those, so it comes from the plan's device and
     * never from a parallel instance nothing renders.
     *
     * Held open for as long as the handle lives, so a UI reading a ring cannot
     * be left on an instance a rebuild freed. Message thread. Null for a path
     * nothing renders yet, and for a device that is not one of MAGDA's own.
     */
    virtual std::shared_ptr<daw::audio::MagdaDevice> renderedDevice(
        const ChainNodePath& /*devicePath*/) const {
        return {};
    }

    /// Moves whenever what renderedDevice() answers may have changed, so a UI holding an
    /// answer knows when to ask again. Message thread.
    virtual std::uint64_t publishCount() const {
        return 0;
    }

    /// The live plan's render-ahead misses and discards (#1898), from zero at each publish.
    /// Message thread; nullopt for an engine without render-ahead.
    struct RenderAheadCounters {
        int misses = 0;
        std::uint64_t discards = 0;
    };
    virtual std::optional<RenderAheadCounters> renderAheadCounters() const {
        return std::nullopt;
    }

    /// Blocks a hosted plugin was skipped because it was suspended or held by the control side
    /// (#3702), counted since launch. Nullopt for an engine that does not count them.
    virtual std::optional<std::uint64_t> skippedPluginBlocks() const {
        return std::nullopt;
    }

    /**
     * @brief Every parameter the plugin at @p devicePath reports (#2629).
     *
     * Message thread. Empty for a path this engine holds no instance for.
     */
    virtual HostParameters describeDeviceParameters(const ChainNodePath& /*devicePath*/) const {
        return {};
    }

    /// What the plugin last reported for this parameter, if anything. A value
    /// the document holds nothing for still has to be drawable.
    virtual std::optional<float> observedParameter(const ChainNodePath& /*devicePath*/,
                                                   int /*paramIndex*/) const {
        return std::nullopt;
    }

    /// @p trackId's post-fader measurement tap, created on first ask; null where this engine
    /// has none (#1388).
    virtual daw::audio::TrackMeasurementTap* ensureTrackMeasurementTap(TrackId /*trackId*/) {
        return nullptr;
    }
    virtual daw::audio::TrackMeasurementTap* trackMeasurementTap(TrackId /*trackId*/) const {
        return nullptr;
    }
    virtual void removeTrackMeasurementTap(TrackId /*trackId*/) {}

    /// The latency the instance at @p devicePath reports, in seconds; zero when this engine
    /// holds none or cannot say.
    virtual double deviceLatencySeconds(const ChainNodePath& /*devicePath*/) const {
        return 0.0;
    }

    /// Each track's and device's render time so far (#3357); null when this engine keeps none.
    virtual const engine::RenderLoad* renderLoad() const {
        return nullptr;
    }

    /// Whether an edit to this parameter was accepted and has not completed.
    /// Its completion publishes a reading of its own.
    virtual bool hostedEditPending(const ChainNodePath& /*devicePath*/, int /*paramIndex*/) const {
        return false;
    }

    /**
     * @brief Deliver a one-off @p normalised position to a hosted parameter.
     *
     * The plugin owns its ordinary parameters, so this is a command to it
     * rather than a document edit: it needs no DeviceInfo entry, no table
     * entry and no plan rebuild
     * (docs/specs/hosted-plugin-parameter-control.md). Message thread.
     *
     * An engine that cannot deliver says so in the receipt, which is what
     * keeps a knob from silently doing nothing.
     */
    /// @p completed says whether the adapter took the write and what the
    /// parameter read after it, on the message thread and later than this returns.
    virtual EditReceipt editHostedParameter(
        const ChainNodePath& /*devicePath*/, int /*paramIndex*/, float normalised,
        EditOrigin /*origin*/, std::function<void(EditCompletion)> /*completed*/ = {}) {
        return {.status = EditStatus::Unavailable, .requested = normalised};
    }

    // ===== The plugins' own windows (#2580) =====
    //
    // The editor belongs to the instance that renders, so the same split as the
    // state above. Message thread; each answers whether the window is showing
    // afterwards, which is what the slot draws.

    /// Plugin programs and preset files belong to the instance that renders.
    virtual std::optional<PluginPrograms> getPluginPrograms(const ChainNodePath&) {
        return std::nullopt;
    }
    virtual bool setPluginCurrentProgram(const ChainNodePath&, int) {
        return false;
    }
    virtual bool loadPluginPresetFile(const ChainNodePath&, const juce::File&) {
        return false;
    }
    virtual bool savePluginPresetFile(const ChainNodePath&, const juce::File&) {
        return false;
    }

    virtual bool showDeviceEditor(const ChainNodePath& devicePath) = 0;
    virtual bool hideDeviceEditor(const ChainNodePath& devicePath) = 0;
    virtual bool toggleDeviceEditor(const ChainNodePath& devicePath) = 0;
    virtual bool isDeviceEditorOpen(const ChainNodePath& devicePath) const = 0;

    // ===== Application Services =====
    virtual MagdaApi& getMagdaApi() = 0;
    virtual InsertRenderCapture* getInsertRenderCapture() = 0;

    // ===== Offline Rendering =====
    /// Null while recording, since a session ends a take (#3781).
    virtual std::unique_ptr<OfflineRenderSession> createOfflineRenderSession(
        bool resumePlaybackWhenFinished) = 0;

    virtual MasterCaptureStartStatus startMasterCapture(const MasterCaptureRequest&) {
        return MasterCaptureStartStatus::Unsupported;
    }
    virtual MasterCaptureResult stopMasterCapture() {
        return {false, "Master capture is unsupported"};
    }
    virtual void cancelMasterCapture() {}

    /// The last @p bars bars the master played, on a new track where they were heard (#2311).
    virtual RecentCaptureResult captureRecentMaster(int /*bars*/) {
        return RecentCaptureResult::failed("Capturing recent audio is unsupported");
    }
    virtual RecentCaptureMeter recentCaptureMeter(int /*slices*/, int /*bars*/,
                                                  bool /*withNotes*/ = false) const {
        return {};
    }
    /// Frames @p first to @p end of the buffer in @p slices peaks, for a zoomed view (#3053).
    virtual std::vector<float> recentPeaks(std::int64_t /*first*/, std::int64_t /*end*/,
                                           int /*slices*/) const {
        return {};
    }
    /// The passes the buffer holds that the transport has finished playing.
    virtual RecentPasses recentPasses() const {
        return {};
    }
    /// The buffer's audio from @p first, for previewing it; false when it has gone.
    virtual bool readRecent(std::int64_t /*first*/, std::int64_t /*frames*/,
                            juce::AudioBuffer<float>& /*out*/) const {
        return false;
    }
    /// Frames @p first to @p end of the buffer onto the timeline: audio, notes or both (#3053).
    virtual RecentCaptureResult importRecent(std::int64_t /*first*/, std::int64_t /*end*/,
                                             bool /*audio*/, bool /*midi*/) {
        return RecentCaptureResult::failed("Capturing recent audio is unsupported");
    }
    virtual MasterCaptureState masterCaptureState() const {
        return {};
    }

    /**
     * @brief Freeze or unfreeze @p trackId. Message thread.
     *
     * A freeze renders the track before its flag flips, modally with progress,
     * and leaves it unfrozen when there is nothing to render or the render fails.
     */
    virtual void setTrackFrozen(TrackId trackId, bool frozen) = 0;

    /** @brief The render that freezes a track, or why there is none. */
    struct TrackFreezePlan {
        std::shared_ptr<OfflineRenderRequest> request;
        juce::String refusal;
    };

    /**
     * @brief What freezing @p trackId renders, for a caller that runs the render itself.
     *
     * Message thread. The default refuses: an engine that freezes only through
     * setTrackFrozen offers no plan.
     */
    virtual TrackFreezePlan planTrackFreeze(TrackId /*trackId*/) {
        return {.request = nullptr, .refusal = "this engine does not plan freezes"};
    }

    /**
     * @brief Play @p file into the master chain in place of every track (#3081). Message thread.
     *
     * The file is the mix taken before the master chain; the master chain, fader and meter run on
     * it live. Nothing is saved with the project. False when the engine cannot, or the file does
     * not resolve. @p gainEnvelope shapes the file's level before the chain, in its seconds
     * (#3593).
     */
    virtual bool setMasterInputSource(const juce::File& /*file*/,
                                      const ClipGainEnvelope& /*gainEnvelope*/ = {}) {
        return false;
    }

    /** @brief Replaces the playing master input's envelope; false when none plays. */
    virtual bool setMasterInputGainEnvelope(const ClipGainEnvelope& /*gainEnvelope*/) {
        return false;
    }

    /** @brief Back to the tracks, at the current position. */
    virtual void clearMasterInputSource() {}
    virtual bool hasMasterInputSource() const {
        return false;
    }

    /**
     * @brief Play @p file in audition @p slot, beside the master path (#3081). Message thread.
     *
     * It skips the master chain and fader, plays at @p gainDecibels from @p offsetBeats, and is
     * latency-aligned with the master. Nothing is saved with the project. False when the engine
     * cannot, the slot is past the eighth, or the file does not resolve.
     */
    virtual bool setAuditionSource(int /*slot*/, const juce::File& /*file*/, float /*gainDecibels*/,
                                   double /*offsetBeats*/) {
        return false;
    }
    virtual void clearAuditionSource(int /*slot*/) {}

    /// Hear audition @p slot in place of the master path, crossfaded; -1 hears the master.
    virtual void hearAuditionSource(int /*slot*/) {}

    /** @brief Take a finished freeze render as what @p trackId plays, and mark it frozen. */
    virtual void adoptTrackFreeze(TrackId /*trackId*/, const OfflineRenderRequest& /*request*/) {}

    // ===== MIDI Preview =====
    /**
     * @brief Preview a MIDI note on a track (for keyboard audition)
     * @param track_id Track ID to send note to
     * @param noteNumber MIDI note number (0-127)
     * @param velocity Velocity (0-127), 0 for note-off
     * @param isNoteOn True for note-on, false for note-off
     * @param rackChannel Channel of the track's multichannel rack it plays, 0 for the live one
     */
    virtual void previewNoteOnTrack(const std::string& track_id, int noteNumber, int velocity,
                                    bool isNoteOn, int rackChannel) = 0;
    /** @brief Send @p message to a track's instruments, as an on-screen keyboard does. */
    virtual void audition(TrackId /*trackId*/, const juce::MidiMessage& /*message*/) {}

    // ===== Recording Preview =====
    /**
     * @brief Get active recording previews for real-time MIDI note display
     * Returns transient preview data that exists only during recording.
     * No ClipManager clips are involved — this is paint-only overlay data.
     */
    virtual const std::unordered_map<TrackId, RecordingPreview>& getRecordingPreviews() const {
        static const std::unordered_map<TrackId, RecordingPreview> empty;
        return empty;
    }
};

/** Construct the production audio-engine backend without exposing its concrete type. */
std::unique_ptr<AudioEngine> createDefaultAudioEngine(AudioEngineOptions options = {});

}  // namespace magda
