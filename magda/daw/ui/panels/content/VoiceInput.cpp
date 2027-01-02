// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VoiceInput.hpp"

#include <atomic>
#include <cmath>
#include <utility>

#include "../../../../agents/speech_transcriber.hpp"
#include "../../../audio/io/MicrophoneAccess.hpp"
#include "../../../core/Config.hpp"
#include "../../../core/StringTable.hpp"
#include "../../components/common/FloatingHostWindow.hpp"
#include "../../dialogs/settings/SettingsLink.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "../../utils/ChannelLabels.hpp"
#include "../../utils/ModelDownloadText.hpp"
#include "SpeechModel.hpp"
#include "VoiceText.hpp"

namespace magda::daw::ui {

namespace {

constexpr double kMaxSeconds = 30.0;  // one whisper window
constexpr double kCountdownSeconds = 10.0;
constexpr double kMinSeconds = 0.3;
constexpr float kSilentPeak = 0.003f;  // about -50 dBFS

constexpr int kPollHz = 30;
/// X11 reports a held key's auto-repeat as releases, so one poll is not a release.
constexpr int kReleasedPolls = 2;

juce::String nameOf(const HardwareChannels::Direction& inputs, int channel) {
    const auto named = inputs.userNames.nameOf(channel, false);
    return named.empty() ? ChannelLabels::nameOrIndex(inputs.channelNames, channel)
                         : juce::String::fromUTF8(named.c_str());
}

constexpr int kRowHeight = 22;
constexpr int kGap = 14;
constexpr int kMeterWidth = 60;

}  // namespace

class VoiceInput::Transcription final : public juce::Thread {
  public:
    Transcription(VoiceInput& owner, int id, InputTake take, juce::String prompt)
        : juce::Thread("Voice to text"),
          owner_(&owner),
          id_(id),
          take_(std::move(take)),
          prompt_(std::move(prompt)) {}

    ~Transcription() override {
        abort();
        stopThread(10000);
    }

    void abort() {
        abort_.store(true, std::memory_order_relaxed);
    }

    void run() override {
        const auto result = SpeechTranscriber::getInstance().transcribe(
            SpeechTranscriber::toWhisperRate(
                take_.samples.data(), static_cast<int>(take_.samples.size()), take_.sampleRate),
            prompt_.toStdString(), &abort_, SpeechTranscriber::Window::Fitted);
        juce::MessageManager::callAsync([owner = owner_, id = id_, result] {
            if (owner != nullptr)
                owner->transcribed(id, juce::String::fromUTF8(result.text.c_str()),
                                   juce::String::fromUTF8(result.error.c_str()));
        });
    }

