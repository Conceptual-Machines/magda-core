// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <cstdint>
#include <functional>
#include <magda/sdk/tap/LevelTap.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../audio/DeviceMeters.hpp"
#include "../../core/ChainNodePath.hpp"
#include "../../core/ClipGainEnvelope.hpp"
#include "../../core/ClipTypes.hpp"
#include "../../core/HostedParameterEdit.hpp"
#include "../../core/TypeIds.hpp"

namespace juce {
class AudioDeviceManager;
class AudioPluginFormatManager;
class KnownPluginList;
class MidiMessage;
class String;
}  // namespace juce

namespace magda::engine {
class RenderLoad;
}

namespace magda {
class CallbackLoad;
class XrunLog;
class PhaseSource;
class InsertRenderCapture;
class OfflineRenderSession;
class TempoMap;
struct RecordingPreview;
struct HostParameters;
struct PluginPrograms;
struct OfflineRenderRequest;
struct MasterCaptureRequest;
struct MasterCaptureResult;
struct RecentCaptureResult;
struct RecentCaptureMeter;
struct RecentPasses;
struct MasterCaptureState;
enum class MasterCaptureStartStatus;
}  // namespace magda

namespace magda::daw::audio {
class MagdaDevice;
class TrackMeasurementTap;
}  // namespace magda::daw::audio

/**
 * @file EngineHost.hpp
 * @brief The app's end of magda::engine: a device callback and a publisher.
 *
 * Everything the engine can do it has so far done offline, driven by a harness
 * (#2551). This is the first thing to drive it from an audio device: it owns an
 * EngineSession, renders it from the callback, and republishes the project
 * whenever the model moves.
 *
 * The engine's own types stay out of this header on purpose. MagdaAudioEngine
 * is compiled into magda_daw, which does not see magda_engine's includes; what
 * crosses that line is one pointer.
 *
 * Threading: everything but the callback runs on the message thread, which is
 * the session's one publishing thread. Model edits are coalesced through an
 * async update rather than published where they are noticed, so a drag that
 * fires a hundred property changes publishes once.
 */

namespace magda::daw::engine_host {

class EngineHost {
  public:
    struct HardwareChannelCatalog {
        juce::BigInteger enabledChannels;
        std::map<int, juce::String> namesByChannel;
        /// Channels ticked singly, which no input pair takes. Outputs ignore it.
        juce::BigInteger monoChannels = {};
    };
    using HardwareChannelProvider = std::function<HardwareChannelCatalog()>;

    static std::vector<double> detectSourceTransients(const juce::String& path, float sensitivity);

    EngineHost();
    ~EngineHost();

    EngineHost(const EngineHost&) = delete;
    EngineHost& operator=(const EngineHost&) = delete;

    /**
     * @brief Render into @p devices, and follow the model from here on.
     *
     * The device decides the sample rate and block size, so the session behind
     * this is built on the first callback rather than here: until then the
     * output is silence and the cursor stands still, which is what a session
     * with no plan renders anyway (EngineSession::process). Each callback's time goes to
     * @p load when one is given, and each xrun with the callbacks before it to @p xruns.
     */
    void start(juce::AudioDeviceManager& devices, CallbackLoad* load = nullptr,
               XrunLog* xruns = nullptr);

    /**
     * @brief Where external plugins are found and what can open them (#2566).
     *
     * Both are the app's, which owns the scan; the engine has no catalog of
     * its own for a plugin that is a file on a machine rather than a class this
     * build contains. Before @ref start, or the first publish goes without
     * them.
     */
    void setPluginServices(juce::AudioPluginFormatManager& formats,
                           const juce::KnownPluginList& knownPlugins);

    /// Render the deterministic side of the mix @p milliseconds ahead of the device, in whole
    /// blocks (#1898), or nothing ahead for zero. A change remakes the session once nothing
    /// plays or records.
    void setRenderAhead(int milliseconds);

    /// How much of the master the capture ring keeps (#2311), or none to switch it off. A
    /// change remakes the session once nothing plays or records, like render-ahead.
    void setCaptureSeconds(int seconds);
    /// Whether what is played goes into the capture ring. Off keeps what it holds, readable and
    /// importable, with no session rebuild. Message thread.
    void setCaptureWriting(bool writing);
    /// A ring is there to read, whether or not it is being written.
    bool hasCaptureHistory() const;

    /// Where the history past the ring goes on disk (#3052); none is the system's temp
    /// folder. A change starts a new history, as setCaptureSeconds does.
    void setCaptureFolder(const juce::File& folder);

