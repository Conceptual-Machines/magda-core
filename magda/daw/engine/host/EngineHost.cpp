// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "EngineHost.hpp"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <magda/sdk/lockfree/SidechainTriggerBus.hpp>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "../../audio/DeviceParameterDisplayTextProvider.hpp"
#include "../../audio/DeviceParameterList.hpp"
#include "../../audio/MidiBridge.hpp"
#include "../../audio/TrackMeters.hpp"
#include "../../audio/io/CallbackLoad.hpp"
#include "../../audio/io/XrunLog.hpp"
#include "../../audio/midi/RecordingPreview.hpp"
#include "../../audio/monitor/CorrectionProfiles.hpp"
#include "../../audio/plugin_manager/ExternalPluginState.hpp"
#include "../../audio/plugins/DevicePatchCompiler.hpp"
#include "../../audio/plugins/DeviceStateDocument.hpp"
#include "../../audio/plugins/engine/ControlExecutor.hpp"
#include "../../audio/plugins/engine/DeviceControl.hpp"
#include "../../audio/plugins/engine/EngineDeviceFactory.hpp"
#include "../../audio/plugins/engine/EngineExternalDevice.hpp"
#include "../../audio/plugins/engine/EngineMagdaDevice.hpp"
#include "../../core/AddressedParameters.hpp"
#include "../../core/AppPaths.hpp"
#include "../../core/AutomationManager.hpp"
#include "../../core/ChainWalk.hpp"
#include "../../core/ClipCommands.hpp"
#include "../../core/ClipManager.hpp"
#include "../../core/Config.hpp"
#include "../../core/DrumGridPads.hpp"
#include "../../core/MidiEventGenerators.hpp"
#include "../../core/MidiNoteCommands.hpp"
#include "../../core/OpenProjectAddressing.hpp"
#include "../../core/RackChannels.hpp"
#include "../../core/SelectionManager.hpp"
#include "../../core/TempoMap.hpp"
#include "../../core/TrackAvailability.hpp"
#include "../../core/TrackCommands.hpp"
#include "../../core/TrackManager.hpp"
#include "../../core/UndoManager.hpp"
#include "../../core/UserAlert.hpp"
#include "../../core/controllers/BindingRegistry.hpp"
#include "../../project/ProjectManager.hpp"
#include "../PhaseSource.hpp"
#include "AraTrackEditing.hpp"
#include "AuditionSources.hpp"
#include "DevicePatchLoads.hpp"
#include "EngineInsertCapture.hpp"
#include "EngineOfflineRender.hpp"
#include "EngineProject.hpp"
#include "EngineRuntimeFactory.hpp"
#include "EngineTrace.hpp"
#include "ExternalPluginLoader.hpp"
#include "HardwareInputMap.hpp"
#include "HardwareMidiOutput.hpp"
#include "HeldAuditions.hpp"
#include "HostMeasurementTaps.hpp"
#include "LiveMidiCollector.hpp"
#include "LiveMidiQueue.hpp"
#include "LiveMidiRouting.hpp"
#include "LiveMidiSources.hpp"
#include "MasterInputSource.hpp"
#include "ModifierReadouts.hpp"
#include "SessionArrangementCapture.hpp"
#include "SlotLauncher.hpp"
#include "TrackFreeze.hpp"
#include "TracksBeingPlayed.hpp"
#include "clip/ClipSnapshotCompiler.hpp"
#include "clip/ClipVoicePool.hpp"
#include "exec/BlockProfile.hpp"
#include "exec/EngineSession.hpp"
#include "exec/ModulationLiveness.hpp"
#include "exec/PlanValues.hpp"
#include "exec/PowerThrottling.hpp"
#include "exec/RealtimePriority.hpp"
#include "exec/RenderLoad.hpp"
#include "exec/RenderThreadPool.hpp"
#include "io/CaptureHistory.hpp"
#include "io/LiveInput.hpp"
#include "io/MidiTakeRecorder.hpp"
#include "io/PrefetchThread.hpp"
#include "io/RecordThread.hpp"
#include "io/TakeRecorder.hpp"
#include "plan/PlanCompiler.hpp"
#include "plan/PlanHandoff.hpp"
#include "trace/PlaybackTrace.hpp"

namespace magda::daw::engine_host {

namespace adapter = magda::daw::audio::engine_adapter;

namespace {

/// Stereo, like everything else in the engine: the model has no mono tracks,
/// and a narrow device is a declared width rather than a smaller buffer.
constexpr int kChannels = 2;

/// 30 fps, fast enough for a smooth meter.
constexpr int kMeterIntervalMs = 33;

// Following a phase source (#3188): drift under the tolerance is left alone, the rest is
// closed over about a second, never faster than the cap, in steps that keep republishes rare.
constexpr double kPhaseToleranceSeconds = 0.0005;
constexpr double kPhaseCatchUpSeconds = 1.0;
constexpr double kMaxTempoNudge = 0.01;
constexpr double kTempoNudgeStep = 0.0005;

/// Per live MIDI pass. Fixed before the audio thread sees the tap.
constexpr std::size_t kRecordingPreviewNotes = 2048;

/// About 23 minutes at 48 kHz with the tap's default 1,024 samples per peak.
constexpr std::size_t kRecordingPreviewPeaks = 65536;

class MasterCaptureWriter {
  public:
    static std::shared_ptr<MasterCaptureWriter> create(const MasterCaptureRequest& request,
                                                       double sampleRate) {
        auto fileStream = request.destination.createOutputStream();
        if (fileStream == nullptr || fileStream->failedToOpen())
            return {};
        std::unique_ptr<juce::OutputStream> stream = std::move(fileStream);

        std::unique_ptr<juce::AudioFormatWriter> writer;
        const auto options = juce::AudioFormatWriterOptions()
                                 .withSampleRate(sampleRate)
                                 .withNumChannels(kChannels)
                                 .withBitsPerSample(request.bitDepth);
        if (request.format == OfflineRenderFormat::Flac) {
            juce::FlacAudioFormat format;
            writer = format.createWriterFor(stream, options);
        } else {
            juce::WavAudioFormat format;
            writer = format.createWriterFor(stream, options);
        }
        if (writer == nullptr)
            return {};

        return std::shared_ptr<MasterCaptureWriter>(
            new MasterCaptureWriter(request.destination, std::move(writer), sampleRate));
    }

    ~MasterCaptureWriter() {
        close();
    }

    void write(const juce::AudioBuffer<float>& buffer, int startSample, int numSamples) {
        writers_.fetch_add(1, std::memory_order_seq_cst);
        if (closing_.load(std::memory_order_seq_cst)) {
            writers_.fetch_sub(1, std::memory_order_acq_rel);
            return;
        }

        const std::array<const float*, kChannels> channels{buffer.getReadPointer(0, startSample),
                                                           buffer.getReadPointer(1, startSample)};
        if (!writer_->write(channels.data(), numSamples))
            failed_.store(true, std::memory_order_release);
        writers_.fetch_sub(1, std::memory_order_acq_rel);
    }

    void markFailed() {
        failed_.store(true, std::memory_order_release);
    }

    MasterCaptureResult finish() {
        close();
        if (failed_.load(std::memory_order_acquire) || !destination_.existsAsFile() ||
            destination_.getSize() <= 0)
            return {false, "Master capture could not be written"};
        return {true, {}};
    }

    bool failed() const {
        return failed_.load(std::memory_order_acquire);
    }

  private:
    MasterCaptureWriter(juce::File destination, std::unique_ptr<juce::AudioFormatWriter> writer,
                        double sampleRate)
        : destination_(std::move(destination)), thread_("Master capture writer") {
        thread_.startThread();
        const auto bufferedSamples = std::max(32768, static_cast<int>(sampleRate * 2.0));
        writer_ = std::make_unique<juce::AudioFormatWriter::ThreadedWriter>(
            writer.release(), thread_, bufferedSamples);
    }

    /// seq_cst here and in write(): each stores, then loads what the other stored (#3851).
    void close() {
        if (closing_.exchange(true, std::memory_order_seq_cst))
            return;
        while (writers_.load(std::memory_order_seq_cst) > 0)
            juce::Thread::yield();
        writer_.reset();
        thread_.stopThread(5000);
    }

    juce::File destination_;
    juce::TimeSliceThread thread_;
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> writer_;
    std::atomic<int> writers_{0};
    std::atomic<bool> closing_{false};
    std::atomic<bool> failed_{false};
};

/// Anything a publish could not honour, named by the half that reported it.
void report(const juce::String& what, const std::vector<std::string>& messages) {
    for (const auto& message : messages)
        juce::Logger::writeToLog("[engine] " + what + ": " + juce::String(message));
}

/**
 * @brief The engine's tempo map as the app's conversion facade (#2579).
 *
 * Holds the map by reference rather than by value: magda::TempoMap is
 * non-movable, so this is a member of the object that owns the map, and every
 * refresh of it is seen here.
 */
class TempoMapView final : public magda::TempoMap {
  public:
    explicit TempoMapView(const engine::TempoMap& map) : map_(map) {}

    double beatToTime(double beat) const override {
        return map_.beatToTime(beat);
    }
    double timeToBeat(double seconds) const override {
        return map_.timeToBeat(seconds);
    }
    double bpmAt(double beat) const override {
        return map_.bpmAt(beat);
    }

  private:
    const engine::TempoMap& map_;
};

/**
 * @brief The model's own DeviceInfo at @p key, or null.
 *
 * Read when it is asked for rather than from a publish's copy: a plugin load
 * takes seconds, and what the model holds when one finishes is what its state
 * has to be restored onto. Per track because TrackManager hands out mutable
 * tracks but not a mutable project.
 *
 * A free function rather than a member, so that an asynchronous operation
 * writing a model carries nothing but its own request (PluginAssignments.hpp).
 */
DeviceInfo* modelDeviceAt(engine::DeviceKey key) {
    DeviceInfo* found = nullptr;

    TrackManager::getInstance().forEachTrackIncludingMaster([&found, key](TrackInfo& track) {
        if (found != nullptr)
            return;

        const auto devices = adapter::devicesIn(track);
        if (const auto device = devices.find(key); device != devices.end())
            found = device->second;
    });

    return found;
}

/**
 * @brief The keys for the device at @p devicePath and any device on its pads.
 *
 * Pad devices have no path of their own, so callers address a Drum Grid by
 * the grid's path (#2207). Looked up through devicesIn(), the walk the
 * publish uses, so both agree which chain section a device is in.
 */
std::vector<engine::DeviceKey> keysOfDevices(const std::set<const DeviceInfo*>& wanted) {
    std::vector<engine::DeviceKey> found;

    TrackManager::getInstance().forEachTrackIncludingMaster([&found, &wanted](TrackInfo& track) {
        for (const auto& [key, device] : adapter::devicesIn(track))
            if (wanted.contains(device))
                found.push_back(key);
    });

    return found;
}

std::vector<engine::DeviceKey> keysOfDeviceAt(const ChainNodePath& devicePath) {
    const auto* target = TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    if (target == nullptr)
        return {};

    std::set<const DeviceInfo*> subtree{target};
    if (target->pads)
        for (const auto& pad : target->pads->chains)
            chain_walk::forEachDevice(pad.elements, devicePath, chain_walk::Pads::Enter,
                                      [&subtree](const DeviceInfo& device, const ChainNodePath&) {
                                          subtree.insert(&device);
                                      });

    return keysOfDevices(subtree);
}

/// The one device @p devicePath names, without the pads a capture also takes:
/// a pad's editor is its own, and not what a click on the grid asked for.
std::optional<engine::DeviceKey> keyOfDeviceAt(const ChainNodePath& devicePath) {
    const auto* target = TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    if (target == nullptr)
        return std::nullopt;

    const auto keys = keysOfDevices({target});
    if (keys.empty())
        return std::nullopt;

    return keys.front();
}

/**
 * @brief The EngineExternalDevice inside @p device, or null if it is not one.
 *
 * Unwraps TracingDevice first, so turning the trace on does not change the
 * answer (#2568).
 */
adapter::EngineExternalDevice* externalIn(engine::EngineDevice& device) {
    if (auto* tracing = dynamic_cast<TracingDevice*>(&device))
        return externalIn(tracing->wrapped());

    return dynamic_cast<adapter::EngineExternalDevice*>(&device);
}

/// @brief The MAGDA device inside @p device, or null if it is not one (#2585).
/// Unwraps the trace the same way externalIn does, and for the same reason.
adapter::EngineMagdaDevice* hostedMagdaIn(engine::EngineDevice& device) {
    if (auto* tracing = dynamic_cast<TracingDevice*>(&device))
        return hostedMagdaIn(tracing->wrapped());

    return dynamic_cast<adapter::EngineMagdaDevice*>(&device);
}

audio::MagdaDevice* magdaIn(engine::EngineDevice& device) {
    auto* hosted = hostedMagdaIn(device);
    return hosted != nullptr ? &hosted->device() : nullptr;
}

/// The racks a project holds, by the id a rack meter is keyed with (#2649).
///
/// A Drum Grid's pad rack is not one: it is addressed by the grid's own path
/// rather than by a rack step, the compiler gives it no meter, and the grid
/// meters its pads itself (#2211).
std::set<RackId> modelRacks(const std::vector<TrackInfo>& tracks, const TrackInfo& master) {
    std::set<RackId> racks;

    const auto collect = [&racks](const TrackInfo& track) {
        chain_walk::forEachRack(track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
                                chain_walk::Pads::Enter,
                                [&racks](const RackInfo& rack, const ChainNodePath& rackPath) {
                                    if (rackPath.getType() == ChainNodeType::Rack)
                                        racks.insert(rack.id);
                                });
    };

    for (const auto& track : tracks)
        collect(track);

    collect(master);
    return racks;
}

/**
 * @brief The external devices the live session holds (#2581).
 *
 * Owned by the host and held weakly by the plane, which is what makes a
 * capture outliving the project answer "the runtime is gone" rather than
 * reach for a session that has been destroyed.
 */
class SessionDevices final : public adapter::DeviceRegistry {
  public:
    using LiveSession = std::function<const engine::EngineSession*()>;

    explicit SessionDevices(LiveSession session) : session_(std::move(session)) {}

    std::shared_ptr<adapter::EngineExternalDevice> find(engine::DeviceKey key) const override {
        const auto* session = session_ ? session_() : nullptr;
        if (session == nullptr)
            return nullptr;

        auto held = session->device(key);
        if (held == nullptr)
            return nullptr;

        auto* external = externalIn(*held);
        if (external == nullptr)
            return nullptr;

        // Aliased onto the store's own lease, so what holds the instance open
        // is the thing that owns it rather than a second count beside it.
        return {std::move(held), external};
    }

  private:
    LiveSession session_;
};

/// One of @p key's outstanding edits has completed.
void settlePendingEdit(std::map<std::pair<engine::DeviceKey, int>, int>& pending,
                       const std::pair<engine::DeviceKey, int>& key) {
    const auto at = pending.find(key);
    if (at != pending.end() && --at->second <= 0)
        pending.erase(at);
}

}  // namespace

/**
 * @brief The session, the callback that drives it, and the model it follows.
 *
 * One class rather than three because the three cannot be separated: what the
 * callback renders is what the model last published, and both are bounded by
 * the device's own start and stop.
 */
/// Whether an edit could have changed what the plan is, as opposed to what it
/// is worth. Only a compile can answer it; this is which edits are worth
/// asking about (#2592).
enum class Shape { Unchanged, MayHaveMoved };

struct EngineHost::Impl final : private juce::AudioIODeviceCallback,
                                private juce::AsyncUpdater,
                                private juce::Timer,
                                private TrackManagerListener,
                                private AutomationManagerListener,
                                private ClipManagerListener,
                                private ProjectManagerListener,
                                private BindingRegistryListener,
                                private SelectionManagerListener,
                                private juce::ChangeListener,
                                private daw::audio::monitor::CorrectionProfiles::Listener,
                                public OfflineRenderHost,
                                public LaunchHost,
                                public InsertCaptureHost {
    Impl()
        : loader_([this](engine::DeviceKey key) { return modelDevice(key); },
                  [this](engine::DeviceKey key, const DeviceInfo& resolved,
                         const std::vector<RestoredParameter>& restored) {
                      applyLoadedDevice(key, resolved, restored);
                  }) {
        factory_.loadExternalsWith(loader_);
        factory_.routeInsertsWith(
            [this](const InsertConfig& insert) { return routeInsert(insert); });
        factory_.reportDeviceStateWith([this](engine::DeviceKey key, sdk::StateNode state) {
            writeReportedDeviceState(key, state);
        });

        // Off the live model rather than the last plan's reading of it: a modifier added or
        // changed in kind republishes the plan from publishValues().
        factory_.tapValuesWith([this] {
            const auto& model = TrackManager::getInstance();
            if (const auto* master = model.getTrack(MASTER_TRACK_ID))
                modifierReadouts_.collect(model.getTracks(), *master);
            return modifierReadouts_.keys();
        });

        // Captures nothing: the model is a singleton and the request guards
        // the key, so a project that closed first is a no-op.
        loader_.onPluginEdit(
            [this](engine::DeviceKey key, adapter::EngineExternalDevice::Observation observation) {
                observePluginParameter(key, observation);
            });

        // A device that applied edits wakes the same drain (#2651).
        loader_.onWoken([this] { plane_.settleParameterEdits(); });

        // Compensation is sized at prepare, so a plugin's new latency needs a new plan.
        loader_.onLatencyMoved([this](engine::DeviceKey) { wantPlan(); });

        // An ARA plugin is bound to its document before the engine prepares it (#1579).
        loader_.onExternalLoaded([this](engine::DeviceKey key,
                                        adapter::EngineExternalDevice& device) {
            if (araTracks_ == nullptr)
                return;
            const auto path = TrackManager::getInstance().findDevicePath(key.deviceId, key.segment);
            if (path.isValid())
                araTracks_->attach(path.trackId, device);
        });

        loader_.onFailed([this](engine::DeviceKey key, const juce::String& reason) {
            markLoadFailed(key, reason);
        });

        // A tap read late loses nothing, since the peak is held until
        // something takes it, so this is how smooth a meter looks.
        startTimer(kMeterIntervalMs);

        if (!EngineTrace::enabled())
            return;

        // Both ends of the race into one stream (#2568): the publishes below
        // write to it on this thread and the devices write to it on the audio
        // thread, and reading them in order is the whole point.
        factory_.traceInto(trace_);
        engine::setPlaybackTraceSink(&Impl::onPlaybackTrace, this);
        EngineTrace::print("MIDI trace on. Publishes and what reached each device, in order.");
    }

    ~Impl() override {
        engine::setPlaybackTraceSink(nullptr, nullptr);
        stopTimer();
        detach();
        dropCaptureHistory();
        engine::BlockProfile::report();
    }

    /// Audio thread: a slot's pass wrap or a voice's read window, into the
    /// same stream as the notes (#2674).
    static void onPlaybackTrace(const engine::PlaybackTraceEntry& entry, void* context) {
        auto* self = static_cast<Impl*>(context);
        self->trace_.write({.kind = entry.kind == engine::PlaybackTraceEntry::Kind::PassWrap
                                        ? EngineTrace::Kind::PassWrap
                                        : EngineTrace::Kind::VoiceWindow,
                            .beat = entry.beat,
                            .clip = entry.clip,
                            .a = entry.a,
                            .b = entry.b,
                            .c = entry.c,
                            .d = entry.d});
    }

    /// The meters, and the audio thread's side of the trace.
    void timerCallback() override {
        // A render-ahead change held back while playing or recording (handleAsyncUpdate).
        if ((renderAheadMoved_.load(std::memory_order_relaxed) ||
             captureMoved_.load(std::memory_order_relaxed)) &&
            !request_.playing && !recording_)
            triggerAsyncUpdate();

        reconcileFinishedSessionTakes();
        publishSessionRecordingStateIfChanged();
        if (sessionCapture_.update())
            publishClips();
        if (sessionCapture_.armed())
            sessionPunchPending_.store(false, std::memory_order_release);
        publishMeters();
        publishDeviceMeters();
        publishRackMeters();
        publishNoteTriggers();
        publishMidiOut();
        if (session_ != nullptr)
            modifierReadouts_.publish(*session_, TrackManager::getInstance());

        for (const auto& line : trace_.drain())
            EngineTrace::print(line);

        traceDroppedLiveMidi();
        followPhaseError();
    }

    /**
     * @brief Nudge the tempo map toward the phase source, and back to exact once in phase.
     *
     * The map rather than the clock: every block converts beats through it, so a nudge
     * anywhere else would move notes off their samples. Not while recording an arrangement,
     * where a tempo change ends the take.
     */
    void followPhaseError() {
        auto nudge = 1.0;
        const auto error =
            session_ != nullptr ? session_->phaseError() : std::numeric_limits<double>::quiet_NaN();
        if (std::isfinite(error) && !arrangementRecording_) {
            const auto errorSeconds = error * 60.0 / bpm_;
            if (std::abs(errorSeconds) > kPhaseToleranceSeconds)
                nudge = 1.0 + std::clamp(errorSeconds / kPhaseCatchUpSeconds, -kMaxTempoNudge,
                                         kMaxTempoNudge);
            nudge = 1.0 + (std::round((nudge - 1.0) / kTempoNudgeStep) * kTempoNudgeStep);
        }
        if (nudge == tempoNudge_)
            return;

        tempoNudge_ = nudge;
        refreshTempoMap();
        publishTransport();
        publishClips();
    }

    /// Live MIDI that never reached the callback. Only when the count moved,
    /// since a line per tick would bury the notes that did arrive.
    void traceDroppedLiveMidi() {
        const auto dropped = queue_.oversized() + queue_.overflowed() + collector_.dropped();
        if (!EngineTrace::enabled() || dropped == tracedDrops_)
            return;

        tracedDrops_ = dropped;
        EngineTrace::print("live midi dropped: " + juce::String(queue_.oversized()) +
                           " too long, " + juce::String(queue_.overflowed()) + " overflowed, " +
                           juce::String(collector_.dropped()) + " in the callback");
    }

    /// What every track's output tap has held since the last tick (#2570).
    /// Walked off the model, and the one reader: LevelTap::read is
    /// destructive.
    void publishMeters() {
        if (session_ == nullptr || meters_ == nullptr)
            return;

        for (const auto& track : TrackManager::getInstance().getTracks())
            publishMeter(track.id, track.recordArmed || track.monitorsInput());

        publishMeter(MASTER_TRACK_ID, false);

        if (outputMeter_ != nullptr) {
            auto* tap = session_->meterTap(engine::outputMeterKey());
            const auto levels = tap != nullptr ? tap->read() : engine::LevelTap::Levels{};
            outputMeter_(tap != nullptr, levels);
        }
    }

    void publishMeter(TrackId trackId, bool monitorsInput) {
        auto* tap = session_->meterTap(engine::trackMeterKey(trackId));
        auto* inputTap = session_->meterTap(engine::liveInputMeterKey(trackId));
        if (tap == nullptr && inputTap == nullptr)
            return;

        auto levels = tap != nullptr ? tap->read() : engine::LevelTap::Levels{};

        // An input that is monitored or being recorded shows at its own level,
        // ahead of the fader (#2553).
        // Drained either way, so switching monitoring on shows now rather than
        // the loudest input since.
        if (inputTap != nullptr) {
            const auto input = inputTap->read();
            if (monitorsInput) {
                for (std::size_t channel = 0; channel < levels.peak.size(); ++channel) {
                    levels.peak[channel] = std::max(levels.peak[channel], input.peak[channel]);
                    levels.rms[channel] = std::max(levels.rms[channel], input.rms[channel]);
                }
            }
        }

        // A meter reading nothing and a meter nothing reads look identical from
        // a still mixer, so the trace says which (#2570).
        if (EngineTrace::enabled() && levels.loudest() > 0.0f)
            EngineTrace::print("meter: track " + juce::String(trackId) + " peak " +
                               juce::String(levels.loudest(), 4));

        meters_(trackId, levels);
    }

    /// What every device slot's tap has held since the last tick (#2570).
    ///
    /// Silence first, for every slot the model has: a slot the plan bound no
    /// tap for -- a bypassed device, one whose plugin is still loading -- would
    /// otherwise hold its last peak for as long as the project is open. Then
    /// the taps that exist report over the top, in the same tick, so nothing
    /// draws the zero.
    void publishDeviceMeters() {
        if (session_ == nullptr || deviceMeters_ == nullptr)
            return;

        for (const auto& slot : devicePaths_)
            deviceMeters_->setDevicePeak(slot.second, {});

        session_->forEachDeviceMeter([this](engine::DeviceKey key, engine::LevelTap& tap) {
            const auto slot = devicePaths_.find(key);
            if (slot == devicePaths_.end())
                return;

            const auto levels = tap.read();
            deviceMeters_->setDevicePeak(slot->second, meterDataOf(levels));
        });
    }

    /// What every rack's own tap has held since the last tick (#2649). Silence
    /// first, for the same reason the slots get it: a bypassed rack is not in
    /// the plan at all, so nothing would report over its last peak.
    void publishRackMeters() {
        if (session_ == nullptr || deviceMeters_ == nullptr)
            return;

        for (const auto rackId : rackIds_)
            deviceMeters_->setRackPeak(rackId, {});

        session_->forEachRackMeter([this](RackId rackId, engine::LevelTap& tap) {
            if (!rackIds_.contains(rackId))
                return;

            const auto levels = tap.read();
            deviceMeters_->setRackPeak(rackId, meterDataOf(levels));
        });
    }

    /// The notes each pad's gate passed since the last tick, as the grid notes
    /// that started them (#2669), and the notes each track's note-triggered
    /// modifiers were fed, as retriggers for the model's copy of them (#3305).
    void publishNoteTriggers() {
        if (session_ == nullptr)
            return;

        session_->forEachNoteOnTap([this](const engine::OpKey& key, engine::NoteOnTap& tap) {
            const auto started = tap.take();
            if (key.role == engine::OpRole::ModulationTap) {
                if (started.any()) {
                    SidechainTriggerBus::getInstance().triggerNoteOn(key.trackId);
                    TrackManager::getInstance().triggerMidiNotesStarted(key.trackId, started);
                }
                if (tap.takeEnded())
                    TrackManager::getInstance().triggerMidiNotesEnded(key.trackId);
                return;
            }
            if (key.role == engine::OpRole::RackChainSplit) {
                if (deviceMeters_ != nullptr)
                    deviceMeters_->setRackVariation(key.rackId, tap.variation());
                return;
            }
            if (started.none() || deviceMeters_ == nullptr)
                return;

            const auto grid = devicePaths_.find(key.deviceKey());
            if (grid == devicePaths_.end())
                return;

            const auto* pads = TrackManager::getInstance().getPads(grid->second);
            if (pads == nullptr)
                return;

            const auto pad = std::ranges::find(pads->chains, key.chainId, &ChainInfo::id);
            if (pad == pads->chains.end())
                return;

            for (const auto note : padNotesPlayed(*pad, started))
                deviceMeters_->startPadNote(grid->second, note);
        });
    }

    /// Which devices and racks sent MIDI on since the last tick, for their MIDI dots (#3798).
    void publishMidiOut() {
        if (session_ == nullptr || deviceMeters_ == nullptr)
            return;

        session_->forEachMidiOut([this](const engine::OpKey& key, engine::MidiActivityTap& tap) {
            if (!tap.take())
                return;
            if (key.deviceId == INVALID_DEVICE_ID)
                deviceMeters_->countRackMidiOut(key.rackId);
            else if (const auto slot = devicePaths_.find(key.deviceKey());
                     slot != devicePaths_.end())
                deviceMeters_->countDeviceMidiOut(slot->second);
        });
    }

    /// Where the transport was when the model moved, in the same stream as the
    /// notes, so an edit can be placed against the block that sounded one.
    void traceEdit(EngineTrace::Kind kind) {
        if (EngineTrace::enabled())
            trace_.write({.kind = kind, .beat = positionBeats()});
    }

    double positionBeats() const {
        return session_ != nullptr ? session_->positionBeats() : 0.0;
    }

    /**
     * @brief What the plan asked for and what it got.
     *
     * The other half of whether this path is live: a trace with no notes in it
     * means one of a device nothing could build, a callback that never ran, or
     * an engine that was never chosen, and those look identical from silence.
     */
    void tracePlan(const engine::RenderPlan& plan) {
        if (!EngineTrace::enabled())
            return;

        const auto devices =
            std::ranges::count(plan.ops, engine::OpKind::Device, &engine::PlanOp::kind);
        const auto midi =
            std::ranges::count(plan.ops, engine::OpKind::ClipMidi, &engine::PlanOp::kind);
        const auto inputs =
            std::ranges::count(plan.ops, engine::OpKind::MidiInput, &engine::PlanOp::kind);

        EngineTrace::print(
            "plan: " + juce::String(devices) + " device ops (" +
            juce::String(static_cast<int>(unbuilt_.size())) + " unbuilt, " +
            juce::String(static_cast<int>(factory_.loadingExternals())) + " loading), " +
            juce::String(midi) + " clip-midi ops, " + juce::String(inputs) + " midi-input ops, " +
            juce::String(rendered_.load(std::memory_order_relaxed)) + " callbacks so far");
    }

    void start(juce::AudioDeviceManager& devices, CallbackLoad* load, XrunLog* xruns) {
        if (devices_ != nullptr)
            return;

        devices_ = &devices;
        load_ = load;
        xruns_ = xruns;
        TrackManager::getInstance().addListener(this);
        AutomationManager::getInstance().addListener(this);
        ClipManager::getInstance().addListener(this);
        MidiEventGenerators::getInstance().addChangeListener(this);
        ProjectManager::getInstance().addListener(this);
        followTimeSignatureChanges();
        BindingRegistry::getInstance().addListener(this);
        SelectionManager::getInstance().addListener(this);
        corrections_.setDirectory(paths::monitorCorrectionDir());
        corrections_.addListener(this);
        devices_->addAudioCallback(this);
    }

    void detach() {
        if (devices_ == nullptr)
            return;

        // Callback drain and pending-update cancellation: specs/tla/host_teardown.
        // The callback first: what follows destroys the session it renders
        // through, and removeAudioCallback returns only once the audio thread
        // is out of here.
        devices_->removeAudioCallback(this);
        stopRecording(true, false);
        stopClockPorts(clockPorts_);
        corrections_.removeListener(this);
        SelectionManager::getInstance().removeListener(this);
        BindingRegistry::getInstance().removeListener(this);
        ProjectManager::getInstance().removeListener(this);
        MidiEventGenerators::getInstance().removeChangeListener(this);
        ClipManager::getInstance().removeListener(this);
        AutomationManager::getInstance().removeListener(this);
        TrackManager::getInstance().removeListener(this);
        devices_ = nullptr;

        cancelPendingUpdate();
        sessionCapture_.reset();
        session_.reset();
        voiceThread_.reset();
        voices_.reset();
    }

    // ===== Publishing, all on the message thread =====

    /// The four things a plan publish is: the topology, the values resolved
    /// against it, the IDs the model still holds, and the context they render
    /// under.
    /// The model as an engine plan. One call, so the compile options cannot
    /// differ between the publish and the comparison below.
    std::shared_ptr<const engine::RenderPlan> compilePlan(const std::vector<TrackInfo>& tracks,
                                                          const TrackInfo& master) const {
        engine::CompileOptions options{.auditionMidi = true};
        // Live playback is where the chord track is heard and its Chord Engine is built (#2446).
        options.monitorTracks = true;
        options.hardwareOutputs = hardwareOutputs_;
        options.tracksMissingDevices = tracksHoldingUnregisteredDevices(tracks, master);
        options.auditionTracks = auditionTrackIds();
        for (const auto& lane : AutomationManager::getInstance().getLanes())
            options.laneTargets.push_back(lane.target);
        if (sessionRendersAhead_) {
            options.sessionTracks = sessionTracks();
            options.playedInstruments = playedInstruments();
        }
        auto plan = engine::compileRenderPlan(tracks, master, options);

        // What modulation makes live is a question about the parameter table, which is
        // resolved against a plan; this one is thrown away once it has answered (#1898).
        engine::PlanValues values;
        resolveValues(plan, valueModel(), master, values);
        if (values.params != nullptr)
            engine::promoteModulatedLiveness(plan, *values.params);
        return std::make_shared<const engine::RenderPlan>(engine::insertHandoffs(plan));
    }

    /// Tracks recording into a slot or holding a clip that launches unquantized: rendered at the
    /// callback while anything renders ahead. Other session tracks render ahead (#3316).
    std::set<TrackId> sessionTracks() const {
        std::set<TrackId> tracks;
        if (masterInput_)
            return tracks;
        const auto& clips = ClipManager::getInstance();
        for (const auto& track : TrackManager::getInstance().getTracks())
            for (const auto clipId : clips.getClipsOnTrack(track.id, ClipView::Session))
                if (const auto* clip = clips.getClip(clipId);
                    clip != nullptr && clip->launchQuantize == LaunchQuantize::None)
                    tracks.insert(track.id);
        for (const auto& entry : sessionSlotTargets_)
            tracks.insert(entry.first);
        return tracks;
    }

    std::set<TrackId> playedInstruments() const {
        auto played =
            tracksBeingPlayed(TrackManager::getInstance().getTracks(),
                              SelectionManager::getInstance(), ClipManager::getInstance());
        played.insert(heldAuditions_.promoted().begin(), heldAuditions_.promoted().end());
        return played;
    }

    /// A selection that moves which instruments are played moves the plan's boundary.
    void selectionMoved() {
        if (sessionRendersAhead_ && playedInstruments() != compiledPlayedInstruments_)
            wantPlan();
    }

    /// A previewed track stays live until the track selection moves, unless notes still wait.
    void trackSelectionMoved() {
        if (!heldAuditions_.waiting())
            heldAuditions_.forgetPromotions();
        selectionMoved();
    }

    void selectionTypeChanged(SelectionType) override {
        selectionMoved();
    }
    void clipInEditorChanged(ClipId) override {
        selectionMoved();
    }
    void trackSelectionChanged(TrackId) override {
        trackSelectionMoved();
    }
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>&) override {
        trackSelectionMoved();
    }
    void clipSelectionChanged(ClipId) override {
        selectionMoved();
    }
    void multiClipSelectionChanged(const std::unordered_set<ClipId>&) override {
        selectionMoved();
    }
    void noteSelectionChanged(const NoteSelection&) override {
        selectionMoved();
    }
    void deviceSelectionChanged(const DeviceSelection&) override {
        selectionMoved();
    }
    void chainNodeSelectionChanged(const ChainNodePath&) override {
        selectionMoved();
    }

