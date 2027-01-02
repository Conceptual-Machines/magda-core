// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_audio_devices/juce_audio_devices.h>

#include <functional>
#include <memory>
#include <optional>

#include "magda/daw/audio/io/AudioDeviceOpenMark.hpp"
#include "magda/daw/audio/io/AudioIOService.hpp"
#include "magda/daw/audio/io/InputRecorder.hpp"
#include "magda/daw/audio/io/MicrophoneAccess.hpp"
#include "magda/daw/core/Config.hpp"

/// @file AudioIOService opening only the channels asked for (#2746).

namespace {

constexpr int kVirtualChannels = 128;
constexpr int kInputLatency = 96;

juce::BigInteger channels(std::initializer_list<int> set) {
    juce::BigInteger result;
    for (const auto channel : set)
        result.setBit(channel);
    return result;
}

juce::StringArray numbered(const juce::String& prefix, int count) {
    juce::StringArray names;
    for (auto channel = 1; channel <= count; ++channel)
        names.add(prefix + " " + juce::String(channel));
    return names;
}

/** @brief A driver's own settings window, as ASIO drivers have (#3091). */
struct DriverPanel {
    bool present = false;
    /// What the panel sets the block size to; 0 when it changes nothing.
    int setsBufferSize = 0;
    int shown = 0;
};

/** @brief What the fake interfaces were last asked to open, which is what the driver sees. */
struct OpenRequest {
    juce::String backend;
    juce::String interfaceName;
    juce::BigInteger inputs;
    juce::BigInteger outputs;
    double sampleRate = 0.0;
    int bufferSize = 0;
    int opens = 0;
    /// Every instance a backend made, which is what a channel probe does too.
    int created = 0;
    DriverPanel panel;
    /// The AudioDeviceOpenMark file, and whether it was there while the driver opened (#3090).
    juce::File mark;
    bool marked = false;
    /// Every interface refuses to open, as one taken by another app does.
    bool refuse = false;
    /// What the running interface calls, for a test to play audio into.
    juce::AudioIODeviceCallback* callback = nullptr;
};

class FakeInterface final : public juce::AudioIODevice {
  public:
    FakeInterface(const juce::String& name, const juce::String& backend, int channelCount,
                  std::shared_ptr<OpenRequest> request)
        : juce::AudioIODevice(name, backend),
          channelCount_(channelCount),
          request_(std::move(request)) {}

    juce::StringArray getOutputChannelNames() override {
        return numbered("Out", channelCount_);
    }
    juce::StringArray getInputChannelNames() override {
        return numbered("In", channelCount_);
    }
    juce::Array<double> getAvailableSampleRates() override {
        return {44100.0, 48000.0};
    }
    juce::Array<int> getAvailableBufferSizes() override {
        return {256, 512};
    }
    int getDefaultBufferSize() override {
        return 512;
    }
    juce::String open(const juce::BigInteger& inputs, const juce::BigInteger& outputs,
                      double sampleRate, int bufferSize) override {
        if (getName() == "Broken" || request_->refuse)
            return "The interface refused to open";

        // Like ASIO after a modal panel: the driver's block size, whatever was asked.
        if (request_->panel.setsBufferSize > 0 && request_->panel.shown > 0)
            bufferSize = request_->panel.setsBufferSize;

        *request_ = {.backend = getTypeName(),
                     .interfaceName = getName(),
                     .inputs = inputs,
                     .outputs = outputs,
                     .sampleRate = sampleRate,
                     .bufferSize = bufferSize,
                     .opens = request_->opens + 1,
                     .created = request_->created,
                     .panel = request_->panel,
                     .mark = request_->mark,
                     .marked = request_->mark.existsAsFile(),
                     .refuse = request_->refuse};
        inputs_ = inputs;
        outputs_ = outputs;
        sampleRate_ = sampleRate;
        bufferSize_ = bufferSize;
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
        request_->callback = callback;
        if (callback_ != nullptr)
            callback_->audioDeviceAboutToStart(this);
    }
    void stop() override {
        if (callback_ != nullptr)
            callback_->audioDeviceStopped();
        callback_ = nullptr;
        request_->callback = nullptr;
    }
    bool isPlaying() override {
        return callback_ != nullptr;
    }
    juce::String getLastError() override {
        return {};
    }
    int getCurrentBufferSizeSamples() override {
        return bufferSize_;
    }
    double getCurrentSampleRate() override {
        return sampleRate_;
    }
    int getCurrentBitDepth() override {
        return 32;
    }
    juce::BigInteger getActiveOutputChannels() const override {
        return outputs_;
    }
    juce::BigInteger getActiveInputChannels() const override {
        return inputs_;
    }
    int getOutputLatencyInSamples() override {
        return 0;
    }
    int getInputLatencyInSamples() override {
        return kInputLatency;
    }
    bool hasControlPanel() const override {
        return request_->panel.present;
    }
    bool showControlPanel() override {
        ++request_->panel.shown;
        return request_->panel.setsBufferSize > 0;
    }