    /**
     * @brief Play @p file into the master chain in place of every track (#3081). Message thread.
     *
     * The file is the mix up to the master's input; beat zero of it is beat zero of the song.
     * @p gainEnvelope shapes its level before the master chain, in the file's seconds (#3593).
     * False, and nothing changes, when the file does not resolve.
     */
    bool setMasterInput(const juce::File& file, const ClipGainEnvelope& gainEnvelope = {});

    /** @brief Replaces the playing master input's envelope without a plan rebuild. Message thread.
     */
    bool setMasterInputGainEnvelope(const ClipGainEnvelope& gainEnvelope);

    /** @brief Back to the tracks, at the current position. Message thread. */
    void clearMasterInput();
    bool hasMasterInput() const;

    /**
     * @brief Play @p file in @p slot beside the master path, from @p offsetBeats (#3081).
     *
     * It skips the master chain and fader and plays at @p gainDecibels. False, and nothing
     * changes, when the slot is past kMaxAuditionSources or the file does not resolve.
     */
    bool setAuditionSource(std::size_t slot, const juce::File& file, float gainDecibels,
                           double offsetBeats);
    void clearAuditionSource(std::size_t slot);

    /// Hear @p slot in place of the master path, or the master for none. Message thread.
    void hearAuditionSource(std::optional<std::size_t> slot);

    /// Supply the wave-device names behind persisted output routes.
    void setHardwareOutputProvider(HardwareChannelProvider provider);

    /// Re-read output enablement and names after the device catalog changes.
    void refreshHardwareOutputs();

    /// Supply the wave-device names behind persisted input routes (#2553).
    void setHardwareInputProvider(HardwareChannelProvider provider);

    /// Re-read input enablement and names after the device catalog changes.
    void refreshHardwareInputs();

    /**
     * @brief Where the levels this renders go (#2570).
     *
     * On the message thread at meter rate, per track and for the master, with
     * the levels since the last call. Set before @ref start; without one nothing
     * reads the taps, which costs only the meters.
     */
    using MeterSink = std::function<void(TrackId trackId, const engine::LevelTap::Levels& levels)>;
    void meterInto(MeterSink sink);

    /// Where the level of what is heard goes (#3081), with whether an output select is compiled
    /// to measure it. Same rate and thread as @ref meterInto.
    using OutputMeterSink =
        std::function<void(bool measured, const engine::LevelTap::Levels& levels)>;
    void meterOutputInto(OutputMeterSink sink);

    /**
     * @brief Where the per-slot device levels go (#2570).
     *
     * The same rate and thread as @ref meterInto, addressed by the device's
     * path because that is what the chain UI draws a slot under. A slot with
     * nothing rendering behind it -- a bypassed device, a plugin still
     * loading -- is reported as silence rather than left holding its last
     * peak.
     *
     * The store itself rather than a sink, unlike @ref meterInto: nothing
     * translates a level on the way, and this is the side that hears the
     * project boundary the store has to be emptied at -- device ids restart
     * at 1 in the next project, so a slot that has not rendered yet would
     * otherwise read what the last project left under its address.
     *
     * @p devices outlives this host.
     */
    void meterDevicesInto(DeviceMeters& devices);

    /// Take the callback back off the device and stop following the model.
    /// Safe to call twice, and called by the destructor.
    void stop();

    /**
     * @brief Drop everything built for the project that is going (#2572).
     *
     * Track and device ids restart at 1 in the next project, so what the store
     * holds and what the meters last read belong to devices that are gone.
     * Called when ProjectManager declares the teardown, while the outgoing
     * project is still the model.
     */
    void forgetProject();

    /// How many times the model has asked this to republish. A count that
    /// stops moving under an edit is one nothing here is listening for.
    std::uint64_t publishRequests() const;

    /// Whether every change asked for is published and the callback renders it.
    /// What a test waits on after an edit or a device restart.
    bool isSettled() const;

    /// External plugins still opening and patches still compiling. Their ops pass audio through
    /// until each arrives.
    std::size_t pluginsLoading() const;

    /**
     * @brief Compile the patches devices hold on a worker from here on, instead of on the message
     *        thread as each device is built.
     *
     * A device shows as loading and makes no sound until its patch is ready. An offline render
     * waits for every patch before it starts. @p runJob replaces the worker, for tests.
     */
    void compilePatchesInBackground(std::function<void(std::function<void()>)> runJob = {});

    /// The published plan's output latency, in samples. On the message thread.
    int latencySamples() const;

    /// Each track's and device's render time so far, on both render threads (#3357).
    const engine::RenderLoad& renderLoad() const;

    // ===== Live MIDI (#2579) =====
    //
    // Both queue one message for the next callback, from the message thread or
    // from a MIDI callback thread. Never from the audio thread.