    bool publishPlan(std::shared_ptr<const engine::RenderPlan> plan = nullptr) {
        const auto& model = TrackManager::getInstance().getTracks();
        const auto* master = TrackManager::getInstance().getTrack(MASTER_TRACK_ID);
        if (session_ == nullptr || master == nullptr)
            return false;
        const auto started = juce::Time::getMillisecondCounterHiRes();
        followMonitoredOutput();

        // Before the plan binds them, so an "all" route resolves to the inputs
        // this machine has now rather than to whichever of them has already
        // played a note.
        sources_.registerAvailableDevices();
        factory_.setModel(model, *master);

        // Off the same reading of the model as the devices the plan is about to
        // bind, so a slot's meter and the slot the UI draws cannot come from
        // two walks that disagree (#2570). Only a structural edit moves a
        // device, which is what gets here.
        devicePaths_ = adapter::devicePathsIn(model, *master);
        deviceKeys_.clear();
        for (const auto& [key, path] : devicePaths_)
            deviceKeys_.emplace(path, key);
        rackIds_ = modelRacks(model, *master);
        followLiveRackChannels();

        const auto tracks = playedTracks();

        // Recording follows the new model before that model can reach an
        // audio block. A newly armed key is ignored by the old epoch; a
        // removed or rerouted key is closed before the new epoch/routing is
        // visible, so no block can fall between model and recorder state.
        // A take of another track's MIDI waits for the plan that carries its route.
        reconcileRecording(TrackInputs::afterPublish);

        // Before the swap, so the new plan's first block renders against
        // routing resolved from the same reading of the model (#2592).
        publishRouting(tracks);

        // The live plan again, for its inserts: it renders the played set it was compiled with.
        const auto republished = plan != nullptr && plan == livePlan_;
        if (plan == nullptr)
            plan = compilePlan(tracks, *master);
        const auto compiled = juce::Time::getMillisecondCounterHiRes();
        auto played = sessionRendersAhead_ ? playedInstruments() : std::set<TrackId>{};
        const auto playedMoved = !republished && played != compiledPlayedInstruments_;
        if (!republished) {
            compiledSessionTracks_ = sessionRendersAhead_ ? sessionTracks() : std::set<TrackId>{};
            compiledPlayedInstruments_ = std::move(played);
        }
        report("plan", plan->diagnostics);

        // Values and ids off the model rather than what plays: a frozen chain's
        // lanes stay addressed and its devices keep their state.
        const auto valueTracks = valueModel();
        engine::PlanValues values;
        report("values", resolveValues(*plan, valueTracks, *master, values));

        const auto ids = idsToRetain(valueTracks, *master);
        const auto result = session_->publish(plan, context_, ids, std::move(values));
        report("publish", result.messages);
        ++publishCount_;

        // How long this held the message thread, and whether a selection moved it (#1898).
        const auto finished = juce::Time::getMillisecondCounterHiRes();
        juce::Logger::writeToLog(
            "[engine] plan published in " + juce::String(finished - started, 1) + " ms (compile " +
            juce::String(compiled - started, 1) + ", swap " + juce::String(finished - compiled, 1) +
            ")" + (playedMoved ? ", played instruments moved" : ""));

        // The publish returned once the callback took the plan, so a promoted track hears them.
        if (!republished)
            heldAuditions_.release([this](TrackId trackId, const juce::MidiMessage& message) {
                play(trackId, message);
            });

        if (!result.published)
            return false;

        devicesToUnload_.clear();
        livePlan_ = std::move(plan);
        publishedHardwareOutputs_ = hardwareOutputs_;
        publishedTakeKeys_ = ids.takes;
        harvestClosedTakes();
        if (std::ranges::any_of(TrackManager::getInstance().getTracks(),
                                [this](const auto& track) { return recordsTrackMidi(track); }))
            reconcileRecording();
        traceEdit(EngineTrace::Kind::Swap);
        tracePlan(*livePlan_);
        reportUnbuiltDevices();
        forgetPluginDriverState();
        markRenderedDevices();
        return true;
    }

    /** @brief What the store keeps past a publish: the model, less what a freeze let go. */
    engine::RuntimeStateIds idsToRetain(const std::vector<TrackInfo>& tracks,
                                        const TrackInfo& master) const {
        auto ids = engine::collectRuntimeStateIds(tracks, master);
        for (const auto key : devicesToUnload_)
            ids.devices.erase(key);
        return ids;
    }

    /**
     * @brief Tell each plugin whether a block will reach it (#2651).
     *
     * A bypassed device is not in the plan, and nothing is rendered while the
     * audio device is stopped; the plane applies what those hold from the
     * control side, so it is asked to settle after every change.
     */
    void markRenderedDevices() {
        if (session_ == nullptr)
            return;

        std::set<engine::DeviceKey> planned;
        if (livePlan_ != nullptr)
            for (const auto& op : livePlan_->ops)
                if (op.kind == engine::OpKind::Device)
                    planned.insert(op.key.deviceKey());

        const auto running = audioRunning_.load(std::memory_order_acquire);
        for (const auto key : factory_.externalKeys())
            if (auto* external = externalDeviceFor(key))
                external->setRendered(running && planned.contains(key));

        plane_.settleParameterEdits();
    }

    /// A mixer move: the same values against the plan already playing. It
    /// escalates itself into a structural publish when a link edit changed the
    /// parameter table's shape, which is the one thing values cannot carry.
    void publishValues() {
        const auto tracks = playedTracks();
        const auto* master = TrackManager::getInstance().getTrack(MASTER_TRACK_ID);
        if (session_ == nullptr || livePlan_ == nullptr || master == nullptr)
            return;

        followLiveRackChannels();

        // A property edit can be one values cannot carry: a bypass takes the
        // device out of the plan, a route moves an edge, a monitor switch
        // decides whether an input op exists at all. Compiling and comparing
        // is the exact question; a list of properties would be one more thing
        // to keep in step with the compiler (#2592).
        if (shape_.exchange(false, std::memory_order_relaxed)) {
            auto compiled = compilePlan(tracks, *master);
            if (engine::planFingerprint(*compiled) != engine::planFingerprint(*livePlan_) ||
                factory_.insertsMoved(TrackManager::getInstance().getTracks(), *master)) {
                publishPlan(std::move(compiled));
                return;
            }
        }

        // Arming is permission for an existing input op to feed a take. With
        // Monitor In it changes no topology, but the epoch still needs the
        // new TakeKey set before the next block. This follows the topology
        // check above so Monitor Auto can first add its input op.
        const auto ids = engine::collectRuntimeStateIds(valueModel(), *master);
        if (ids.takes != publishedTakeKeys_) {
            publishPlan(livePlan_);
            return;
        }

        reconcileRecording();

        engine::PlanValues values;
        report("values", resolveValues(*livePlan_, valueModel(), *master, values));

        // A link edit is a values publish until it reaches something live: then it moves the
        // boundary, which only a plan can carry (#1898).
        if (values.params != nullptr) {
            auto promoted = *livePlan_;
            if (engine::promoteModulatedLiveness(promoted, *values.params)) {
                publishPlan(compilePlan(tracks, *master));
                return;
            }
        }
        report("values", session_->publishValues(std::move(values)).messages);

        // A monitor or route change arrives as a track property, off the same
        // reading of the model as the values above.
        publishRouting(tracks);

        // A lane drawn on a parameter is a values publish, and it is what makes
        // that slot addressed (#2633).
        forgetPluginDriverState();
    }

    /**
     * @brief Publish what every track hears of the live input (#2592, #2553).
     *
     * One snapshot per reading of the model. The store keeps its inputs across
     * a recompile, and they read this.
     */
    void publishRouting(const std::vector<TrackInfo>& tracks) {
        if (session_ == nullptr)
            return;

        if (auto routing = routing_.resolve(tracks, liveAudioFor(tracks)))
            session_->liveInputs().publishRouting(std::move(routing));
    }

    /// The callback channels each track's hardware audio input names. A name
    /// this interface does not have reads silence, and is reported once.
    std::vector<engine::TrackLiveAudio> liveAudioFor(const std::vector<TrackInfo>& tracks) {
        std::vector<engine::TrackLiveAudio> audio;
        std::set<juce::String> unresolved;

        for (const auto& track : tracks) {
            const auto& input = track.audioInputDevice;
            if (input.isEmpty() || input.startsWith("track:"))
                continue;

            const auto found = hardwareInputs_.find(input);
            if (found != hardwareInputs_.end()) {
                audio.push_back({.trackId = track.id, .channels = found->second});
                continue;
            }

            if (!unresolvedInputs_.contains(input))
                juce::Logger::writeToLog("[engine] audio input \"" + input + "\" on track " +
                                         juce::String(track.id) +
                                         " is not on this interface, it renders silence");
            unresolved.insert(input);
        }

        unresolvedInputs_ = std::move(unresolved);
        std::ranges::sort(audio, {}, &engine::TrackLiveAudio::trackId);
        return audio;
    }

    /**
     * @brief Where @p insert's two ends are on the open interface, or nothing (#2279).
     *
     * Nothing leaves the insert unbound, which the executor reports: an end naming a
     * port this interface does not have is an insert that cannot run here.
     */
    std::optional<engine::LiveInsertRoute> routeInsert(const InsertConfig& insert) {
        const auto unresolved = [this](const juce::String& end, const juce::String& name) {
            const auto key = end + ":" + name;
            if (unresolvedInsertEnds_.insert(key).second)
                juce::Logger::writeToLog("[engine] insert " + end + " \"" + name +
                                         "\" is not on this interface, the insert is not run");
            return std::nullopt;
        };

        const auto rate = rate_.load(std::memory_order_relaxed);
        const auto output = deviceOutputAdjustmentSamples_.load(std::memory_order_relaxed);
        const auto input =
            deviceRecordingAdjustmentSamples_.load(std::memory_order_relaxed) - output;

        engine::LiveInsertRoute route;
        auto latency = rate > 0.0 ? std::llround(insert.manualAdjustMs * rate / 1000.0) : 0LL;

        using Endpoint = InsertConfig::Endpoint;
        if (insert.sendType == Endpoint::Audio) {
            const auto found = hardwareOutputs_.find(insert.sendDevice.toStdString());
            if (found == hardwareOutputs_.end() || !found->second.valid())
                return unresolved("send", insert.sendDevice);
            route.sendChannels.push_back(found->second.leftChannel);
            if (found->second.rightChannel >= 0)
                route.sendChannels.push_back(found->second.rightChannel);
            latency += output;
        } else if (insert.sendType == Endpoint::MIDI) {
            route.midi = midiOutputs_.open(insert.sendDevice);
            if (route.midi == nullptr)
                return unresolved("send", insert.sendDevice);
            latency += output;
        }

        if (insert.returnType == Endpoint::Audio) {
            const auto found = hardwareInputs_.find(insert.returnDevice);
            if (found == hardwareInputs_.end() || found->second.empty())
                return unresolved("return", insert.returnDevice);
            route.returnChannels = found->second;
            latency += input;
        } else if (insert.returnType == Endpoint::MIDI) {
            return unresolved("MIDI return", insert.returnDevice);
        }

        // The CC knobs: an unplugged CC port leaves them silent rather than the insert unrun.
        route.control = insert.sendType == Endpoint::MIDI ? route.midi
                        : insert.ccDevice.isNotEmpty()    ? midiOutputs_.open(insert.ccDevice)
                                                          : nullptr;
        if (route.control == nullptr && insert.ccDevice.isNotEmpty() &&
            insert.sendType != Endpoint::MIDI &&
            unresolvedInsertEnds_.insert("cc:" + insert.ccDevice).second)
            juce::Logger::writeToLog("[engine] insert CC port \"" + insert.ccDevice +
                                     "\" is not on this interface, its CCs are not sent");
        route.channel = insert.midiChannel;
        for (const auto& slot : insert.ccSlots)
            route.ccs.emplace_back(slot.paramIndex, slot.ccNumber);

        unresolvedInsertEnds_.erase("send:" + insert.sendDevice);
        unresolvedInsertEnds_.erase("return:" + insert.returnDevice);
        if (route.control != nullptr)
            unresolvedInsertEnds_.erase("cc:" + insert.ccDevice);
        route.latencySamples = static_cast<int>(std::max(0LL, latency));
        return route;
    }

    /// A device plugged in or unplugged since the last structural publish.
    /// Without this the snapshot a route resolves against is the one the last
    /// plan was compiled with, and a track selecting a newly connected device
    /// would resolve to a source nothing pushes under.
    void refreshLiveMidiDevices() {
        sources_.registerAvailableDevices();
        reconcileRecording();
        publishRouting(playedTracks());

        // A MIDI port an insert sends to may have just arrived or gone (#2279).
        midiOutputs_.devicesChanged();
        clockMidiOutputs_.devicesChanged();
        resolveClockPorts();
        if (factory_.holdsInserts()) {
            factory_.rerouteInserts();
            plan_.store(true, std::memory_order_relaxed);
            triggerAsyncUpdate();
        }
    }

    // ===== Arrangement input recording (#2553) =====

    /// What a MIDI take reads: hardware inputs, and the MIDI other tracks hand this one (#3797).
    struct MidiTakeInput {
        std::vector<engine::LiveMidiSourceId> sources;
        std::vector<engine::TrackMidiTap*> fromTracks;

        bool operator==(const MidiTakeInput&) const = default;
    };

    struct ActiveMidiRoute {
        juce::String input;
        MidiTakeInput reads;
        std::optional<int> sessionScene;
        int channel = 0;

        bool operator==(const ActiveMidiRoute&) const = default;
    };

    struct ActiveAudioRoute {
        juce::String input;
        std::vector<int> channels;
        std::uint64_t deviceGeneration = 0;
        std::optional<int> sessionScene;

        bool operator==(const ActiveAudioRoute&) const = default;
    };

    struct ClosingTake {
        bool createClip = true;
        bool releaseSessionOnSuccess = false;
        std::optional<int> pendingSessionScene;
    };

    int planRecordingAdjustmentSamples() const {
        return session_ == nullptr ? 0 : std::max(0, session_->latencySamples());
    }

    int boundedRecordingAdjustment(std::int64_t samples) const {
        const auto limit = static_cast<std::int64_t>(std::clamp(
            rate_.load() * 3.0, 0.0, static_cast<double>(std::numeric_limits<int>::max())));
        return static_cast<int>(std::clamp(samples, -limit, limit));
    }

    int midiRecordingAdjustmentSamples() const {
        const auto sum = static_cast<std::int64_t>(
                             deviceOutputAdjustmentSamples_.load(std::memory_order_relaxed)) +
                         planRecordingAdjustmentSamples();
        return boundedRecordingAdjustment(sum);
    }

    int audioRecordingAdjustmentSamples() const {
        const auto sum = static_cast<std::int64_t>(
                             deviceRecordingAdjustmentSamples_.load(std::memory_order_relaxed)) +
                         planRecordingAdjustmentSamples();
        return boundedRecordingAdjustment(sum);
    }

    bool hasActiveAudioTakes() const {
        return std::ranges::any_of(audioRecordingRoutes_, [this](const auto& entry) {
            return !closingAudioTakes_.contains(entry.first);
        });
    }

    bool hasActiveMidiTakes() const {
        return std::ranges::any_of(recordingRoutes_, [this](const auto& entry) {
            return !closingMidiTakes_.contains(entry.first);
        });
    }

    bool hasClosingTake(TrackId trackId) const {
        return closingAudioTakes_.contains(trackId) || closingMidiTakes_.contains(trackId);
    }

    bool frozen(TrackId trackId) const {
        return std::ranges::any_of(
            frozen_, [trackId](const FrozenTrack& track) { return track.trackId == trackId; });
    }

    /// Whether @p track may record, whatever its input.
    bool armedToRecord(const TrackInfo& track) const {
        return track.recordArmed && track.takesExternalInput() && !frozen(track.id);
    }

    static bool sendsMidiTo(const TrackInfo& sender, const TrackInfo& track) {
        return sender.midiOutputDevice == "track:" + juce::String(track.id);
    }

    /// Whether another track may hand @p track MIDI to record: its input names one, or one's MIDI
    /// Out names it.
    static bool takesTrackMidi(const TrackInfo& track) {
        return track.audioInputDevice.isEmpty() &&
               (track.midiInputDevice.startsWith("track:") ||
                std::ranges::any_of(
                    TrackManager::getInstance().getTracks(),
                    [&](const auto& sender) { return sendsMidiTo(sender, track); }));
    }

    bool recordsTrackMidi(const TrackInfo& track) const {
        return armedToRecord(track) && takesTrackMidi(track);
    }

    /// A take keeps a tap past its route, so the live plan says whether anything feeds it.
    bool routeIsLive(const engine::OpKey& route) const {
        return livePlan_ != nullptr &&
               std::ranges::any_of(livePlan_->ops, [&](const auto& op) { return op.key == route; });
    }

    /// The taps on the MIDI other tracks hand @p track. An input track whose MIDI Out names
    /// @p track as well is one connection, carried by the MIDI Out.
    std::vector<engine::TrackMidiTap*> midiFromTracks(const TrackInfo& track) const {
        std::vector<engine::TrackMidiTap*> taps;
        if (session_ == nullptr || !takesTrackMidi(track))
            return taps;

        for (const auto& sender : TrackManager::getInstance().getTracks())
            if (sendsMidiTo(sender, track) && routeIsLive(engine::midiOutRouteKey(sender.id)))
                taps.push_back(session_->midiOutTap(sender.id));
        // Compiled only for an input its MIDI Out does not already carry.
        if (track.midiInputDevice.startsWith("track:") &&
            routeIsLive(engine::midiInputRouteKey(track.id)))
            taps.push_back(session_->midiInputTap(track.id));

        std::erase(taps, nullptr);
        std::ranges::sort(taps, std::less<>{});
        return taps;
    }

    std::vector<engine::LiveMidiSourceId> recordingDevices(
        const TrackInfo& track, const std::vector<engine::LiveMidiSourceId>& devices) {
        if (track.midiInputDevice.isEmpty() || track.midiInputDevice.startsWith("track:"))
            return {};
        if (track.midiInputDevice == "all")
            return devices;

        const auto source = sources_.resolveRoute(track.midiInputDevice);
        if (source == LiveMidiSources::kNoSource ||
            std::ranges::find(devices, source) == devices.end())
            return {};
        return {source};
    }

    std::optional<MidiTakeInput> recordingMidiInput(
        const TrackInfo& track, const std::vector<engine::LiveMidiSourceId>& devices) {
        if (!armedToRecord(track))
            return std::nullopt;

        MidiTakeInput reads{.sources = recordingDevices(track, devices),
                            .fromTracks = midiFromTracks(track)};
        if (reads.sources.empty() && reads.fromTracks.empty())
            return std::nullopt;
        return reads;
    }

    static ActiveMidiRoute midiRouteFor(const TrackInfo& track, MidiTakeInput reads,
                                        std::optional<int> sessionScene) {
        // The input channel picks from hardware inputs; a track's MIDI arrives whole.
        const auto channel = reads.sources.empty() ? 0 : track.midiInputChannel;
        return {.input = track.midiInputDevice,
                .reads = std::move(reads),
                .sessionScene = sessionScene,
                .channel = channel};
    }

    std::optional<std::vector<int>> recordingChannels(const TrackInfo& track) const {
        if (!track.recordArmed || !track.takesExternalInput() || frozen(track.id) ||
            track.audioInputDevice.isEmpty())
            return std::nullopt;

        // Another track's output: the channels of the tap its input meter feeds (#3632).
        if (track.audioInputDevice.startsWith("track:")) {
            const auto* tap = session_ != nullptr ? session_->trackInputTap(track.id) : nullptr;
            if (tap == nullptr || tap->numChannels() <= 0)
                return std::nullopt;
            std::vector<int> channels(static_cast<std::size_t>(tap->numChannels()));
            std::iota(channels.begin(), channels.end(), 0);
            return channels;
        }

        const auto input = hardwareInputs_.find(track.audioInputDevice);
        if (input == hardwareInputs_.end() || input->second.empty())
            return std::nullopt;
        return input->second;
    }