  private:
    int channelCount_;
    std::shared_ptr<OpenRequest> request_;
    juce::AudioIODeviceCallback* callback_ = nullptr;
    juce::BigInteger inputs_, outputs_;
    double sampleRate_ = 44100.0;
    int bufferSize_ = 512;
    bool open_ = false;
};

/** @brief Its default, "Virtual", has 128 channels each way, like #2528's ALSA endpoint. */
class FakeBackend final : public juce::AudioIODeviceType {
  public:
    FakeBackend(const juce::String& name, std::shared_ptr<OpenRequest> request)
        : juce::AudioIODeviceType(name), request_(std::move(request)) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool = false) const override {
        return {"Virtual", "Stereo", "Broken"};
    }
    int getDefaultDeviceIndex(bool) const override {
        return 0;
    }
    int getIndexOfDevice(juce::AudioIODevice* device, bool) const override {
        return device != nullptr ? getDeviceNames().indexOf(device->getName()) : -1;
    }
    bool hasSeparateInputsAndOutputs() const override {
        return true;
    }
    juce::AudioIODevice* createDevice(const juce::String& output,
                                      const juce::String& input) override {
        const auto name = output.isNotEmpty() ? output : input;
        if (!getDeviceNames().contains(name))
            return nullptr;
        ++request_->created;
        return new FakeInterface(name, getTypeName(), name == "Virtual" ? kVirtualChannels : 2,
                                 request_);
    }

  private:
    std::shared_ptr<OpenRequest> request_;
};

/** @brief macOS's microphone prompt, answered when a test says so. */
struct FakePrompt {
    bool undecided = true;
    int shown = 0;
    std::function<void()> answered;

    magda::MicrophoneAccess access() {
        return {.undecided = [this] { return undecided; },
                .request =
                    [this](std::function<void()> then) {
                        ++shown;
                        answered = std::move(then);
                    }};
    }

    void answer() {
        undecided = false;
        answered();
    }
};

/** @brief A service on the fake backend, starting from @p saved and no Tracktion settings. */
struct Rig {
    explicit Rig(std::optional<magda::AudioIOSettings> saved, juce::File openMark = {},
                 magda::MicrophoneAccess microphone = {}) {
        magda::Config::getInstance().setAudioIO(std::move(saved));
        request->mark = openMark;

        std::vector<std::unique_ptr<juce::AudioIODeviceType>> backends;
        // The same interfaces on both, as Windows Audio's shared and exclusive modes have.
        backends.push_back(std::make_unique<FakeBackend>("Fake", request));
        backends.push_back(std::make_unique<FakeBackend>("Fake Exclusive", request));
        // The one backend that asks about the microphone.
        if (microphone.undecided)
            backends.push_back(std::make_unique<FakeBackend>("CoreAudio", request));
        service =
            std::make_unique<magda::AudioIOService>(std::move(backends), legacySettings.getFile(),
                                                    std::move(openMark), std::move(microphone));
    }

