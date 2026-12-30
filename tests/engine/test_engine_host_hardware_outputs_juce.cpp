// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/audio/io/AudioIOService.hpp"
#include "magda/daw/audio/monitor/CorrectionProfiles.hpp"
#include "magda/daw/audio/plugins/compiled/MagdaPolySynthCompiledPlugin.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/engine/host/EngineHost.hpp"

namespace {

constexpr int kPhysicalOutputs = 64;
constexpr int kBlockSize = 480;

magda::DeviceInfo polySynth(magda::DeviceId id) {
    using PolySynth = magda::daw::audio::compiled::MagdaPolySynthCompiledPlugin;

    magda::DeviceInfo device;
    device.id = id;
    device.name = "Poly Synth";
    device.pluginId = PolySynth::xmlTypeName;
    device.deviceType = magda::DeviceType::Instrument;
    device.isInstrument = true;
    device.canReceiveMidi = true;
    device.format = magda::PluginFormat::Internal;
    device.audioOutputChannels = 2;

    const PolySynth metadata;
    for (auto index = 0; index < metadata.parameterCount(); ++index) {
        auto info = metadata.parameterInfo(index);
        info.currentValue = info.defaultValue;
        device.parameters.push_back(std::move(info));
    }
    return device;
}

juce::BigInteger channels(std::initializer_list<int> set) {
    juce::BigInteger result;
    for (const auto channel : set)
        result.setBit(channel);
    return result;
}

class OutputPumpDevice final : public juce::AudioIODevice {
  public:
    explicit OutputPumpDevice(const juce::String& name = "Output Pump")
        : juce::AudioIODevice(name, "Output Pump") {}

    juce::StringArray getOutputChannelNames() override {
        juce::StringArray names;
        for (auto channel = 0; channel < kPhysicalOutputs; ++channel)
            names.add("Output " + juce::String(channel + 1));
        return names;
    }
    juce::StringArray getInputChannelNames() override {
        return {};
    }
    juce::Array<double> getAvailableSampleRates() override {
        return {48000.0};
    }
    juce::Array<int> getAvailableBufferSizes() override {
        return {kBlockSize};
    }
    int getDefaultBufferSize() override {
        return kBlockSize;
    }
    juce::String open(const juce::BigInteger&, const juce::BigInteger& outputs, double,
                      int) override {
        if (!outputs.isZero())
            active_ = outputs;
        open_ = true;
        return {};
    }
    void close() override {
        stop();
        open_ = false;
    }
    bool isOpen() override {
        return open_;
    }
    void start(juce::AudioIODeviceCallback* callback) override {
        callback_ = callback;
        if (callback_ != nullptr)
            callback_->audioDeviceAboutToStart(this);
    }
    void stop() override {
        if (callback_ != nullptr)
            callback_->audioDeviceStopped();
        callback_ = nullptr;
    }
    bool isPlaying() override {
        return callback_ != nullptr;
    }
    juce::String getLastError() override {
        return {};
    }
    int getCurrentBufferSizeSamples() override {
        return kBlockSize;
    }
    double getCurrentSampleRate() override {
        return 48000.0;
    }
    int getCurrentBitDepth() override {
        return 32;
    }
    juce::BigInteger getActiveOutputChannels() const override {
        return active_;
    }
    juce::BigInteger getActiveInputChannels() const override {
        return {};
    }
    int getOutputLatencyInSamples() override {
        return 0;
    }
    int getInputLatencyInSamples() override {
        return 0;
    }

    void restart(const juce::BigInteger& active) {
        if (callback_ != nullptr)
            callback_->audioDeviceStopped();
        active_ = active;
        if (callback_ != nullptr)
            callback_->audioDeviceAboutToStart(this);
    }