    /// Why Record would not start now, or nothing when it would (#3632).
    juce::String recordingBlocker() {
        if (session_ == nullptr || !audioRunning_.load(std::memory_order_acquire))
            return "The audio device is not running.";
        if (offlineRenders_ > 0)
            return "A render or bounce is in progress.";

        sources_.registerAvailableDevices();
        const auto devices = sources_.deviceSources();
        juce::StringArray why;
        bool armed = false;
        for (const auto& track : TrackManager::getInstance().getTracks()) {
            if (!track.recordArmed)
                continue;
            armed = true;
            if (recordingChannels(track) || recordingMidiInput(track, devices))
                return {};

            const auto name = "'" + track.name + "'";
            if (frozen(track.id))
                why.add(name + " is frozen");
            else if (!track.takesExternalInput())
                why.add(name + " takes no input");
            else if (track.audioInputDevice.isEmpty() && track.midiInputDevice.isEmpty())
                why.add(name + " has no input");
            else if (track.audioInputDevice.startsWith("track:"))
                why.add(name + " has no signal from its input track");
            else if (track.audioInputDevice.isEmpty() && track.midiInputDevice.startsWith("track:"))
                why.add(name + " gets no MIDI from its input track");
            else if (track.audioInputDevice.isEmpty() && track.midiInputDevice == "all")
                why.add(name + " has no MIDI input connected");
            else if (track.audioInputDevice.isNotEmpty())
                why.add(name + "'s input '" + track.audioInputDevice +
                        "' is not on this audio interface");
            else
                why.add(name + "'s MIDI input '" + track.midiInputDevice + "' is not connected");
        }
        if (!armed)
            return "No track is armed for recording.";
        return "No armed track can record: " + why.joinIntoString("; ") + ".";
    }

    bool previewTakeActive(const engine::TakeKey& key) const {
        return key.material == engine::RecordMaterial::audio
                   ? audioRecordingRoutes_.contains(key.trackId) &&
                         !closingAudioTakes_.contains(key.trackId)
                   : recordingRoutes_.contains(key.trackId) &&
                         !closingMidiTakes_.contains(key.trackId);
    }

    void erasePreview(const engine::TakeKey& key) {
        previewReadings_.erase(key);
        const auto preview = recordingPreviews_.find(key.trackId);
        if (preview != recordingPreviews_.end() &&
            preview->second.isAudioRecording == (key.material == engine::RecordMaterial::audio))
            recordingPreviews_.erase(preview);
    }

    /// Puts on each track's live table the rack channel its MIDI input plays now, which is where
    /// a take in flight records it (#3938).
    void followLiveRackChannels() {
        for (const auto& [trackId, live] : liveRackChannels_) {
            const auto* track = TrackManager::getInstance().getTrack(trackId);
            const auto* rack = track != nullptr ? multichannelRackOf(*track) : nullptr;
            for (int midiChannel = 1; midiChannel <= 16; ++midiChannel)
                live->set(midiChannel, rack != nullptr ? playedLiveChannel(*rack, midiChannel) : 0);
        }
    }

    /// The live table of @p trackId, read by its takes.
    std::shared_ptr<const engine::LiveRackChannels> liveRackChannelsFor(TrackId trackId) {
        auto& live = liveRackChannels_[trackId];
        if (live == nullptr)
            live = std::make_shared<engine::LiveRackChannels>();
        followLiveRackChannels();
        return live;
    }

    void startMidiTake(const TrackInfo& track, MidiTakeInput reads,
                       std::optional<int> sessionScene = {}) {
        if (session_ == nullptr)
            return;

        const auto adjustment = midiRecordingAdjustmentSamples();
        auto route = midiRouteFor(track, std::move(reads), sessionScene);
        recordingRoutes_[track.id] = route;
        const engine::TakeKey key{track.id, engine::RecordMaterial::midi};
        erasePreview(key);
        session_->startTake(
            key,
            {.target =
                 sessionScene ? engine::RecordTarget::slot : engine::RecordTarget::arrangement,
             .scene = sessionScene.value_or(-1),
             .maxNotes = kRecordingPreviewNotes},
            [this, route = std::move(route), adjustment, sessionScene, trackId = track.id,
             rackChannels = liveRackChannelsFor(track.id)](engine::RecordTap& tap) mutable {
                engine::MidiTakeRecorderSettings settings;
                settings.rackChannels = std::move(rackChannels);
                settings.trackInputs = std::move(route.reads.fromTracks);
                // Another track's MIDI is not late: alone it is owed no correction, and beside
                // an input it is read back by one, which cannot be negative.
                if (settings.trackInputs.empty())
                    settings.latencySamples = adjustment;
                else if (!route.reads.sources.empty())
                    settings.latencySamples = std::max(0, adjustment);
                settings.sources = std::move(route.reads.sources);
                settings.channel = route.channel;
                if (sessionScene)
                    settings.slot = session_->slotRunTarget({trackId, *sessionScene});
                auto recorder = std::make_unique<engine::MidiTakeRecorder>(session_->liveInputs(),
                                                                           tap, settings);
                recordThread_.add(recorder->stream());
                return recorder;
            });
    }

    void startAudioTake(const TrackInfo& track, std::vector<int> channels,
                        std::optional<int> sessionScene = {}) {
        if (session_ == nullptr)
            return;

        const auto adjustment = audioRecordingAdjustmentSamples();
        const auto generation = inputGeneration_.load(std::memory_order_relaxed);
        audioRecordingRoutes_[track.id] = ActiveAudioRoute{.input = track.audioInputDevice,
                                                           .channels = channels,
                                                           .deviceGeneration = generation,
                                                           .sessionScene = sessionScene};
        const engine::TakeKey key{track.id, engine::RecordMaterial::audio};
        erasePreview(key);
        session_->startTake(
            key,
            {.target =
                 sessionScene ? engine::RecordTarget::slot : engine::RecordTarget::arrangement,
             .scene = sessionScene.value_or(-1),
             .maxPeaks = kRecordingPreviewPeaks},
            [this, channels = std::move(channels), adjustment, sessionScene,
             fromTrack = track.audioInputDevice.startsWith("track:"),
             trackId = track.id](engine::RecordTap& tap) {
                engine::TakeRecorderSettings settings;
                settings.channels = channels;
                // A track's output arrives with the block that made it, so nothing to correct.
                settings.latencySamples = fromTrack ? 0 : adjustment;
                if (fromTrack)
                    settings.trackInput = session_->trackInputTap(trackId);
                settings.directory = ProjectManager::getInstance().getRecordingsDirectory();
                settings.name = "Track " + juce::String(trackId);
                if (sessionScene)
                    settings.slot = session_->slotRunTarget({trackId, *sessionScene});
                auto recorder = std::make_unique<engine::TakeRecorder>(
                    session_->liveInputs(), context_, tap, std::move(settings));
                recordThread_.add(recorder->stream());
                return recorder;
            });
    }

    /// A stretch of the ring, by frame.
    struct KeepRange {
        std::int64_t first = 0;
        std::int64_t end = 0;
    };

    /// What KEEP takes (#2311): the most recent of the latest transport pass's last
    /// @p bars bars, and the latest phrase heard while stopped with a tail, at most
    /// @p bars bars at the tempo under the playhead.
    std::optional<KeepRange> planKeep(const engine::CaptureMeter& ring, int bars) const {
        const auto rate = captureRingRate_;
        if (rate <= 0.0)
            return std::nullopt;
        const auto toFrames = [rate](double seconds) {
            return static_cast<std::int64_t>(std::llround(seconds * rate));
        };

        if (!ring.phrase.empty() && ring.phrase.end > ring.pass.end) {
            constexpr double kTailSeconds = 1.0;
            const auto end = std::min(ring.writtenFrames, ring.phrase.end + toFrames(kTailSeconds));
            const auto at = playheadBeat();
            const auto where = map_.barsAndBeatsAt(at);
            const auto longest = std::max(1, bars) * where.numerator * 4.0 / where.denominator *
                                 60.0 / map_.bpmAt(at);
            const auto first =
                std::max({ring.phrase.start, end - toFrames(longest), ring.oldestReadable});
            return end > first ? std::optional(KeepRange{first, end}) : std::nullopt;
        }

        if (ring.pass.empty())
            return std::nullopt;
        const auto startBeat =
            std::max(ring.passBeats.start, engine::barsBefore(map_, ring.passBeats.end, bars));
        const auto first =
            std::max(ring.pass.start, ring.pass.end - toFrames(map_.beatToTime(ring.passBeats.end) -
                                                               map_.beatToTime(startBeat)));
        return ring.pass.end > first ? std::optional(KeepRange{first, ring.pass.end})
                                     : std::nullopt;
    }

    double playheadBeat() const {
        return session_ != nullptr ? session_->positionBeats() : 0.0;
    }

    /// The beat @p frame lands on: where it was heard when the latest pass holds all of
    /// @p range, and otherwise from the playhead on.
    std::function<double(std::int64_t)> placement(const engine::CaptureMeter& ring,
                                                  KeepRange range) const {
        const auto heard =
            !ring.pass.empty() && range.first >= ring.pass.start && range.end <= ring.pass.end;
        const auto anchorFrame = heard ? ring.pass.end : range.first;
        const auto anchorTime = map_.beatToTime(heard ? ring.passBeats.end : playheadBeat());
        return [this, anchorFrame, anchorTime, rate = captureRingRate_](std::int64_t frame) {
            return map_.timeToBeat(anchorTime + static_cast<double>(frame - anchorFrame) / rate);
        };
    }

    /// The device notes the ring heard inside @p range, by source, in frames.
    struct HeardNote {
        engine::LiveMidiSourceId source = engine::kAnyLiveMidiSource;
        std::int64_t start = 0;
        std::int64_t end = 0;
        int note = 0;
        int velocity = 0;
    };
    std::vector<HeardNote> heardNotes(KeepRange range) const {
        if (captureHistory_ == nullptr)
            return {};
        const auto devices = sources_.everyDeviceSource();
        std::map<std::tuple<int, int, int>, HeardNote> held;
        std::vector<HeardNote> notes;
        for (const auto& event : captureHistory_->midiFrom(range.first)) {
            if (event.frame >= range.end || event.size < 3 || !devices.contains(event.source))
                continue;
            const auto status = event.bytes[0] & 0xf0;
            const auto key = std::tuple{event.source, event.bytes[0] & 0x0f, event.bytes[1] & 0x7f};
            if (status == 0x90 && event.bytes[2] > 0) {
                held[key] = {event.source, event.frame, range.end, event.bytes[1] & 0x7f,
                             event.bytes[2]};
            } else if (status == 0x80 || status == 0x90) {
                if (const auto on = held.find(key); on != held.end()) {
                    notes.push_back(on->second);
                    notes.back().end = event.frame;
                    held.erase(on);
                }
            }
        }
        // Still held when the range ends: they end with it.
        for (const auto& [key, note] : held)
            notes.push_back(note);
        std::ranges::sort(notes, {}, &HeardNote::start);
        return notes;
    }

    /// @p range of the ring onto the timeline as one undo step (#3053): its audio on a new
    /// Capture track, its notes on a new track for each input that played them.
    RecentCaptureResult importRecent(std::int64_t first, std::int64_t end, bool audio, bool midi) {
        if (captureHistory_ == nullptr)
            return RecentCaptureResult::failed("The capture buffer is off");
        const auto ring = captureHistory_->meter(1);
        const KeepRange range{std::max(first, ring.oldestReadable),
                              std::min(end, ring.writtenFrames)};
        if (range.end <= range.first)
            return RecentCaptureResult::failed("That stretch has already left the capture buffer");

        const auto beatAt = placement(ring, range);
        const auto startBeat = beatAt(range.first);
        const auto lengthBeats = beatAt(range.end) - startBeat;
        const auto notes = midi ? heardNotes(range) : std::vector<HeardNote>{};
        if (!audio && notes.empty())
            return RecentCaptureResult::failed("No notes were played in that stretch");

        RecentCaptureResult result{
            .success = true, .startBeat = startBeat, .lengthBeats = lengthBeats};
        CompoundOperationScope scope("Keep Recent");

        if (audio) {
            juce::AudioBuffer<float> buffer;
            if (!captureHistory_->read(range.first, range.end - range.first, buffer))
                return RecentCaptureResult::failed(
                    "That audio has already left the capture buffer");
            auto folder = ProjectManager::getInstance().getRecordingsDirectory();
            folder.createDirectory();
            const auto file = folder.getNonexistentChildFile("Capture", ".wav");
            {
                std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
                juce::WavAudioFormat wav;
                auto writer =
                    stream != nullptr
                        ? wav.createWriterFor(stream, juce::AudioFormatWriterOptions()
                                                          .withSampleRate(captureRingRate_)
                                                          .withNumChannels(buffer.getNumChannels())
                                                          .withBitsPerSample(24))
                        : nullptr;
                if (writer == nullptr ||
                    !writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()))
                    return RecentCaptureResult::failed("The capture could not be written to " +
                                                       file.getFullPathName());
            }
            result.filePath = file.getFullPathName();

            auto createTrack =
                std::make_unique<CreateTrackCommand>(TrackType::Media, "Capture Audio");
            auto* created = createTrack.get();
            UndoManager::getInstance().executeCommand(std::move(createTrack));
            result.trackId = created->getCreatedTrackId();
            if (result.trackId == INVALID_TRACK_ID)
                return RecentCaptureResult::failed("The capture track could not be created");
            landTake(result.trackId, ClipView::Arrangement, [&] {
                result.clipId = ClipManager::getInstance().createRecordedAudioClip(
                    result.trackId, RecordedAudioClipData{.startBeat = startBeat,
                                                          .lengthBeats = lengthBeats,
                                                          .filePath = result.filePath});
                return result.clipId;
            });
            if (result.clipId == INVALID_CLIP_ID)
                return RecentCaptureResult::failed("The captured clip could not be placed");
        }