    /// A note played at @p trackId itself: the piano roll, the chord panel and
    /// the drum pads, which preview whatever the track is monitoring.
    void audition(TrackId trackId, const juce::MidiMessage& message);

    /// A message from @p deviceId, for whichever tracks are routed to it.
    void pushMidi(const juce::String& deviceId, const juce::MidiMessage& message);

    /// Name a device the system's MIDI list does not hold -- the QWERTY
    /// keyboard -- so a track routed to "all" is bound to it at the next
    /// publish and stays bound to it. Message thread.
    void registerVirtualMidiSource(const juce::String& deviceId);

    /// Rebind "all" routes after the inputs Audio Settings has active changed. Message thread.
    void refreshMidiInputs();

    // ===== Plugin state =====
    //
    // All three run on the message thread and return once the plugin has been
    // read or written, because a save writes the file immediately after.

    /** @brief Read every external plugin this renders, and what playing moved in MAGDA's own
     *         devices, back into the model. */
    void captureExternalPluginStates();

    /**
     * @brief Read the plugin at @p devicePath, plus any on its pads.
     *
     * Callers use this before copying, removing or snapshotting one slot.
     * Pass a Drum Grid's own path to reach its pads: pad plugins have no
     * path of their own (#2207).
     */
    void captureExternalPluginStateAt(const ChainNodePath& devicePath);

    /**
     * @brief Write the model's state for @p devicePath into the plugin (#2573).
     *
     * The model is then updated from the plugin, because a state chunk can
     * change parameters the model's array does not list.
     */
    void applyExternalPluginStateAt(const ChainNodePath& devicePath);

    /**
     * @brief The plugin's own text for a parameter value (#2600).
     *
     * @p paramIndex is the plan slot, which is what ParameterInfo carries.
     * @p normalised is the position the plugin takes. Empty for a device this
     * is not rendering, and for a parameter it does not have -- which is the
     * caller's signal to format from the range instead.
     *
     * Message thread, and synchronous: a value's text is read inside a paint.
     * See EngineExternalDevice::parameterText() for why this one operation
     * does not go through the control plane.
     */
    juce::String formatDeviceParameter(const ChainNodePath& devicePath, int paramIndex,
                                       float normalised) const;

    /** @brief The normalised value the plugin reads from @p text; same terms as above (#3631). */
    std::optional<float> parseDeviceParameter(const ChainNodePath& devicePath, int paramIndex,
                                              const juce::String& text) const;

    /** @brief The latency the device at @p devicePath declares, in seconds. Message thread. */
    double deviceLatencySeconds(const ChainNodePath& devicePath) const;

    /** @brief Every parameter the plugin at @p devicePath reports (#2629). */
    HostParameters describeDeviceParameters(const ChainNodePath& devicePath) const;

    /**
     * @brief The MAGDA device the plan renders at @p devicePath, or null (#2585).
     *
     * What a faceplate reads its telemetry off. Held open by the store's own
     * lease, so a UI reading a ring is still holding the instance a rebuild
     * has taken out of the plan.
     *
     * Message thread, and synchronous: a ring is read inside a repaint. It is
     * a query -- nothing is suspended and nothing moves -- which is why it does
     * not go through the control plane, the same exemption formatDeviceParameter
     * has.
     */
    std::shared_ptr<audio::MagdaDevice> renderedDevice(const ChainNodePath& devicePath) const;

    /// Moves whenever what renderedDevice() answers may have changed: every publish, and a
    /// project closing. Message thread.
    std::uint64_t publishCount() const;

    /// The live session's render-ahead misses and discards; zeros without one. Message thread.
    std::pair<int, std::uint64_t> renderAheadCounters() const;

    /// Blocks hosted plugins skipped since launch, every instance included (#3702).
    std::uint64_t skippedPluginBlocks() const;

    /// @brief Rewrites every parameter of the MAGDA device at @p devicePath on its next block.
    /// For a state restored onto the rendered instance, which resets its parameters.
    void invalidateParameterWritesAt(const ChainNodePath& devicePath) const;

    /**
     * @brief What the plugin last reported for @p paramIndex, if anything.
     *
     * The runtime value of a parameter the document holds nothing for, which
     * is every ordinary parameter of a hosted plugin.
     */
    std::optional<float> observedParameter(const ChainNodePath& devicePath, int paramIndex) const;

    /// Whether an edit to this parameter was accepted and has not completed.
    bool hostedEditPending(const ChainNodePath& devicePath, int paramIndex) const;

