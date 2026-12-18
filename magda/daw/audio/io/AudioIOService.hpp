// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file AudioIOService.hpp
 * @brief The one owner of hardware audio I/O (#2746).
 */

#include <juce_audio_devices/juce_audio_devices.h>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "../../core/Config.hpp"
#include "AudioIOControl.hpp"
#include "CallbackLoad.hpp"
#include "MicrophoneAccess.hpp"

namespace magda {

/**
 * @brief Backend, interface and the channels open on it, opened only as asked (#2746).
 *
 * No mask is derived from the channels an interface advertises: a virtual endpoint offering
 * 128 stays a stereo stream unless 128 were chosen (#2528).
 */
class AudioIOService : public AudioIOControl, private juce::ChangeListener {
  public:
    /** @brief What is open, as the interface reports it. Empty when nothing is. */
    struct ActiveConfiguration {
        juce::String backend;
        juce::String inputInterface;
        juce::String outputInterface;
        double sampleRate = 0.0;
        int bufferSize = 0;
        juce::BigInteger inputChannels;
        juce::BigInteger outputChannels;
        /// Every channel the open interface has, by its own names (#2737).
        juce::StringArray inputChannelNames;
        juce::StringArray outputChannelNames;
        int inputLatencySamples = 0;
    };

    /** @brief On the platform's backends, migrating from MAGDA's Tracktion Settings.xml. */
    AudioIOService();

    /**
     * @brief On @p backends instead, with @p legacySettings as what a first run migrates.
     *
     * @p openMark is the AudioDeviceOpenMark file; empty marks nothing.
     */
    AudioIOService(std::vector<std::unique_ptr<juce::AudioIODeviceType>> backends,
                   juce::File legacySettings, juce::File openMark = {},
                   MicrophoneAccess microphone = {});

    ~AudioIOService() override;

    AudioIOService(const AudioIOService&) = delete;
    AudioIOService& operator=(const AudioIOService&) = delete;

    /**
     * @brief Open what was saved, else what Tracktion-based versions saved, else stereo out
     *        and no input.
     *
     * A failure is logged and leaves nothing open, so the app still launches. After a launch
     * that died opening an interface, the default is opened and saved instead (#3090). With
     * inputs chosen and the microphone undecided, nothing opens until the prompt is answered.
     */
    void open();

    /**
     * @brief Open @p settings and save them as the user's choice; returns the open error.
     *
     * A failure reopens what was open before, or closes the device if nothing was (#3709).
     */
    juce::String apply(const AudioIOSettings& settings) override;

    /** @brief apply(), with a CoreAudio rate switch waited out off the message thread. */
    void applyAsync(const AudioIOSettings& settings,
                    std::function<void(juce::String)> done) override;

    /** @brief What was saved, or what is open when nothing was. */
    AudioIOSettings chosen() const override;

    juce::StringArray channelNames(const juce::String& backend, const juce::String& interfaceName,
                                   bool inputs) override {
        return getChannelNames(backend, interfaceName, inputs);
    }

    juce::StringArray getBackendNames();
    juce::StringArray getInterfaceNames(const juce::String& backend, bool inputs);

    juce::StringArray backendNames() override {
        return getBackendNames();
    }
    juce::StringArray interfaceNames(const juce::String& backend, bool inputs) override {
        return getInterfaceNames(backend, inputs);
    }
    juce::String defaultInterface(const juce::String& backend, bool inputs) override;
    bool isSingleInterfaceBackend(const juce::String& backend) override;
    std::vector<double> availableSampleRates() const override;
    std::vector<int> availableBufferSizes() const override;
    bool hasControlPanel() const override;
    void showControlPanel() override;

    void addCallback(juce::AudioIODeviceCallback* callback) override {
        manager_.addAudioCallback(callback);
    }
    void removeCallback(juce::AudioIODeviceCallback* callback) override {
        manager_.removeAudioCallback(callback);
    }

    void setMidiInputEnabled(const juce::String& identifier, bool enabled) override {
        manager_.setMidiInputDeviceEnabled(identifier, enabled);
    }
    bool isMidiInputEnabled(const juce::String& identifier) const override {
        return manager_.isMidiInputDeviceEnabled(identifier);
    }
    void setDefaultMidiOutput(const juce::String& identifier) override {
        manager_.setDefaultMidiOutputDevice(identifier);
    }
    juce::String defaultMidiOutput() const override {
        return manager_.getDefaultMidiOutputIdentifier();
    }

    Status status() const override;

    /** @brief What @p interfaceName calls its channels, whether or not it is open. */
    juce::StringArray getChannelNames(const juce::String& backend,
                                      const juce::String& interfaceName, bool inputs);

    ActiveConfiguration getActiveConfiguration() const;

    /** @brief What is open, in the form apply() takes. */
    AudioIOSettings openSettings() const;

    bool isOpen() const override;
    Direction inputs() const override;
    Direction outputs() const override;

    /** @brief Where an audio callback attaches. Configuration goes through open() and apply(). */
    juce::AudioDeviceManager& getDeviceManager() {
        return manager_;
    }

    /** @brief What the attached callback records its time into, for status().cpuUsage. */
    CallbackLoad& callbackLoad() {
        return callbackLoad_;
    }

    XrunLog& xrunLog() override {
        return xrunLog_;
    }

    /** @brief Where status() learns whether an audio thread was left time-shared (#3380). */
    void setRealtimeRefusedProbe(std::function<bool()> probe) {
        realtimeRefused_ = std::move(probe);
    }

  private:
    std::function<bool()> realtimeRefused_;
    Direction openDirection(bool inputs) const;

    /// What the open interface calls its channels. Asking it is a round trip per channel and every
    /// routing menu asks, so the answer is kept until the device changes. Message thread.
    juce::StringArray reportedChannelNames(juce::AudioIODevice& device, bool inputs) const;

    struct ReportedNames {
        const juce::AudioIODevice* device = nullptr;
        juce::String identity;
        juce::StringArray names;
    };
    mutable ReportedNames reportedInputNames_;
    mutable ReportedNames reportedOutputNames_;

    /** @brief Which of @p open the saved choice ticked singly, when it is for @p interfaceName. */
    juce::BigInteger monoChannels(const juce::String& interfaceName, const juce::BigInteger& open,
                                  bool inputs) const;
    juce::AudioIODeviceType* backendNamed(const juce::String& name);
    juce::AudioIODeviceType* defaultBackend();

    /**
     * @brief Whether @p backend's inputs have to wait for the microphone prompt, showing it once.
     *
     * Until it is answered coreaudiod serves nothing else from this process: every HAL call times
     * out after 30 s on the calling thread, and a stream opened through that never starts.
     */
    bool awaitingMicrophone(const juce::String& backend);

    /** @brief @p wanted cut to the interfaces present and the channels they have. */
    AudioIOSettings fit(const std::optional<AudioIOSettings>& wanted);

    /// @p settle false when whenSettled() already waited, so a timed-out switch is not
    /// waited out again on the message thread.
    juce::String openFitted(const AudioIOSettings& fitted, bool settle = true);

    /** @brief Open @p settings and save them when they open; no rollback. */
    juce::String openAndSave(const AudioIOSettings& settings, bool settle = true);

    /** @brief Reopen @p previous after a failed apply; what to append to its error. */
    juce::String restore(const AudioIOSettings& previous, bool settle = true);

    /** @brief Run @p then once a CoreAudio rate switch for @p fitted is waited out off thread. */
    void whenSettled(const AudioIOSettings& fitted, std::function<void()> then);

    /** @brief The CoreAudio interfaces @p fitted opens at a rate they are not at. */
    static std::vector<std::string> interfacesChangingRate(const AudioIOSettings& fitted);

    /** @brief Switch a CoreAudio interface to the fitted rate before opening it (#2950). */
    void settleCoreAudioRate(const AudioIOSettings& fitted);
    void changeListenerCallback(juce::ChangeBroadcaster*) override;

    juce::AudioDeviceManager manager_;
    CallbackLoad callbackLoad_;
    XrunLog xrunLog_;
    juce::File legacySettings_;
    juce::File openMark_;
    MicrophoneAccess microphone_;
    bool microphoneAsked_ = false;
    bool microphoneDecided_ = false;

    /// Cleared on destruction, so a rate switch finishing late does not open a dead service.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace magda