        // Notes keep the input they came from: each input gets a new track of its own,
        // named after its device, so two instruments played at once stay apart.
        std::map<engine::LiveMidiSourceId, std::vector<MidiNote>> byInput;
        for (const auto& note : notes) {
            const auto noteStart = beatAt(note.start);
            byInput[note.source].push_back(
                {.noteNumber = note.note,
                 .velocity = note.velocity,
                 .startBeat = noteStart - startBeat,
                 .lengthBeats = std::max(1.0 / 64.0, beatAt(note.end) - noteStart)});
        }
        // "Capture MIDI", and the device's own name beside it when several played.
        const auto devices = MidiBridge::getInstance().getAvailableMidiInputs();
        const auto nameFor = [&](engine::LiveMidiSourceId source) {
            if (byInput.size() == 1)
                return juce::String("Capture MIDI");
            const auto id = sources_.deviceIdOf(source);
            const auto device = std::ranges::find(devices, id, &MidiDeviceInfo::id);
            return "Capture MIDI - " + (device != devices.end() ? device->name : id);
        };
        for (auto& [source, clipNotes] : byInput) {
            auto createTrack =
                std::make_unique<CreateTrackCommand>(TrackType::Media, nameFor(source));
            auto* created = createTrack.get();
            UndoManager::getInstance().executeCommand(std::move(createTrack));
            const auto trackId = created->getCreatedTrackId();
            if (trackId == INVALID_TRACK_ID)
                return RecentCaptureResult::failed(
                    "The captured MIDI's track could not be created");

            auto createClip = std::make_unique<CreateClipCommand>(
                ClipType::MIDI, trackId, BeatPosition{startBeat}, BeatDuration{lengthBeats},
                juce::String{}, ClipView::Arrangement);
            auto* clip = createClip.get();
            UndoManager::getInstance().executeCommand(std::move(createClip));
            if (clip->getCreatedClipId() == INVALID_CLIP_ID)
                return RecentCaptureResult::failed("The captured MIDI could not be placed");
            UndoManager::getInstance().executeCommand(std::make_unique<AddMultipleMidiNotesCommand>(
                clip->getCreatedClipId(), std::move(clipNotes), "Keep Recent MIDI"));

            if (result.midiTrackId == INVALID_TRACK_ID) {
                result.midiTrackId = trackId;
                result.midiClipId = clip->getCreatedClipId();
            }
        }
        return result;
    }

    /// KEEP (#2311): what planKeep finds, as notes when a device was played in it and as
    /// audio otherwise.
    RecentCaptureResult captureRecentMaster(int bars) {
        if (captureHistory_ == nullptr)
            return RecentCaptureResult::failed("The capture buffer is off");
        const auto plan = planKeep(captureHistory_->meter(1), bars);
        if (!plan)
            return RecentCaptureResult::failed(
                "Nothing has been heard since the capture buffer started");
        const auto played = !heardNotes(*plan).empty();
        return importRecent(plan->first, plan->end, !played, played);
    }

    /// Create a take's clip through @p create and make it one undo step (#2951).
    template <typename Create>
    static bool landTake(TrackId trackId, ClipView view, Create&& create) {
        auto before = RecordTakeCommand::snapshot(trackId, view);
        if (create() == INVALID_CLIP_ID)
            return false;
        UndoManager::getInstance().executeCommand(
            std::make_unique<RecordTakeCommand>(trackId, view, std::move(before)));
        return true;
    }

    bool materializeMidi(engine::ClosedTake closed, bool createClip = true,
                         std::optional<int> sessionScene = {}) {
        if (closed.take == nullptr)
            return false;

        recordThread_.remove(closed.take->stream());
        auto* recorder = dynamic_cast<engine::MidiTakeRecorder*>(closed.take.get());
        if (recorder == nullptr)
            return false;

        auto take = recorder->finish(map_);
        if (take.eventsLost > 0 || take.messagesDropped > 0 || take.passesLost > 0)
            juce::Logger::writeToLog("[engine] MIDI take track " +
                                     juce::String(closed.key.trackId) + ": " +
                                     juce::String(take.eventsLost) + " events lost, " +
                                     juce::String(take.messagesDropped) + " messages dropped, " +
                                     juce::String(take.passesLost) + " pass boundaries lost");

        if (take.empty() || !createClip)
            return false;

        if (TrackManager::getInstance().getTrack(closed.key.trackId) == nullptr) {
            juce::Logger::writeToLog("[engine] discarded MIDI take for deleted track " +
                                     juce::String(closed.key.trackId));
            return false;
        }

        RecordedMidiClipData data{.startBeat = take.startBeat,
                                  .lengthBeats = take.lengthBeats,
                                  .active = std::move(take.active),
                                  .takeModel = std::move(take.clip)};
        if (sessionScene)
            data.startBeat = 0.0;
        auto& clips = ClipManager::getInstance();
        bool collisionFallback = false;
        if (sessionScene &&
            clips.getClipInSlot(closed.key.trackId, *sessionScene) != INVALID_CLIP_ID) {
            juce::Logger::writeToLog("[engine] Session MIDI target was filled during capture; "
                                     "preserving take in Arrangement");
            sessionScene.reset();
            collisionFallback = true;
            data.startBeat = take.startBeat;
        }
        const auto view = sessionScene ? ClipView::Session : ClipView::Arrangement;
        return landTake(closed.key.trackId, view,
                        [&] {
                            return clips.createRecordedMidiClip(
                                closed.key.trackId, std::move(data),
                                collisionFallback ? ClipOverlapPolicy::PreserveExisting
                                                  : ClipOverlapPolicy::ResolveOverlaps,
                                view, sessionScene.value_or(-1));
                        }) &&
               sessionScene.has_value();
    }

    bool materializeAudio(engine::ClosedTake closed, bool createClip = true,
                          std::optional<int> sessionScene = {}) {
        if (closed.take == nullptr)
            return false;

        recordThread_.remove(closed.take->stream());
        auto* recorder = dynamic_cast<engine::TakeRecorder*>(closed.take.get());
        if (recorder == nullptr)
            return false;

        auto take = recorder->finish();
        if (take.samplesLost > 0 || take.passesLost > 0 || take.failed)
            juce::Logger::writeToLog(
                "[engine] audio take track " + juce::String(closed.key.trackId) + ": " +
                juce::String(take.samplesLost) + " samples lost, " + juce::String(take.passesLost) +
                " pass boundaries lost" + (take.failed ? ", file write failed" : ""));

        if (take.empty() || !createClip)
            return false;

        if (TrackManager::getInstance().getTrack(closed.key.trackId) == nullptr) {
            juce::Logger::writeToLog("[engine] discarded audio take for deleted track " +
                                     juce::String(closed.key.trackId));
            return false;
        }

        RecordedAudioClipData data{.startBeat = take.startBeat,
                                   .lengthBeats = take.lengthBeats,
                                   .filePath = take.file.getFullPathName(),
                                   .takeModel = std::move(take.clip)};
        if (sessionScene)
            data.startBeat = 0.0;
        auto& clips = ClipManager::getInstance();
        bool collisionFallback = false;
        if (sessionScene &&
            clips.getClipInSlot(closed.key.trackId, *sessionScene) != INVALID_CLIP_ID) {
            juce::Logger::writeToLog("[engine] Session audio target was filled during capture; "
                                     "preserving take in Arrangement");
            sessionScene.reset();
            collisionFallback = true;
            data.startBeat = take.startBeat;
        }
        const auto view = sessionScene ? ClipView::Session : ClipView::Arrangement;
        return landTake(closed.key.trackId, view,
                        [&] {
                            return clips.createRecordedAudioClip(
                                closed.key.trackId, std::move(data),
                                collisionFallback ? ClipOverlapPolicy::PreserveExisting
                                                  : ClipOverlapPolicy::ResolveOverlaps,
                                view, sessionScene.value_or(-1));
                        }) &&
               sessionScene.has_value();
    }

    bool harvestClosedTakes(bool createClips = true) {
        if (session_ == nullptr)
            return false;

        bool removedSessionTarget = false;
        bool harvested = false;
        std::vector<engine::SlotKey> releases;

        // Takes that close together are one recording pass, so one undo step.
        UndoManager::getInstance().beginCompoundOperation("Record");
        for (auto& closed : session_->takeClosedTakes()) {
            harvested = true;
            const auto trackId = closed.key.trackId;
            if (closed.key.material == engine::RecordMaterial::audio) {
                const auto route = audioRecordingRoutes_.find(trackId);
                const auto scene = route == audioRecordingRoutes_.end()
                                       ? std::optional<int>{}
                                       : route->second.sessionScene;
                auto launchedScene = std::optional<int>{};
                if (const auto target = sessionSlotTargets_.find(trackId);
                    target != sessionSlotTargets_.end() && target->second.launched)
                    launchedScene = target->second.scene;
                auto closeSettings = ClosingTake{.createClip = createClips};
                if (const auto closing = closingAudioTakes_.find(trackId);
                    closing != closingAudioTakes_.end()) {
                    closeSettings = closing->second;
                    closingAudioTakes_.erase(closing);
                }
                if (scene)
                    removedSessionTarget |= sessionSlotTargets_.erase(trackId) > 0;
                audioRecordingRoutes_.erase(trackId);
                erasePreview(closed.key);
                const auto handedOver =
                    materializeAudio(std::move(closed), closeSettings.createClip, scene);
                const auto releaseScene = launchedScene ? launchedScene : scene;
                if (releaseScene && (!handedOver || closeSettings.releaseSessionOnSuccess))
                    releases.push_back({trackId, *releaseScene});
                if (closeSettings.pendingSessionScene) {
                    sessionSlotTargets_[trackId] = {.scene = *closeSettings.pendingSessionScene};
                    removedSessionTarget = true;
                }
                continue;
            }
            const auto route = recordingRoutes_.find(trackId);
            const auto scene =
                route == recordingRoutes_.end() ? std::optional<int>{} : route->second.sessionScene;
            auto launchedScene = std::optional<int>{};
            if (const auto target = sessionSlotTargets_.find(trackId);
                target != sessionSlotTargets_.end() && target->second.launched)
                launchedScene = target->second.scene;
            auto closeSettings = ClosingTake{.createClip = createClips};
            if (const auto closing = closingMidiTakes_.find(trackId);
                closing != closingMidiTakes_.end()) {
                closeSettings = closing->second;
                closingMidiTakes_.erase(closing);
            }
            if (scene)
                removedSessionTarget |= sessionSlotTargets_.erase(trackId) > 0;
            recordingRoutes_.erase(trackId);
            erasePreview(closed.key);
            const auto handedOver =
                materializeMidi(std::move(closed), closeSettings.createClip, scene);
            const auto releaseScene = launchedScene ? launchedScene : scene;
            if (releaseScene && (!handedOver || closeSettings.releaseSessionOnSuccess))
                releases.push_back({trackId, *releaseScene});
            if (closeSettings.pendingSessionScene) {
                sessionSlotTargets_[trackId] = {.scene = *closeSettings.pendingSessionScene};
                removedSessionTarget = true;
            }
        }
        UndoManager::getInstance().endCompoundOperation();

        if (!releases.empty()) {
            engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());
            for (const auto& key : releases)
                gesture.backToArrangement(key);
        }
        if (removedSessionTarget) {
            launcher_.recordTargetsChanged();
            publishClips();
        }
        return harvested;
    }

    bool stopMidiTake(TrackId trackId, bool createClip = true, bool allowPostRoll = true,
                      bool releaseSessionOnSuccess = false) {
        if (session_ == nullptr)
            return false;

        if (auto closing = closingMidiTakes_.find(trackId); closing != closingMidiTakes_.end()) {
            closing->second.createClip &= createClip;
            closing->second.releaseSessionOnSuccess |= releaseSessionOnSuccess;
            if (allowPostRoll)
                return true;
            createClip = closing->second.createClip;
            closingMidiTakes_.erase(closing);
        }

        const auto route = recordingRoutes_.find(trackId);
        const auto scene =
            route == recordingRoutes_.end() ? std::optional<int>{} : route->second.sessionScene;
        const engine::TakeKey key{trackId, engine::RecordMaterial::midi};
        erasePreview(key);
        if (allowPostRoll) {
            auto stopped = session_->stopTakeAfterPostRoll(key);
            if (stopped.deferred) {
                closingMidiTakes_[trackId] = {.createClip = createClip,
                                              .releaseSessionOnSuccess = releaseSessionOnSuccess};
                return true;
            }
            recordingRoutes_.erase(trackId);
            return materializeMidi(std::move(stopped.closed), createClip, scene);
        }

        recordingRoutes_.erase(trackId);
        return materializeMidi(session_->stopTake(key), createClip, scene);
    }

    bool stopAudioTake(TrackId trackId, bool createClip = true, bool allowPostRoll = true,
                       bool releaseSessionOnSuccess = false) {
        if (session_ == nullptr)
            return false;

        if (auto closing = closingAudioTakes_.find(trackId); closing != closingAudioTakes_.end()) {
            closing->second.createClip &= createClip;
            closing->second.releaseSessionOnSuccess |= releaseSessionOnSuccess;
            if (allowPostRoll)
                return true;
            createClip = closing->second.createClip;
            closingAudioTakes_.erase(closing);
        }

        const auto route = audioRecordingRoutes_.find(trackId);
        const auto scene = route == audioRecordingRoutes_.end() ? std::optional<int>{}
                                                                : route->second.sessionScene;
        const engine::TakeKey key{trackId, engine::RecordMaterial::audio};
        erasePreview(key);
        if (allowPostRoll) {
            auto stopped = session_->stopTakeAfterPostRoll(key);
            if (stopped.deferred) {
                closingAudioTakes_[trackId] = {.createClip = createClip,
                                               .releaseSessionOnSuccess = releaseSessionOnSuccess};
                return true;
            }
            audioRecordingRoutes_.erase(trackId);
            return materializeAudio(std::move(stopped.closed), createClip, scene);
        }

        audioRecordingRoutes_.erase(trackId);
        return materializeAudio(session_->stopTake(key), createClip, scene);
    }

    void stopRecording(bool createClips = true, bool allowPostRoll = true) {
        arrangementPunchActive_.store(false, std::memory_order_release);
        sessionPunchPending_.store(false, std::memory_order_release);
        const auto invalidatePunch = punch_.recordingRequested;
        if (punch_.recordingRequested) {
            punch_.recordingRequested = false;
            ++punch_.recordingGeneration;
            publishTransport();
        }
        recording_ = false;
        arrangementRecording_ = false;
        for (auto& [trackId, closing] : closingMidiTakes_) {
            juce::ignoreUnused(trackId);
            closing.pendingSessionScene.reset();
        }
        for (auto& [trackId, closing] : closingAudioTakes_) {
            juce::ignoreUnused(trackId);
            closing.pendingSessionScene.reset();
        }
        sessionCapture_.disarm(createClips);
        if (invalidatePunch)
            sessionCapture_.invalidateRecordingGeneration(punch_.recordingGeneration);
        const auto active = recordingRoutes_;
        std::vector<engine::SlotKey> releases;
        for (const auto& [trackId, unused] : active) {
            juce::ignoreUnused(unused);
            const auto target = sessionSlotTargets_.find(trackId);
            const auto launched = target != sessionSlotTargets_.end() && target->second.launched;
            const auto handedOver = stopMidiTake(trackId, createClips, allowPostRoll, false);
            if (launched && !handedOver)
                releases.push_back({trackId, target->second.scene});
        }
        const auto activeAudio = audioRecordingRoutes_;
        for (const auto& [trackId, unused] : activeAudio) {
            juce::ignoreUnused(unused);
            const auto target = sessionSlotTargets_.find(trackId);
            const auto launched = target != sessionSlotTargets_.end() && target->second.launched;
            const auto handedOver = stopAudioTake(trackId, createClips, allowPostRoll, false);
            if (launched && !handedOver)
                releases.push_back({trackId, target->second.scene});
        }
        if (session_ != nullptr && !releases.empty()) {
            engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());
            for (const auto& key : releases)
                gesture.backToArrangement(key);
        }
        std::erase_if(sessionSlotTargets_,
                      [this](const auto& entry) { return !hasClosingTake(entry.first); });
        launcher_.recordTargetsChanged();
        harvestClosedTakes(createClips);
        publishClips();
    }

    struct SessionSlotTarget {
        int scene = -1;
        bool launched = false;
        std::uint64_t launchedAtCallback = 0;
    };

    void stopSessionMaterialTakes(TrackId trackId, bool createClip = true,
                                  bool releaseSessionOnSuccess = false) {
        if (const auto route = recordingRoutes_.find(trackId);
            route != recordingRoutes_.end() && route->second.sessionScene)
            stopMidiTake(trackId, createClip, true, releaseSessionOnSuccess);
        if (const auto route = audioRecordingRoutes_.find(trackId);
            route != audioRecordingRoutes_.end() && route->second.sessionScene)
            stopAudioTake(trackId, createClip, true, releaseSessionOnSuccess);
    }

    void setPendingSessionScene(TrackId trackId, std::optional<int> scene) {
        if (auto closing = closingMidiTakes_.find(trackId); closing != closingMidiTakes_.end())
            closing->second.pendingSessionScene = scene;
        if (auto closing = closingAudioTakes_.find(trackId); closing != closingAudioTakes_.end())
            closing->second.pendingSessionScene = scene;
    }

    void armSessionSlotRecording(TrackId trackId, int sceneIndex) {
        if (trackId == INVALID_TRACK_ID || sceneIndex < 0 ||
            TrackManager::getInstance().getTrack(trackId) == nullptr ||
            ClipManager::getInstance().getClipInSlot(trackId, sceneIndex) != INVALID_CLIP_ID)
            return;

        const auto found = sessionSlotTargets_.find(trackId);
        if (found != sessionSlotTargets_.end() && found->second.scene == sceneIndex) {
            auto deferred = false;
            if (found->second.launched) {
                stopSessionMaterialTakes(trackId, true, true);
                deferred = hasClosingTake(trackId);
                if (session_ != nullptr && !deferred) {
                    engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());
                    gesture.backToArrangement({trackId, found->second.scene});
                }
            }
            if (deferred)
                setPendingSessionScene(trackId, {});
            else
                sessionSlotTargets_.erase(found);
        } else {
            auto deferred = false;
            if (found != sessionSlotTargets_.end() && found->second.launched) {
                stopSessionMaterialTakes(trackId, true, true);
                deferred = hasClosingTake(trackId);
                if (session_ != nullptr && !deferred) {
                    engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());
                    gesture.backToArrangement({trackId, found->second.scene});
                }
            }
            if (deferred)
                setPendingSessionScene(trackId, sceneIndex);
            else
                sessionSlotTargets_[trackId] = {.scene = sceneIndex};
        }
        recording_ = sessionCapture_.ownsRecording() ||
                     sessionPunchPending_.load(std::memory_order_acquire) || hasActiveMidiTakes() ||
                     hasActiveAudioTakes();
        launcher_.recordTargetsChanged();
        publishClips();
    }

    bool isSessionSlotRecordArmed(TrackId trackId, int sceneIndex) const {
        const auto found = sessionSlotTargets_.find(trackId);
        return found != sessionSlotTargets_.end() && found->second.scene == sceneIndex;
    }

    bool isSessionSlotRecording(TrackId trackId, int sceneIndex) const {
        const auto found = sessionSlotTargets_.find(trackId);
        if (found == sessionSlotTargets_.end() || found->second.scene != sceneIndex ||
            !found->second.launched)
            return false;
        if (session_ == nullptr)
            return false;
        const engine::RecordTap* tap = nullptr;
        if (const auto route = audioRecordingRoutes_.find(trackId);
            route != audioRecordingRoutes_.end() && route->second.sessionScene == sceneIndex &&
            !closingAudioTakes_.contains(trackId))
            tap = session_->takeTap({trackId, engine::RecordMaterial::audio});
        else if (const auto route = recordingRoutes_.find(trackId);
                 route != recordingRoutes_.end() && route->second.sessionScene == sceneIndex &&
                 !closingMidiTakes_.contains(trackId))
            tap = session_->takeTap({trackId, engine::RecordMaterial::midi});
        if (tap == nullptr)
            return false;
        engine::RecordTap::Reading reading;
        return tap->read(reading) && reading.recording && reading.pass > 0 &&
               reading.target == engine::RecordTarget::slot && reading.scene == sceneIndex;
    }

    void publishSessionRecordingStateIfChanged() {
        std::vector<std::pair<TrackId, int>> recordingSlots;
        for (const auto& [trackId, target] : sessionSlotTargets_)
            if (isSessionSlotRecording(trackId, target.scene))
                recordingSlots.emplace_back(trackId, target.scene);

        if (recordingSlots == publishedSessionRecordingSlots_)
            return;
        publishedSessionRecordingSlots_ = std::move(recordingSlots);
        ClipManager::getInstance().notifySessionRuntimeStateChanged();
    }

    bool stopSessionSlotRecording(TrackId trackId, bool createClip = true) {
        const auto found = sessionSlotTargets_.find(trackId);
        if (found == sessionSlotTargets_.end())
            return false;
        const auto target = found->second;
        if (target.launched)
            stopSessionMaterialTakes(trackId, createClip, createClip);
        const auto deferred = hasClosingTake(trackId);
        if (deferred)
            setPendingSessionScene(trackId, {});
        else
            sessionSlotTargets_.erase(found);
        launcher_.recordTargetsChanged();
        if (session_ != nullptr && !deferred) {
            engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());
            gesture.backToArrangement({trackId, target.scene});
        }
        recording_ = sessionCapture_.ownsRecording() ||
                     sessionPunchPending_.load(std::memory_order_acquire) || hasActiveMidiTakes() ||
                     hasActiveAudioTakes();
        publishClips();
        return true;
    }

    void beginArmedSessionSlotRecordings(std::optional<double> positionBeat = {},
                                         std::optional<double> dueBeat = {},
                                         std::optional<bool> wasPlaying = {}) {
        handleUpdateNowIfNeeded();
        if (session_ == nullptr || !audioRunning_.load(std::memory_order_acquire) ||
            offlineRenders_ > 0)
            return;

        sources_.registerAvailableDevices();
        auto devices = sources_.deviceSources();
        std::erase_if(devices, [this](auto source) {
            return sources_.slotFor(source) == LiveMidiSources::kNoSlot;
        });
        std::ranges::sort(devices);
        devices.erase(std::unique(devices.begin(), devices.end()), devices.end());

        const auto startBeat = positionBeat ? *positionBeat : positionBeats();
        std::vector<TrackId> launched;
        {
            std::optional<double> due;
            if (dueBeat) {
                const auto sync = session_->syncPoint();
                due = wasPlaying.value_or(request_.playing)
                          ? sync.monotonicAt(*dueBeat)
                          : sync.monotonicBeat + countInBeats(startBeat) +
                                (*dueBeat - positionBeat.value_or(0.0));
            } else if (wasPlaying.value_or(request_.playing)) {
                const auto sync = session_->syncPoint();
                const auto period = launchBeatsPerBar();
                const auto boundary = std::floor(sync.beat / period + 1.0) * period;
                due = sync.monotonicAt(boundary);
            } else if (const auto countIn = countInBeats(startBeat); countIn > 0.0) {
                // The count-in holds the cursor but not the monotonic count, so
                // it ends that many beats past where the count stands now.
                due = session_->syncPoint().monotonicBeat + countIn;
            }
            engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());

            for (auto& [trackId, target] : sessionSlotTargets_) {
                if (target.launched)
                    continue;
                const auto* track = TrackManager::getInstance().getTrack(trackId);
                if (track == nullptr || ClipManager::getInstance().getClipInSlot(
                                            trackId, target.scene) != INVALID_CLIP_ID)
                    continue;
                auto channels = recordingChannels(*track);
                auto inputs = recordingMidiInput(*track, devices);
                if (!channels && !inputs)
                    continue;

                const engine::SlotKey key{trackId, target.scene};
                if (!session_->slotRunTarget(key))
                    continue;
                if (recordingRoutes_.contains(trackId))
                    stopMidiTake(trackId);
                if (audioRecordingRoutes_.contains(trackId))
                    stopAudioTake(trackId);
                if (channels)
                    startAudioTake(*track, std::move(*channels), target.scene);
                else
                    startMidiTake(*track, std::move(*inputs), target.scene);

                for (const auto clipId :
                     ClipManager::getInstance().getClipsOnTrack(trackId, ClipView::Session)) {
                    if (const auto* clip = ClipManager::getInstance().getClip(clipId))
                        gesture.stop({trackId, clip->sceneIndex}, due);
                }
                gesture.play(key, due);
                target.launched = true;
                launcher_.recordTargetLaunched(trackId);
                launched.push_back(trackId);
                recording_ = true;
            }
        }
        const auto committedAfter = rendered_.load(std::memory_order_acquire);
        for (const auto trackId : launched)
            if (const auto target = sessionSlotTargets_.find(trackId);
                target != sessionSlotTargets_.end())
                target->second.launchedAtCallback = committedAfter;

        if (recording_ && !request_.playing)
            publishRequest({.playing = true,
                            .locate = positionBeat.has_value(),
                            .positionBeat = positionBeat.value_or(0.0),
                            .countInBeats = countInBeats(startBeat)});
    }

    /// When a take of another track's MIDI is settled: a publish has yet to make or drop its route.
    enum class TrackInputs { now, afterPublish };

    void reconcileRecording(TrackInputs trackInputs = TrackInputs::now) {
        if (session_ == nullptr)
            return;

        harvestClosedTakes();
        if (!recording_)
            return;

        sources_.registerAvailableDevices();
        auto devices = sources_.deviceSources();
        std::erase_if(devices, [this](auto source) {
            return sources_.slotFor(source) == LiveMidiSources::kNoSlot;
        });
        std::ranges::sort(devices);
        devices.erase(std::unique(devices.begin(), devices.end()), devices.end());

        std::vector<TrackId> endedSessionTargets;
        for (const auto& [trackId, target] : sessionSlotTargets_) {
            if (!target.launched)
                continue;
            const auto* track = TrackManager::getInstance().getTrack(trackId);
            if (track == nullptr) {
                endedSessionTargets.push_back(trackId);
                continue;
            }

            const auto channels = recordingChannels(*track);
            if (channels) {
                const auto active = audioRecordingRoutes_.find(trackId);
                const ActiveAudioRoute wanted{.input = track->audioInputDevice,
                                              .channels = *channels,
                                              .deviceGeneration =
                                                  inputGeneration_.load(std::memory_order_relaxed),
                                              .sessionScene = target.scene};
                if (active == audioRecordingRoutes_.end() || active->second != wanted)
                    endedSessionTargets.push_back(trackId);
                continue;
            }

            if (trackInputs == TrackInputs::afterPublish && recordsTrackMidi(*track))
                continue;

            const auto reads = recordingMidiInput(*track, devices);
            if (!reads) {
                endedSessionTargets.push_back(trackId);
                continue;
            }
            const auto active = recordingRoutes_.find(trackId);
            const auto wanted = midiRouteFor(*track, *reads, target.scene);
            if (active == recordingRoutes_.end() || active->second != wanted)
                endedSessionTargets.push_back(trackId);
        }
        for (const auto trackId : endedSessionTargets)
            stopSessionSlotRecording(trackId);

        if (!arrangementRecording_) {
            recording_ = sessionCapture_.ownsRecording() ||
                         sessionPunchPending_.load(std::memory_order_acquire) ||
                         hasActiveMidiTakes() || hasActiveAudioTakes();
            return;
        }

        std::set<TrackId> eligible;
        for (const auto& track : TrackManager::getInstance().getTracks()) {
            if (trackInputs == TrackInputs::afterPublish && recordsTrackMidi(track)) {
                eligible.insert(track.id);
                continue;
            }

            auto reads = recordingMidiInput(track, devices);
            if (!reads.has_value())
                continue;

            eligible.insert(track.id);
            if (closingMidiTakes_.contains(track.id))
                continue;
            const auto active = recordingRoutes_.find(track.id);
            if (sessionSlotTargets_.contains(track.id))
                continue;
            const auto wanted = midiRouteFor(track, *reads, {});
            if (active != recordingRoutes_.end() && active->second == wanted)
                continue;

            if (active != recordingRoutes_.end()) {
                stopMidiTake(track.id);
                if (closingMidiTakes_.contains(track.id))
                    continue;
            }
            startMidiTake(track, std::move(*reads));
        }

        const auto active = recordingRoutes_;
        for (const auto& [trackId, unused] : active) {
            juce::ignoreUnused(unused);
            if (closingMidiTakes_.contains(trackId))
                continue;
            if (!eligible.contains(trackId))
                stopMidiTake(trackId);
        }

        std::set<TrackId> audioEligible;
        for (const auto& track : TrackManager::getInstance().getTracks()) {
            auto channels = recordingChannels(track);
            if (!channels)
                continue;

            // A Session target owns this track's recording gesture and its
            // route was reconciled above. Never duplicate it in Arrangement.
            if (sessionSlotTargets_.contains(track.id))
                continue;

            audioEligible.insert(track.id);
            if (closingAudioTakes_.contains(track.id))
                continue;
            const auto activeAudio = audioRecordingRoutes_.find(track.id);
            const ActiveAudioRoute wanted{.input = track.audioInputDevice,
                                          .channels = *channels,
                                          .deviceGeneration =
                                              inputGeneration_.load(std::memory_order_relaxed),
                                          .sessionScene = {}};
            if (activeAudio != audioRecordingRoutes_.end() && activeAudio->second == wanted)
                continue;

            if (activeAudio != audioRecordingRoutes_.end()) {
                stopAudioTake(track.id);
                if (closingAudioTakes_.contains(track.id))
                    continue;
            }
            startAudioTake(track, std::move(*channels));
        }

        const auto activeAudio = audioRecordingRoutes_;
        for (const auto& [trackId, unused] : activeAudio) {
            juce::ignoreUnused(unused);
            if (closingAudioTakes_.contains(trackId))
                continue;
            if (!audioEligible.contains(trackId))
                stopAudioTake(trackId);
        }

        recording_ = sessionCapture_.ownsRecording() ||
                     sessionPunchPending_.load(std::memory_order_acquire) || hasActiveMidiTakes() ||
                     hasActiveAudioTakes() ||
                     std::ranges::any_of(eligible,
                                         [this](const auto trackId) {
                                             return closingMidiTakes_.contains(trackId);
                                         }) ||
                     std::ranges::any_of(audioEligible, [this](const auto trackId) {
                         return closingAudioTakes_.contains(trackId);
                     });
    }

    void reschedulePunchedSessionSlots() {
        if (!punch_.recordingRequested || session_ == nullptr)
            return;
        const auto sync = session_->syncPoint();
        const auto due = punch_.punchInEnabled && punch_.valid()
                             ? std::optional<double>{sync.monotonicAt(punch_.startBeat)}
                             : std::optional<double>{};
        engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());
        for (const auto& [trackId, target] : sessionSlotTargets_) {
            if (!target.launched)
                continue;
            const auto material = audioRecordingRoutes_.contains(trackId)
                                      ? engine::RecordMaterial::audio
                                      : engine::RecordMaterial::midi;
            const auto* tap = session_->takeTap({trackId, material});
            engine::RecordTap::Reading reading;
            if (tap != nullptr && tap->read(reading) && !reading.recording)
                gesture.play({trackId, target.scene}, due);
        }
    }

    bool startRecording(double positionBeat, bool armedSlotsWillLaunch = false) {
        if (recording_)
            return recording_;

        // Arm and route edits are coalesced. Record is a boundary: the live
        // epoch must name the takes before its next callback can feed them.
        handleUpdateNowIfNeeded();
        if (session_ == nullptr || !audioRunning_.load(std::memory_order_acquire) ||
            offlineRenders_ > 0)
            return false;

        recording_ = true;
        arrangementRecording_ = true;
        sessionPunchPending_.store(sessionCapture_.hasMaterial(), std::memory_order_release);
        punch_.recordingRequested = true;
        ++punch_.recordingGeneration;
        publishTransport();
        reconcileRecording();
        if (!recording_ && armedSlotsWillLaunch) {
            sources_.registerAvailableDevices();
            auto devices = sources_.deviceSources();
            std::erase_if(devices, [this](auto source) {
                return sources_.slotFor(source) == LiveMidiSources::kNoSlot;
            });
            for (const auto& [trackId, target] : sessionSlotTargets_) {
                const auto* track = TrackManager::getInstance().getTrack(trackId);
                if (track != nullptr &&
                    ClipManager::getInstance().getClipInSlot(trackId, target.scene) ==
                        INVALID_CLIP_ID &&
                    session_->slotRunTarget({trackId, target.scene}) &&
                    (recordingChannels(*track) || recordingMidiInput(*track, devices))) {
                    recording_ = true;
                    break;
                }
            }
        }
        if (!recording_) {
            arrangementRecording_ = false;
            punch_.recordingRequested = false;
            ++punch_.recordingGeneration;
            sessionCapture_.invalidateRecordingGeneration(punch_.recordingGeneration);
            publishTransport();
            return false;
        }

        activePunchGeneration_.store(punch_.recordingGeneration, std::memory_order_release);
        arrangementPunchActive_.store(punch_.recordingRequested, std::memory_order_release);

        if (!request_.playing)
            publishRequest({.playing = true,
                            .locate = true,
                            .positionBeat = positionBeat,
                            .countInBeats = countInBeats(positionBeat)});
        return true;
    }

    void resumeRecording() {
        recording_ = true;
        arrangementRecording_ = true;
        sessionPunchPending_.store(sessionCapture_.hasMaterial(), std::memory_order_release);
        punch_.recordingRequested = true;
        ++punch_.recordingGeneration;
        publishTransport();
        reconcileRecording();
        activePunchGeneration_.store(punch_.recordingGeneration, std::memory_order_release);
        arrangementPunchActive_.store(recording_, std::memory_order_release);
    }

    void reconcileFinishedSessionTakes() {
        if (session_ == nullptr)
            return;
        std::vector<TrackId> finishedSlots;
        const auto completedCallbacks = completedCallbacks_.load(std::memory_order_acquire);
        for (const auto& [trackId, target] : sessionSlotTargets_) {
            if (!target.launched)
                continue;
            // A host-requested close owns this target until its correction-sized
            // post-roll has been materialized into the same slot. Removing it
            // here would retire the launch handle between the recording run and
            // the completed clip.
            if (hasClosingTake(trackId))
                continue;
            auto material = std::optional<engine::RecordMaterial>{};
            if (const auto route = audioRecordingRoutes_.find(trackId);
                route != audioRecordingRoutes_.end() && route->second.sessionScene == target.scene)
                material = engine::RecordMaterial::audio;
            else if (const auto route = recordingRoutes_.find(trackId);
                     route != recordingRoutes_.end() && route->second.sessionScene == target.scene)
                material = engine::RecordMaterial::midi;
            if (!material)
                continue;

            const auto* tap = session_->takeTap({trackId, *material});
            engine::RecordTap::Reading reading;
            if (tap == nullptr || !tap->read(reading))
                continue;
            const auto* launch = session_->launchTap({trackId, target.scene});
            const auto launchReading =
                launch != nullptr ? launch->read() : engine::LaunchTap::Reading{};
            const auto launchInactive = !launchReading.playing && !launchReading.holdsSection &&
                                        launchReading.queued == engine::LaunchTap::Queued::nothing;
            const auto callbackAcknowledged = completedCallbacks > target.launchedAtCallback;
            if ((reading.pass > 0 && !reading.recording) ||
                (reading.pass == 0 && callbackAcknowledged && launchInactive))
                finishedSlots.push_back(trackId);
        }
        for (const auto trackId : finishedSlots) {
            const auto target = sessionSlotTargets_.find(trackId);
            if (target == sessionSlotTargets_.end())
                continue;
            const engine::SlotKey key{trackId, target->second.scene};
            sessionSlotTargets_.erase(target);
            const auto handedOver = audioRecordingRoutes_.contains(trackId)
                                        ? stopAudioTake(trackId, true, true, false)
                                        : stopMidiTake(trackId);
            if (!handedOver) {
                engine::LaunchRequestQueue::Gesture gesture(session_->launchRequests());
                gesture.backToArrangement(key);
            }
        }
        if (!finishedSlots.empty()) {
            launcher_.recordTargetsChanged();
            recording_ = sessionCapture_.ownsRecording() ||
                         sessionPunchPending_.load(std::memory_order_acquire) ||
                         hasActiveMidiTakes() || hasActiveAudioTakes();
            publishClips();
        }
    }

    const std::unordered_map<TrackId, RecordingPreview>& recordingPreviews() {
        reconcileFinishedSessionTakes();
        if (session_ == nullptr || !recording_) {
            previewReadings_.clear();
            recordingPreviews_.clear();
            return recordingPreviews_;
        }

        for (auto at = previewReadings_.begin(); at != previewReadings_.end();) {
            if (!previewTakeActive(at->first))
                at = previewReadings_.erase(at);
            else
                ++at;
        }

        const auto refresh = [this](const engine::TakeKey& key) {
            const auto* tap = session_->takeTap(key);
            if (tap == nullptr) {
                previewReadings_.erase(key);
                return;
            }

            auto& reading = previewReadings_[key];
            tap->read(reading);
            if (reading.pass == 0 || reading.material != key.material)
                previewReadings_.erase(key);
        };

        for (const auto& [trackId, route] : audioRecordingRoutes_) {
            juce::ignoreUnused(route);
            if (closingAudioTakes_.contains(trackId))
                continue;
            refresh({trackId, engine::RecordMaterial::audio});
        }
        for (const auto& [trackId, route] : recordingRoutes_) {
            juce::ignoreUnused(route);
            if (closingMidiTakes_.contains(trackId))
                continue;
            refresh({trackId, engine::RecordMaterial::midi});
        }

        recordingPreviews_.clear();
        for (const auto& [trackId, route] : recordingRoutes_) {
            if (closingMidiTakes_.contains(trackId))
                continue;
            const auto reading = previewReadings_.find({trackId, engine::RecordMaterial::midi});
            if (reading == previewReadings_.end())
                continue;

            auto& preview = recordingPreviews_[trackId];
            preview.trackId = trackId;
            const auto scene = route.sessionScene;
            preview.target =
                scene ? RecordingTargetKind::SessionSlot : RecordingTargetKind::Arrangement;
            preview.sceneIndex = scene.value_or(-1);
            preview.startBeat = reading->second.startBeat;
            preview.currentLengthBeats = reading->second.lengthBeats;
            preview.isAudioRecording = false;
            preview.notes.resize(reading->second.notes.size());
            std::ranges::transform(reading->second.notes, preview.notes.begin(),
                                   [](const auto& note) {
                                       return MidiNote{.noteNumber = note.noteNumber,
                                                       .velocity = note.velocity,
                                                       .startBeat = note.startBeat,
                                                       .lengthBeats = note.lengthBeats};
                                   });
        }

        // The public surface has one preview per track. When both material
        // types record, the waveform is the useful visual and wins without
        // destroying the MIDI reading kept above.
        for (const auto& [trackId, route] : audioRecordingRoutes_) {
            if (closingAudioTakes_.contains(trackId))
                continue;
            const auto reading = previewReadings_.find({trackId, engine::RecordMaterial::audio});
            if (reading == previewReadings_.end())
                continue;

            auto& preview = recordingPreviews_[trackId];
            preview.trackId = trackId;
            const auto scene = route.sessionScene;
            preview.target =
                scene ? RecordingTargetKind::SessionSlot : RecordingTargetKind::Arrangement;
            preview.sceneIndex = scene.value_or(-1);
            preview.startBeat = reading->second.startBeat;
            preview.currentLengthBeats = reading->second.lengthBeats;
            preview.isAudioRecording = true;
            preview.numChannels = std::clamp(static_cast<int>(route.channels.size()), 1, 2);
            preview.notes.clear();
            preview.audioPeaks.resize(reading->second.peaks.size());
            std::ranges::transform(
                reading->second.peaks, preview.audioPeaks.begin(), [](const auto& peak) {
                    return AudioPeakSample{.peakL = peak.left, .peakR = peak.right};
                });
        }

        return recordingPreviews_;
    }

    /// What every track plays, resolved against the tempo the transport is
    /// published with: a snapshot compiled against a different map would place
    /// every clip at the seconds that map gave it.
    void publishClips() {
        if (session_ == nullptr)
            return;

        // A track gaining an unquantized clip or a slot take moves to the callback before the
        // snapshot that can launch it there goes live (CompileOptions::sessionTracks).
        if (sessionRendersAhead_ && sessionTracks() != compiledSessionTracks_)
            publishPlan();

        // A publish can retire and complete a captured run. One extra pass puts
        // the resulting Arrangement clip in the same live model transition.
        for (auto pass = 0; pass < 2; ++pass) {
            const auto& tracks = TrackManager::getInstance().getTracks();
            auto lanes =
                masterInput_
                    ? std::vector<engine::ClipLane>{masterInputLane(*masterInput_, tempoMap())}
                    : lanesAsPlayed(clipLanesFor(tracks), tracks, frozen_, tempoMap());
            clipRackChannels_.clear();
            for (const auto& lane : lanes)
                clipRackChannels_[lane.trackId] = lane.rackChannels;
            for (std::size_t slot = 0; slot < auditions_.size(); ++slot)
                if (auditions_[slot])
                    lanes.push_back(auditionLane(slot, *auditions_[slot], tempoMap()));
            for (auto& lane : lanes) {
                // Live handles own sample-exact section boundaries; model mode only reports
                // them (#2725).
                lane.playbackMode = TrackPlaybackMode::Arrangement;
                if (const auto target = sessionSlotTargets_.find(lane.trackId);
                    target != sessionSlotTargets_.end())
                    lane.recordSlots.push_back(target->second.scene);
            }
            sessionCapture_.prepare(lanes, tempoMap().bpmAt(0.0));
            auto snapshot = std::make_shared<const engine::ClipSnapshot>(
                engine::compileClipSnapshot(lanes, clipSources(), tempoMap()));
            report("clips", snapshot->diagnostics);

            traceEdit(EngineTrace::Kind::Publish);
            session_->publishClips(std::move(snapshot));
            const auto created = sessionCapture_.published();
            if (!created)
                break;
        }
    }

    void publishTransport() {
        if (session_ == nullptr)
            return;

        session_->publishTransport({.tempo = tempoMap(),
                                    .loop = loop_,
                                    .punch = punch_,
                                    .click = click_,
                                    .request = request_,
                                    .midiClock = clockPorts_});
    }

    /** @brief Open the clock ports by name again, after the names or the devices changed. */
    void resolveClockPorts() {
        engine::ClockOutputs resolved;
        for (const auto& name : clockPortNames_) {
            if (resolved.count == engine::ClockOutputs::kMaxPorts)
                break;
            if (auto* port = clockMidiOutputs_.open(name))
                resolved.ports[static_cast<std::size_t>(resolved.count++)] = port;
        }

        // A port left out is told to stop, since nothing will send it another clock.
        auto dropped = clockPorts_;
        dropped.count = 0;
        for (auto index = 0; index < clockPorts_.count; ++index) {
            auto* port = clockPorts_.ports[static_cast<std::size_t>(index)];
            const auto kept =
                std::span(resolved.ports.data(), static_cast<std::size_t>(resolved.count));
            if (std::ranges::find(kept, port) == kept.end())
                dropped.ports[static_cast<std::size_t>(dropped.count++)] = port;
        }
        stopClockPorts(dropped);

        clockPorts_ = resolved;
        publishTransport();
    }

    static void stopClockPorts(const engine::ClockOutputs& ports) {
        for (auto index = 0; index < ports.count; ++index)
            if (auto* port = ports.ports[static_cast<std::size_t>(index)])
                port->sendAfterQueued(juce::MidiMessage::midiStop());
    }

    /// A play, a stop or a locate. The generation is what makes a snapshot a
    /// request rather than a description, so it is bumped here and nowhere
    /// else.
    std::uint64_t locateIds_ = 0;

    void publishRequest(engine::TransportRequest request) {
        // A snapshot replaces the last rather than queueing behind it, so a locate the callback
        // has not taken yet is carried into the next request. Otherwise play straight after a
        // locate, which is what play-from-here is, starts wherever the cursor already was.
        const bool locatePending =
            request_.locate &&
            (session_ == nullptr || session_->appliedTransportGeneration() < request_.generation);
        if (request.locate) {
            request.locateId = ++locateIds_;
        } else if (locatePending) {
            // Under its own id: the callback may take the original between the check above and
            // this publish, and the clock applies an id once.
            request.locate = true;
            request.positionBeat = request_.positionBeat;
            request.locateId = request_.locateId;
        }

        request_ = request;
        request_.generation = ++generation_;
        publishTransport();
    }

    // ===== Following the model =====

    /// Nothing the store holds outlives the project it was built for: track
    /// and device ids restart at 1 in the next one, so its keys would collide
    /// with devices that are already gone (#2572).
    void projectTeardown() override {
        forgetProject();
    }

    /// Before the first publish reads the loaded model.
    void projectOpened(const ProjectInfo&) override {
        unfreezeTracksWithoutFiles();
        followTimeSignatureChanges();
    }
    void projectClosed() override {
        followTimeSignatureChanges();
    }
    void projectPropertiesChanged() override {
        followTimeSignatureChanges();
    }

    /// What live playback compiles: the model, with each frozen track playing its file, or only
    /// the master input while one is set (#3081).
    std::vector<TrackInfo> playedTracks() const {
        auto tracks = masterInput_
                          ? std::vector<TrackInfo>{masterInputTrack()}
                          : tracksAsPlayed(TrackManager::getInstance().getTracks(), frozen_);
        appendAuditionTracks(tracks);
        return tracks;
    }

    /// What values and runtime ids resolve against: the model, plus the master input's and the
    /// audition sources' tracks, which the model does not hold.
    std::vector<TrackInfo> valueModel() const {
        auto tracks = TrackManager::getInstance().getTracks();
        if (masterInput_)
            tracks.push_back(masterInputTrack());
        appendAuditionTracks(tracks);
        return tracks;
    }

    void appendAuditionTracks(std::vector<TrackInfo>& tracks) const {
        for (std::size_t slot = 0; slot < auditions_.size(); ++slot)
            if (auditions_[slot])
                tracks.push_back(auditionTrack(slot, *auditions_[slot]));
    }

    /// The audition tracks in slot order, which is how the output select numbers its inputs.
    std::vector<TrackId> auditionTrackIds() const {
        std::vector<TrackId> ids;
        for (std::size_t slot = 0; slot < auditions_.size(); ++slot)
            if (auditions_[slot])
                ids.push_back(auditionTrackId(slot));
        return ids;
    }

    /// The output select's input for what is heard: 0 the master, else the heard slot's place
    /// among the sources set.
    int heardInput() const {
        if (!heardSlot_ || !auditions_[*heardSlot_])
            return 0;
        int input = 1;
        for (std::size_t slot = 0; slot < *heardSlot_; ++slot)
            if (auditions_[slot])
                ++input;
        return input;
    }

    /// Whether a track froze, thawed or lost its file since the last reading.
    bool refreshFrozenTracks() {
        auto frozen = frozenTracksWithFiles(TrackManager::getInstance().getTracks());
        if (frozen == frozen_)
            return false;

        frozen_ = std::move(frozen);
        return true;
    }

    void forgetProject() {
        devicesToUnload_.clear();
        stopRecording(false, false);
        if (session_ != nullptr) {
            // Track and clip IDs restart in the next project. Retire every old
            // handle before the capture forgets their incarnation and source.
            session_->publishClips(nullptr);
            sessionCapture_.published();
            sessionCapture_.attach(*session_);
        }
        factory_.forgetBuiltDevices();
        if (araTracks_ != nullptr)
            araTracks_->forgetProject();
        routing_.reset();
        heldAuditions_.clear();
        {
            const juce::ScopedLock held(incomingAuditionsLock_);
            incomingAuditions_.clear();
        }
        devicePaths_.clear();
        deviceKeys_.clear();
        modifierReadouts_.clear();
        ++publishCount_;

        // Before the next project names the same addresses, since the first
        // tick that reports over them is a frame away (#2570).
        if (deviceMeters_ != nullptr)
            deviceMeters_->clear();
    }

    void tracksChanged() override {
        wantPlan();
    }
    void trackDevicesChanged(TrackId trackId) override {
        wantPlan();
        // Clips name the channels of the track's multichannel rack as they are compiled (#3938).
        const auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track != nullptr && rackChannelsOf(*track) != clipRackChannels_[trackId])
            wantClips();
    }
    void deviceAdded(const ChainNodePath& devicePath, const DeviceInfo& device) override {
        if (device.hasEditorWindow() && Config::getInstance().getOpenPluginWindowOnDrop())
            if (const auto key = keyOfDeviceAt(devicePath))
                editorsToOpen_.push_back(*key);
        wantPlan();
    }

    // A property is the kind of edit that can move the plan's shape -- a
    // bypass takes the device out of it, a route moves an edge -- so these say
    // so, and publishValues() checks. A parameter cannot: that is what values
    // are for.
    void trackPropertyChanged(int) override {
        wantValues(Shape::MayHaveMoved);
    }
    void masterChannelChanged() override {
        wantValues(Shape::MayHaveMoved);
    }
    void devicePropertyChanged(const ChainNodePath&) override {
        wantValues(Shape::MayHaveMoved);
    }
    void deviceParameterChanged(const ChainNodePath&, int, float) override {
        wantValues(Shape::Unchanged);
    }
    void deviceModifiersChanged(TrackId) override {
        wantValues(Shape::MayHaveMoved);
    }
    /// A macro's value is a base the table carries.
    void macroValueChanged(TrackId, ChainScope, int, int, float) override {
        wantValues(Shape::Unchanged);
    }
    /// Lanes are read where the table is compiled, and drawing one is what
    /// makes its parameter one the table carries.
    void automationLanesChanged() override {
        followTempoLane();
        wantValues(Shape::MayHaveMoved);
    }
    void automationLanePropertyChanged(AutomationLaneId) override {
        wantValues(Shape::MayHaveMoved);
    }
    void automationPointsChanged(AutomationLaneId) override {
        followTempoLane();
        wantValues(Shape::Unchanged);
    }
    void automationClipsChanged(AutomationLaneId) override {
        wantValues(Shape::Unchanged);
    }
    /// Bindings decide which hosted slots have model-owned base values.
    void bindingRegistryChanged(BindingScope) override {
        wantValues(Shape::MayHaveMoved);
    }

    void clipsChanged() override {
        wantClips();
    }
    void clipPropertyChanged(ClipId) override {
        wantClips();
    }
    /// An extension's MIDI generators changed what clips play (#3640).
    void changeListenerCallback(juce::ChangeBroadcaster*) override {
        wantClips();
    }

    /// The session grid's launches, which is the one model signal that is an
    /// order rather than an edit: it asks for something to happen at a beat
    /// rather than describing what to publish (#2552).
    void clipPlaybackRequested(ClipId clipId, ClipPlaybackRequest request) override {
        if (request == ClipPlaybackRequest::Play)
            launcher_.launch(clipId);
        else
            launcher_.stop(clipId);
    }

    // ===== LaunchHost =====

    engine::EngineSession* launchSession() override {
        return session_.get();
    }

    const engine::TempoMap& launchTempo() const override {
        return map_;
    }

    double launchBeatsPerBar() const override {
        return static_cast<double>(numerator_) * 4.0 / static_cast<double>(denominator_);
    }

    /// The count-in to @p startBeat in the clock's quarter-note beats. It runs over the bars
    /// before the start, so it counts in their signature: 6/8 counts in eighths.
    double countInBeats(double startBeat) const {
        constexpr double kInside = 1.0e-6;
        const auto before = map_.barsAndBeatsAt(startBeat - kInside);
        const auto bar = beatsPerBar(before.numerator, before.denominator);
        const auto beat = signatureBeatLength(before.denominator);
        switch (countInMode_) {
            case 1:
                return bar;
            case 2: {
                const auto first = map_.barsAndBeatsAt(startBeat - bar - kInside);
                return bar + beatsPerBar(first.numerator, first.denominator);
            }
            case 3: {
                const auto first = map_.barsAndBeatsAt(startBeat - beat - kInside);
                return beat + signatureBeatLength(first.denominator);
            }
            case 4:
                return beat;
            default:
                return 0.0;
        }
    }

    bool launchTransportPlaying() const override {
        return request_.playing;
    }
    std::optional<engine::SlotKey> launchRecordTarget(TrackId trackId) const override {
        const auto found = sessionSlotTargets_.find(trackId);
        if (found == sessionSlotTargets_.end() || !found->second.launched)
            return std::nullopt;
        return engine::SlotKey{trackId, found->second.scene};
    }

    void startLaunchTransport() override {
        publishRequest({.playing = true, .locate = false});
    }

    /// The session remade at the next update, for a setting it is made with.
    void wantRebuild() {
        triggerAsyncUpdate();
    }

    void wantPlan() {
        requests_.fetch_add(1, std::memory_order_relaxed);
        plan_.store(true, std::memory_order_relaxed);
        triggerAsyncUpdate();
    }

    // ===== Previews =====

    /// A preview, from any thread. What the played set needs is the message thread's.
    void audition(TrackId trackId, const juce::MidiMessage& message) {
        if (juce::MessageManager::existsAndIsCurrentThread()) {
            // Behind whatever another thread queued first, so a note-off cannot overtake its
            // note-on.
            admitIncomingAuditions();
            admitAudition(trackId, message);
            return;
        }
        {
            const juce::ScopedLock held(incomingAuditionsLock_);
            incomingAuditions_.emplace_back(trackId, message);
        }
        triggerAsyncUpdate();
    }

    void admitIncomingAuditions() {
        std::vector<std::pair<TrackId, juce::MidiMessage>> incoming;
        {
            const juce::ScopedLock held(incomingAuditionsLock_);
            incoming.swap(incomingAuditions_);
        }
        for (const auto& [trackId, message] : incoming)
            admitAudition(trackId, message);
    }

    /// A track rendered ahead has no live input, so its preview promotes it and waits (#1898).
    void admitAudition(TrackId trackId, const juce::MidiMessage& message) {
        const auto live = !sessionRendersAhead_ || compiledPlayedInstruments_.contains(trackId);
        if (heldAuditions_.admit(trackId, message, live))
            play(trackId, message);
        else if (!live)
            wantPlan();
    }

    void play(TrackId trackId, const juce::MidiMessage& message) {
        const auto source = sources_.auditionSourceFor(trackId);
        queue_.push(source, sources_.slotFor(source), message);
    }
    void wantValues(Shape shape) {
        requests_.fetch_add(1, std::memory_order_relaxed);
        if (shape == Shape::MayHaveMoved)
            shape_.store(true, std::memory_order_relaxed);

        values_.store(true, std::memory_order_relaxed);
        triggerAsyncUpdate();
    }
    std::uint64_t publishRequests() const {
        return requests_.load(std::memory_order_relaxed);
    }

    bool isSettled() const {
        return session_ != nullptr && !isUpdatePending() &&
               hardwareOutputReadyGeneration_.load(std::memory_order_acquire) ==
                   hardwareOutputGeneration_.load(std::memory_order_acquire);
    }

    void wantClips() {
        clips_.store(true, std::memory_order_relaxed);
        triggerAsyncUpdate();
    }

    bool setMasterInput(const juce::File& file, const ClipGainEnvelope& gainEnvelope) {
        auto input = pooledMasterInput(file);
        if (!input)
            return false;
        input->gainEnvelope = gainEnvelope;
        if (input != masterInput_) {
            // The same file with another envelope is a clip change, as a clip envelope edit is.
            const bool sameFile = masterInput_ && masterInput_->source == input->source &&
                                  masterInput_->durationSeconds == input->durationSeconds;
            masterInput_ = std::move(input);
            if (!sameFile)
                wantPlan();
            wantClips();
        }
        return true;
    }

    bool setMasterInputGainEnvelope(const ClipGainEnvelope& gainEnvelope) {
        if (!masterInput_)
            return false;
        if (!(masterInput_->gainEnvelope == gainEnvelope)) {
            masterInput_->gainEnvelope = gainEnvelope;
            wantClips();
        }
        return true;
    }

    void clearMasterInput() {
        if (!masterInput_)
            return;
        masterInput_.reset();
        wantPlan();
        wantClips();
    }

    bool setAuditionSource(std::size_t slot, const juce::File& file, float gainDecibels,
                           double offsetBeats) {
        if (slot >= auditions_.size())
            return false;
        auto source = pooledAuditionSource(file, gainDecibels, offsetBeats);
        if (!source)
            return false;

        auto& current = auditions_[slot];
        const auto wasSet = current.has_value();
        const auto sameFile = wasSet && current->source == source->source;
        const auto samePlace = sameFile && current->offsetBeats == source->offsetBeats;
        const auto sameGain = sameFile && current->gainDecibels == source->gainDecibels;
        current = std::move(source);

        if (!sameFile)
            wantPlan();
        else if (!sameGain)
            wantValues(Shape::Unchanged);
        if (!samePlace)
            wantClips();
        return true;
    }

    void clearAuditionSource(std::size_t slot) {
        if (slot >= auditions_.size() || !auditions_[slot])
            return;
        auditions_[slot].reset();
        wantPlan();
        wantClips();
    }

    void hearAuditionSource(std::optional<std::size_t> slot) {
        if (slot && *slot >= auditions_.size())
            slot.reset();
        if (slot == heardSlot_)
            return;
        heardSlot_ = slot;
        wantValues(Shape::Unchanged);
    }

    /// Everything the model has asked for since the last one. A plan publish
    /// resolves values on its way through, so the two are alternatives; clips
    /// travel on their own and are published beside either.
    void handleAsyncUpdate() override {
        if (const auto thread = callbackThreadToRaise_.exchange(0, std::memory_order_acq_rel))
            raiseCallbackThread(thread);

        admitIncomingAuditions();

        // Restart/rebuild interleavings and the ready-generation gate: specs/tla/device_restart.
        // Held rather than dropped: the flags stay set, and the end of the render asks again.
        if (offlineRenders_ > 0)
            return;

        // An added or undone device can still be loading with nobody compiling its patch.
        if (plan_.load(std::memory_order_relaxed) || shape_.load(std::memory_order_relaxed))
            reconcilePatchLoads();

        const auto outputGeneration = hardwareOutputGeneration_.load(std::memory_order_acquire);
        const auto outputsMoved =
            hardwareOutputsStale_.exchange(false, std::memory_order_acq_rel) &&
            refreshHardwareOutputMap();
        if (outputsMoved)
            plan_.store(true, std::memory_order_relaxed);
        // Another interface can have the same channels, and still be other monitors.
        followMonitoredOutput();
        const auto inputsRefreshed =
            hardwareInputsStale_.exchange(false, std::memory_order_acq_rel);
        const auto inputsMoved = inputsRefreshed && refreshHardwareInputMap();

        // An insert holds channels and a latency read off the interface, so a device
        // that started again is a set of inserts to build again (#2279).
        if ((outputsMoved || inputsRefreshed) && factory_.holdsInserts()) {
            factory_.rerouteInserts();
            plan_.store(true, std::memory_order_relaxed);
        }

        // A physical device stop has no block in which a take can close. An
        // intentional remove/add during rebuild reaches this handler only
        // after the callback has been installed again.
        if ((recording_ || !closingAudioTakes_.empty() || !closingMidiTakes_.empty()) &&
            !audioRunning_.load(std::memory_order_acquire))
            stopRecording(true, false);
        if (arrangementRecording_ &&
            punchedOutGeneration_.load(std::memory_order_acquire) == punch_.recordingGeneration)
            stopRecording();

        if (session_ != nullptr && session_->takeCompletionPending() && harvestClosedTakes()) {
            publishClips();
            if (recording_)
                reconcileRecording();
        }

        const engine::RenderContext wanted{.sampleRate = rate_.load(),
                                           .maxBlockSize = blockSize_.load(),
                                           .numChannels = kChannels};
        if (wanted.sampleRate <= 0.0 || wanted.maxBlockSize <= 0)
            return;

        // The feed only grows while no callback runs, so more inputs is a rebuild. A session
        // renders ahead or not from when it is made, so a change waits for the transport to
        // stop and nothing to record: a rebuild restarts the clock and ends slot takes.
        const auto renderAheadMoved =
            !request_.playing && !recording_ &&
            (renderAheadMoved_.exchange(false, std::memory_order_relaxed) |
             captureMoved_.exchange(false, std::memory_order_relaxed));
        if (session_ == nullptr || wanted != context_ || renderAheadMoved ||
            scratch_.getNumChannels() != hardwareOutputChannels_ ||
            session_->liveInputs().preparedChannels() <
                inputChannels_.load(std::memory_order_relaxed)) {
            rebuild(wanted);
            return;
        }

        // A freeze changes the plan's shape and the lanes together.
        const auto frozenMoved = refreshFrozenTracks();
        if (frozenMoved)
            shape_.store(true, std::memory_order_relaxed);

        // All three taken before any of them runs, so a plan publish clears the
        // values it already resolved rather than leaving them to be published
        // again at whatever the next edit turns out to be.
        const auto plan = plan_.exchange(false);
        const auto values = values_.exchange(false) || frozenMoved;
        const auto clips = clips_.exchange(false) || frozenMoved;

        // Before either publish reads the model, so the table it compiles
        // carries whatever the edit just addressed (#2635).
        if (plan || values)
            syncMirroredParameters();

        if (plan) {
            publishPlan();
            openAddedEditors();
        } else if (values) {
            publishValues();
        }

        if (clips)
            publishClips();

        // Before the output gate opens below, so a restarted device's first
        // block reads its inputs where they are now.
        if (inputsRefreshed)
            reconcileRecording();
        if (inputsMoved)
            publishRouting(playedTracks());

        if (renderedStale_.exchange(false, std::memory_order_acq_rel))
            markRenderedDevices();

        if (hardwareOutputGeneration_.load(std::memory_order_acquire) == outputGeneration &&
            livePlan_ != nullptr && publishedHardwareOutputs_ == hardwareOutputs_) {
            hardwareOutputReadyGeneration_.store(outputGeneration, std::memory_order_release);
        } else if (hardwareOutputGeneration_.load(std::memory_order_acquire) != outputGeneration) {
            hardwareOutputsStale_.store(true, std::memory_order_release);
            triggerAsyncUpdate();
        }
    }

    /**
     * @brief What a plugin said one of its parameters holds, fanned out.
     *
     * The cache and the knob take every observation, since a parameter the
     * document knows nothing about still has to draw itself. The document
     * takes only a gesture in the plugin's own editor, and only as the base of
     * a parameter it holds (docs/specs/hosted-plugin-parameter-control.md).
     */
    void observePluginParameter(engine::DeviceKey key,
                                adapter::EngineExternalDevice::Observation observation) {
        const auto path = publishObservation(key, observation);
        if (!path.isValid() || observation.source != ObservationSource::EditorGesture)
            return;

        // setDeviceParameterValueFromPlugin does nothing for a slot the
        // document holds no value for, and that is the rule, not an accident.
        auto* device = modelDevice(key);
        if (device != nullptr && device->findParameterByIndex(observation.slot) != nullptr)
            TrackManager::getInstance().setDeviceParameterValueFromPlugin(path, observation.slot,
                                                                          observation.normalised);
    }

    /// Into the cache and out to the UI. The path it went to, invalid for a
    /// device the model no longer has.
    ChainNodePath publishObservation(
        engine::DeviceKey key, const adapter::EngineExternalDevice::Observation& observation) {
        auto& tracks = TrackManager::getInstance();
        const auto path = tracks.findDevicePath(key.deviceId, key.segment);
        if (!path.isValid())
            return path;

        observed_[key][observation.slot] = observation.normalised;
        tracks.notifyDeviceParameterObserved(path, observation.slot, observation.normalised,
                                             observation.source);
        return path;
    }

    /// The last value each plugin reported per slot. Runtime only: the plugin
    /// owns these, and its chunk carries them into a save.
    std::map<engine::DeviceKey, std::map<int, float>> observed_;

    /// Accepted edits not yet completed, per slot. Shared with each completion,
    /// which can outlive this.
    std::shared_ptr<std::map<std::pair<engine::DeviceKey, int>, int>> pendingEdits_ =
        std::make_shared<std::map<std::pair<engine::DeviceKey, int>, int>>();

    /**
     * @brief Mirror the slots something addresses, for every plugin this renders.
     *
     * The model carries a hosted plugin's value only where something reaches it
     * (#2629); the chunk carries the rest. The instance is asked to describe
     * itself only for a device that has gained a slot, since describing one is
     * a call per parameter.
     */
    void syncMirroredParameters() {
        if (session_ == nullptr)
            return;

        auto& tracks = TrackManager::getInstance();
        const auto addressed = addressedInOpenProject();

        for (const auto key : factory_.externalKeys()) {
            auto* device = modelDevice(key);
            if (device == nullptr)
                continue;

            const auto path = tracks.findDevicePath(key.deviceId, key.segment);
            const auto slots = addressed.forDevice(path);

            const auto gained = std::ranges::any_of(slots, [device](int slot) {
                return device->findParameterByIndex(slot) == nullptr;
            });

            std::vector<ParameterInfo> described;
            if (gained) {
                auto* external = externalDeviceFor(key);
                if (external == nullptr)
                    continue;

                described = external->describeParameters().parameters;
            }

            mirrorAddressedParameters(*device, described, slots);
        }
    }

    /**
     * @brief Let each plugin forget what was driving it, which the plan decides.
     *
     * After a publish rather than before one: a device the new plan dropped
     * renders no block, so nothing else would clear the driver state its last
     * one left behind.
     */
    void forgetPluginDriverState() {
        if (session_ == nullptr)
            return;

        for (const auto key : factory_.externalKeys())
            if (auto* external = externalDeviceFor(key))
                external->forgetDriverState();
    }

    /// The ring's share of a history that goes on to a file (#3052): far more than the
    /// record thread ever falls behind by, at about 23 MB a minute at 48 kHz.
    static constexpr double kCaptureMemorySeconds = 60.0;
    /// The whole history in memory when no file can be had: where #3051 stopped.
    static constexpr double kCaptureMemoryOnlySeconds = 1800.0;

    struct CaptureFile {
        juce::File file;
        std::unique_ptr<juce::FileOutputStream> out;
    };

    /// A new file for @p frames of history under @p parent (the temp folder when none), or
    /// none when the disk can't take it.
    static CaptureFile openCaptureFile(const juce::File& parent, std::int64_t frames) {
        // A folder of its own, so clearing stale files never touches the user's.
        const auto folder =
            (parent != juce::File() ? parent
                                    : juce::File::getSpecialLocation(juce::File::tempDirectory))
                .getChildFile("MAGDA Capture");
        if (!folder.createDirectory()) {
            juce::Logger::writeToLog("[engine] Could not use " + folder.getFullPathName() +
                                     " for the capture history; keeping it in memory");
            return {};
        }
        // Left by a run that crashed: a live one rewrites its file every few milliseconds.
        const auto stale = juce::Time::getCurrentTime() - juce::RelativeTime::minutes(1);
        for (const auto& old : folder.findChildFiles(juce::File::findFiles, false, "capture*.raw"))
            if (old.getLastModificationTime() < stale)
                old.deleteFile();

        // The whole file and a gigabyte besides, so the history never fills the disk.
        const auto bytes = frames * kChannels * static_cast<std::int64_t>(sizeof(float));
        if (folder.getBytesFreeOnVolume() < bytes + (std::int64_t{1} << 30)) {
            juce::Logger::writeToLog("[engine] Not enough disk for the capture history; "
                                     "keeping it in memory");
            return {};
        }
        auto file = folder.getNonexistentChildFile("capture", ".raw");
        auto out = std::make_unique<juce::FileOutputStream>(file);
        if (out->failedToOpen()) {
            juce::Logger::writeToLog("[engine] Could not open " + file.getFullPathName() +
                                     " for the capture history; keeping it in memory");
            return {};
        }
        return {file, std::move(out)};
    }

    /// The ring, and the file behind it when the history is longer than the ring. Kept
    /// across rebuilds: what was heard is still where it was heard.
    void prepareCapture(double sampleRate) {
        const auto frames =
            static_cast<std::int64_t>(captureSeconds_.load(std::memory_order_relaxed) * sampleRate);
        if (captureRing_ != nullptr && frames == captureFrames_ && captureRingRate_ == sampleRate &&
            captureFolder_ == captureFolderInUse_)
            return;

        dropCaptureHistory();
        captureRing_.reset();
        captureFrames_ = frames;
        captureFolderInUse_ = captureFolder_;
        captureRingRate_ = frames > 0 ? sampleRate : 0.0;
        // No length is the buffer switched off: nothing allocated, nothing written.
        if (frames <= 0)
            return;

        const auto toFrames = [sampleRate](double seconds) {
            return static_cast<std::int64_t>(seconds * sampleRate);
        };
        const auto inMemory = std::min(frames, toFrames(kCaptureMemorySeconds));
        auto file = frames > inMemory ? openCaptureFile(captureFolder_, frames) : CaptureFile{};
        const auto ringFrames =
            file.out != nullptr ? inMemory : std::min(frames, toFrames(kCaptureMemoryOnlySeconds));
        captureRing_ = std::make_unique<engine::CaptureRing>(kChannels, ringFrames, sampleRate);
        captureRing_->setPaused(!captureWriting_);
        if (file.out == nullptr) {
            captureHistory_ = std::make_unique<engine::CaptureHistory>(*captureRing_);
            return;
        }
        captureHistory_ = std::make_unique<engine::CaptureHistory>(*captureRing_, file.file,
                                                                   std::move(file.out), frames);
        recordThread_.add(*captureHistory_);
    }

    /// Off the record thread first: removing it waits until the thread is out of it.
    void dropCaptureHistory() {
        if (captureHistory_ != nullptr && captureHistory_->onDisk())
            recordThread_.remove(*captureHistory_);
        captureHistory_.reset();
    }

    /**
     * @brief Build the session the device just described, and fill it.
     *
     * A sample rate or block size change means every prepared object is
     * prepared for the wrong one, and the pool's readers are cued in the wrong
     * samples, so the session is remade rather than adjusted. Off the device
     * for the length of it: everything here allocates, and the session being
     * destroyed is the one the callback renders through.
     */
    void rebuild(const engine::RenderContext& context) {
        // Removing the callback protects session retirement: specs/tla/device_restart.
        devices_->removeAudioCallback(this);

        const auto resumeAfterRebuild = arrangementRecording_;
        stopRecording(true, false);

        // The clock ports' state goes with the session, and the next one starts stopped.
        stopClockPorts(clockPorts_);
        sessionCapture_.reset();
        session_.reset();
        voiceThread_.reset();
        voices_.reset();
        livePlan_.reset();
        publishedHardwareOutputs_.clear();

        context_ = context;
        scratch_.setSize(hardwareOutputChannels_, context.maxBlockSize);
        masterScratch_.setSize(kChannels, context.maxBlockSize);

        // What a plugin is created at. Everything the store held has gone with
        // the session, so the publish below asks for each of them again.
        loader_.setContext(context);

        voices_ = std::make_unique<engine::ClipVoicePool>(files_, reader_, context);
        voiceThread_ = std::make_unique<engine::ClipVoiceThread>(*voices_);

        session_ = std::make_unique<engine::EngineSession>(factory_, &renderPool_, voices_.get());
        session_->setRenderLoad(&renderLoad_);
        session_->setCallbackRunning(&audioRunning_);
        prepareCapture(context.sampleRate);
        session_->setCaptureRing(captureRing_.get());
        sessionRendersAhead_ = renderAheadBlocks(context) > 0;
        session_->setRenderAhead(renderAheadBlocks(context));
        sessionCapture_.attach(*session_);
        factory_.attach(session_->clipFeed(), voices_->feed(), session_->launchHandleFeed(),
                        session_->liveInputs(), session_->liveOutputs());

        // The publish below fills the new feed with a full snapshot.
        routing_.reset();

        session_->liveInputs().prepare(inputChannels_.load(std::memory_order_relaxed),
                                       context.maxBlockSize);
        prepareLiveMidi();
        refreshFrozenTracks();

        plan_.store(false, std::memory_order_relaxed);
        values_.store(false, std::memory_order_relaxed);
        shape_.store(false, std::memory_order_relaxed);
        clips_.store(false, std::memory_order_relaxed);

        publishTransport();
        publishPlan();
        publishClips();

        // Installing the callback synchronously publishes the device's new
        // latency and generation. Resume against that epoch so the follow-up
        // device update cannot immediately split the replacement take.
        devices_->addAudioCallback(this);

        if (resumeAfterRebuild)
            resumeRecording();
    }

    // ===== Offline renders (#2555) =====

    void beginOfflineRender() override {
        // A device still compiling would render as nothing.
        finishPatchLoads();
        // The render builds its devices from the model.
        capturePerformedStates();

        if (offlineRenders_++ > 0)
            return;

        stopRecording(true, false);
        if (request_.playing)
            publishRequest({.playing = false, .locate = false});

        // removeAudioCallback returns once the callback has left, so a render
        // borrowing a device never shares it with a block.
        if (devices_ != nullptr)
            devices_->removeAudioCallback(this);
    }

    void endOfflineRender(bool resumePlayback) override {
        if (--offlineRenders_ > 0)
            return;

        // Structural, so the live executor prepares its devices' MIDI bounds again.
        if (session_ != nullptr)
            publishPlan(livePlan_);

        if (devices_ != nullptr)
            devices_->addAudioCallback(this);

        if (resumePlayback)
            publishRequest({.playing = true, .locate = false});

        triggerAsyncUpdate();
    }

    std::shared_ptr<engine::EngineDevice> liveDevice(engine::DeviceKey key) const override {
        return session_ != nullptr ? session_->device(key) : nullptr;
    }

    std::unique_ptr<engine::EngineInsert> insertPlayback(
        engine::DeviceKey key, const engine::CaptureWindow& window,
        const engine::RenderContext& context) const override {
        return capture_.playbackFor(key, window, context);
    }

    // ===== Insert capture (#2279) =====

    std::vector<engine::DeviceKey> capturableInserts() const override {
        std::vector<engine::DeviceKey> keys;
        if (livePlan_ != nullptr)
            for (const auto& op : livePlan_->ops)
                if (op.kind == engine::OpKind::InsertReturn && !op.outputs.empty() &&
                    op.outputs[0].kind == engine::SignalKind::Audio)
                    keys.push_back(op.key.deviceKey());
        return keys;
    }

    bool rewrapInserts(EngineRuntimeFactory::InsertWrapper wrapper) override {
        factory_.wrapInsertsWith(std::move(wrapper));
        factory_.rerouteInserts();
        return publishPlan(livePlan_);
    }

    double liveSampleRate() const override {
        return session_ != nullptr && audioRunning_.load(std::memory_order_acquire)
                   ? context_.sampleRate
                   : 0.0;
    }

    double livePlanLatencySeconds() const override {
        return session_ != nullptr && context_.sampleRate > 0.0
                   ? session_->latencySamples() / context_.sampleRate
                   : 0.0;
    }

    bool transportPlaying() const override {
        return request_.playing;
    }

    double transportSeconds() const override {
        return tempoMap().beatToTime(positionBeats());
    }

    bool transportLooping() const override {
        return loop_.enabled;
    }

    void playFrom(double seconds) override {
        stopRecording();
        if (loop_.enabled) {
            loop_.enabled = false;
            publishTransport();
        }

        const auto starting = !request_.playing;
        publishRequest(
            {.playing = true, .locate = true, .positionBeat = tempoMap().timeToBeat(seconds)});
        if (starting)
            launcher_.transportStarted();
    }

    void stopAt(double seconds, bool looping) override {
        const auto stopping = request_.playing;
        publishRequest(
            {.playing = false, .locate = true, .positionBeat = tempoMap().timeToBeat(seconds)});
        if (stopping)
            launcher_.transportStopped();

        if (loop_.enabled != looping) {
            loop_.enabled = looping;
            publishTransport();
        }
    }

    std::optional<engine::RenderContext> liveContext() const override {
        return session_ != nullptr ? std::optional(context_) : std::nullopt;
    }

    engine::TempoMap renderTempo() const override {
        return map_;
    }

    adapter::ExternalPluginServices pluginServices() const override {
        return {.formats = formats_, .knownPlugins = knownPlugins_, .context = context_};
    }

    // ===== The device =====

    /// Tells the monitor corrections which device and channels the master plays to (#3831).
    void followMonitoredOutput() {
        daw::audio::monitor::MonitorOutput output;
        auto* device = devices_ != nullptr ? devices_->getCurrentAudioDevice() : nullptr;
        const auto* master = TrackManager::getInstance().getTrack(MASTER_TRACK_ID);
        if (device != nullptr && master != nullptr) {
            output.device = devices_->getAudioDeviceSetup().outputDeviceName;
            if (output.device.isEmpty())
                output.device = device->getName();
            const auto route = engine::openMasterOutput(*master, hardwareOutputs_)
                                   .value_or(engine::HardwareOutputRoute{});
            const auto active = device->getActiveOutputChannels();
            // Routes count the open channels; a profile names the interface's own.
            for (auto physical = 0, packed = 0; physical <= active.getHighestBit(); ++physical)
                if (active[physical]) {
                    if (packed == route.leftChannel || packed == route.rightChannel)
                        output.channels.push_back(physical);
                    ++packed;
                }
        }
        corrections_.setCurrentOutput(std::move(output));
    }

    /// A correction's latency is the master's, which only a plan carries.
    void monitorCorrectionChanged() override {
        wantPlan();
    }

    bool refreshHardwareOutputMap() {
        juce::BigInteger active;
        if (devices_ != nullptr)
            if (auto* device = devices_->getCurrentAudioDevice())
                active = device->getActiveOutputChannels();

        const auto hasProvider = static_cast<bool>(hardwareOutputProvider_);
        auto catalog =
            hasProvider ? hardwareOutputProvider_() : EngineHost::HardwareChannelCatalog{};
        auto enabled = catalog.enabledChannels;
        if (!hasProvider && enabled.isZero())
            enabled = active;

        std::vector<int> physicalChannels;
        for (auto channel = 0; channel <= active.getHighestBit(); ++channel)
            if (active[channel] && enabled[channel])
                physicalChannels.push_back(channel);

        const auto packed = [&active](int physical) {
            auto index = 0;
            for (auto channel = 0; channel < physical; ++channel)
                if (active[channel])
                    ++index;
            return index;
        };
        const auto route = [&packed](const std::vector<int>& channels) {
            return engine::HardwareOutputRoute{
                .leftChannel = packed(channels.front()),
                .rightChannel = channels.size() == 2 ? packed(channels.back()) : -1};
        };

        std::map<std::string, engine::HardwareOutputRoute> resolved;
        for (std::size_t i = 0; i < physicalChannels.size();) {
            const auto first = physicalChannels[i];
            if (i + 1 < physicalChannels.size()) {
                resolved["stereo:Out " + std::to_string(first + 1)] =
                    route({first, physicalChannels[i + 1]});
                i += 2;
            } else {
                resolved["Out " + std::to_string(first + 1)] = route({first});
                ++i;
            }
        }

        struct NamedOutput {
            juce::String name;
            std::vector<int> channels;
        };
        std::vector<NamedOutput> named;
        if (!catalog.namesByChannel.empty()) {
            for (const auto channel : physicalChannels) {
                const auto found = catalog.namesByChannel.find(channel);
                const auto name = found != catalog.namesByChannel.end()
                                      ? found->second
                                      : "Out " + juce::String(channel + 1);
                if (!named.empty() && named.back().name == name &&
                    named.back().channels.size() < 2) {
                    named.back().channels.push_back(channel);
                } else {
                    named.push_back({name, {channel}});
                }
            }

            std::set<std::string> exactNames;
            for (const auto& output : named) {
                const auto name = output.name.toStdString();
                if (!exactNames.insert(name).second)
                    continue;

                const auto destination = route(output.channels);
                resolved[name] = destination;
                if (output.channels.size() == 2)
                    resolved["stereo:" + name] = destination;
            }
        }

        const auto changed = resolved != hardwareOutputs_;
        hardwareOutputs_ = std::move(resolved);
        hardwareOutputChannels_ = std::max(kChannels, active.countNumberOfSetBits());
        return changed;
    }

    /// Whether the input map moved. Channels are packed by the device's active
    /// mask, so a restart can move them without any name changing.
    bool refreshHardwareInputMap() {
        juce::BigInteger active;
        if (devices_ != nullptr)
            if (auto* device = devices_->getCurrentAudioDevice())
                active = device->getActiveInputChannels();

        const auto catalog = hardwareInputProvider_ ? hardwareInputProvider_()
                                                    : EngineHost::HardwareChannelCatalog{};
        const auto enabled = hardwareInputProvider_
                                 ? std::optional<juce::BigInteger>(catalog.enabledChannels)
                                 : std::nullopt;
        auto resolved =
            resolveHardwareInputs(enabled, catalog.namesByChannel, active, catalog.monoChannels);

        const auto changed = resolved != hardwareInputs_;
        hardwareInputs_ = std::move(resolved);
        return changed;
    }

    void requestHardwareInputRefresh() {
        hardwareInputsStale_.store(true, std::memory_order_release);
        triggerAsyncUpdate();
    }

    void requestHardwareOutputRefresh() {
        hardwareOutputGeneration_.fetch_add(1, std::memory_order_acq_rel);
        hardwareOutputsStale_.store(true, std::memory_order_release);
        triggerAsyncUpdate();
    }

    /// At 83, PipeWire's data loop priority, above the render threads it waits for.
    static void raiseCallbackThread(std::int64_t thread) {
        const auto grant = engine::realtime::raise(thread, 83);
        juce::Logger::writeToLog("[engine] audio callback thread: " +
                                 engine::realtime::describe(grant));
    }

    void audioDeviceAboutToStart(juce::AudioIODevice* device) override {
        // Only what the device is. Building a session allocates and publishing
        // one waits, and both belong to the publishing thread.
        const auto sampleRate = device->getCurrentSampleRate();
        rate_.store(sampleRate);
        blockSize_.store(device->getCurrentBufferSizeSamples());
        renderPool_.configure(device->getCurrentBufferSizeSamples() / std::max(1.0, sampleRate),
                              device->getWorkgroup());
        inputChannels_.store(device->getActiveInputChannels().countNumberOfSetBits());
        const auto reportedAdjustment =
            static_cast<std::int64_t>(device->getInputLatencyInSamples()) +
            static_cast<std::int64_t>(device->getOutputLatencyInSamples());
        const auto limit = static_cast<std::int64_t>(std::clamp(
            sampleRate * 3.0, 0.0, static_cast<double>(std::numeric_limits<int>::max())));
        deviceRecordingAdjustmentSamples_.store(
            static_cast<int>(std::clamp(reportedAdjustment, -limit, limit)),
            std::memory_order_relaxed);
        deviceOutputAdjustmentSamples_.store(
            static_cast<int>(
                std::clamp<std::int64_t>(device->getOutputLatencyInSamples(), -limit, limit)),
            std::memory_order_relaxed);
        inputGeneration_.fetch_add(1, std::memory_order_relaxed);
        if (xruns_ != nullptr)
            xruns_->restart();
        engine::power_throttling::exemptProcess(true);
        audioRunning_.store(true, std::memory_order_release);
        renderedStale_.store(true, std::memory_order_release);
        hardwareOutputGeneration_.fetch_add(1, std::memory_order_acq_rel);
        hardwareOutputsStale_.store(true, std::memory_order_release);
        hardwareInputsStale_.store(true, std::memory_order_release);
        triggerAsyncUpdate();

        if (EngineTrace::enabled())
            EngineTrace::print(
                "device \"" + device->getName() + "\" at " +
                juce::String(device->getCurrentSampleRate(), 0) + " Hz, " +
                juce::String(device->getCurrentBufferSizeSamples()) + " samples, " +
                juce::String(device->getActiveOutputChannels().countNumberOfSetBits()) +
                " outputs");
    }

    /// Also called by removeAudioCallback, so a rebuild passes through here.
    void audioDeviceStopped() override {
        audioRunning_.store(false, std::memory_order_release);
        engine::power_throttling::exemptProcess(false);
        if (const auto capture =
                std::atomic_load_explicit(&masterCapture_, std::memory_order_acquire))
            capture->markFailed();
        renderedStale_.store(true, std::memory_order_release);
        hardwareOutputGeneration_.fetch_add(1, std::memory_order_acq_rel);
        triggerAsyncUpdate();
    }

    /** @brief The phase source's beat when the sample @p samplesAhead from now is heard. */
    std::optional<engine::PhaseReference> phaseFor(int samplesAhead, double rate) {
        if (rate <= 0.0)
            return std::nullopt;

        phaseReaders_.fetch_add(1);
        std::optional<engine::PhaseReference> phase;
        if (auto* source = phaseSource_.load()) {
            const auto quantum = phaseQuantum_.load(std::memory_order_relaxed);
            const auto ahead = std::chrono::microseconds(std::llround(samplesAhead * 1.0e6 / rate));
            if (const auto beat = source->beatAfter(ahead, quantum))
                phase = engine::PhaseReference{
                    .beat = *beat, .quantum = quantum, .joinsOnStart = source->joinsOnStart()};
        }
        phaseReaders_.fetch_sub(1);
        return phase;
    }

    void audioDeviceIOCallbackWithContext(const float* const* input, int numInputChannels,
                                          float* const* output, int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext&) override {
        const auto entered = juce::Time::getMillisecondCounterHiRes();
        const auto enteredAtMs = juce::Time::currentTimeMillis();
        // Before rendering: a rise now blames a callback already in the log.
        if (xruns_ != nullptr)
            xruns_->check(devices_->getXRunCount(), enteredAtMs);
        bool rendered = false;
        // JUCE's ALSA thread starts time-shared; JACK's callback is the server's and is real-time.
        thread_local bool priorityChecked = false;
        if (!std::exchange(priorityChecked, true)) {
            engine::power_throttling::exemptCurrentThread();
            if (!engine::realtime::currentThreadIsRealtime()) {
                callbackThreadToRaise_.store(engine::realtime::currentThreadId(),
                                             std::memory_order_release);
                triggerAsyncUpdate();
            }
        }

        const juce::ScopeGuard recordLoad{[&] {
            const auto busyMs = juce::Time::getMillisecondCounterHiRes() - entered;
            const auto rate = rate_.load(std::memory_order_relaxed);
            if (xruns_ != nullptr)
                xruns_->record(xrunEntry(enteredAtMs, busyMs, numSamples, rate, rendered), entered);
            if (load_ == nullptr)
                return;
            const auto ahead = renderLoad_.takeAhead();
            load_->record(busyMs, numSamples, rate, ahead.busyMs, ahead.worstBlock);
        }};

        for (auto channel = 0; channel < numOutputChannels; ++channel)
            if (output[channel] != nullptr)
                juce::FloatVectorOperations::clear(output[channel], numSamples);

        // A restarted device stays silent until its generation is prepared
        // (specs/tla/device_restart).
        const auto outputGeneration = hardwareOutputGeneration_.load(std::memory_order_acquire);
        if (outputGeneration == 0 ||
            hardwareOutputReadyGeneration_.load(std::memory_order_acquire) != outputGeneration)
            return;

        const auto callback = rendered_.fetch_add(1, std::memory_order_relaxed) + 1;

        // Read without a guard because there is nothing to guard against:
        // rebuild() takes this callback off the device before it touches the
        // session, and removeAudioCallback returns only once this has left.
        if (session_ == nullptr || numSamples <= 0)
            return;

        const auto outputs = std::min(numOutputChannels, scratch_.getNumChannels());
        const auto streams = collectLiveMidi();
        const auto audioIn = liveAudioIn(input, numInputChannels, numSamples);
        const auto startedMs = juce::Time::getMillisecondCounterHiRes();
        const auto rate = rate_.load(std::memory_order_relaxed);
        const auto outputLatency = deviceOutputAdjustmentSamples_.load(std::memory_order_relaxed);

        // In pieces no longer than the plan was prepared for. A driver handing
        // over more than the block size it declared is rare and legal, and
        // rendering it in one go is a buffer overrun rather than a wrong sound.
        for (auto done = 0; done < numSamples;) {
            const auto piece = std::min(numSamples - done, scratch_.getNumSamples());

            // The callback's live MIDI belongs to its first piece alone: every
            // event is stamped at offset 0, so handing the streams to a second
            // piece would sound each note again.
            const auto pieceIn = audioIn.getNumChannels() > 0
                                     ? audioIn.getSubBlock(static_cast<std::size_t>(done),
                                                           static_cast<std::size_t>(piece))
                                     : juce::dsp::AudioBlock<const float>{};
            const auto pieceMs = rate > 0.0 ? startedMs + 1000.0 * done / rate : startedMs;
            midiOutputs_.beginBlock(pieceMs, rate, outputLatency);
            clockMidiOutputs_.beginBlock(pieceMs, rate, outputLatency);
            const auto phase = phaseFor(done + outputLatency, rate);
            session_->process(piece, scratch_,
                              done == 0 ? engine::LiveInputBlock{pieceIn, streams}
                                        : engine::LiveInputBlock{pieceIn, {}},
                              phase ? &*phase : nullptr, &masterScratch_);

            if (session_->takeCompletionPending())
                triggerAsyncUpdate();

            const auto activeGeneration = activePunchGeneration_.load(std::memory_order_acquire);
            if (arrangementPunchActive_.load(std::memory_order_acquire) &&
                session_->punchOutGeneration() == activeGeneration) {
                punchedOutGeneration_.store(activeGeneration, std::memory_order_release);
                triggerAsyncUpdate();
            }

            for (auto channel = 0; channel < outputs; ++channel)
                if (output[channel] != nullptr)
                    juce::FloatVectorOperations::copy(output[channel] + done,
                                                      scratch_.getReadPointer(channel), piece);
            if (const auto capture =
                    std::atomic_load_explicit(&masterCapture_, std::memory_order_acquire))
                capture->write(masterScratch_, 0, piece);
            done += piece;
        }
        rendered = true;
        completedCallbacks_.store(callback, std::memory_order_release);
    }

    /// This callback for the xrun log, with what the session's blocks were when it rendered.
    XrunLog::Callback xrunEntry(std::int64_t atMs, double busyMs, int numSamples, double rate,
                                bool rendered) const {
        XrunLog::Callback entry{
            .atMs = atMs,
            .renderMs = static_cast<float>(busyMs),
            .lengthMs = rate > 0.0 ? static_cast<float>(numSamples * 1000.0 / rate) : 0.0f};
        if (!rendered || session_ == nullptr)
            return entry;
        const auto& summary = session_->lastCallback();
        const auto clamp = [](int n) { return static_cast<std::uint8_t>(std::clamp(n, 0, 255)); };
        entry.writerWaitMs = std::chrono::duration<float, std::milli>(summary.writerWait).count();
        entry.blocks = clamp(summary.blocks);
        entry.wholeBlocks = clamp(summary.wholeBlocks);
        entry.missedBlocks = clamp(summary.missedBlocks);
        entry.started = summary.started;
        entry.jumped = summary.jumped;
        entry.published = summary.published;
        return entry;
    }

    /// The device's input for this callback, or none when a channel is missing.
    static juce::dsp::AudioBlock<const float> liveAudioIn(const float* const* input, int channels,
                                                          int numSamples) {
        if (input == nullptr || channels <= 0 ||
            std::any_of(input, input + channels, [](const float* c) { return c == nullptr; }))
            return {};

        return {input, static_cast<std::size_t>(channels), static_cast<std::size_t>(numSamples)};
    }

    /// Room for every source the callback may see. Off the device, from
    /// rebuild(), because it allocates.
    void prepareLiveMidi() {
        collector_.prepare();
    }

    /// The queue's events as the streams the session renders. Audio thread.
    std::span<const engine::LiveMidiStream> collectLiveMidi() {
        return collector_.collect(queue_, sources_);
    }

    // ===== Odds and ends =====

    const engine::TempoMap& tempoMap() const {
        return map_;
    }

    /** @brief Bake the map again, after anything it is baked from moves. */
    void refreshTempoMap() {
        map_ = tempoMapFor(laneFollowed_ ? laneChanges_ : std::vector<engine::TempoChange>{},
                           bpm_ * tempoNudge_,
                           timeSignaturesFor(numerator_, denominator_, signatureChanges_));
        phaseQuantum_.store(numerator_ * 4.0 / denominator_, std::memory_order_relaxed);
    }

    /** @brief Follow the tempo lane, re-placing clips when its curve moved. */
    void followTempoLane() {
        auto changes = tempoLaneChanges();
        const auto same = [](const engine::TempoChange& a, const engine::TempoChange& b) {
            return a.startBeat == b.startBeat && a.bpm == b.bpm && a.tension == b.tension;
        };
        if (std::ranges::equal(changes, laneChanges_, same))
            return;

        const auto resume = arrangementRecording_;
        stopRecording();
        laneChanges_ = std::move(changes);
        refreshTempoMap();
        publishTransport();
        publishClips();
        if (resume)
            resumeRecording();
    }

    /** @brief Follow the project's time signature changes (#3858). */
    void followTimeSignatureChanges() {
        const auto& changes =
            ProjectManager::getInstance().getCurrentProjectInfo().timeSignatureChanges;
        if (changes == signatureChanges_)
            return;

        const auto resume = arrangementRecording_;
        stopRecording();
        signatureChanges_ = changes;
        signaturesMoved();
        if (resume)
            resumeRecording();
    }

    /** @brief Bake and publish the bar grid again, after a signature in it changed. */
    void signaturesMoved() {
        refreshTempoMap();
        publishTransport();
        // A clip's time bend cycles by the bar it starts in. Asked for rather than published here:
        // a project that is opening has no plan for its tracks yet.
        wantClips();
        // It hears of a project change before this host does.
        if (araTracks_ != nullptr)
            araTracks_->tempoMapChanged();
    }

    std::vector<std::string> resolveValues(const engine::RenderPlan& plan,
                                           const std::vector<TrackInfo>& tracks,
                                           const TrackInfo& master,
                                           engine::PlanValues& values) const {
        const auto& automation = AutomationManager::getInstance();
        auto messages = engine::resolvePlanValues(plan, tracks, master, values,
                                                  automation.getLanes(), automation.getClips());
        engine::selectHeardInput(plan, heardInput(), values);
        return messages;
    }

    DeviceInfo* modelDevice(engine::DeviceKey key) {
        return modelDeviceAt(key);
    }

    /**
     * @brief Write what a plugin turned out to be back into the model.
     *
     * The engine never corrects the model itself, so this is where an external
     * plugin's real bus widths, MIDI capability and role arrive, and the plan
     * compiles port widths and MIDI edges from exactly those. The parameters
     * come with them because a chunk is allowed to disagree with the array a
     * project saved, and everything downstream reads the model.
     */
    void applyLoadedDevice(engine::DeviceKey key, const DeviceInfo& resolved,
                           const std::vector<RestoredParameter>& restored) {
        auto* device = modelDevice(key);
        if (device == nullptr)
            return;

        *device = resolved;
        device->loadState = DeviceLoadState::Loaded;
        applyRestoredParameters(*device, restored);

        // Asked with the segment, because a DeviceId is section-local and on
        // its own names up to three devices (#1899).
        const auto path = TrackManager::getInstance().findDevicePath(key.deviceId, key.segment);

        // Here rather than where the parameters were described, because this is
        // where the device's address is known: a DeviceInfo does not say which
        // section holds it, and a provider that had to look the id up again
        // would find the wrong device (#2600).
        attachParameterTextProviders(*device, path);

        if (path.isValid()) {
            TrackManager::getInstance().notifyDevicePropertyChanged(path);

            // The chain rebuilds its slots on this one, and a slot built
            // before its plugin loaded holds an empty array until it does
            // (#2617).
            TrackManager::getInstance().notifyTrackDevicesChanged(path.trackId);
        }

        // The instance is here, so what it reports can be mirrored for the
        // slots something addresses and dropped for the rest (#2635).
        syncMirroredParameters();

        // Last, so the plan that binds the loader's instance is compiled from
        // the model as corrected above.
        wantPlan();
    }

    /// The slot shows "Failed to load"; the loader has logged the reason (#3150).
    void markLoadFailed(engine::DeviceKey key, const juce::String& reason) {
        auto* device = modelDevice(key);
        if (device == nullptr)
            return;

        device->loadState = DeviceLoadState::Failed;
        notifyPluginLoadFailure(device->name, reason);
        const auto path = TrackManager::getInstance().findDevicePath(key.deviceId, key.segment);
        if (path.isValid())
            TrackManager::getInstance().notifyTrackDevicesChanged(path.trackId);
    }

    // ===== What the plugins hold =====

    /**
     * @brief Read every external plugin this renders back into the model.
     *
     * A key with no plugin bound is logged and skipped, so a plugin that is
     * still loading keeps its saved state (#2581).
     */
    void captureExternalPluginStates() {
        if (session_ == nullptr)
            return;

        capturePerformedStates();

        for (const auto key : factory_.externalKeys())
            requestCapture(key);

        // drain() rather than returning to the message loop: the caller
        // writes the project file as soon as this returns.
        control_->drain();
    }

    /** @brief Write what playing moved in MAGDA's own devices into the model (#3892). */
    void capturePerformedStates() {
        TrackManager::getInstance().forEachTrackIncludingMaster([this](TrackInfo& track) {
            for (const auto& [key, device] : adapter::devicesIn(track))
                if (device->format == PluginFormat::Internal)
                    capturePerformedState(key, *device);
        });
    }

    /// Written without a projection or a notification: the device already plays it.
    void capturePerformedState(engine::DeviceKey key, DeviceInfo& model) const {
        const auto held = session_ != nullptr ? session_->device(key) : nullptr;
        auto* device = held != nullptr ? magdaIn(*held) : nullptr;
        if (device == nullptr || device_state::isFutureDeviceState(model.pluginState))
            return;
        const auto performed = device->takePerformedState();
        if (performed.properties().empty() && performed.children().empty())
            return;
        if (auto doc = device_state::decode(model.pluginState)) {
            audio::applyReportedState(*doc, performed);
            model.pluginState = device_state::encode(*doc);
        }
    }

    // Message-thread menu operations. Drain before returning to the caller;
    // commit the resulting patch only onto the assignment that requested it.
    adapter::PresetOutcome pluginPreset(const ChainNodePath& path,
                                        adapter::PresetRequest operation) {
        const auto key = keyOfDeviceAt(path);
        if (!key || !factory_.isExternalKey(*key))
            return {.failure = "no hosted plugin at this path"};
        operation.assignment = loader_.request(*key);
        const auto assignment = *operation.assignment;
        adapter::PresetOutcome result{.failure = "the control plane rejected the preset request"};
        if (plane_.pluginPreset(*key, std::move(operation), [&](adapter::PresetOutcome outcome) {
                if (outcome.ok() && outcome.snapshot) {
                    if (!adapter::commitCapturedState(assignment, *outcome.snapshot, modelDeviceAt))
                        outcome.failure =
                            "the plugin assignment changed before its state was captured";
                    else
                        TrackManager::getInstance().notifyDevicePropertyChanged(path);
                }
                result = std::move(outcome);
            }))
            control_->drain();
        if (!result.ok())
            juce::Logger::writeToLog("[engine] preset: " + result.failure);
        return result;
    }

    /**
     * @brief The editor of the device at @p devicePath, and what it is now (#2580).
     *
     * Synchronous: every caller is a click whose slot draws the answer, and
     * the drain is what makes it arrive before this returns.
     */
    bool deviceEditor(const ChainNodePath& devicePath, adapter::EditorAction action) {
        const auto key = keyOfDeviceAt(devicePath);
        if (!key.has_value() || !factory_.isExternalKey(*key))
            return false;

        auto showing = false;
        const auto asked = plane_.editorWindow(*key, action, [&showing](adapter::EditorOutcome it) {
            // Said out loud: a click that opened nothing has no other way to
            // report why.
            if (!it.ok()) {
                juce::Logger::writeToLog("[engine] editor: " + it.failure());
                return;
            }

            showing = it.isShowing();
        });

        if (!asked)
            return false;

        // The completion writes a local, so it must have run before this
        // returns. drain() is what says it has.
        control_->drain();
        return showing;
    }

    /// Opens each waiting plugin's window once a publish has bound its loaded instance.
    void openAddedEditors() {
        std::erase_if(editorsToOpen_, [this](engine::DeviceKey key) {
            const auto* device = modelDevice(key);
            if (device == nullptr || device->loadState == DeviceLoadState::Failed ||
                device->loadState == DeviceLoadState::Unavailable)
                return true;
            if (externalDeviceFor(key) == nullptr)
                return false;
            const auto path = TrackManager::getInstance().findDevicePath(key.deviceId, key.segment);
            if (path.isValid())
                deviceEditor(path, adapter::EditorAction::Show);
            return true;
        });
    }

    /**
     * @brief The plugin's own text for one parameter value (#2600).
     *
     * Straight to the device rather than through the plane: this is called
     * from a paint, and the plane queues everything it is given
     * (ControlExecutor.hpp). Safe because it is a query -- nothing is
     * suspended and nothing moves -- and because the message thread this runs
     * on is the control executor's own, so it overlaps no operation that does.
     */
    juce::String formatDeviceParameter(const ChainNodePath& devicePath, int paramIndex,
                                       float normalised) const {
        auto* external = externalDeviceAt(devicePath);
        return external != nullptr ? external->parameterText(paramIndex, normalised)
                                   : juce::String{};
    }

    /// The plugin's reading of @p text, on formatDeviceParameter's terms (#3631).
    std::optional<float> parseDeviceParameter(const ChainNodePath& devicePath, int paramIndex,
                                              const juce::String& text) const {
        auto* external = externalDeviceAt(devicePath);
        return external != nullptr ? external->parameterValueForText(paramIndex, text)
                                   : std::nullopt;
    }

    /** @brief The latency the device at @p devicePath declares, or 0. Message thread. */
    double deviceLatencySeconds(const ChainNodePath& devicePath) const {
        const auto key = keyOfDeviceAt(devicePath);
        if (!key.has_value() || session_ == nullptr || context_.sampleRate <= 0.0)
            return 0.0;
        const auto held = session_->device(*key);
        return held != nullptr ? held->latencySamples() / context_.sampleRate : 0.0;
    }

    /** @brief The plugin rendering at @p devicePath, or null. Message thread. */
    adapter::EngineExternalDevice* externalDeviceAt(const ChainNodePath& devicePath) const {
        const auto key = keyOfDeviceAt(devicePath);
        return key.has_value() ? externalDeviceFor(*key) : nullptr;
    }

    /** @brief The plugin the live session renders for @p key, or null. */
    adapter::EngineExternalDevice* externalDeviceFor(engine::DeviceKey key) const {
        if (session_ == nullptr)
            return nullptr;

        auto held = session_->device(key);
        return held != nullptr ? externalIn(*held) : nullptr;
    }

    /**
     * @brief Put state a device reported about itself into the model's document.
     *
     * The model owns the document; a device that holds state it could not have been
     * handed (a UI toggle that lives on the device) says so through
     * sdk::DeviceHost::stateChanged, and this is where that lands. Control thread.
     */
    void writeReportedDeviceState(engine::DeviceKey key, const sdk::StateNode& state) {
        const auto slot = devicePaths_.find(key);
        if (slot == devicePaths_.end())
            return;

        const bool changed = TrackManager::getInstance().updateDeviceAuthoredState(
            slot->second,
            [&state](device_state::Doc& doc) { audio::applyReportedState(doc, state); });
        if (changed)
            ProjectManager::getInstance().markDirty();
    }

    HostParameters describeDeviceParameters(const ChainNodePath& devicePath) const {
        auto* external = externalDeviceAt(devicePath);
        return external != nullptr ? external->describeParameters() : HostParameters{};
    }

    /**
     * @brief The MAGDA device rendering at @p devicePath, or null (#2585).
     *
     * Addressed off the same reading of the model the slot meters use, so the
     * device a faceplate draws and the device it reads telemetry off cannot
     * come from two walks that disagree.
     *
     * The store's lease comes back with it: a UI reading a ring holds the
     * instance open for the duration of the read, whatever a publish does to
     * the plan in between.
     */
    std::shared_ptr<engine::EngineDevice> heldDeviceAt(const ChainNodePath& devicePath) const {
        if (session_ == nullptr || !devicePath.isValid())
            return {};

        const auto slot = deviceKeys_.find(devicePath);
        if (slot == deviceKeys_.end())
            return {};

        return session_->device(slot->second);
    }

    void invalidateParameterWritesAt(const ChainNodePath& devicePath) const {
        if (auto held = heldDeviceAt(devicePath))
            if (auto* hosted = hostedMagdaIn(*held))
                hosted->invalidateParameterWrites();
    }

    std::shared_ptr<audio::MagdaDevice> renderedDevice(const ChainNodePath& devicePath) const {
        auto held = heldDeviceAt(devicePath);
        if (held == nullptr)
            return {};

        auto* device = magdaIn(*held);
        return device != nullptr ? std::shared_ptr<audio::MagdaDevice>{std::move(held), device}
                                 : nullptr;
    }

    std::uint64_t publishCount() const {
        return publishCount_;
    }

    std::pair<int, std::uint64_t> renderAheadCounters() const {
        if (session_ == nullptr)
            return {0, 0};
        return {session_->renderAheadMisses(), session_->renderAheadDiscards()};
    }

    std::optional<float> observedParameter(const ChainNodePath& devicePath, int paramIndex) const {
        const auto key = keyOfDeviceAt(devicePath);
        if (!key.has_value())
            return std::nullopt;

        const auto device = observed_.find(*key);
        if (device == observed_.end())
            return std::nullopt;

        const auto slot = device->second.find(paramIndex);
        return slot == device->second.end() ? std::nullopt : std::optional{slot->second};
    }

    bool hostedEditPending(const ChainNodePath& devicePath, int paramIndex) const {
        const auto key = keyOfDeviceAt(devicePath);
        return key.has_value() && pendingEdits_->contains({*key, paramIndex});
    }

    /**
     * @brief Hand a hosted parameter a value of its own, through the plane.
     *
     * Nothing is written here and nothing is published: the plugin owns this
     * parameter's value, and the document is not involved
     * (docs/specs/hosted-plugin-parameter-control.md).
     */
    EditReceipt editHostedParameter(const ChainNodePath& devicePath, int paramIndex,
                                    float normalised, EditOrigin,
                                    std::function<void(EditCompletion)> completed) {
        const EditReceipt refused{.status = EditStatus::Unavailable, .requested = normalised};

        // Refused rather than clamped: a caller working in a configured
        // display range would otherwise silently move the wrong distance.
        if (!std::isfinite(normalised) || normalised < 0.0f || normalised > 1.0f)
            return {.status = EditStatus::InvalidValue, .requested = normalised};

        if (paramIndex < 0)
            return {.status = EditStatus::UnknownParameter, .requested = normalised};

        const auto key = keyOfDeviceAt(devicePath);
        if (session_ == nullptr || !key.has_value() || !factory_.isExternalKey(*key))
            return refused;

        // The assignment as it is now, so a slot that changes plugin before
        // this runs refuses the edit rather than moving the new one.
        // The reading goes out as an observation whether or not the write was
        // taken, so a control that asked for a value it did not get drops it.
        // `this` is read only while the request is wanted: the table it
        // watches dies with the loader, which dies with this.
        const auto request = loader_.request(*key);
        const std::pair pendingKey{*key, paramIndex};
        ++(*pendingEdits_)[pendingKey];

        const auto status = plane_.editParameter(
            *key, {.slot = paramIndex, .normalised = normalised, .request = request},
            [this, request, pending = pendingEdits_, pendingKey,
             completed = std::move(completed)](EditCompletion done) {
                // Settled first, so a control reading it from the observation
                // below already sees nothing outstanding.
                settlePendingEdit(*pending, pendingKey);

                if (done.observed.has_value() && request.isStillWanted())
                    publishObservation(pendingKey.first,
                                       {.slot = pendingKey.second,
                                        .normalised = *done.observed,
                                        .source = ObservationSource::CommandReadback});
                if (completed)
                    completed(done);
            });

        if (status != EditStatus::Accepted)
            settlePendingEdit(*pendingEdits_, pendingKey);

        return {.status = status, .requested = normalised};
    }

    void captureExternalPluginStateAt(const ChainNodePath& devicePath) {
        if (session_ == nullptr)
            return;

        auto asked = false;
        for (const auto key : keysOfDeviceAt(devicePath)) {
            if (factory_.isExternalKey(key)) {
                requestCapture(key);
                asked = true;
            } else if (auto* model = modelDeviceAt(key)) {
                capturePerformedState(key, *model);
            }
        }

        if (asked)
            control_->drain();
    }

    /**
     * @brief Write the model's state for @p devicePath into the plugin (#2573).
     *
     * The plan sends the parameter array every block; the state chunk is
     * otherwise only written when the instance is built.
     */
    void applyExternalPluginStateAt(const ChainNodePath& devicePath) {
        if (session_ == nullptr)
            return;

        auto asked = false;
        for (const auto key : keysOfDeviceAt(devicePath))
            if (factory_.isExternalKey(key)) {
                requestApply(key);
                asked = true;
            }

        if (asked)
            control_->drain();
    }

    /**
     * @brief Write the model's state for @p key into its plugin, then read it back.
     *
     * The read-back is committed only if @p key still names the same plugin,
     * since a slot can be given a different one while the work runs.
     */
    void requestApply(engine::DeviceKey key) {
        const auto* saved = modelDeviceAt(key);
        if (saved == nullptr)
            return;

        plane_.applyState(
            key, *saved, [request = loader_.request(key)](adapter::CaptureOutcome held) {
                if (!held.ok()) {
                    if (request.isStillWanted())
                        juce::Logger::writeToLog("[engine] not applied: " + held.failure());
                    return;
                }

                adapter::commitCapturedState(request, held.snapshot(), modelDeviceAt);
            });
    }

    /**
     * @brief Read @p key's plugin and store the result on the model.
     *
     * The callback captures only its AssignmentRequest: it runs after this
     * returns, and capturing `this` would tie it to a project that may close
     * first (PluginAssignments.hpp).
     */
    void requestCapture(engine::DeviceKey key) {
        plane_.captureState(key, [request = loader_.request(key)](adapter::CaptureOutcome taken) {
            if (!taken.ok()) {
                // A device deleted or replaced mid-read fails for a reason
                // nobody needs reporting.
                if (request.isStillWanted())
                    juce::Logger::writeToLog("[engine] not saved: " + taken.failure());
                return;
            }

            adapter::commitCapturedState(request, taken.snapshot(), modelDeviceAt);
        });
    }

    /**
     * @brief Let go of the devices a freeze of @p trackId stops playing, at the next plan (#2067).
     *
     * A plugin that cannot be read stays loaded: its instance is the only copy of its state.
     */
    void unloadDevicesBakedInto(TrackId trackId) {
        const auto* master = TrackManager::getInstance().getTrack(MASTER_TRACK_ID);
        if (session_ == nullptr || master == nullptr)
            return;

        const auto& tracks = TrackManager::getInstance().getTracks();
        capturePerformedStates();
        for (const auto key : devicesBakedInto(tracks, *master, trackId))
            if (!factory_.isExternalKey(key) || readPluginIntoModel(key))
                devicesToUnload_.insert(key);

        wantPlan();
    }

    /** @brief Read @p key's plugin into the model before returning, and say whether it landed. */
    bool readPluginIntoModel(engine::DeviceKey key) {
        auto landed = false;
        const auto asked = plane_.captureState(
            key, [&landed, request = loader_.request(key)](adapter::CaptureOutcome taken) {
                if (taken.ok())
                    landed = adapter::commitCapturedState(request, taken.snapshot(), modelDeviceAt);
                else
                    juce::Logger::writeToLog("[engine] kept loaded: " + taken.failure());
            });

        if (asked)
            control_->drain();

        return landed;
    }

    /// Devices the model names and no catalog could build. Named rather than
    /// counted, and only when the set changes: a line per publish would bury
    /// everything else.
    void reportUnbuiltDevices() {
        if (factory_.unbuilt() == unbuilt_)
            return;

        unbuilt_ = factory_.unbuilt();
        for (const auto& name : unbuilt_)
            juce::Logger::writeToLog("[engine] nothing to build \"" + name + "\" with");
    }

    EngineFileReaders files_;
    engine::PrefetchThread reader_;
    engine::RecordThread recordThread_;

    /// Who is playing, what they played, and which track hears it. The message
    /// thread and the MIDI threads share the registry; the queue carries
    /// messages between them.
    LiveMidiSources sources_;
    LiveMidiRouting routing_{sources_};
    LiveMidiQueue queue_;

    /// Previews waiting for a plan that renders their track live; message thread.
    HeldAuditions heldAuditions_;
    /// Previews from other threads, on their way to the message thread.
    juce::CriticalSection incomingAuditionsLock_;
    std::vector<std::pair<TrackId, juce::MidiMessage>> incomingAuditions_;

    /// The queue's events as per-slot streams, sized in rebuild().
    LiveMidiCollector collector_;

    std::uint32_t tracedDrops_ = 0;

    /// Before the factory and the session, so it outlives every insert holding a port.
    HardwareMidiOutputs midiOutputs_;

    /// Where MIDI clock goes (#3190), by name and as opened. Ports of their own: one queue is
    /// sent in order, and a clock queued after an insert's later note would wait for it.
    HardwareMidiOutputs clockMidiOutputs_{systemMidiEndpoints(), "MAGDA MIDI clock"};
    std::vector<juce::String> clockPortNames_;
    engine::ClockOutputs clockPorts_;

    /// Before the factory and the session for the same reason: a capturing insert the
    /// store destroys tells this it has gone.
    EngineInsertCapture capture_{*this};

    EngineRuntimeFactory factory_;

    /// After the factory, so it is destroyed first: a load still in flight is
    /// gated on the assignment table this owns, and a table that has gone is a
    /// load nobody is waiting for.
    ExternalPluginLoader loader_;

    /// Null when patches compile where a device is built, which is what a headless run wants.
    std::unique_ptr<daw::audio::DevicePatchCompiler> patchCompiler_;

    /// Where everything that is not a block runs (#2270). The message thread,
    /// which is where a plugin's editor lives and where the model a completion
    /// writes is edited from.
    std::shared_ptr<adapter::ControlExecutor> control_ =
        std::make_shared<adapter::MessageThreadControlExecutor>();

    /// Held by shared_ptr because the plane holds it weakly: a capture whose
    /// project closed first finds no registry, which is the answer rather than
    /// a session that has gone.
    std::shared_ptr<SessionDevices> sessionDevices_ =
        std::make_shared<SessionDevices>([this] { return session_.get(); });

    /// After both, since it is built from them.
    adapter::LocalDeviceControlPlane plane_{control_, sessionDevices_};

    juce::AudioDeviceManager* devices_ = nullptr;
    CallbackLoad* load_ = nullptr;
    XrunLog* xruns_ = nullptr;
    engine::RenderLoad renderLoad_;

    /// Plugin services an offline render loads a plugin with when no live instance exists.
    juce::AudioPluginFormatManager* formats_ = nullptr;
    const juce::KnownPluginList* knownPlugins_ = nullptr;

    /// Offline render sessions open. Nested ones share the first one's suspension.
    int offlineRenders_ = 0;

    engine::RenderContext context_{};
    juce::AudioBuffer<float> scratch_;
    /// The master's own signal for each piece, wherever it plays (#3424).
    juce::AudioBuffer<float> masterScratch_;
    EngineHost::HardwareChannelProvider hardwareOutputProvider_;
    std::map<std::string, engine::HardwareOutputRoute> hardwareOutputs_;
    daw::audio::monitor::CorrectionProfiles& corrections_ =
        daw::audio::monitor::CorrectionProfiles::getInstance();
    std::map<std::string, engine::HardwareOutputRoute> publishedHardwareOutputs_;
    int hardwareOutputChannels_ = kChannels;
    std::atomic<bool> hardwareOutputsStale_{true};
    std::atomic<std::uint64_t> hardwareOutputGeneration_{1};
    std::atomic<std::uint64_t> hardwareOutputReadyGeneration_{0};

    /// Input names resolved against the open device, and the ones reported
    /// unresolvable since they last resolved (#2553).
    EngineHost::HardwareChannelProvider hardwareInputProvider_;
    HardwareInputMap hardwareInputs_;
    std::set<juce::String> unresolvedInputs_;

    /// Insert ends reported as not on this interface, until they resolve again.
    std::set<juce::String> unresolvedInsertEnds_;
    std::atomic<bool> hardwareInputsStale_{true};
    /// Automatic take correction owned by the active interface: its input and
    /// output latency, positive because TakeRecorder removes it from the head.
    std::atomic<int> deviceRecordingAdjustmentSamples_{0};
    /// The portion a MIDI arrival shares with a simultaneously recorded audio
    /// input: playback through the active interface.
    std::atomic<int> deviceOutputAdjustmentSamples_{0};

    /// The timeline the callback follows (#3188), and how many callbacks are reading it, so a
    /// source being taken away can wait for them.
    std::atomic<PhaseSource*> phaseSource_{nullptr};
    std::atomic<int> phaseReaders_{0};
    /// Beats in a bar of the map's signature: the cycle whose phase is shared.
    std::atomic<double> phaseQuantum_{4.0};
    std::atomic<std::uint64_t> inputGeneration_{0};

    // Declared so that destruction unwinds inwards: the session lets go of the
    // pool before the thread servicing it stops, and the thread stops before
    // the pool it is inside goes away.
    //
    // The render workers outlive every session: a retired epoch releases them.
    engine::RenderThreadPool renderPool_{engine::RenderThreadPool::workersForThisMachine()};
    std::unique_ptr<engine::ClipVoicePool> voices_;
    std::unique_ptr<engine::ClipVoiceThread> voiceThread_;
    /// The master's recent audio (#2311). Before the session, so it outlives it; only
    /// replaced in rebuild(), with no callback running.
    std::unique_ptr<engine::CaptureRing> captureRing_;
    /// The ring with its rolling file (#3052); drained by recordThread_ while on disk.
    std::unique_ptr<engine::CaptureHistory> captureHistory_;
    double captureRingRate_ = 0.0;
    std::int64_t captureFrames_ = 0;
    juce::File captureFolder_;
    juce::File captureFolderInUse_;
    std::atomic<int> captureSeconds_{60};
    bool captureWriting_ = true;
    std::atomic<bool> captureMoved_{false};

    std::unique_ptr<engine::EngineSession> session_;
    SessionArrangementCapture sessionCapture_;

    /// Arrangement takes owned by the live session. Resolved inputs are part
    /// of the identity so a hot-plug or route edit closes one before another begins.
    std::map<TrackId, ActiveMidiRoute> recordingRoutes_;
    std::map<TrackId, ActiveAudioRoute> audioRecordingRoutes_;
    std::map<TrackId, ClosingTake> closingAudioTakes_;
    std::map<TrackId, ClosingTake> closingMidiTakes_;
    std::map<TrackId, SessionSlotTarget> sessionSlotTargets_;

    /// The rack channels each track's clips were last compiled against.
    std::map<TrackId, std::vector<int>> clipRackChannels_;

    /// Where each recorded track's live notes go in its multichannel rack.
    std::map<TrackId, std::shared_ptr<engine::LiveRackChannels>> liveRackChannels_;
    std::vector<std::pair<TrackId, int>> publishedSessionRecordingSlots_;
    std::set<engine::TakeKey> publishedTakeKeys_;
    bool recording_ = false;
    bool arrangementRecording_ = false;
    std::atomic<bool> arrangementPunchActive_{false};
    std::atomic<std::uint64_t> activePunchGeneration_{0};
    std::atomic<std::uint64_t> punchedOutGeneration_{0};
    std::atomic<bool> sessionPunchPending_{false};
    std::map<engine::TakeKey, engine::RecordTap::Reading> previewReadings_;
    std::unordered_map<TrackId, RecordingPreview> recordingPreviews_;

    /// What the session grid asks of the launcher, and what it reads back
    /// (#2552). Holds this rather than the session, which is rebuilt whenever
    /// the device changes.
    SlotLauncher launcher_{*this};

    /// The plan the session is rendering, kept so a mixer move can resolve
    /// values against it without compiling another.
    std::shared_ptr<const engine::RenderPlan> livePlan_;

    /// The frozen tracks the plan and the lanes were last published with.
    std::vector<FrozenTrack> frozen_;
    /// What the next plan publish lets go of, each already readable from the model (#2067).
    std::set<engine::DeviceKey> devicesToUnload_;
    std::optional<MasterInput> masterInput_;
    AuditionSlots auditions_;
    /// The audition slot heard in place of the master path, or none for the master (#3081).
    std::optional<std::size_t> heardSlot_;

    double bpm_ = 120.0;
    /// What bpm_ is scaled by while a phase source's drift is being caught up (#3188).
    double tempoNudge_ = 1.0;
    int numerator_ = 4;
    int denominator_ = 4;
    /// The project's changes after bar 1.
    std::vector<ProjectTimeSignatureChange> signatureChanges_;
    int countInMode_ = 0;

    /// The three above, baked. Cached rather than rebuilt per read: everything
    /// published with a tempo reads it, and so does the app through @ref view_.
    /// The tempo lane's curve; empty leaves bpm_ in charge.
    std::vector<engine::TempoChange> laneChanges_;
    /// Off while an Ableton Link session sets one tempo for every peer (#929).
    bool laneFollowed_ = true;
    engine::TempoMap map_ = tempoMapAt(bpm_, numerator_, denominator_);
    TempoMapView view_{map_};

    engine::LoopRange loop_;
    engine::PunchRange punch_;
    engine::ClickSettings click_;
    engine::TransportRequest request_;
    std::uint64_t generation_ = 0;

    std::atomic<double> rate_{0.0};

    /// Whether the device is calling back, and whether the plugins have been told since it changed.
    std::atomic<bool> audioRunning_{false};
    /// A time-shared callback thread's tid, for the message thread to raise.
    std::atomic<std::int64_t> callbackThreadToRaise_{0};
    std::atomic<bool> renderedStale_{false};
    std::atomic<int> blockSize_{0};
    std::atomic<int> inputChannels_{0};
    std::shared_ptr<MasterCaptureWriter> masterCapture_;
    /// Every ask to republish, whether or not one followed.
    std::atomic<std::uint64_t> requests_{0};

    /// The tracks the live plan renders at the callback for their session clips, and whether
    /// the session renders anything ahead, as it was made.
    std::set<TrackId> compiledSessionTracks_;
    std::set<TrackId> compiledPlayedInstruments_;
    bool sessionRendersAhead_ = false;

    /// How far the session renders ahead (#1898), applied when it is made.
    std::atomic<int> renderAheadMs_{0};

    /// That time in whole blocks of @p context, at least one, or none when it is off.
    int renderAheadBlocks(const engine::RenderContext& context) const {
        const auto milliseconds = renderAheadMs_.load(std::memory_order_relaxed);
        if (milliseconds <= 0 || context.maxBlockSize <= 0)
            return 0;
        const auto samples = milliseconds * context.sampleRate / 1000.0;
        return std::max(1, static_cast<int>(std::ceil(samples / context.maxBlockSize)));
    }
    std::atomic<bool> renderAheadMoved_{false};

    std::atomic<bool> plan_{false};
    std::atomic<bool> values_{false};

    /// Plugins added with "open plugin window" on, waiting for a publish to bind them (#3419).
    std::vector<engine::DeviceKey> editorsToOpen_;

    /// An edit arrived that a values publish may not be able to carry.
    std::atomic<bool> shape_{false};
    std::atomic<bool> clips_{false};

    /// Callback serials at entry and after processing completes.
    std::atomic<std::uint64_t> rendered_{0};
    std::atomic<std::uint64_t> completedCallbacks_{0};

    std::vector<juce::String> unbuilt_;
    EngineTrace trace_;

    /// Where the levels go. Null until a caller asks (#2570).
    EngineHost::MeterSink meters_;
    EngineHost::OutputMeterSink outputMeter_;

    /// The app's store for the per-slot levels, emptied at a project
    /// boundary. Null until a caller hands one over (#2570).
    DeviceMeters* deviceMeters_ = nullptr;

    /// Where each device the model holds sits, by the key its ops carry.
    /// Rebuilt with every plan, which is what a device moving is (#2570).
    std::map<engine::DeviceKey, ChainNodePath> devicePaths_;

    /// The same map turned round, for the faceplates that look a device up by path every frame.
    std::map<ChainNodePath, engine::DeviceKey> deviceKeys_;

    ModifierReadouts modifierReadouts_;

    /// Moves whenever what renderedDevice() answers may have changed.
    std::uint64_t publishCount_ = 0;

    /// The racks the model holds, which a rack id alone addresses (#2649).
    std::set<RackId> rackIds_;

    /// ARA plugins on tracks (#1579), once there are plugin services to load with. Late, so it
    /// goes before the tempo map it reads; documents outlive it on the devices bound to them.
    std::unique_ptr<AraTrackEditing> araTracks_;

    /// The app's measurement taps over the session's (#3502). After it, so they disarm into it.
    HostMeasurementTaps measurementTaps_{
        [this](TrackId trackId) {
            return session_ != nullptr ? session_->measureTap(engine::trackMeterKey(trackId))
                                       : nullptr;
        },
        [this] {
            return audioRunning_.load(std::memory_order_acquire)
                       ? rate_.load(std::memory_order_acquire)
                       : 0.0;
        }};

    /// Hot-plug, on the message thread. Last, so it is destroyed first and
    /// nothing calls back into a host that is already unwinding.
    juce::MidiDeviceListConnection deviceList_ =
        juce::MidiDeviceListConnection::make([this] { refreshLiveMidiDevices(); });
};

