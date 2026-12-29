// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AudioIOService.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

#include "../../core/AppPaths.hpp"
#include "AudioDeviceOpenMark.hpp"
#include "CoreAudioRate.hpp"
#include "DriverControlPanel.hpp"
#include "HardwareRouteNames.hpp"
#include "JackAudioBackend.hpp"
#include "LegacyAudioSettings.hpp"

namespace magda {

namespace {

/// What a fresh configuration opens, and what replaces an output that is gone.
const std::vector<int> kStereoOut{0, 1};

/// Long enough for an interface re-locking its clock; the wait ends as soon as it reports.
constexpr int kRateSettleTimeoutMs = 3000;

std::vector<int> within(const std::vector<int>& channels, int count) {
    std::vector<int> kept;
    std::ranges::copy_if(channels, std::back_inserter(kept),
                         [count](int channel) { return channel >= 0 && channel < count; });
    return kept;
}

juce::BigInteger maskOf(const std::vector<int>& channels) {
    juce::BigInteger mask;
    for (const auto channel : channels)
        mask.setBit(channel);
    return mask;
}

bool hasInterfaces(const juce::AudioIODeviceType& backend) {
    return !backend.getDeviceNames(true).isEmpty() || !backend.getDeviceNames(false).isEmpty();
}

void log(const juce::String& message) {
    juce::Logger::writeToLog("[audio-io] " + message);
}

}  // namespace

AudioIOService::AudioIOService()
    : AudioIOService({}, legacySettingsFile(), paths::audioDeviceOpenMarkFile(),
                     systemMicrophoneAccess()) {
    jack::addBackend(manager_);
}

AudioIOService::AudioIOService(std::vector<std::unique_ptr<juce::AudioIODeviceType>> backends,
                               juce::File legacySettings, juce::File openMark,
                               MicrophoneAccess microphone)
    : legacySettings_(std::move(legacySettings)),
      openMark_(std::move(openMark)),
      microphone_(std::move(microphone)) {
    // Before the first scan: JUCE creates the platform's backends only when it has none.
    for (auto& backend : backends)
        manager_.addAudioDeviceType(std::move(backend));

    manager_.addChangeListener(this);
}

AudioIOService::~AudioIOService() {
    *alive_ = false;
    manager_.removeChangeListener(this);
    manager_.closeAudioDevice();
}

void AudioIOService::open() {
    auto& config = Config::getInstance();
    const auto recovering = takeCrashedAudioDevice(openMark_).has_value();
    auto wanted = recovering ? std::nullopt : config.getAudioIO();
    const auto migrating = !recovering && !wanted.has_value();
    if (migrating)
        wanted = readLegacyAudioSettings(legacySettings_);

    if (wanted && !wanted->inputInterface.empty() && !wanted->inputChannels.empty() &&
        awaitingMicrophone(wanted->backend)) {
        log("nothing opens until the microphone prompt is answered");
        return;
    }

    AudioIOSettings fitted;
    {
        // Over fit() too: probing the interface's channels loads its driver.
        const AudioDeviceOpenMark mark(
            openMark_, wanted ? juce::String(wanted->backend + ": " + wanted->outputInterface)
                              : juce::String());
        fitted = fit(wanted);
        if (const auto error = openFitted(fitted); error.isNotEmpty())
            log("could not open " + juce::String(fitted.outputInterface) + " on " +
                juce::String(fitted.backend) + ": " + error);
    }

    if (recovering) {
        config.setAudioIO(fitted);
        config.save();
        return;
    }
    if (!migrating || !wanted)
        return;

    // Saved clipped to what the interface has, unless it is gone and its count unknown.
    const auto interfacesKept = fitted.backend == wanted->backend &&
                                fitted.inputInterface == wanted->inputInterface &&
                                fitted.outputInterface == wanted->outputInterface;
    config.setAudioIO(interfacesKept ? fitted : *wanted);
    config.save();
}

juce::String AudioIOService::apply(const AudioIOSettings& settings) {
    const auto previous = openSettings();
    auto error = openAndSave(settings);
    if (error.isNotEmpty())
        error += restore(previous);
    return error;
}

juce::String AudioIOService::openAndSave(const AudioIOSettings& settings, bool settle) {
    auto error = openFitted(fit(settings), settle);
    if (error.isNotEmpty()) {
        log("could not apply " + juce::String(settings.outputInterface) + ": " + error);
        return error;
    }

    auto& config = Config::getInstance();
    const auto saved = config.getAudioIO().value_or(AudioIOSettings{});
    config.setAudioIO(settings);
    config.save();

    // JUCE stays quiet when the same channels reopen, but the pairs the menus offer moved.
    if (saved.inputMonoChannels != settings.inputMonoChannels ||
        saved.outputMonoChannels != settings.outputMonoChannels)
        manager_.sendChangeMessage();
    return {};
}

juce::String AudioIOService::restore(const AudioIOSettings& previous, bool settle) {
    if (previous.backend.empty()) {
        manager_.closeAudioDevice();
        return {};
    }

    const auto error = openFitted(previous, settle);
    if (error.isEmpty())
        return {};
    log("could not restore " + juce::String(previous.outputInterface) + ": " + error);
    return "; previous interface could not be restored: " + error;
}

juce::StringArray AudioIOService::getBackendNames() {
    juce::StringArray names;
    for (const auto* backend : manager_.getAvailableDeviceTypes())
        names.add(backend->getTypeName());
    return names;
}

juce::StringArray AudioIOService::getInterfaceNames(const juce::String& backend, bool inputs) {
    const auto* found = backendNamed(backend);
    return found != nullptr ? found->getDeviceNames(inputs) : juce::StringArray{};
}

juce::String AudioIOService::defaultInterface(const juce::String& backend, bool inputs) {
    auto* found = backendNamed(backend);
    if (found == nullptr)
        return {};

    found->scanForDevices();
    const auto names = found->getDeviceNames(inputs);
    return names[found->getDefaultDeviceIndex(inputs)];
}

bool AudioIOService::isSingleInterfaceBackend(const juce::String& backend) {
    const auto* found = backendNamed(backend);
    return found != nullptr && found->hasSeparateInputsAndOutputs() == false;
}

std::vector<double> AudioIOService::availableSampleRates() const {
    std::vector<double> rates;
    if (auto* device = manager_.getCurrentAudioDevice())
        for (const auto rate : device->getAvailableSampleRates())
            rates.push_back(rate);
    return rates;
}

std::vector<int> AudioIOService::availableBufferSizes() const {
    std::vector<int> sizes;
    if (auto* device = manager_.getCurrentAudioDevice())
        for (const auto size : device->getAvailableBufferSizes())
            sizes.push_back(size);
    return sizes;
}

bool AudioIOService::hasControlPanel() const {
    const auto* device = manager_.getCurrentAudioDevice();
    return device != nullptr && device->hasControlPanel();
}

void AudioIOService::showControlPanel() {
    auto* device = manager_.getCurrentAudioDevice();
    if (device == nullptr || !device->hasControlPanel())
        return;

    // Read before closing: with nothing saved, the choice is what is open.
    auto settings = chosen();
    if (!showDriverControlPanel(*device))
        return;

    // The driver now picks the block size, so the choice keeps what it opened at.
    manager_.closeAudioDevice();
    if (const auto error = openFitted(fit(settings)); error.isNotEmpty()) {
        log("could not reopen " + juce::String(settings.outputInterface) + ": " + error);
        return;
    }
    const auto open = openSettings();
    settings.sampleRate = open.sampleRate;
    settings.bufferSize = open.bufferSize;
    auto& config = Config::getInstance();
    config.setAudioIO(settings);
    config.save();
}

AudioIOControl::Status AudioIOService::status() const {
    Status status;
    if (auto* device = manager_.getCurrentAudioDevice()) {
        status.interfaceName = device->getName();
        status.deviceOpen = device->isOpen();
        status.sampleRate = device->getCurrentSampleRate();
        status.bufferSize = device->getCurrentBufferSizeSamples();
    }
    status.cpuWindow = callbackLoad_.window();
    status.cpuUsage = status.cpuWindow.total();
    status.xruns = manager_.getXRunCount();
    status.realtimeRefused = realtimeRefused_ && realtimeRefused_();
    return status;
}

juce::StringArray AudioIOService::getChannelNames(const juce::String& backend,
                                                  const juce::String& interfaceName, bool inputs) {
    // The open interface answers for itself rather than through a second instance of its driver.
    if (auto* device = manager_.getCurrentAudioDevice();
        device != nullptr && device->getTypeName() == backend) {
        const auto setup = manager_.getAudioDeviceSetup();
        const auto& sameSide = inputs ? setup.inputDeviceName : setup.outputDeviceName;
        const auto& otherSide = inputs ? setup.outputDeviceName : setup.inputDeviceName;
        // An ASIO interface opened with no inputs names none, and a second instance of its
        // driver leaves the open one silent (#3151).
        if (sameSide == interfaceName ||
            (isSingleInterfaceBackend(backend) && otherSide == interfaceName))
            return inputs ? device->getInputChannelNames() : device->getOutputChannelNames();
    }

    auto* found = backendNamed(backend);
    if (found == nullptr || interfaceName.isEmpty())
        return {};

    if (inputs && awaitingMicrophone(backend))
        return {};

    const std::unique_ptr<juce::AudioIODevice> probe(found->createDevice(
        inputs ? juce::String() : interfaceName, inputs ? interfaceName : juce::String()));
    if (probe == nullptr)
        return {};

    return inputs ? probe->getInputChannelNames() : probe->getOutputChannelNames();
}

AudioIOService::ActiveConfiguration AudioIOService::getActiveConfiguration() const {
    auto* device = manager_.getCurrentAudioDevice();
    if (device == nullptr || !device->isOpen())
        return {};

    const auto setup = manager_.getAudioDeviceSetup();
    return {.backend = device->getTypeName(),
            .inputInterface = setup.inputDeviceName,
            .outputInterface = setup.outputDeviceName,
            .sampleRate = device->getCurrentSampleRate(),
            .bufferSize = device->getCurrentBufferSizeSamples(),
            .inputChannels = device->getActiveInputChannels(),
            .outputChannels = device->getActiveOutputChannels(),
            .inputChannelNames = device->getInputChannelNames(),
            .outputChannelNames = device->getOutputChannelNames(),
            .inputLatencySamples = device->getInputLatencyInSamples()};
}

AudioIOSettings AudioIOService::openSettings() const {
    const auto active = getActiveConfiguration();
    const auto channelsOf = [](const juce::BigInteger& mask) {
        std::vector<int> channels;
        for (auto bit = mask.findNextSetBit(0); bit >= 0; bit = mask.findNextSetBit(bit + 1))
            channels.push_back(bit);
        return channels;
    };
    return {.backend = active.backend.toStdString(),
            .inputInterface = active.inputInterface.toStdString(),
            .outputInterface = active.outputInterface.toStdString(),
            .sampleRate = active.sampleRate,
            .bufferSize = active.bufferSize,
            .inputChannels = channelsOf(active.inputChannels),
            .outputChannels = channelsOf(active.outputChannels)};
}

AudioIOSettings AudioIOService::chosen() const {
    const auto& saved = Config::getInstance().getAudioIO();
    return saved.has_value() ? *saved : openSettings();
}

bool AudioIOService::isOpen() const {
    // Without the channel names and latency getActiveConfiguration() asks the interface for:
    // routing menus check this per track.
    auto* device = manager_.getCurrentAudioDevice();
    return device != nullptr && device->isOpen() && device->getTypeName().isNotEmpty();
}

juce::BigInteger AudioIOService::monoChannels(const juce::String& interfaceName,
                                              const juce::BigInteger& open, bool inputs) const {
    juce::BigInteger mono;
    const auto& saved = Config::getInstance().getAudioIO();
    if (!saved ||
        juce::String(inputs ? saved->inputInterface : saved->outputInterface) != interfaceName)
        return mono;
    for (const auto channel : inputs ? saved->inputMonoChannels : saved->outputMonoChannels)
        if (open[channel])
            mono.setBit(channel);
    return mono;
}

HardwareChannels::Direction AudioIOService::inputs() const {
    return openDirection(true);
}

HardwareChannels::Direction AudioIOService::outputs() const {
    return openDirection(false);
}

HardwareChannels::Direction AudioIOService::openDirection(bool inputs) const {
    // Only the side asked for: each name the interface reports is a round trip to it.
    juce::String interfaceName;
    juce::BigInteger open;
    juce::StringArray channelNames;
    if (auto* device = manager_.getCurrentAudioDevice(); device != nullptr && device->isOpen()) {
        const auto setup = manager_.getAudioDeviceSetup();
        interfaceName = inputs ? setup.inputDeviceName : setup.outputDeviceName;
        open = inputs ? device->getActiveInputChannels() : device->getActiveOutputChannels();
        channelNames = reportedChannelNames(*device, inputs);
    }

    return {.open = open,
            .channelNames = channelNames,
            .routeNames = routeNamesByChannel(channelNames, open, inputs),
            .userNames = Config::getInstance().getChannelNames(interfaceName.toStdString(), inputs),
            .mono = monoChannels(interfaceName, open, inputs)};
}

juce::StringArray AudioIOService::reportedChannelNames(juce::AudioIODevice& device,
                                                       bool inputs) const {
    auto& reported = inputs ? reportedInputNames_ : reportedOutputNames_;
    const auto identity = device.getTypeName() + "/" + device.getName();
    if (reported.device != &device || reported.identity != identity)
        reported = {.device = &device,
                    .identity = identity,
                    .names =
                        inputs ? device.getInputChannelNames() : device.getOutputChannelNames()};
    return reported.names;
}

juce::AudioIODeviceType* AudioIOService::backendNamed(const juce::String& name) {
    for (auto* backend : manager_.getAvailableDeviceTypes())
        if (backend->getTypeName() == name)
            return backend;
    return nullptr;
}

juce::AudioIODeviceType* AudioIOService::defaultBackend() {
    for (auto* backend : manager_.getAvailableDeviceTypes())
        if (hasInterfaces(*backend))
            return backend;
    return nullptr;
}

bool AudioIOService::awaitingMicrophone(const juce::String& backend) {
    if (backend != "CoreAudio" || microphoneDecided_)
        return false;

    if (!microphone_.undecided || !microphone_.undecided()) {
        microphoneDecided_ = true;
        return false;
    }

    if (!std::exchange(microphoneAsked_, true))
        microphone_.request([alive = alive_, this] {
            juce::MessageManager::callAsync([alive, this] {
                if (!*alive)
                    return;
                microphoneDecided_ = true;
                open();
                notifyChanged();
            });
        });
    return true;
}

AudioIOSettings AudioIOService::fit(const std::optional<AudioIOSettings>& wanted) {
    auto* savedBackend = wanted ? backendNamed(wanted->backend) : nullptr;
    const auto* saved =
        savedBackend != nullptr && hasInterfaces(*savedBackend) ? &*wanted : nullptr;
    auto* backend = saved != nullptr ? savedBackend : defaultBackend();
    if (backend == nullptr)
        return {};

    AudioIOSettings fitted;
    fitted.backend = backend->getTypeName().toStdString();
    if (wanted) {
        fitted.sampleRate = wanted->sampleRate;
        fitted.bufferSize = wanted->bufferSize;
    }

    const auto present = [&](const std::string& name, bool inputs) {
        return !name.empty() && backend->getDeviceNames(inputs).contains(juce::String(name));
    };
    const auto channelCount = [&](const std::string& name, bool inputs) {
        return getChannelNames(backend->getTypeName(), name, inputs).size();
    };

    if (saved != nullptr && present(saved->outputInterface, false)) {
        fitted.outputInterface = saved->outputInterface;
        fitted.outputChannels =
            within(saved->outputChannels, channelCount(saved->outputInterface, false));
    } else if (saved == nullptr || !saved->outputInterface.empty()) {
        // Fresh, or the saved output is gone: the backend's default, at stereo.
        const auto outputs = backend->getDeviceNames(false);
        if (!outputs.isEmpty()) {
            const auto name = outputs[std::max(0, backend->getDefaultDeviceIndex(false))];
            fitted.outputInterface = name.toStdString();
            fitted.outputChannels = within(kStereoOut, channelCount(fitted.outputInterface, false));
        }
    }

    if (saved != nullptr && present(saved->inputInterface, true)) {
        fitted.inputInterface = saved->inputInterface;
        if (!saved->inputChannels.empty())
            fitted.inputChannels =
                within(saved->inputChannels, channelCount(saved->inputInterface, true));
    }

    return fitted;
}

juce::String AudioIOService::openFitted(const AudioIOSettings& fitted, bool settle) {
    // The XML path is the one JUCE call that picks a backend without first opening that
    // backend's default interface. Whatever MIDI the manager holds is carried over.
    auto xml = manager_.createStateXml();
    if (xml == nullptr)
        xml = std::make_unique<juce::XmlElement>("DEVICESETUP");

    // An interface with no channels selected is not opened at all.
    const auto inputs = maskOf(fitted.inputChannels);
    const auto outputs = maskOf(fitted.outputChannels);
    xml->removeAttribute("audioDeviceName");
    xml->setAttribute("deviceType", juce::String(fitted.backend));
    xml->setAttribute("audioInputDeviceName",
                      inputs.isZero() ? juce::String() : juce::String(fitted.inputInterface));
    xml->setAttribute("audioOutputDeviceName",
                      outputs.isZero() ? juce::String() : juce::String(fitted.outputInterface));
    xml->setAttribute("audioDeviceRate", fitted.sampleRate);
    xml->setAttribute("audioDeviceBufferSize", fitted.bufferSize);
    xml->setAttribute("audioDeviceInChans", inputs.toString(2));
    xml->setAttribute("audioDeviceOutChans", outputs.toString(2));

    // JUCE compares setups without the backend, so a same-named interface on another backend
    // (Windows Audio's shared and exclusive modes) would keep the old device running.
    if (auto* device = manager_.getCurrentAudioDevice();
        device != nullptr && device->getTypeName() != juce::String(fitted.backend))
        manager_.closeAudioDevice();

    if (settle)
        settleCoreAudioRate(fitted);

    auto error = manager_.initialise(0, 0, xml.get(), false);
    if (const auto active = getActiveConfiguration(); active.backend.isEmpty()) {
        log("no interface open");
    } else {
        log("opened " + active.outputInterface + " / " + active.inputInterface + " on " +
            active.backend + ": " + juce::String(active.outputChannels.countNumberOfSetBits()) +
            " out, " + juce::String(active.inputChannels.countNumberOfSetBits()) + " in, " +
            juce::String(active.sampleRate) + " Hz, " + juce::String(active.bufferSize) +
            " samples");
    }
    return error;
}

namespace {

/// Blocks until each interface reports @p sampleRate. Any thread.
void settleRate(const std::vector<std::string>& interfaces, double sampleRate) {
    for (const auto& name : interfaces) {
        const auto ms = coreaudio::settleSampleRate(name, sampleRate, kRateSettleTimeoutMs);
        log(juce::String(name) + (ms >= 0 ? " settled at " : " did not settle at ") +
            juce::String(sampleRate, 0) + " Hz" +
            (ms >= 0 ? " after " + juce::String(ms) + " ms" : juce::String()));
    }
}

}  // namespace

std::vector<std::string> AudioIOService::interfacesChangingRate(const AudioIOSettings& fitted) {
    if (fitted.backend != "CoreAudio" || fitted.sampleRate <= 0.0)
        return {};

    std::vector<std::string> interfaces;
    if (!fitted.outputChannels.empty() && !fitted.outputInterface.empty())
        interfaces.push_back(fitted.outputInterface);
    if (!fitted.inputChannels.empty() && !fitted.inputInterface.empty() &&
        fitted.inputInterface != fitted.outputInterface)
        interfaces.push_back(fitted.inputInterface);

    const auto changing = std::ranges::any_of(interfaces, [&](const std::string& name) {
        const auto current = coreaudio::nominalSampleRate(name);
        return current > 0.0 && std::abs(current - fitted.sampleRate) >= 1.0;
    });
    return changing ? interfaces : std::vector<std::string>{};
}

void AudioIOService::settleCoreAudioRate(const AudioIOSettings& fitted) {
    const auto interfaces = interfacesChangingRate(fitted);
    if (interfaces.empty())
        return;

    // Not streaming while the interface switches, so the late report reaches no open device.
    manager_.closeAudioDevice();
    settleRate(interfaces, fitted.sampleRate);
}

void AudioIOService::applyAsync(const AudioIOSettings& settings,
                                std::function<void(juce::String)> done) {
    // Read before anything closes the interface, or a failure has nothing to go back to.
    const auto previous = openSettings();
    whenSettled(fit(settings), [this, settings, previous, done = std::move(done)]() mutable {
        auto error = openAndSave(settings, false);
        if (error.isEmpty()) {
            done(error);
            return;
        }
        // The failed open may have switched the old interface's rate too.
        whenSettled(previous, [this, previous, error, done = std::move(done)]() mutable {
            done(error + restore(previous, false));
        });
    });
}

void AudioIOService::whenSettled(const AudioIOSettings& fitted, std::function<void()> then) {
    auto interfaces = interfacesChangingRate(fitted);
    if (interfaces.empty()) {
        then();
        return;
    }

    manager_.closeAudioDevice();
    juce::Thread::launch([interfaces = std::move(interfaces), rate = fitted.sampleRate,
                          alive = alive_, then = std::move(then)]() mutable {
        settleRate(interfaces, rate);
        juce::MessageManager::callAsync([alive = std::move(alive), then = std::move(then)] {
            if (*alive)
                then();
        });
    });
}

void AudioIOService::changeListenerCallback(juce::ChangeBroadcaster*) {
    reportedInputNames_ = {};
    reportedOutputNames_ = {};
    notifyChanged();
}

}  // namespace magda