    std::array<float, kPhysicalOutputs> pump(int nullPhysicalChannel = -1) {
        for (auto& channel : buffers_)
            channel.fill(0.0f);

        std::array<float*, kPhysicalOutputs> packed{};
        auto count = 0;
        for (auto physical = 0; physical < kPhysicalOutputs; ++physical) {
            if (!active_[physical])
                continue;
            packed[static_cast<std::size_t>(count++)] =
                physical == nullPhysicalChannel ? nullptr : buffers_[physical].data();
        }
        if (callback_ != nullptr)
            callback_->audioDeviceIOCallbackWithContext(nullptr, 0, packed.data(), count,
                                                        kBlockSize, {});

        std::array<float, kPhysicalOutputs> peaks{};
        for (auto physical = 0; physical < kPhysicalOutputs; ++physical)
            for (const auto sample : buffers_[physical])
                peaks[physical] = std::max(peaks[physical], std::abs(sample));
        return peaks;
    }

  private:
    juce::AudioIODeviceCallback* callback_ = nullptr;
    juce::BigInteger active_ = channels({0, 1, 2, 3});
    std::array<std::array<float, kBlockSize>, kPhysicalOutputs> buffers_{};
    bool open_ = false;
};

class OutputPumpType final : public juce::AudioIODeviceType {
  public:
    explicit OutputPumpType(OutputPumpDevice*& device)
        : juce::AudioIODeviceType("Output Pump"), device_(device) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool input) const override {
        return input ? juce::StringArray{} : juce::StringArray{"Output Pump", "Output Pump B"};
    }
    int getDefaultDeviceIndex(bool) const override {
        return 0;
    }
    int getIndexOfDevice(juce::AudioIODevice* device, bool input) const override {
        return device != nullptr ? getDeviceNames(input).indexOf(device->getName()) : -1;
    }
    bool hasSeparateInputsAndOutputs() const override {
        return true;
    }
    juce::AudioIODevice* createDevice(const juce::String& output, const juce::String&) override {
        if (!getDeviceNames(false).contains(output))
            return nullptr;
        auto device = std::make_unique<OutputPumpDevice>(output);
        device_ = device.get();
        return device.release();
    }

  private:
    OutputPumpDevice*& device_;
};

class OutputPumpManager final : public juce::AudioDeviceManager {
  public:
    OutputPumpDevice* device = nullptr;

  protected:
    void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType>& types) override {
        types.add(new OutputPumpType(device));
    }
};

class EngineHostHardwareOutputTest final : public juce::UnitTest {
  public:
    EngineHostHardwareOutputTest() : juce::UnitTest("Engine Host Hardware Outputs", "magda") {}

    void runTest() override {
        magda::test::runWithCleanJuceState([this] { routesToPackedHardwareChannels(); });
        magda::test::runWithCleanJuceState([this] { followsTheAudioInterface(); });
        magda::test::runWithCleanJuceState([this] { insertSendsToItsChannels(); });
        magda::test::runWithCleanJuceState([this] { correctsTheMonitorsInUse(); });
    }

  private:
    static void settle(magda::daw::engine_host::EngineHost& host) {
        for (auto tick = 0; tick < 400 && !host.isSettled(); ++tick)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    }

    static std::array<float, kPhysicalOutputs> sound(magda::daw::engine_host::EngineHost& host,
                                                     OutputPumpDevice& device, magda::TrackId track,
                                                     int note = 60) {
        host.audition(track, juce::MidiMessage::noteOn(1, note, (juce::uint8)100));
        std::array<float, kPhysicalOutputs> peaks{};
        for (auto block = 0; block < 8; ++block) {
            const auto next = device.pump();
            for (auto channel = 0; channel < kPhysicalOutputs; ++channel)
                peaks[channel] = std::max(peaks[channel], next[channel]);
        }
        host.audition(track, juce::MidiMessage::noteOff(1, note));
        device.pump();
        return peaks;
    }

    void expectOnly(const std::array<float, kPhysicalOutputs>& peaks,
                    std::initializer_list<int> sounding) {
        for (auto channel = 0; channel < kPhysicalOutputs; ++channel) {
            const auto wanted = std::ranges::find(sounding, channel) != sounding.end();
            if (wanted)
                expect(peaks[channel] > 0.0001f,
                       "physical output " + juce::String(channel + 1) + " should sound");
            else
                expectWithinAbsoluteError(peaks[channel], 0.0f, 0.000001f,
                                          "unexpected signal on physical output " +
                                              juce::String(channel + 1));
        }
    }