EngineHost::EngineHost() : impl_(std::make_unique<Impl>()) {}

EngineHost::~EngineHost() = default;

void EngineHost::start(juce::AudioDeviceManager& devices, CallbackLoad* load, XrunLog* xruns) {
    impl_->start(devices, load, xruns);
}

void EngineHost::setPluginServices(juce::AudioPluginFormatManager& formats,
                                   const juce::KnownPluginList& knownPlugins) {
    impl_->loader_.setServices(&formats, &knownPlugins);
    impl_->formats_ = &formats;
    impl_->knownPlugins_ = &knownPlugins;
    impl_->araTracks_ = std::make_unique<AraTrackEditing>(
        formats, knownPlugins,
        [impl = impl_.get()]() -> const engine::TempoMap& { return impl->tempoMap(); });
}

void EngineHost::setCaptureSeconds(int seconds) {
    seconds = std::max(seconds, 0);
    if (impl_->captureSeconds_.exchange(seconds) != seconds) {
        impl_->captureMoved_.store(true, std::memory_order_relaxed);
        impl_->wantRebuild();
    }
}

void EngineHost::setCaptureWriting(bool writing) {
    impl_->captureWriting_ = writing;
    if (impl_->captureRing_ != nullptr)
        impl_->captureRing_->setPaused(!writing);
}