    /**
     * @brief Deliver a one-off @p normalised position to a hosted parameter.
     *
     * The ordinary edit of a parameter the plugin owns
     * (docs/specs/hosted-plugin-parameter-control.md): it changes no document
     * state, adds no table entry and rebuilds no plan. Accepted from the
     * message thread and delivered on the control executor, so a device with
     * no render op takes it like any other.
     */
    EditReceipt editHostedParameter(const ChainNodePath& devicePath, int paramIndex,
                                    float normalised, EditOrigin origin,
                                    std::function<void(EditCompletion)> completed = {});

    // ===== The plugins' own windows (#2580) =====
    //
    // Message thread, each answering what the window is afterwards, which is
    // what the slot draws. False for a device this is not rendering.

    std::optional<PluginPrograms> getPluginPrograms(const ChainNodePath& devicePath);
    bool setPluginCurrentProgram(const ChainNodePath& devicePath, int programIndex);
    bool loadPluginPresetFile(const ChainNodePath& devicePath, const juce::File& file);
    bool savePluginPresetFile(const ChainNodePath& devicePath, const juce::File& file);

    bool showDeviceEditor(const ChainNodePath& devicePath);
    bool hideDeviceEditor(const ChainNodePath& devicePath);
    bool toggleDeviceEditor(const ChainNodePath& devicePath);
    bool isDeviceEditorOpen(const ChainNodePath& devicePath);

    // ===== Transport =====
    //
    // Play, stop and locate are a request the clock applies once, so each of
    // these publishes a transport rather than reaching into the audio thread.

    void play();
    void stopPlaying();
    void locateSeconds(double seconds);
    void locateBeat(double beat);
    bool isPlaying() const;

    /**
     * @brief Begin Arrangement input takes and Session performance capture.
     *
     * Locates first when playback is stopped, then starts the transport. While
     * rolling, begins at the current cursor. Session clips need no armed input.
     * False means neither an eligible input nor Session material was available.
     */
    bool startMidiRecording(double positionBeat);
    bool startPunchRecording(double positionBeat, std::optional<double> punchInBeat);

    /// Finish Arrangement takes and Session capture without stopping playback.
    void stopMidiRecording();

    /// Whether this host currently owns any Arrangement recording work.
    bool isRecording() const;

    /// Why Record would not start now, or empty when it would (#3632).
    juce::String recordingBlocker() const;

    void armSessionSlotRecording(TrackId trackId, int sceneIndex);
    void beginArmedSessionSlotRecordings();
    void beginArmedSessionSlotRecordings(double positionBeat);
    bool stopSessionSlotRecording(TrackId trackId, bool commit);
    bool isSessionSlotRecordArmed(TrackId trackId, int sceneIndex) const;
    bool isSessionSlotRecording(TrackId trackId, int sceneIndex) const;

    /** @brief Arrangement input passes as the record taps last published them. */
    const std::unordered_map<TrackId, RecordingPreview>& recordingPreviews();

    /// Where the cursor is. Readable from any thread; what a playhead is drawn
    /// from.
    double positionBeats() const;
    double positionSeconds() const;

    // ===== What the transport is published with =====

    void setTempo(double bpm);
    double tempo() const;
    /** @brief Whether the tempo lane's curve drives the map; off leaves the tempo flat. */
    void setTempoLaneFollowed(bool followed);

    /**
     * @brief Follow @p source's phase: a start waits for it and drift is nudged out (#3188).
     *
     * Null stops following. Message thread; returns once the audio thread has let go of the
     * previous source, so it can be destroyed.
     */
    void setPhaseSource(PhaseSource* source);
    /** @brief Whether a start is held for the phase source's downbeat. */
    bool isWaitingForPhase() const;
    void setTimeSignature(int numerator, int denominator);
    void getTimeSignature(int& numerator, int& denominator) const;
    void setLoop(bool enabled, double startBeat, double endBeat);
    /** @brief True once an audio thread here was left time-shared (#3380). */
    bool realtimeRefused() const;
    void setPunch(double startBeat, double endBeat, bool punchInEnabled, bool punchOutEnabled);
    struct PunchState {
        double startBeat = 0.0;
        double endBeat = 0.0;
        bool punchInEnabled = false;
        bool punchOutEnabled = false;
    };
    PunchState punch() const;
    void setMetronomeEnabled(bool enabled);
    bool isMetronomeEnabled() const;

    /** @brief Send MIDI clock to the outputs @p names names, now or once plugged in (#3190). */
    void setMidiClockOutputs(std::vector<juce::String> names);

    /**
     * @brief What Record rolls in for when it starts the transport, as the
     *        transport panel numbers it: 0 none, 1 one bar, 2 two bars, 3 two
     *        beats, 4 one beat. A plain play never counts in.
     */
    void setCountInMode(int mode);
    int countInMode() const;