  private:
    const juce::Component::SafePointer<VoiceInput> owner_;
    const int id_;
    const InputTake take_;
    const juce::String prompt_;
    std::atomic<bool> abort_{false};
};

VoiceInput::VoiceInput(Host host) : host_(std::move(host)) {
    text_.setFont(FontManager::getInstance().getUIFont(13.0f));
    text_.setBorderSize({});
    addAndMakeVisible(text_);
    applyColours();
    SpeechModel::getInstance().addChangeListener(this);
}

VoiceInput::~VoiceInput() {
    SpeechModel::getInstance().removeChangeListener(this);
}

bool VoiceInput::isAvailable() {
    return SpeechTranscriber::isAvailable();
}

void VoiceInput::toggle() {
    if (isListening())
        finish();
    else if (isBusy())
        cancel();
    else
        start();
}

void VoiceInput::listenWhile(std::function<bool()> stillHeld) {
    // The key repeats while it is held, also after the recording has ended.
    if (stillHeld_ || isBusy())
        return;
    stillHeld_ = std::move(stillHeld);
    releasedPolls_ = 0;
    start();
    startTimerHz(kPollHz);
}

void VoiceInput::start() {
    if (!SpeechModel::getInstance().isDownloaded())
        showModelState();
    else
        listen();
}

void VoiceInput::listen() {
    auto* audio = host_.audio();
    const auto open =
        audio != nullptr && audio->isOpen() ? audio->inputs().open : juce::BigInteger();
    channel_ = voiceInputChannel(open, Config::getInstance().getVoiceInputChannel());
    if (channel_ < 0) {
        show(State::Message, tr("ai_chat.voice.no_input"),
             {{tr("ai_chat.voice.audio_settings"),
               [this] {
                   if (auto* console = findParentComponentOfClass<FloatingHostWindow>())
                       console->setVisible(false);
                   cancel();
                   openSettings(SettingsSectionId::AudioMidi);
               }},
              {tr("ai_chat.voice.close"), [this] { cancel(); }}});
        return;
    }
    if (microphoneDenied()) {
        show(State::Message, tr("ai_chat.voice.denied"),
             {{tr("ai_chat.voice.close"), [this] { cancel(); }}});
        return;
    }

    SpeechModel::getInstance().load();
    level_ = 0.0f;
    recorder_ = std::make_unique<InputRecorder>(*audio, channel_, kMaxSeconds);
    showListening();
    startTimerHz(kPollHz);
}

void VoiceInput::finish() {
    if (!isListening())
        return;
    auto take = recorder_->finish();
    recorder_.reset();

    if (take.seconds() < kMinSeconds)
        show(State::Message, tr("ai_chat.voice.too_short"),
             {{tr("ai_chat.voice.close"), [this] { cancel(); }}});
    else if (take.peak() < kSilentPeak)
        show(State::Message, tr("ai_chat.voice.silent").replace("{0}", inputName()),
             {{tr("ai_chat.voice.choose_input"), [this] { chooseInput(); }},
              {tr("ai_chat.voice.close"), [this] { cancel(); }}});
    else
        transcribe(std::move(take));
}

void VoiceInput::transcribe(InputTake take) {
    transcription_ = std::make_unique<Transcription>(*this, ++transcriptionId_, std::move(take),
                                                     host_.expectedWords());
    transcription_->startThread();
    show(State::Transcribing, trEllipsis("ai_chat.voice.transcribing"),
         {{tr("ai_chat.voice.cancel"), [this] { cancel(); }}});
}

void VoiceInput::transcribed(int id, const juce::String& text, const juce::String& error) {
    if (id != transcriptionId_ || state_ != State::Transcribing)
        return;
    SpeechModel::getInstance().notify();
    if (error.isNotEmpty() || text.isEmpty()) {
        show(State::Message, error.isNotEmpty() ? error : tr("ai_chat.voice.no_words"),
             {{tr("ai_chat.voice.close"), [this] { cancel(); }}});
        return;
    }
    show(State::Idle, {}, {});
    host_.heard(text);
}

void VoiceInput::cancel() {
    recorder_.reset();
    ++transcriptionId_;
    // Only told to stop: joining it here would wait out a model load.
    if (transcription_ != nullptr)
        transcription_->abort();
    if (hasLine())
        show(State::Idle, {}, {});
}

void VoiceInput::chooseInput() {
    auto* audio = host_.audio();
    if (audio == nullptr || !audio->isOpen() || audio->inputs().open.isZero()) {
        listen();
        return;
    }

    const auto inputs = audio->inputs();
    const auto current =
        voiceInputChannel(inputs.open, Config::getInstance().getVoiceInputChannel());
    juce::PopupMenu menu;
    menu.addSectionHeader(tr("ai_chat.voice.input"));
    for (auto channel = inputs.open.findNextSetBit(0); channel >= 0;
         channel = inputs.open.findNextSetBit(channel + 1))
        menu.addItem(channel + 1, nameOf(inputs, channel), true, channel == current);

    menu.showMenuAsync({}, [safe = SafePointer<VoiceInput>(this)](int picked) {
        if (safe == nullptr || picked == 0)
            return;
        auto& config = Config::getInstance();
        config.setVoiceInputChannel(picked - 1);
        config.save();
        const bool listening = safe->isListening();
        safe->cancel();
        if (listening)
            safe->listen();
    });
}

juce::String VoiceInput::inputName() const {
    auto* audio = host_.audio();
    return audio != nullptr ? nameOf(audio->inputs(), channel_) : juce::String();
}

// ============================================================================
// The line
// ============================================================================

void VoiceInput::show(State state, const juce::String& text, std::vector<Link> links) {
    state_ = state;
    text_.setText(text, juce::dontSendNotification);
    links_.clear();
    for (auto& link : links) {
        auto button = std::make_unique<juce::HyperlinkButton>();
        button->setButtonText(link.text);
        button->setFont(text_.getFont(), false, juce::Justification::centredLeft);
        button->setTooltip({});
        // Later, since the action replaces the button that was clicked.
        button->onClick = [safe = SafePointer<VoiceInput>(this), action = std::move(link.action)] {
            juce::MessageManager::callAsync([safe, action] {
                if (safe != nullptr)
                    action();
            });
        };
        addAndMakeVisible(*button);
        links_.push_back(std::move(button));
    }
    applyColours();
    host_.changed();
    resized();
    repaint();
}

void VoiceInput::showListening() {
    show(State::Listening, tr("ai_chat.voice.listening").replace("{0}", inputName()),
         {{tr("ai_chat.voice.done"), [this] { finish(); }},
          {tr("ai_chat.voice.cancel"), [this] { cancel(); }},
          {tr("ai_chat.voice.choose_input"), [this] { chooseInput(); }}});
}

void VoiceInput::showModelState() {
    auto& model = SpeechModel::getInstance();
    if (model.isDownloading()) {
        const auto percent = juce::roundToInt(model.downloadProgress() * 100.0);
        show(State::Downloading,
             tr("ai_chat.voice.downloading").replace("{0}", juce::String(percent)),
             {{tr("ai_chat.voice.cancel"), [] { SpeechModel::getInstance().cancelDownload(); }}});
        return;
    }
    const auto problem =
        model.lastError().isNotEmpty() ? model.lastError() : tr("ai_chat.voice.needs_model");
    show(State::NeedsModel, problem,
         {{tr("ai_chat.voice.download")
               .replace("{0}", downloadSizeText(SpeechTranscriber::kModelBytes)),
           [] { SpeechModel::getInstance().download(); }},
          {tr("ai_chat.voice.close"), [this] { cancel(); }}});
}

void VoiceInput::changeListenerCallback(juce::ChangeBroadcaster*) {
    if (state_ != State::NeedsModel && state_ != State::Downloading)
        return;
    if (SpeechModel::getInstance().isDownloaded())
        show(State::Message, tr("ai_chat.voice.ready"),
             {{tr("ai_chat.voice.close"), [this] { cancel(); }}});
    else
        showModelState();
}

bool VoiceInput::keyReleased() {
    if (!stillHeld_)
        return false;
    releasedPolls_ = stillHeld_() ? 0 : releasedPolls_ + 1;
    if (releasedPolls_ < kReleasedPolls)
        return false;
    stillHeld_ = nullptr;
    return true;
}

void VoiceInput::timerCallback() {
    const bool released = keyReleased();
    if (!isListening()) {
        if (!stillHeld_)
            stopTimer();
        return;
    }

    // A console that was closed must not go on listening.
    if (const auto* console = getParentComponent(); console == nullptr || !console->isShowing()) {
        cancel();
        return;
    }
    if (released || recorder_->hasEnded()) {
        finish();
        return;
    }

    level_ = juce::jmax(recorder_->takeLevel(), level_ * 0.8f);
    if (const auto left = kMaxSeconds - recorder_->seconds(); left <= kCountdownSeconds)
        text_.setText(tr("ai_chat.voice.seconds_left")
                          .replace("{0}", juce::String(static_cast<int>(std::ceil(left)))),
                      juce::dontSendNotification);
    repaint(meterBounds());
}

juce::Rectangle<int> VoiceInput::meterBounds() const {
    return {0, 0, kMeterWidth, kRowHeight};
}

void VoiceInput::paint(juce::Graphics& g) {
    if (state_ != State::Listening)
        return;
    auto area = meterBounds().toFloat();
    g.setColour(ActiveTheme::getColour(ActiveTheme::STATUS_DANGER));
    g.fillEllipse(area.removeFromLeft(8.0f).withSizeKeepingCentre(8.0f, 8.0f));
    area.removeFromLeft(7.0f);

    const auto bar = area.withSizeKeepingCentre(area.getWidth(), 4.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
    g.fillRoundedRectangle(bar, 2.0f);
    constexpr float kFloorDb = -60.0f;
    const auto fill = 1.0f - juce::Decibels::gainToDecibels(level_, kFloorDb) / kFloorDb;
    g.setColour(ActiveTheme::getColour(ActiveTheme::STATUS_SUCCESS));
    g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * juce::jlimit(0.0f, 1.0f, fill)), 2.0f);
}

int VoiceInput::flow(int width, bool place) {
    const auto font = text_.getFont();
    int x = state_ == State::Listening ? kMeterWidth + 8 : 0;
    int y = 0;
    const auto add = [&](juce::Component& part, const juce::String& words) {
        const int needed =
            juce::jmin(width, juce::GlyphArrangement::getStringWidthInt(font, words) + 4);
        if (x > 0 && x + needed > width) {
            x = 0;
            y += kRowHeight;
        }
        if (place)
            part.setBounds(x, y, needed, kRowHeight);
        x += needed + kGap;
    };
    add(text_, text_.getText());
    for (auto& link : links_)
        add(*link, link->getButtonText());
    return y + kRowHeight;
}

void VoiceInput::resized() {
    flow(getWidth(), true);
}

void VoiceInput::applyColours() {
    text_.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
    for (auto& link : links_)
        link->setColour(juce::HyperlinkButton::textColourId, ActiveTheme::getAccentColour());
}

void VoiceInput::lookAndFeelChanged() {
    applyColours();
}

}  // namespace magda::daw::ui