bool EngineHost::hasCaptureHistory() const {
    return impl_->captureRing_ != nullptr;
}

void EngineHost::setCaptureFolder(const juce::File& folder) {
    // Message thread, as rebuild() which reads it.
    if (impl_->captureFolder_ != folder) {
        impl_->captureFolder_ = folder;
        impl_->captureMoved_.store(true, std::memory_order_relaxed);
        impl_->wantRebuild();
    }
}

void EngineHost::setRenderAhead(int milliseconds) {
    milliseconds = std::max(milliseconds, 0);
    if (impl_->renderAheadMs_.exchange(milliseconds) != milliseconds) {
        impl_->renderAheadMoved_.store(true, std::memory_order_relaxed);
        impl_->wantRebuild();
    }
}

bool EngineHost::setMasterInput(const juce::File& file, const ClipGainEnvelope& gainEnvelope) {
    return impl_->setMasterInput(file, gainEnvelope);
}

bool EngineHost::setMasterInputGainEnvelope(const ClipGainEnvelope& gainEnvelope) {
    return impl_->setMasterInputGainEnvelope(gainEnvelope);
}

void EngineHost::clearMasterInput() {
    impl_->clearMasterInput();
}

bool EngineHost::hasMasterInput() const {
    return impl_->masterInput_.has_value();
}