    /** @brief The loop, as the one value the transport is published with. */
    struct LoopState {
        bool enabled = false;
        double startBeat = 0.0;
        double endBeat = 0.0;
    };
    LoopState loop() const;

    /**
     * @brief An offline render over this host's devices (#2555).
     *
     * The live callback is off and publishes are held until the session is
     * destroyed. Null while recording (#3781). Message thread.
     */
    std::unique_ptr<OfflineRenderSession> createOfflineRenderSession(
        bool resumePlaybackWhenFinished);

    MasterCaptureStartStatus startMasterCapture(const MasterCaptureRequest& request);
    MasterCaptureResult stopMasterCapture();
    RecentCaptureResult captureRecentMaster(int bars);
    /// The buffer in @p slices peaks, and what capturing @p bars bars would take now.
    RecentCaptureMeter recentCaptureMeter(int slices, int bars, bool withNotes = false) const;
    RecentCaptureResult importRecent(std::int64_t first, std::int64_t end, bool audio, bool midi);
    std::vector<float> recentPeaks(std::int64_t first, std::int64_t end, int slices) const;
    /// The finished passes the buffer still holds whole, oldest first (#3487). Message thread.
    RecentPasses recentPasses() const;
    /// @p trackId's post-fader measurement, per pass (#3502). Message thread.
    daw::audio::TrackMeasurementTap* ensureTrackMeasurementTap(TrackId trackId);
    daw::audio::TrackMeasurementTap* trackMeasurementTap(TrackId trackId) const;
    void removeTrackMeasurementTap(TrackId trackId);
    bool readRecent(std::int64_t first, std::int64_t frames, juce::AudioBuffer<float>& out) const;
    void cancelMasterCapture();
    MasterCaptureState masterCaptureState() const;

    /** @brief The live pass that records hardware inserts for a render (#2279). */
    InsertRenderCapture& insertCapture();

    /** @brief The render that freezes a track, or why there is none. */
    struct FreezePlan {
        std::shared_ptr<OfflineRenderRequest> request;
        juce::String refusal;
    };

    /** @brief What freezing @p trackId renders, at the device's rate (#2555). Message thread. */
    FreezePlan planFreeze(TrackId trackId) const;

    /// Take @p request's finished file as what its track plays once frozen.
    void adoptFreeze(const OfflineRenderRequest& request);

    /**
     * @brief Let go of the devices a freeze of @p trackId stops playing, at the next plan (#2067).
     *
     * Reads each plugin into the model first, and an unfreeze builds them again from it. Message
     * thread.
     */
    void unloadDevicesBakedInto(TrackId trackId);

    /// The tempo and signature above as the app's beats<->seconds facade.
    /// Never null, and valid until this host is destroyed.
    const magda::TempoMap* tempoMap() const;

    // ===== The session launcher (#2552) =====
    //
    // A launch is a request queued against the slot's handle at the beat it is
    // due on, and what a slot is doing is read back off the tap the block that
    // advanced it wrote. SlotLauncher.hpp is the whole of it; these forward.

    /** @brief Launch @p clipId's slot, at the clip's own quantization. */
    void launchClip(ClipId clipId);

    /** @brief Stop what @p clipId's track is playing, at the stopping clip's quantization. */
    void stopClip(ClipId clipId);

    /** @brief Scene @p sceneIndex across @p trackIds, launched on one beat. */
    void launchScene(const std::vector<TrackId>& trackIds, int sceneIndex);

    /** @brief Stop what @p trackId is playing, at the stopping clip's quantization. */
    void stopSessionTrack(TrackId trackId);

    /** @brief Stop every slot and return every track to its arrangement. */
    void stopAllSessionClips();

    /** @brief What @p clipId's slot is doing, as the last block left it. */
    SessionClipPlayState sessionClipPlayState(ClipId clipId) const;

    /** @brief Whether a quantized stop is in flight on @p trackId. */
    bool sessionTrackStopPending(TrackId trackId) const;

    /** @brief Where the session playhead is, in clip-elapsed beats, or -1.0. */
    double sessionPlayheadBeats() const;

    /** @brief The clip the session playhead follows, or INVALID_CLIP_ID. */
    ClipId sessionPlayheadClip() const;

    /** @brief Every sounding slot's playhead, in clip-elapsed beats. */
    std::unordered_map<ClipId, double> sessionPlayheads() const;

    /** @brief Turn what the taps say into the model's own state, once a frame. */
    void processSessionStateEvents();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace magda::daw::engine_host