    ~Rig() {
        service.reset();
        magda::Config::getInstance().setAudioIO(std::nullopt);
    }

    std::shared_ptr<OpenRequest> request = std::make_shared<OpenRequest>();
    juce::TemporaryFile legacySettings{".xml"};
    std::unique_ptr<magda::AudioIOService> service;
};

magda::AudioIOSettings savedOn(const std::string& interfaceName, std::vector<int> inputs,
                               std::vector<int> outputs) {
    return {.backend = "Fake",
            .inputInterface = interfaceName,
            .outputInterface = interfaceName,
            .sampleRate = 48000.0,
            .bufferSize = 256,
            .inputChannels = std::move(inputs),
            .outputChannels = std::move(outputs)};
}

magda::AudioIOSettings onCoreAudio(magda::AudioIOSettings settings) {
    settings.backend = "CoreAudio";
    return settings;
}

/// One 256-sample block whose first open input is 0.25 and second 0.5; the peak it plays.
float playBlock(juce::AudioIODeviceCallback& callback) {
    std::vector<float> first(256, 0.25f), second(256, 0.5f), left(256, 1.0f), right(256, 1.0f);
    const float* inputs[] = {first.data(), second.data()};
    float* outputs[] = {left.data(), right.data()};
    callback.audioDeviceIOCallbackWithContext(inputs, 2, outputs, 2, 256, {});
    const auto range = juce::FloatVectorOperations::findMinAndMax(left.data(), 256);
    return juce::jmax(-range.getStart(), range.getEnd());
}

void dispatchUntil(const std::function<bool()>& done) {
    for (auto tick = 0; tick < 200 && !done(); ++tick)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
}

}  // namespace

class AudioIOServiceTest final : public juce::UnitTest {
  public:
    AudioIOServiceTest() : juce::UnitTest("Audio IO Service", "magda") {}

