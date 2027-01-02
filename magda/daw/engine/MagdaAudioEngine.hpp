// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <map>
#include <memory>

#include "../audio/DeviceMeters.hpp"
#include "../audio/MidiBridge.hpp"
#include "../audio/TrackMeters.hpp"
#include "../audio/io/AudioIOService.hpp"
#include "../core/Config.hpp"
#include "AudioEngine.hpp"
#include "PluginService.hpp"

namespace magda::daw::engine_host {
class EngineHost;
}

namespace magda {
class GrooveStore;
class MagdaApiLive;
}  // namespace magda

/**
 * @file MagdaAudioEngine.hpp
 * @brief Native audio engine and the app services it owns.
 *
 * EngineHost renders transport, playback, recording and offline exports.
 * Plugin lists, MIDI, grooves and project save hooks use app-owned services.
 */

namespace magda {

class MagdaAudioEngine final : public AudioEngine,
                               public PluginStateProvider,
                               public LiveMidiSink,
                               private HardwareChannels::Listener,
                               private MidiBridge::Listener,
                               private ConfigListener {
  public:
    explicit MagdaAudioEngine(AudioEngineOptions options);
    ~MagdaAudioEngine() override;

    juce::String engineName() const override {
        return "magda::engine";
    }

    bool initialize() override;
    void shutdown() override;
    bool hasActiveEdit() const override;
    BeatDuration getEditLengthBeats() const override;
    juce::File getEditFile() const override;
    void play() override;
    void stop() override;
    void pause() override;
    void record() override;
    void locate(double positionSeconds) override;
    double getCurrentPosition() const override;
    bool isPlaying() const override;
    bool isRecording() const override;
    double getSessionPlayheadBeats() const override;
    ClipId getSessionPlayheadClipId() const override;
    std::unordered_map<ClipId, double> getActiveClipPlayheadBeats() const override;
    SessionClipPlayState getSessionClipPlayState(ClipId clipId) const override;
    void stopSessionTrack(TrackId trackId) override;
    bool isSessionTrackStopPending(TrackId trackId) const override;
    double getAudioThreadTransportSeconds() const override;
    void deactivateAllSessionClips() override;
    void launchSessionScene(const std::vector<TrackId>& trackIds, int sceneIndex) override;
    void setTempo(double bpm) override;
    double getTempo() const override;
    void setTempoLaneFollowed(bool followed) override;
    void setPhaseSource(PhaseSource* source) override;
    bool isWaitingForPhase() const override;
    void setTimeSignature(int numerator, int denominator) override;
    void getTimeSignature(int& numerator, int& denominator) const override;
    const TempoMap* tempoMap() const override;
    void setLooping(bool enabled) override;
    void setLoopRegionBeats(BeatRange range) override;
    bool isLooping() const override;
    BeatRange getLoopRegionBeats() const override;
    void setMetronomeEnabled(bool enabled) override;
    bool isMetronomeEnabled() const override;
    void setCountInMode(int mode) override;
    int getCountInMode() const override;
    void updateTriggerState() override;
    void processSessionStateEvents() override;
    AudioIOControl* getAudioIO() override;
    void setMidiDevicesReadyCallback(std::function<void()> callback) override;
    TrackMeters& meters() override {
        return meters_;
    }
    const TrackMeters& meters() const override {
        return meters_;
    }
    DeviceMeters& deviceMeters() override {
        return deviceMeters_;
    }
    const DeviceMeters& deviceMeters() const override {
        return deviceMeters_;
    }
    void captureAllPluginStates() override;
    void capturePluginStateAt(const ChainNodePath& devicePath) override;
    void applyPluginStateAt(const ChainNodePath& devicePath) override;
    void projectAuthoredStateAt(const ChainNodePath& devicePath) override;
    double deviceLatencySeconds(const ChainNodePath& devicePath) const override;
    std::optional<PluginPrograms> getPluginPrograms(const ChainNodePath& devicePath) override;
    bool setPluginCurrentProgram(const ChainNodePath& devicePath, int programIndex) override;
    bool loadPluginPresetFile(const ChainNodePath& devicePath, const juce::File& file) override;
    bool savePluginPresetFile(const ChainNodePath& devicePath, const juce::File& file) override;

    bool showDeviceEditor(const ChainNodePath& devicePath) override;
    bool hideDeviceEditor(const ChainNodePath& devicePath) override;
    bool toggleDeviceEditor(const ChainNodePath& devicePath) override;
    bool isDeviceEditorOpen(const ChainNodePath& devicePath) const override;
    const engine::RenderLoad* renderLoad() const override;

    std::shared_ptr<daw::audio::MagdaDevice> renderedDevice(
        const ChainNodePath& devicePath) const override;
    std::uint64_t publishCount() const override;
    std::optional<RenderAheadCounters> renderAheadCounters() const override;
    std::optional<std::uint64_t> skippedPluginBlocks() const override;
    HostParameters describeDeviceParameters(const ChainNodePath& devicePath) const override;
    std::optional<float> observedParameter(const ChainNodePath& devicePath,
                                           int paramIndex) const override;
    bool hostedEditPending(const ChainNodePath& devicePath, int paramIndex) const override;
    EditReceipt editHostedParameter(const ChainNodePath& devicePath, int paramIndex,
                                    float normalised, EditOrigin origin,
                                    std::function<void(EditCompletion)> completed = {}) override;
    MagdaApi& getMagdaApi() override;
    InsertRenderCapture* getInsertRenderCapture() override;
    std::unique_ptr<OfflineRenderSession> createOfflineRenderSession(
        bool resumePlaybackWhenFinished) override;
    MasterCaptureStartStatus startMasterCapture(const MasterCaptureRequest& request) override;
    MasterCaptureResult stopMasterCapture() override;
    RecentCaptureResult captureRecentMaster(int bars) override;
    RecentCaptureMeter recentCaptureMeter(int slices, int bars,
                                          bool withNotes = false) const override;
    RecentCaptureResult importRecent(std::int64_t first, std::int64_t end, bool audio,
                                     bool midi) override;
    std::vector<float> recentPeaks(std::int64_t first, std::int64_t end, int slices) const override;
    RecentPasses recentPasses() const override;
    daw::audio::TrackMeasurementTap* ensureTrackMeasurementTap(TrackId trackId) override;
    daw::audio::TrackMeasurementTap* trackMeasurementTap(TrackId trackId) const override;
    void removeTrackMeasurementTap(TrackId trackId) override;
    bool readRecent(std::int64_t first, std::int64_t frames,
                    juce::AudioBuffer<float>& out) const override;
    void cancelMasterCapture() override;
    MasterCaptureState masterCaptureState() const override;
    void setTrackFrozen(TrackId trackId, bool frozen) override;
    TrackFreezePlan planTrackFreeze(TrackId trackId) override;
    bool setMasterInputSource(const juce::File& file,
                              const ClipGainEnvelope& gainEnvelope = {}) override;
    bool setMasterInputGainEnvelope(const ClipGainEnvelope& gainEnvelope) override;
    void clearMasterInputSource() override;
    bool hasMasterInputSource() const override;
    bool setAuditionSource(int slot, const juce::File& file, float gainDecibels,
                           double offsetBeats) override;
    void clearAuditionSource(int slot) override;
    void hearAuditionSource(int slot) override;
    void adoptTrackFreeze(TrackId trackId, const OfflineRenderRequest& request) override;
    void previewNoteOnTrack(const std::string& track_id, int noteNumber, int velocity,
                            bool isNoteOn, int rackChannel) override;
    void onTransportPlay(double positionBeat) override;
    void onTransportStop(double returnBeat) override;
    void onTransportPause() override;
    void onTransportRecord(double positionBeat) override;
    void onTransportStopRecording() override;
    void onEditPositionChanged(double positionBeat) override;
    void onTempoChanged(double bpm) override;
    void onTimeSignatureChanged(int numerator, int denominator) override;
    void onLoopRegionChanged(double startBeat, double endBeat, bool enabled) override;
    void onLoopEnabledChanged(bool enabled) override;

    /** @brief A message from @p deviceId, for whichever tracks are routed to it. */
    void pushMidi(const juce::String& deviceId, const juce::MidiMessage& message) override;

    /** @brief A note played at @p trackId itself: the piano roll, pads and chords. */
    void audition(TrackId trackId, const juce::MidiMessage& message) override;

#ifdef MAGDA_ENABLE_TEST_HOOKS
    /** @brief Every method that has named itself unwired, in the order it did. */
    static juce::StringArray unwiredMethods();
#endif

    /** @brief The host, for a tool waiting on it to settle, such as the parity bench (#2082). */
    daw::engine_host::EngineHost& host() {
        return *host_;
    }

    // Overridden because AudioEngine and AudioEngineListener give these default
    // bodies rather than leaving them pure. Not forwarding them compiles
    // perfectly and then answers no-op, false and empty for the rest of the
    // run, which is the failure a generated surface cannot see.
    void armSessionSlotRecording(TrackId trackId, int sceneIndex) override;
    void beginArmedSessionSlotRecordings() override;
    bool isSessionSlotRecordArmed(TrackId trackId, int sceneIndex) const override;
    bool isSessionSlotRecording(TrackId trackId, int sceneIndex) const override;
    SessionRecordingCapabilities sessionRecordingCapabilities() const override;
    bool stopSessionSlotRecording(TrackId trackId, bool commit) override;
    const std::unordered_map<TrackId, RecordingPreview>& getRecordingPreviews() const override;
    void onPunchRegionChanged(double startBeat, double endBeat, bool punchInEnabled,
                              bool punchOutEnabled) override;
    void onPunchEnabledChanged(bool punchInEnabled, bool punchOutEnabled) override;
    bool hasSampleAccuratePunch() const override {
        return true;
    }

  private:
    /** @brief Wire the host's levels into @ref meters_. Once, in initialize(). */
    void meterInto();

    /** @brief Say once that @p method has not moved to magda::engine yet. */
    void reportUnwired(const char* method, const char* issue) const;

    void hardwareChannelsChanged() override;
    /// A name is for the menus; nothing the engine routes through moved.
    void hardwareChannelNamesChanged() override {}
    void midiDeviceListChanged() override;

    /// Hands the render-ahead preference to the host (#1898).
    void configChanged() override;

    /// Track and master meters, fed by the host (#2579).
    TrackMeters meters_;

    /// Per-slot device meters, fed by the host from the tap behind each
    /// slot's Meter op (#2570).
    DeviceMeters deviceMeters_;

    /// Whether initialize() brought the services up. What "there is a project"
    /// means with no Edit to ask.
    bool initialised_ = false;

    /// Asked to run without devices or a UI (app_services::isHeadless).
    bool headless_ = false;

    /// Last frame's transport, for the play-start and loop edges modulators
    /// retrigger on.
    bool wasPlaying_ = false;
    double lastPosition_ = 0.0;

    /// Told on a MIDI device-list change, when a device is listed.
    std::function<void()> midiDevicesReady_;

    /// The groove library's persistence while this engine is up.
    std::unique_ptr<GrooveStore> grooveStore_;

    /// The one audio interface (#2747).
    std::unique_ptr<AudioIOService> audioIO_;

    /// What actually renders. Declared after the interface so it is destroyed
    /// first, being a callback on it.
    std::unique_ptr<daw::engine_host::EngineHost> host_;

    /// This engine's own facade onto the model.
    std::unique_ptr<MagdaApiLive> api_;
};

}  // namespace magda