void EngineHost::setHardwareOutputProvider(HardwareChannelProvider provider) {
    impl_->hardwareOutputProvider_ = std::move(provider);
    impl_->requestHardwareOutputRefresh();
}

void EngineHost::refreshHardwareOutputs() {
    impl_->requestHardwareOutputRefresh();
}

void EngineHost::setHardwareInputProvider(HardwareChannelProvider provider) {
    impl_->hardwareInputProvider_ = std::move(provider);
    impl_->requestHardwareInputRefresh();
}

void EngineHost::refreshHardwareInputs() {
    impl_->requestHardwareInputRefresh();
}

void EngineHost::meterInto(MeterSink sink) {
    impl_->meters_ = std::move(sink);
}

void EngineHost::meterOutputInto(OutputMeterSink sink) {
    impl_->outputMeter_ = std::move(sink);
}

bool EngineHost::setAuditionSource(std::size_t slot, const juce::File& file, float gainDecibels,
                                   double offsetBeats) {
    return impl_->setAuditionSource(slot, file, gainDecibels, offsetBeats);
}

void EngineHost::clearAuditionSource(std::size_t slot) {
    impl_->clearAuditionSource(slot);
}

void EngineHost::hearAuditionSource(std::optional<std::size_t> slot) {
    impl_->hearAuditionSource(slot);
}