    void runTest() override {
        beginTest("two outputs selected on 128 advertised opens two outputs and no inputs");
        {
            Rig rig(savedOn("Virtual", {}, {0, 1}));
            rig.service->open();

            expect(rig.request->interfaceName == "Virtual");
            expect(rig.request->outputs == channels({0, 1}));
            expect(rig.request->inputs.isZero());

            const auto active = rig.service->getActiveConfiguration();
            expect(active.outputChannels == channels({0, 1}));
            expect(active.inputChannels.isZero());
            expectEquals(active.inputInterface, juce::String());
            expect(rig.service->status().deviceOpen);
        }

        beginTest("a fresh configuration opens stereo out and no inputs");
        {
            Rig rig(std::nullopt);
            rig.service->open();

            expect(rig.request->interfaceName == "Virtual");
            expect(rig.request->outputs == channels({0, 1}));
            expect(rig.request->inputs.isZero());
            expect(!magda::Config::getInstance().getAudioIO().has_value(),
                   "nothing was chosen, so nothing is saved");
        }

        beginTest("saved channels the interface does not have are dropped");
        {
            Rig rig(savedOn("Stereo", {0, 5}, {0, 1, 2, 3, 7}));
            rig.service->open();

            expect(rig.request->interfaceName == "Stereo");
            expect(rig.request->outputs == channels({0, 1}));
            expect(rig.request->inputs == channels({0}));
            expectEquals(rig.request->sampleRate, 48000.0);
            expectEquals(rig.request->bufferSize, 256);
        }

        beginTest("an interface that is gone falls back to the default at stereo out");
        {
            Rig rig(savedOn("Unplugged", {0}, {4, 5}));
            rig.service->open();

            expect(rig.request->interfaceName == "Virtual");
            expect(rig.request->outputs == channels({0, 1}));
            expect(rig.request->inputs.isZero());
            expect(magda::Config::getInstance().getAudioIO() == savedOn("Unplugged", {0}, {4, 5}),
                   "the choice outlives the interface being away");
        }

        beginTest("a backend that is gone falls back to the default one");
        {
            auto saved = savedOn("Stereo", {0}, {0, 1});
            saved.backend = "Uninstalled";
            Rig rig(saved);
            rig.service->open();

            expect(rig.request->interfaceName == "Virtual");
            expect(rig.request->outputs == channels({0, 1}));
            expect(rig.request->inputs.isZero());
        }

        beginTest("a failed open leaves nothing open and the service usable");
        {
            Rig rig(savedOn("Broken", {}, {0, 1}));
            rig.service->open();

            expectEquals(rig.request->opens, 0);
            expect(rig.service->getActiveConfiguration().backend.isEmpty());

            expect(rig.service->apply(savedOn("Stereo", {}, {1})).isEmpty());
            expect(rig.request->outputs == channels({1}));
        }

        beginTest("a failed apply reopens the interface that was open and keeps the choice");
        {
            auto saved = savedOn("Stereo", {0}, {0, 1});
            saved.backend = "Fake Exclusive";
            Rig rig(saved);
            rig.service->open();

            const auto error = rig.service->apply(savedOn("Broken", {}, {0, 1}));
            expect(error.contains("refused"));
            expect(!error.contains("could not be restored"));

            const auto active = rig.service->getActiveConfiguration();
            expectEquals(active.backend, juce::String("Fake Exclusive"));
            expectEquals(active.outputInterface, juce::String("Stereo"));
            expect(active.inputChannels == channels({0}));
            expect(active.outputChannels == channels({0, 1}));
            expect(magda::Config::getInstance().getAudioIO() == saved);
        }

        beginTest("a failed apply with nothing open leaves no device behind");
        {
            Rig rig(std::nullopt);

            expect(rig.service->apply(savedOn("Broken", {}, {0, 1})).isNotEmpty());
            expect(rig.service->getDeviceManager().getCurrentAudioDevice() == nullptr);
            expect(!magda::Config::getInstance().getAudioIO().has_value());
        }

        beginTest("an interface that cannot be reopened either is named in the error");
        {
            Rig rig(savedOn("Stereo", {}, {0, 1}));
            rig.service->open();
            rig.request->refuse = true;

            const auto error = rig.service->apply(savedOn("Virtual", {}, {0, 1}));
            expect(error.contains("previous interface could not be restored: The interface "
                                  "refused to open"));
        }

        beginTest("an async apply that fails reopens the interface that was open");
        {
            Rig rig(savedOn("Stereo", {}, {0, 1}));
            rig.service->open();

            std::optional<juce::String> error;
            rig.service->applyAsync(savedOn("Broken", {}, {0, 1}),
                                    [&](juce::String result) { error = std::move(result); });
            dispatchUntil([&] { return error.has_value(); });

            expect(error.has_value() && error->contains("refused"));
            expectEquals(rig.service->getActiveConfiguration().outputInterface,
                         juce::String("Stereo"));
        }

        beginTest("apply opens exactly what it is given and saves it");
        {
            Rig rig(std::nullopt);
            rig.service->open();

            const auto chosen = savedOn("Virtual", {2, 3}, {4, 5});
            expect(rig.service->apply(chosen).isEmpty());
            expect(rig.request->inputs == channels({2, 3}));
            expect(rig.request->outputs == channels({4, 5}));
            expect(magda::Config::getInstance().getAudioIO() == chosen);
        }

        beginTest("switching backend reopens an interface of the same name on the new one");
        {
            Rig rig(savedOn("Stereo", {}, {0, 1}));
            rig.service->open();
            expectEquals(rig.request->backend, juce::String("Fake"));

            auto exclusive = savedOn("Stereo", {}, {0, 1});
            exclusive.backend = "Fake Exclusive";
            expect(rig.service->apply(exclusive).isEmpty());

            expectEquals(rig.request->backend, juce::String("Fake Exclusive"));
            expectEquals(rig.request->opens, 2);
            expectEquals(rig.service->getActiveConfiguration().backend,
                         juce::String("Fake Exclusive"));
        }

        beginTest("two of 128 outputs chosen are the two that reopen after a restart");
        {
            Rig before(std::nullopt);
            before.service->open();
            expect(before.service->apply(savedOn("Virtual", {}, {6, 7})).isEmpty());
            expect(before.request->outputs == channels({6, 7}));

            // A second service over the same settings, as the next launch builds one.
            std::vector<std::unique_ptr<juce::AudioIODeviceType>> backends;
            backends.push_back(std::make_unique<FakeBackend>("Fake", before.request));
            magda::AudioIOService after(std::move(backends), juce::File());
            before.service.reset();
            after.open();
            expect(before.request->outputs == channels({6, 7}));
            expect(before.request->inputs.isZero());
            expect(after.chosen() == savedOn("Virtual", {}, {6, 7}));
        }

        beginTest("the active configuration reports what the interface opened");
        {
            Rig rig(savedOn("Virtual", {6, 7}, {0, 1}));
            rig.service->open();

            const auto active = rig.service->getActiveConfiguration();
            expectEquals(active.backend, juce::String("Fake"));
            expectEquals(active.inputInterface, juce::String("Virtual"));
            expectEquals(active.outputInterface, juce::String("Virtual"));
            expectEquals(active.sampleRate, 48000.0);
            expectEquals(active.bufferSize, 256);
            expect(active.inputChannels == channels({6, 7}));
            expectEquals(active.inputChannelNames.size(), kVirtualChannels);
            expectEquals(active.inputChannelNames[6], juce::String("In 7"));
            expectEquals(active.outputChannelNames[1], juce::String("Out 2"));
            expectEquals(active.inputLatencySamples, kInputLatency);
        }

        beginTest("enumeration names backends, interfaces and channels without opening them");
        {
            Rig rig(std::nullopt);

            expect(rig.service->getBackendNames() == juce::StringArray{"Fake", "Fake Exclusive"});
            expect(rig.service->getInterfaceNames("Fake", false) ==
                   juce::StringArray{"Virtual", "Stereo", "Broken"});
            expectEquals(rig.service->getChannelNames("Fake", "Stereo", true).size(), 2);
            expectEquals(rig.request->opens, 0);
        }

        beginTest("what Tracktion saved opens and is saved as masks");
        {
            Rig rig(std::nullopt);
            const auto allOn = juce::String::repeatedString("1", 256);
            expect(rig.legacySettings.getFile().replaceWithText(
                R"(<?xml version="1.0" encoding="UTF-8"?>
<PROPERTIES>
  <VALUE name="audio_device_setup">
    <DEVICESETUP deviceType="Fake" audioOutputDeviceName="Stereo" audioInputDeviceName="Stereo"
                 audioDeviceRate="48000.0" audioDeviceBufferSize="256"/>
  </VALUE>
  <VALUE name="audiosettings_Fake">
    <AUDIODEVICE outEnabled=")" +
                allOn + R"(" inEnabled="10" monoChansOut="0" stereoChansIn="0"/>
  </VALUE>
</PROPERTIES>
)"));
            rig.service->open();

            expect(rig.request->interfaceName == "Stereo");
            expect(rig.request->inputs == channels({1}));
            expect(rig.request->outputs == channels({0, 1}));
            expectEquals(rig.request->sampleRate, 48000.0);
            expectEquals(rig.request->bufferSize, 256);
            expect(magda::Config::getInstance().getAudioIO() == savedOn("Stereo", {1}, {0, 1}),
                   "saved cut to the channels the interface has");
        }

        beginTest("an interface without a control panel shows none");
        {
            Rig rig(savedOn("Stereo", {}, {0, 1}));
            rig.service->open();
            const auto opens = rig.request->opens;

            expect(!rig.service->hasControlPanel());
            rig.service->showControlPanel();
            expectEquals(rig.request->panel.shown, 0);
            expectEquals(rig.request->opens, opens);
        }

        beginTest("a control panel that changed nothing leaves the interface as it was");
        {
            Rig rig(savedOn("Stereo", {}, {0, 1}));
            rig.request->panel.present = true;
            rig.service->open();
            const auto opens = rig.request->opens;

            expect(rig.service->hasControlPanel());
            rig.service->showControlPanel();
            expectEquals(rig.request->panel.shown, 1);
            expectEquals(rig.request->opens, opens);
            expectEquals(rig.service->status().bufferSize, 256);
        }

        beginTest("a control panel's block size reopens the interface and is saved");
        {
            Rig rig(savedOn("Stereo", {0}, {0, 1}));
            rig.request->panel = {.present = true, .setsBufferSize = 1024};
            rig.service->open();
            const auto opens = rig.request->opens;

            rig.service->showControlPanel();
            expectEquals(rig.request->opens, opens + 1);
            expectEquals(rig.service->status().bufferSize, 1024);
            expect(rig.request->inputs == channels({0}));
            expect(rig.request->outputs == channels({0, 1}));

            const auto saved = magda::Config::getInstance().getAudioIO();
            expect(saved.has_value());
            expectEquals(saved->bufferSize, 1024);
            expectEquals(saved->sampleRate, 48000.0);
            expect(saved->inputChannels == std::vector<int>{0});
        }

        beginTest("an open marks the interface while the driver opens and clears it after");
        {
            juce::TemporaryFile mark(".txt");
            Rig rig(savedOn("Stereo", {}, {0, 1}), mark.getFile());
            rig.service->open();

            expect(rig.request->marked, "a driver crashing here would leave the mark behind");
            expect(!mark.getFile().existsAsFile());
            expect(rig.request->interfaceName == "Stereo");
        }

        beginTest("a mark the last launch left skips its interface for the default, saved");
        {
            juce::TemporaryFile mark(".txt");
            mark.getFile().replaceWithText("Fake Exclusive: Stereo");
            auto saved = savedOn("Stereo", {}, {0, 1});
            saved.backend = "Fake Exclusive";
            Rig rig(saved, mark.getFile());
            rig.service->open();

            expect(rig.request->backend == "Fake");
            expect(rig.request->interfaceName == "Virtual");
            expect(!mark.getFile().existsAsFile(), "the default opened, so nothing is left");

            const auto& now = magda::Config::getInstance().getAudioIO();
            expect(now.has_value() && now->backend == "Fake" && now->outputInterface == "Virtual",
                   "the crashing choice is replaced, or the next launch opens it again");
            expectEquals(magda::crashedAudioDeviceThisLaunch().value_or("none"),
                         juce::String("Fake Exclusive: Stereo"));
        }

        beginTest("listeners hear the interface change");
        {
            struct Heard final : magda::HardwareChannels::Listener {
                void hardwareChannelsChanged() override {
                    ++changes;
                }
                int changes = 0;
            } heard;

            Rig rig(std::nullopt);
            rig.service->addListener(&heard);
            rig.service->open();

            for (auto tick = 0; tick < 200 && heard.changes == 0; ++tick)
                juce::MessageManager::getInstance()->runDispatchLoopUntil(5);

            expect(heard.changes > 0);
            rig.service->removeListener(&heard);
        }

        beginTest("listeners hear mono ticks change on channels already open");
        {
            struct Heard final : magda::HardwareChannels::Listener {
                void hardwareChannelsChanged() override {
                    ++changes;
                }
                int changes = 0;
            } heard;

            Rig rig(std::nullopt);
            auto settings = savedOn("Virtual", {0, 1}, {0, 1});
            expect(rig.service->apply(settings).isEmpty());
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);

            rig.service->addListener(&heard);
            settings.inputMonoChannels = {0, 1};
            expect(rig.service->apply(settings).isEmpty());
            dispatchUntil([&heard] { return heard.changes > 0; });

            expect(heard.changes > 0);
            expect(rig.service->inputs().mono == channels({0, 1}));
            rig.service->removeListener(&heard);
        }

        beginTest("chosen inputs and an undecided microphone open nothing until it is answered");
        {
            FakePrompt prompt;
            const auto saved = onCoreAudio(savedOn("Virtual", {0, 1}, {0, 1}));
            Rig rig(saved, {}, prompt.access());
            rig.service->open();

            expectEquals(prompt.shown, 1);
            expectEquals(rig.request->created, 0, "coreaudiod blocks on a probe as on an open");
            expect(!rig.service->isOpen());
            expect(magda::Config::getInstance().getAudioIO() == saved);

            prompt.answer();
            dispatchUntil([&] { return rig.service->isOpen(); });

            expect(rig.request->backend == "CoreAudio");
            expect(rig.request->inputs == channels({0, 1}));
            expect(rig.request->outputs == channels({0, 1}));
            expectEquals(prompt.shown, 1);
        }

        beginTest("a decided microphone opens inputs at once without asking");
        {
            FakePrompt prompt;
            prompt.undecided = false;
            Rig rig(onCoreAudio(savedOn("Virtual", {0}, {0, 1})), {}, prompt.access());
            rig.service->open();

            expect(rig.request->inputs == channels({0}));
            expectEquals(prompt.shown, 0);
        }

        beginTest("an interface chosen with no input channels on it never asks");
        {
            FakePrompt prompt;
            Rig rig(onCoreAudio(savedOn("Virtual", {}, {0, 1})), {}, prompt.access());
            rig.service->open();

            expect(rig.request->outputs == channels({0, 1}));
            expect(rig.request->inputs.isZero());
            expectEquals(prompt.shown, 0);
        }

        beginTest("inputs on a backend coreaudiod does not serve do not wait for the microphone");
        {
            FakePrompt prompt;
            Rig rig(savedOn("Virtual", {0}, {0, 1}), {}, prompt.access());
            rig.service->open();

            expect(rig.request->inputs == channels({0}));
            expectEquals(prompt.shown, 0);
        }

        beginTest("an input's channels are not probed for until the microphone is answered");
        {
            FakePrompt prompt;
            Rig rig(std::nullopt, {}, prompt.access());
            struct Heard final : magda::HardwareChannels::Listener {
                void hardwareChannelsChanged() override {
                    ++changes;
                }
                int changes = 0;
            } heard;
            rig.service->addListener(&heard);

            expect(rig.service->getChannelNames("CoreAudio", "Stereo", true).isEmpty());
            expect(rig.service->getChannelNames("CoreAudio", "Stereo", true).isEmpty());
            expectEquals(prompt.shown, 1);
            expectEquals(rig.request->created, 0);
            expectEquals(rig.service->getChannelNames("CoreAudio", "Stereo", false).size(), 2,
                         "outputs have nothing to wait for");

            prompt.answer();
            dispatchUntil([&] { return heard.changes > 0; });

            expect(heard.changes > 0, "what lists the names hears to list them again");
            expectEquals(rig.service->getChannelNames("CoreAudio", "Stereo", true).size(), 2);
            rig.service->removeListener(&heard);
        }

        beginTest("apply while undecided opens outputs, then the inputs it kept once answered");
        {
            FakePrompt prompt;
            Rig rig(std::nullopt, {}, prompt.access());
            const auto settings = onCoreAudio(savedOn("Stereo", {0}, {0, 1}));

            expectEquals(rig.service->apply(settings), juce::String());
            expect(rig.request->outputs == channels({0, 1}));
            expect(rig.request->inputs.isZero());
            expect(magda::Config::getInstance().getAudioIO() == settings);
            expectEquals(prompt.shown, 1);

            prompt.answer();
            dispatchUntil([&] { return !rig.request->inputs.isZero(); });

            expect(rig.request->inputs == channels({0}));
            expect(magda::Config::getInstance().getAudioIO() == settings);
        }

        beginTest("what Tracktion saved waits for the microphone and is still migrated");
        {
            FakePrompt prompt;
            Rig rig(std::nullopt, {}, prompt.access());
            expect(rig.legacySettings.getFile().replaceWithText(
                R"(<?xml version="1.0" encoding="UTF-8"?>
<PROPERTIES>
  <VALUE name="audio_device_setup">
    <DEVICESETUP deviceType="CoreAudio" audioOutputDeviceName="Stereo" audioInputDeviceName="Stereo"
                 audioDeviceRate="48000.0" audioDeviceBufferSize="256"/>
  </VALUE>
  <VALUE name="audiosettings_CoreAudio">
    <AUDIODEVICE outEnabled="11" inEnabled="10" monoChansOut="0" stereoChansIn="0"/>
  </VALUE>
</PROPERTIES>
)"));
            rig.service->open();

            expectEquals(prompt.shown, 1);
            expect(!magda::Config::getInstance().getAudioIO().has_value());

            prompt.answer();
            dispatchUntil([&] { return rig.service->isOpen(); });

            expect(rig.request->inputs == channels({1}));
            expect(magda::Config::getInstance().getAudioIO() ==
                   onCoreAudio(savedOn("Stereo", {1}, {0, 1})));
        }

        beginTest("an answer that leaves the microphone undecided opens anyway, asking only once");
        {
            FakePrompt prompt;
            Rig rig(onCoreAudio(savedOn("Virtual", {0}, {0, 1})), {}, prompt.access());
            rig.service->open();

            prompt.answered();
            dispatchUntil([&] { return rig.service->isOpen(); });

            expect(rig.request->inputs == channels({0}));
            expectEquals(prompt.shown, 1);
        }

        beginTest("an answer after the service is gone is dropped");
        {
            FakePrompt prompt;
            {
                Rig rig(onCoreAudio(savedOn("Virtual", {0}, {0, 1})), {}, prompt.access());
                rig.service->open();
            }

            prompt.answered();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            expect(!magda::Config::getInstance().getAudioIO().has_value());
        }

        beginTest("a recorder takes its physical channel and plays nothing (#3944)");
        {
            Rig rig(savedOn("Virtual", {4, 5}, {0, 1}));
            rig.service->open();

            magda::InputRecorder recorder(*rig.service, 5, 1.0);
            expectEquals(playBlock(*rig.request->callback), 0.0f);
            playBlock(*rig.request->callback);
            expectEquals(recorder.takeLevel(), 0.5f);
            expectEquals(recorder.takeLevel(), 0.0f);

            const auto take = recorder.finish();
            expectEquals(static_cast<int>(take.samples.size()), 512);
            expectEquals(take.sampleRate, 48000.0);
            expectEquals(take.peak(), 0.5f);
            expect(rig.service->isOpen());
        }

        beginTest("a recorder ends when it is full");
        {
            Rig rig(savedOn("Virtual", {4, 5}, {0, 1}));
            rig.service->open();

            magda::InputRecorder recorder(*rig.service, 4, 300.0 / 48000.0);
            playBlock(*rig.request->callback);
            expect(!recorder.hasEnded());
            playBlock(*rig.request->callback);
            expect(recorder.hasEnded());
            expectEquals(static_cast<int>(recorder.finish().samples.size()), 300);
        }

        beginTest("a recorder ends when the interface reopens, and keeps what it has");
        {
            Rig rig(savedOn("Virtual", {4, 5}, {0, 1}));
            rig.service->open();

            magda::InputRecorder recorder(*rig.service, 4, 1.0);
            playBlock(*rig.request->callback);
            expect(rig.service->apply(savedOn("Virtual", {0, 1}, {0, 1})).isEmpty());
            playBlock(*rig.request->callback);
            expect(recorder.hasEnded());
            expectEquals(static_cast<int>(recorder.finish().samples.size()), 256);
        }

        beginTest("a recorder on a closed channel ends at once");
        {
            Rig rig(savedOn("Virtual", {4}, {0, 1}));
            rig.service->open();
            magda::InputRecorder recorder(*rig.service, 0, 1.0);
            expect(recorder.hasEnded());
        }
    }
};

static AudioIOServiceTest audioIOServiceTest;