    void routesToPackedHardwareChannels() {
        beginTest("named, legacy, mono, missing and remapped hardware outputs");

        OutputPumpManager devices;
        expect(devices.initialise(0, kPhysicalOutputs, nullptr, true).isEmpty());
        if (devices.device == nullptr)
            return;

        auto catalog = magda::daw::engine_host::EngineHost::HardwareChannelCatalog{
            .enabledChannels = channels({0, 1, 2, 3}),
            .namesByChannel = {{0, "Main"}, {1, "Main"}, {2, "Cue"}, {3, "Cue"}}};

        auto& tracks = magda::TrackManager::getInstance();
        const auto track = tracks.createTrack("Hardware routed");
        tracks.getTrack(track)->chain.fxChainElements.emplace_back(polySynth(1));
        tracks.setTrackAudioOutput(track, "stereo:Cue");

        magda::daw::engine_host::EngineHost host;
        host.setHardwareOutputProvider([&catalog] { return catalog; });
        host.start(devices);
        settle(host);

        expectOnly(sound(host, *devices.device, track), {2, 3});

        tracks.setTrackAudioOutput(track, "Cue");
        settle(host);
        expectOnly(sound(host, *devices.device, track, 62), {2, 3});

        catalog = {.enabledChannels = channels({2, 3, 4, 5}),
                   .namesByChannel = {{2, "Cue"}, {3, "Cue"}, {4, "Aux 5"}, {5, "Mono 6"}}};
        devices.device->restart(catalog.enabledChannels);
        expectOnly(devices.device->pump(), {});
        settle(host);
        expectOnly(sound(host, *devices.device, track, 64), {2, 3});

        tracks.setTrackAudioOutput(track, "stereo:Out 3");
        settle(host);
        expectOnly(sound(host, *devices.device, track, 65), {2, 3});

        tracks.setTrackAudioOutput(track, "Mono 6");
        settle(host);
        expectOnly(sound(host, *devices.device, track, 67), {5});
        devices.device->pump(5);

        catalog.enabledChannels = channels({2, 3});
        host.refreshHardwareOutputs();
        expectOnly(devices.device->pump(), {});
        settle(host);
        expectOnly(sound(host, *devices.device, track, 68), {});

        catalog.enabledChannels = {};
        host.refreshHardwareOutputs();
        settle(host);
        expectOnly(sound(host, *devices.device, track, 68), {});

        catalog.enabledChannels = channels({2, 3, 4, 5});
        host.refreshHardwareOutputs();
        expectOnly(devices.device->pump(), {});
        settle(host);
        expectOnly(sound(host, *devices.device, track, 68), {5});

        tracks.setTrackAudioOutput(track, "stereo:Unavailable");
        settle(host);
        expectOnly(sound(host, *devices.device, track, 69), {});

        juce::BigInteger wideChannels;
        wideChannels.setRange(0, kPhysicalOutputs, true);
        catalog = {.enabledChannels = channels({62, 63}),
                   .namesByChannel = {{62, "Out 63 + 64"}, {63, "Out 63 + 64"}}};
        tracks.setTrackAudioOutput(track, "stereo:Out 63 + 64");
        devices.device->restart(wideChannels);
        expectOnly(devices.device->pump(), {});
        settle(host);
        expectOnly(sound(host, *devices.device, track, 71), {62, 63});

        host.stop();
        devices.closeAudioDevice();
    }