void EngineHost::meterDevicesInto(DeviceMeters& devices) {
    impl_->deviceMeters_ = &devices;
}

void EngineHost::forgetProject() {
    impl_->forgetProject();
}

std::uint64_t EngineHost::publishRequests() const {
    return impl_->publishRequests();
}

bool EngineHost::isSettled() const {
    return impl_->isSettled();
}

std::size_t EngineHost::pluginsLoading() const {
    const auto& patches = impl_->patchCompiler_;
    return impl_->loader_.loading() + (patches != nullptr ? patches->pending() : 0);
}

void EngineHost::compilePatchesInBackground(std::function<void(std::function<void()>)> runJob) {
    impl_->patchCompiler_ = std::make_unique<daw::audio::DevicePatchCompiler>(
        [impl = impl_.get()] {
            reconcilePatchLoads();
            impl->wantPlan();
        },
        std::move(runJob));
}

int EngineHost::latencySamples() const {
    return impl_->planRecordingAdjustmentSamples();
}

const engine::RenderLoad& EngineHost::renderLoad() const {
    return impl_->renderLoad_;
}

void EngineHost::stop() {
    impl_->detach();
}

void EngineHost::audition(TrackId trackId, const juce::MidiMessage& message) {
    impl_->audition(trackId, message);
}

void EngineHost::pushMidi(const juce::String& deviceId, const juce::MidiMessage& message) {
    const auto source = impl_->sources_.sourceFor(deviceId);
    impl_->queue_.push(source, impl_->sources_.slotFor(source), message);
}

void EngineHost::registerVirtualMidiSource(const juce::String& deviceId) {
    impl_->sources_.registerVirtualDevice(deviceId);
}

void EngineHost::refreshMidiInputs() {
    impl_->refreshLiveMidiDevices();
}

void EngineHost::captureExternalPluginStates() {
    impl_->captureExternalPluginStates();
}

void EngineHost::captureExternalPluginStateAt(const ChainNodePath& devicePath) {
    impl_->captureExternalPluginStateAt(devicePath);
}

void EngineHost::applyExternalPluginStateAt(const ChainNodePath& devicePath) {
    impl_->applyExternalPluginStateAt(devicePath);
}

std::optional<PluginPrograms> EngineHost::getPluginPrograms(const ChainNodePath& path) {
    return impl_->pluginPreset(path, {.action = adapter::PresetAction::Programs}).programs;
}
bool EngineHost::setPluginCurrentProgram(const ChainNodePath& path, int index) {
    return impl_
        ->pluginPreset(path,
                       {.action = adapter::PresetAction::SelectProgram, .programIndex = index})
        .ok();
}
bool EngineHost::loadPluginPresetFile(const ChainNodePath& path, const juce::File& file) {
    return impl_->pluginPreset(path, {.action = adapter::PresetAction::LoadFile, .file = file})
        .ok();
}
bool EngineHost::savePluginPresetFile(const ChainNodePath& path, const juce::File& file) {
    return impl_->pluginPreset(path, {.action = adapter::PresetAction::SaveFile, .file = file})
        .ok();
}

bool EngineHost::showDeviceEditor(const ChainNodePath& devicePath) {
    return impl_->deviceEditor(devicePath, adapter::EditorAction::Show);
}

bool EngineHost::hideDeviceEditor(const ChainNodePath& devicePath) {
    return impl_->deviceEditor(devicePath, adapter::EditorAction::Hide);
}

bool EngineHost::toggleDeviceEditor(const ChainNodePath& devicePath) {
    return impl_->deviceEditor(devicePath, adapter::EditorAction::Toggle);
}

bool EngineHost::isDeviceEditorOpen(const ChainNodePath& devicePath) {
    // UI refreshes must not queue control work or drain pending operations.
    // Like parameter formatting, this is a message-thread read of the live instance.
    auto* external = impl_->externalDeviceAt(devicePath);
    return external != nullptr && external->isEditorOpen();
}

juce::String EngineHost::formatDeviceParameter(const ChainNodePath& devicePath, int paramIndex,
                                               float normalised) const {
    return impl_->formatDeviceParameter(devicePath, paramIndex, normalised);
}

std::optional<float> EngineHost::parseDeviceParameter(const ChainNodePath& devicePath,
                                                      int paramIndex,
                                                      const juce::String& text) const {
    return impl_->parseDeviceParameter(devicePath, paramIndex, text);
}

double EngineHost::deviceLatencySeconds(const ChainNodePath& devicePath) const {
    return impl_->deviceLatencySeconds(devicePath);
}

HostParameters EngineHost::describeDeviceParameters(const ChainNodePath& devicePath) const {
    return impl_->describeDeviceParameters(devicePath);
}

std::shared_ptr<audio::MagdaDevice> EngineHost::renderedDevice(
    const ChainNodePath& devicePath) const {
    return impl_->renderedDevice(devicePath);
}

std::uint64_t EngineHost::publishCount() const {
    return impl_->publishCount();
}

std::pair<int, std::uint64_t> EngineHost::renderAheadCounters() const {
    return impl_->renderAheadCounters();
}

std::uint64_t EngineHost::skippedPluginBlocks() const {
    return adapter::EngineExternalDevice::totalSkippedBlocks();
}

void EngineHost::invalidateParameterWritesAt(const ChainNodePath& devicePath) const {
    impl_->invalidateParameterWritesAt(devicePath);
}

std::optional<float> EngineHost::observedParameter(const ChainNodePath& devicePath,
                                                   int paramIndex) const {
    return impl_->observedParameter(devicePath, paramIndex);
}

bool EngineHost::hostedEditPending(const ChainNodePath& devicePath, int paramIndex) const {
    return impl_->hostedEditPending(devicePath, paramIndex);
}

EditReceipt EngineHost::editHostedParameter(const ChainNodePath& devicePath, int paramIndex,
                                            float normalised, EditOrigin origin,
                                            std::function<void(EditCompletion)> completed) {
    return impl_->editHostedParameter(devicePath, paramIndex, normalised, origin,
                                      std::move(completed));
}

void EngineHost::play() {
    const auto starting = !impl_->request_.playing;
    impl_->publishRequest({.playing = true, .locate = false});
    if (starting)
        impl_->launcher_.transportStarted();
}

void EngineHost::stopPlaying() {
    impl_->stopRecording();
    const auto stopping = impl_->request_.playing;
    impl_->publishRequest({.playing = false, .locate = false});
    if (stopping)
        impl_->launcher_.transportStopped();
}

void EngineHost::locateSeconds(double seconds) {
    locateBeat(impl_->tempoMap().timeToBeat(seconds));
}

void EngineHost::locateBeat(double beat) {
    impl_->stopRecording();
    impl_->publishRequest(
        {.playing = impl_->request_.playing, .locate = true, .positionBeat = beat});
}

bool EngineHost::isPlaying() const {
    return impl_->request_.playing;
}

bool EngineHost::startMidiRecording(double positionBeat) {
    return impl_->startRecording(positionBeat);
}

bool EngineHost::startPunchRecording(double positionBeat, std::optional<double> punchInBeat) {
    const auto wasPlaying = impl_->request_.playing;
    if (!impl_->startRecording(positionBeat, true))
        return false;
    impl_->beginArmedSessionSlotRecordings(positionBeat, punchInBeat, wasPlaying);
    return true;
}

void EngineHost::stopMidiRecording() {
    impl_->stopRecording();
}

bool EngineHost::isRecording() const {
    return impl_->recording_;
}

juce::String EngineHost::recordingBlocker() const {
    return impl_->recordingBlocker();
}

void EngineHost::armSessionSlotRecording(TrackId trackId, int sceneIndex) {
    impl_->armSessionSlotRecording(trackId, sceneIndex);
}

void EngineHost::beginArmedSessionSlotRecordings() {
    impl_->beginArmedSessionSlotRecordings();
}

void EngineHost::beginArmedSessionSlotRecordings(double positionBeat) {
    impl_->beginArmedSessionSlotRecordings(positionBeat);
}

bool EngineHost::stopSessionSlotRecording(TrackId trackId, bool commit) {
    return impl_->stopSessionSlotRecording(trackId, commit);
}

bool EngineHost::isSessionSlotRecordArmed(TrackId trackId, int sceneIndex) const {
    return impl_->isSessionSlotRecordArmed(trackId, sceneIndex);
}

bool EngineHost::isSessionSlotRecording(TrackId trackId, int sceneIndex) const {
    return impl_->isSessionSlotRecording(trackId, sceneIndex);
}

const std::unordered_map<TrackId, RecordingPreview>& EngineHost::recordingPreviews() {
    return impl_->recordingPreviews();
}

double EngineHost::positionBeats() const {
    return impl_->positionBeats();
}

double EngineHost::positionSeconds() const {
    return impl_->tempoMap().beatToTime(positionBeats());
}

void EngineHost::setTempo(double bpm) {
    if (impl_->bpm_ == bpm)
        return;

    const auto resumeRecording = impl_->arrangementRecording_;
    impl_->stopRecording();
    impl_->bpm_ = bpm;
    impl_->refreshTempoMap();
    impl_->publishTransport();

    // The snapshot's seconds were derived through the map that just changed, so
    // it is compiled again rather than left placing clips at the old tempo.
    impl_->publishClips();
    if (resumeRecording) {
        impl_->resumeRecording();
    }
}

double EngineHost::tempo() const {
    return impl_->bpm_;
}

void EngineHost::setPhaseSource(PhaseSource* source) {
    impl_->phaseSource_.store(source);
    while (impl_->phaseReaders_.load() > 0)
        std::this_thread::yield();
    if (source == nullptr && impl_->tempoNudge_ != 1.0) {
        impl_->tempoNudge_ = 1.0;
        impl_->refreshTempoMap();
        impl_->publishTransport();
        impl_->publishClips();
    }
}

bool EngineHost::isWaitingForPhase() const {
    return impl_->session_ != nullptr && impl_->session_->isWaitingForPhase();
}

void EngineHost::setTempoLaneFollowed(bool followed) {
    if (impl_->laneFollowed_ == followed)
        return;

    const auto resumeRecording = impl_->arrangementRecording_;
    impl_->stopRecording();
    impl_->laneFollowed_ = followed;
    impl_->refreshTempoMap();
    impl_->publishTransport();
    impl_->publishClips();
    if (resumeRecording)
        impl_->resumeRecording();
}

void EngineHost::setTimeSignature(int numerator, int denominator) {
    if (impl_->numerator_ == numerator && impl_->denominator_ == denominator)
        return;

    const auto resumeRecording = impl_->arrangementRecording_;
    impl_->stopRecording();
    impl_->numerator_ = numerator;
    impl_->denominator_ = denominator;
    impl_->signaturesMoved();
    if (resumeRecording) {
        impl_->resumeRecording();
    }
}

void EngineHost::getTimeSignature(int& numerator, int& denominator) const {
    numerator = impl_->numerator_;
    denominator = impl_->denominator_;
}

bool EngineHost::realtimeRefused() const {
    return engine::realtime::anyThreadRefused();
}

void EngineHost::setLoop(bool enabled, double startBeat, double endBeat) {
    const engine::LoopRange wanted{.enabled = enabled, .startBeat = startBeat, .endBeat = endBeat};
    if (impl_->loop_ == wanted)
        return;

    const auto resumeRecording = impl_->arrangementRecording_;
    impl_->stopRecording();
    impl_->loop_ = wanted;
    impl_->publishTransport();
    if (resumeRecording) {
        impl_->resumeRecording();
    }
}

void EngineHost::setPunch(double startBeat, double endBeat, bool punchInEnabled,
                          bool punchOutEnabled) {
    auto wanted = impl_->punch_;
    wanted.startBeat = startBeat;
    wanted.endBeat = endBeat;
    wanted.punchInEnabled = punchInEnabled;
    wanted.punchOutEnabled = punchOutEnabled;
    if (impl_->punch_ == wanted)
        return;
    impl_->punch_ = wanted;
    impl_->publishTransport();
    impl_->reschedulePunchedSessionSlots();
}

EngineHost::PunchState EngineHost::punch() const {
    return {impl_->punch_.startBeat, impl_->punch_.endBeat, impl_->punch_.punchInEnabled,
            impl_->punch_.punchOutEnabled};
}

void EngineHost::setMidiClockOutputs(std::vector<juce::String> names) {
    if (names == impl_->clockPortNames_)
        return;
    impl_->clockPortNames_ = std::move(names);
    impl_->resolveClockPorts();
}

void EngineHost::setMetronomeEnabled(bool enabled) {
    impl_->click_.enabled = enabled;
    impl_->publishTransport();
}

void EngineHost::setCountInMode(int mode) {
    impl_->countInMode_ = mode;
}

int EngineHost::countInMode() const {
    return impl_->countInMode_;
}

bool EngineHost::isMetronomeEnabled() const {
    return impl_->click_.enabled;
}

EngineHost::FreezePlan EngineHost::planFreeze(TrackId trackId) const {
    const auto& tracks = TrackManager::getInstance().getTracks();
    if (auto refusal = freezeRefusal(tracks, trackId); refusal.isNotEmpty())
        return {.refusal = std::move(refusal)};

    const auto file = freezeFileFor(trackId);
    if (file == juce::File())
        return {.refusal = "There is no project to keep the freeze in"};

    const auto context = impl_->liveContext().value_or(engine::RenderContext{
        .sampleRate = ProjectManager::getInstance().getCurrentProjectInfo().sampleRate,
        .maxBlockSize = 512,
        .numChannels = kChannels});

    auto request = freezeRequest(tracks, clipLanesFor(tracks), trackId, file, context);
    if (!request.has_value())
        return {.refusal = "Nothing to freeze"};

    return {.request = std::make_shared<OfflineRenderRequest>(std::move(*request))};
}

void EngineHost::adoptFreeze(const OfflineRenderRequest& request) {
    refreshPooledFile(request.destination);
}

void EngineHost::unloadDevicesBakedInto(TrackId trackId) {
    impl_->unloadDevicesBakedInto(trackId);
}

std::unique_ptr<OfflineRenderSession> EngineHost::createOfflineRenderSession(
    bool resumePlaybackWhenFinished) {
    if (isRecording())
        return nullptr;
    return createEngineOfflineRenderSession(*impl_, resumePlaybackWhenFinished);
}

MasterCaptureStartStatus EngineHost::startMasterCapture(const MasterCaptureRequest& request) {
    if (std::atomic_load_explicit(&impl_->masterCapture_, std::memory_order_acquire) != nullptr)
        return MasterCaptureStartStatus::Busy;
    const auto sampleRate = impl_->rate_.load(std::memory_order_acquire);
    if (!impl_->audioRunning_.load(std::memory_order_acquire) || sampleRate <= 0.0)
        return MasterCaptureStartStatus::Unavailable;
    // MasterCaptureWriter writes WAV and FLAC only; lossy capture is #3031's to decide.
    if (request.destination == juce::File() || request.format == OfflineRenderFormat::Opus ||
        request.format == OfflineRenderFormat::Mp3 ||
        (request.format == OfflineRenderFormat::Flac && request.bitDepth == 32))
        return MasterCaptureStartStatus::Failed;

    auto capture = MasterCaptureWriter::create(request, sampleRate);
    if (capture == nullptr)
        return MasterCaptureStartStatus::Failed;
    std::shared_ptr<MasterCaptureWriter> expected;
    if (!std::atomic_compare_exchange_strong_explicit(&impl_->masterCapture_, &expected, capture,
                                                      std::memory_order_acq_rel,
                                                      std::memory_order_acquire))
        return MasterCaptureStartStatus::Busy;
    return MasterCaptureStartStatus::Started;
}

RecentCaptureResult EngineHost::captureRecentMaster(int bars) {
    return impl_->captureRecentMaster(bars);
}

RecentCaptureMeter EngineHost::recentCaptureMeter(int slices, int bars, bool withNotes) const {
    // Message thread, like the ring's only replacement in rebuild().
    const auto* ring = impl_->captureHistory_.get();
    const auto rate = impl_->captureRingRate_;
    if (ring == nullptr || rate <= 0.0)
        return {};
    auto meter = ring->meter(slices);
    const auto capacity = static_cast<double>(meter.capacityFrames);
    const auto windowStart = meter.writtenFrames - meter.capacityFrames;
    const auto fraction = [&](std::int64_t frame) {
        return static_cast<float>(static_cast<double>(frame - windowStart) / capacity);
    };
    RecentCaptureMeter out{.enabled = true,
                           .capturing = impl_->captureWriting_,
                           .sampleRate = rate,
                           .recordedSeconds = static_cast<double>(meter.writtenFrames) / rate,
                           .capacitySeconds = capacity / rate,
                           .peaks = std::move(meter.peaks),
                           .windowEndFrame = meter.writtenFrames,
                           .windowFrames = meter.capacityFrames};
    if (const auto plan = impl_->planKeep(meter, bars)) {
        out.available = true;
        out.keepSeconds = static_cast<double>(plan->end - plan->first) / rate;
        out.passFrom = fraction(plan->first);
        out.passTo = fraction(plan->end);
    }
    if (withNotes)
        for (const auto& note :
             impl_->heardNotes({std::max<std::int64_t>(0, windowStart), meter.writtenFrames}))
            out.notes.push_back({fraction(note.start), fraction(note.end), note.note,
                                 static_cast<float>(note.velocity) / 127.0f});
    return out;
}

std::vector<float> EngineHost::recentPeaks(std::int64_t first, std::int64_t end, int slices) const {
    const auto* ring = impl_->captureHistory_.get();
    return ring != nullptr ? ring->peaks(first, end, slices) : std::vector<float>{};
}

daw::audio::TrackMeasurementTap* EngineHost::ensureTrackMeasurementTap(TrackId trackId) {
    return impl_->measurementTaps_.ensure(trackId);
}

daw::audio::TrackMeasurementTap* EngineHost::trackMeasurementTap(TrackId trackId) const {
    return impl_->measurementTaps_.find(trackId);
}

void EngineHost::removeTrackMeasurementTap(TrackId trackId) {
    impl_->measurementTaps_.remove(trackId);
}

RecentPasses EngineHost::recentPasses() const {
    const auto* ring = impl_->captureHistory_.get();
    const auto rate = impl_->captureRingRate_;
    if (ring == nullptr || rate <= 0.0)
        return {};
    const auto meter = ring->meter(1);
    RecentPasses out{.sampleRate = rate, .writtenFrames = meter.writtenFrames};
    const auto latestKept = meter.passWhole;
    // The two marks are read apart, so a previous pass that overlaps the latest is torn.
    if (!meter.previousPass.empty() && (!latestKept || meter.previousPass.end <= meter.pass.start))
        out.passes.push_back({meter.previousPass.start, meter.previousPass.end,
                              meter.previousPassBeats.start, meter.previousPassBeats.end,
                              meter.previousPassClock});
    if (latestKept && !meter.passOpen)
        out.passes.push_back({meter.pass.start, meter.pass.end, meter.passBeats.start,
                              meter.passBeats.end, meter.passClock});
    return out;
}

bool EngineHost::readRecent(std::int64_t first, std::int64_t frames,
                            juce::AudioBuffer<float>& out) const {
    const auto* ring = impl_->captureHistory_.get();
    return ring != nullptr && ring->read(first, frames, out);
}

RecentCaptureResult EngineHost::importRecent(std::int64_t first, std::int64_t end, bool audio,
                                             bool midi) {
    return impl_->importRecent(first, end, audio, midi);
}

MasterCaptureResult EngineHost::stopMasterCapture() {
    auto capture = std::atomic_exchange_explicit(
        &impl_->masterCapture_, std::shared_ptr<MasterCaptureWriter>{}, std::memory_order_acq_rel);
    return capture != nullptr ? capture->finish()
                              : MasterCaptureResult{false, "Master capture is not active"};
}

void EngineHost::cancelMasterCapture() {
    auto capture = std::atomic_exchange_explicit(
        &impl_->masterCapture_, std::shared_ptr<MasterCaptureWriter>{}, std::memory_order_acq_rel);
    if (capture != nullptr)
        capture->finish();
}

MasterCaptureState EngineHost::masterCaptureState() const {
    const auto capture =
        std::atomic_load_explicit(&impl_->masterCapture_, std::memory_order_acquire);
    return {.supported = true,
            .active = capture != nullptr,
            .failed = capture != nullptr && capture->failed()};
}

InsertRenderCapture& EngineHost::insertCapture() {
    return impl_->capture_;
}

EngineHost::LoopState EngineHost::loop() const {
    return {.enabled = impl_->loop_.enabled,
            .startBeat = impl_->loop_.startBeat,
            .endBeat = impl_->loop_.endBeat};
}

void EngineHost::launchClip(ClipId clipId) {
    impl_->launcher_.launch(clipId);
}

void EngineHost::stopClip(ClipId clipId) {
    impl_->launcher_.stop(clipId);
}

void EngineHost::launchScene(const std::vector<TrackId>& trackIds, int sceneIndex) {
    impl_->launcher_.launchScene(trackIds, sceneIndex);
}

void EngineHost::stopSessionTrack(TrackId trackId) {
    impl_->stopSessionSlotRecording(trackId);
    impl_->launcher_.stopTrack(trackId);
}

void EngineHost::stopAllSessionClips() {
    std::vector<TrackId> targets;
    targets.reserve(impl_->sessionSlotTargets_.size());
    for (const auto& [trackId, unused] : impl_->sessionSlotTargets_) {
        juce::ignoreUnused(unused);
        targets.push_back(trackId);
    }
    for (const auto trackId : targets)
        impl_->stopSessionSlotRecording(trackId);
    impl_->launcher_.stopEverything();
}

SessionClipPlayState EngineHost::sessionClipPlayState(ClipId clipId) const {
    return impl_->launcher_.playState(clipId);
}

bool EngineHost::sessionTrackStopPending(TrackId trackId) const {
    return impl_->launcher_.stopPending(trackId);
}

double EngineHost::sessionPlayheadBeats() const {
    return impl_->launcher_.playheadBeats(impl_->launcher_.playheadClip());
}

ClipId EngineHost::sessionPlayheadClip() const {
    return impl_->launcher_.playheadClip();
}

std::unordered_map<ClipId, double> EngineHost::sessionPlayheads() const {
    return impl_->launcher_.playheads();
}

void EngineHost::processSessionStateEvents() {
    if (impl_->sessionCapture_.update())
        impl_->publishClips();
    impl_->launcher_.processStateEvents();
}

const magda::TempoMap* EngineHost::tempoMap() const {
    return &impl_->view_;
}

}  // namespace magda::daw::engine_host
