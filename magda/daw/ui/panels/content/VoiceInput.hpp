// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file VoiceInput.hpp
 * @brief Talking to the AI chat: records the microphone and turns it into text (#3944).
 */

#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

#include "../../../audio/io/InputRecorder.hpp"

namespace magda::daw::ui {

/**
 * @brief Records, transcribes, and shows one line above the input box while it has to say
 * something: the level while listening, the model's download, or what is wrong.
 *
 * The recording lives in memory only. Nothing here touches the project or sends the text.
 */
class VoiceInput : public juce::Component, private juce::Timer, private juce::ChangeListener {
  public:
    struct Host {
        std::function<AudioIOControl*()> audio;
        std::function<juce::String()> expectedWords;
        std::function<void(const juce::String&)> heard;
        /// The line appeared, went or changed height, or listening began or ended.
        std::function<void()> changed;
    };

    explicit VoiceInput(Host host);
    ~VoiceInput() override;

    /** @brief False in builds without local inference, which have no speech model. */
    static bool isAvailable();

    /** @brief Start listening, or stop and write down what was said. */
    void toggle();

    /** @brief Listen for as long as @p stillHeld says the key is down. */
    void listenWhile(std::function<bool()> stillHeld);

    /** @brief Stop listening and write down what was said. */
    void finish();

    /** @brief Drop the recording or the text on its way, and hide the line. */
    void cancel();

    bool isListening() const {
        return recorder_ != nullptr;
    }
    /** @brief Listening, or turning speech into text. */
    bool isBusy() const {
        return state_ == State::Listening || state_ == State::Transcribing;
    }
    bool hasLine() const {
        return state_ != State::Idle;
    }
    int getIdealHeight(int width) {
        return flow(width, false);
    }

    /** @brief List the open inputs at the mouse; the one picked is kept in the settings. */
    void chooseInput();

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;

  private:
    enum class State { Idle, NeedsModel, Downloading, Listening, Transcribing, Message };
    struct Link {
        juce::String text;
        std::function<void()> action;
    };
    class Transcription;

    void start();
    void listen();
    void show(State state, const juce::String& text, std::vector<Link> links);
    void showListening();
    void showModelState();
    void transcribe(InputTake take);
    void transcribed(int id, const juce::String& text, const juce::String& error);
    bool keyReleased();
    juce::String inputName() const;
    juce::Rectangle<int> meterBounds() const;
    int flow(int width, bool place);
    void applyColours();

    void timerCallback() override;
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    Host host_;
    State state_ = State::Idle;
    std::unique_ptr<InputRecorder> recorder_;
    int channel_ = -1;
    float level_ = 0.0f;
    std::function<bool()> stillHeld_;
    int releasedPolls_ = 0;
    std::unique_ptr<Transcription> transcription_;
    int transcriptionId_ = 0;  ///< Bumped on cancel, so a late result is dropped.

    juce::Label text_;
    std::vector<std::unique_ptr<juce::HyperlinkButton>> links_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VoiceInput)
};

}  // namespace magda::daw::ui