    void insertSendsToItsChannels() {
        beginTest("A hardware insert's send leaves on the channels it names, and follows edits");

        OutputPumpManager devices;
        expect(devices.initialise(0, kPhysicalOutputs, nullptr, true).isEmpty());
        if (devices.device == nullptr)
            return;

        const auto catalog = magda::daw::engine_host::EngineHost::HardwareChannelCatalog{
            .enabledChannels = channels({0, 1, 2, 3}),
            .namesByChannel = {{0, "Main"}, {1, "Main"}, {2, "Cue"}, {3, "Cue"}}};

        // A send with no return: the chain carries on to the master past it (#2279).
        magda::DeviceInfo insert;
        insert.id = 2;
        insert.name = "External FX";
        insert.deviceType = magda::DeviceType::Effect;
        insert.insert.sendType = magda::InsertConfig::Endpoint::Audio;
        insert.insert.sendDevice = "Cue";

        auto& tracks = magda::TrackManager::getInstance();
        const auto track = tracks.createTrack("Through outboard");
        tracks.getTrack(track)->chain.fxChainElements.emplace_back(polySynth(1));
        tracks.getTrack(track)->chain.fxChainElements.emplace_back(insert);

        magda::daw::engine_host::EngineHost host;
        host.setHardwareOutputProvider([&catalog] { return catalog; });
        host.start(devices);
        settle(host);

        expectOnly(sound(host, *devices.device, track), {0, 1, 2, 3});

        // A name moves no op, so the host has to see the edit itself.
        const auto path = magda::ChainNodePath::topLevelDevice(track, 2);
        tracks.getDeviceInChainByPath(path)->insert.sendDevice = "Missing";
        tracks.notifyDevicePropertyChanged(path);
        settle(host);
        expectOnly(sound(host, *devices.device, track, 62), {0, 1});

        host.stop();
        devices.closeAudioDevice();
    }

    /// What the master plays on @p channel while a clip-free project sounds @p track.
    static float heard(magda::daw::engine_host::EngineHost& host, OutputPumpDevice& device,
                       magda::TrackId track, int channel) {
        // Past the correction's own warm-up and fade.
        for (auto block = 0; block < 40; ++block)
            device.pump();
        return sound(host, device, track)[static_cast<std::size_t>(channel)];
    }

    void correctsTheMonitorsInUse() {
        beginTest("the master's correction is the profile of the device and pair it plays to");

        namespace monitor = magda::daw::audio::monitor;
        auto& profiles = monitor::CorrectionProfiles::getInstance();
        const auto quieter = [&profiles](const juce::String& device, std::vector<int> channels,
                                         float gain, int latency) {
            profiles.setCurrentOutput({device, std::move(channels)});
            monitor::Correction correction;
            for (auto& speaker : correction.speakers) {
                speaker.taps.assign(static_cast<std::size_t>(latency) + 1, 0.0f);
                speaker.taps.back() = gain;
                speaker.tapRate = 48000.0;
            }
            return !profiles.setCorrection(correction).has_value();
        };

        OutputPumpManager devices;
        expect(devices.initialise(0, kPhysicalOutputs, nullptr, true).isEmpty());
        if (devices.device == nullptr)
            return;

        auto& tracks = magda::TrackManager::getInstance();
        const auto track = tracks.createTrack("Played");
        tracks.getTrack(track)->chain.fxChainElements.emplace_back(polySynth(1));
        magda::DeviceInfo correction;
        correction.name = "Monitor Correction";
        correction.pluginId = "magda_monitor_correction";
        correction.format = magda::PluginFormat::Internal;
        const auto deviceId = tracks.addDeviceToPostFx(magda::MASTER_TRACK_ID, correction);
        expect(deviceId != magda::INVALID_DEVICE_ID);

        magda::daw::engine_host::EngineHost host;
        host.start(devices);
        settle(host);
        expect(profiles.currentOutput() == monitor::MonitorOutput{"Output Pump", {0, 1}});
        const auto uncorrected = heard(host, *devices.device, track, 0);
        expect(uncorrected > 0.001f, "no profile passes the mix through");

        expect(quieter("Output Pump", {2, 3}, 0.25f, 100));
        expect(quieter("Output Pump", {0, 1}, 0.5f, 300));
        settle(host);
        expectWithinAbsoluteError(heard(host, *devices.device, track, 0), uncorrected * 0.5f,
                                  uncorrected * 0.05f);

        tracks.setTrackAudioOutput(magda::MASTER_TRACK_ID, "stereo:Out 3");
        settle(host);
        expect(profiles.currentOutput() == monitor::MonitorOutput{"Output Pump", {2, 3}});
        expectWithinAbsoluteError(heard(host, *devices.device, track, 2), uncorrected * 0.25f,
                                  uncorrected * 0.05f);

        auto setup = devices.getAudioDeviceSetup();
        setup.outputDeviceName = "Output Pump B";
        expect(devices.setAudioDeviceSetup(setup, true).isEmpty());
        settle(host);
        expectEquals(profiles.currentOutput().device, juce::String("Output Pump B"));
        expect(profiles.current() == nullptr, "another interface has no correction yet");

        host.stop();
        devices.closeAudioDevice();
        for (const auto& output : {monitor::MonitorOutput{"Output Pump", {0, 1}},
                                   monitor::MonitorOutput{"Output Pump", {2, 3}}}) {
            profiles.setCurrentOutput(output);
            expect(!profiles.setCorrection({}).has_value());
        }
        profiles.setCurrentOutput({});
    }

    /** @brief The native engine's wiring: routes named as saved, masks from what is open. */
    struct AudioIORefresh final : magda::HardwareChannels::Listener {
        explicit AudioIORefresh(magda::daw::engine_host::EngineHost& host) : host(host) {}
        void hardwareChannelsChanged() override {
            host.refreshHardwareOutputs();
        }
        magda::daw::engine_host::EngineHost& host;
    };

    static magda::AudioIOSettings pumpOutputs(std::vector<int> outputs,
                                              std::string interfaceName = "Output Pump") {
        return {.backend = "Output Pump",
                .inputInterface = {},
                .outputInterface = std::move(interfaceName),
                .sampleRate = 48000.0,
                .bufferSize = kBlockSize,
                .inputChannels = {},
                .outputChannels = std::move(outputs)};
    }

    void followsTheAudioInterface() {
        beginTest("native outputs follow what AudioIOService opens, across a reopen and a switch");

        OutputPumpDevice* device = nullptr;
        std::vector<std::unique_ptr<juce::AudioIODeviceType>> backends;
        backends.push_back(std::make_unique<OutputPumpType>(device));
        magda::AudioIOService audioIO(std::move(backends), juce::File());
        magda::Config::getInstance().setAudioIO(pumpOutputs({2, 3}));
        audioIO.open();
        expect(device != nullptr, "the service opened the pump");
        if (device == nullptr)
            return;

        auto& tracks = magda::TrackManager::getInstance();
        const auto track = tracks.createTrack("Hardware routed");
        tracks.getTrack(track)->chain.fxChainElements.emplace_back(polySynth(1));
        tracks.setTrackAudioOutput(track, "stereo:Output 3 + 4");

        magda::daw::engine_host::EngineHost host;
        host.setHardwareOutputProvider([&audioIO] {
            auto outputs = audioIO.outputs();
            return magda::daw::engine_host::EngineHost::HardwareChannelCatalog{
                .enabledChannels = std::move(outputs.open),
                .namesByChannel = std::move(outputs.routeNames)};
        });
        AudioIORefresh refresh(host);
        audioIO.addListener(&refresh);
        host.start(audioIO.getDeviceManager());
        settle(host);

        expectOnly(sound(host, *device, track), {2, 3});

        expect(audioIO.apply(pumpOutputs({4, 5})).isEmpty());
        tracks.setTrackAudioOutput(track, "stereo:Output 5 + 6");
        settle(host);
        expectOnly(sound(host, *device, track, 62), {4, 5});

        // Another interface altogether: the host renders into the device that replaced it.
        expect(audioIO.apply(pumpOutputs({0, 1}, "Output Pump B")).isEmpty());
        expectEquals(device->getName(), juce::String("Output Pump B"));
        tracks.setTrackAudioOutput(track, "stereo:Output 1 + 2");
        settle(host);
        expectOnly(sound(host, *device, track, 64), {0, 1});

        audioIO.removeListener(&refresh);
        host.stop();
        magda::Config::getInstance().setAudioIO(std::nullopt);
    }
};

EngineHostHardwareOutputTest engineHostHardwareOutputTest;

}  // namespace
