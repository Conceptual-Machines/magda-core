// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "slot/DeviceSlotSidechainControls.hpp"

#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

#include "core/PluginCapabilities.hpp"
#include "core/TrackManager.hpp"
#include "ui/components/common/SegmentedChoice.hpp"
#include "ui/components/common/TextSlider.hpp"
#include "ui/components/common/ToggleSwitch.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/themes/InspectorComboBoxLookAndFeel.hpp"

namespace magda::daw::ui {

namespace {

using Type = magda::SidechainConfig::Type;

struct SourceEntry {
    Type type = Type::None;
    magda::TrackId trackId = magda::INVALID_TRACK_ID;
};

constexpr magda::ModTapPoint kTapPoints[] = {magda::ModTapPoint::PreFx, magda::ModTapPoint::PostFx,
                                             magda::ModTapPoint::PostFader};

juce::String trimLabel(double decibels) {
    return (decibels > 0.0 ? "+" : "") + juce::String(decibels, 1) + " dB";
}

juce::String frequencyLabel(double hz) {
    return hz < 1000.0 ? juce::String(juce::roundToInt(hz)) + " Hz"
                       : juce::String(hz / 1000.0, 1) + " kHz";
}

double parseFrequency(const juce::String& text) {
    const auto value = text.retainCharacters("0123456789.").getDoubleValue();
    return text.containsIgnoreCase("k") ? value * 1000.0 : value;
}

juce::String noteLabel(double note) {
    return juce::MidiMessage::getMidiNoteName(juce::roundToInt(note), true, true, 3);
}

/// Everything about a slot's sidechain in one popover: the source, and what is done to it.
class SidechainPanel : public juce::Component {
  public:
    SidechainPanel(magda::DeviceId deviceId, magda::ChainNodePath nodePath, bool canAudio,
                   bool canMidi, std::function<void()> onChanged)
        : deviceId_(deviceId), nodePath_(std::move(nodePath)), onChanged_(std::move(onChanged)) {
        sourceLabel_ = makeLabel("Source");
        tapLabel_ = makeLabel("Tap");
        trimLabel_ = makeLabel("Trim");
        listenLabel_ = makeLabel("Listen");
        highPassLabel_ = makeLabel("High-pass");
        lowPassLabel_ = makeLabel("Low-pass");
        lowNoteLabel_ = makeLabel("Lowest note");
        highNoteLabel_ = makeLabel("Highest note");

        buildSources(canAudio, canMidi);
        source_.setLookAndFeel(&InspectorComboBoxLookAndFeel::getInstance());
        source_.setColour(juce::ComboBox::backgroundColourId,
                          ActiveTheme::getColour(ActiveTheme::SURFACE));
        source_.setColour(juce::ComboBox::textColourId, ActiveTheme::getTextColour());
        source_.setColour(juce::ComboBox::outlineColourId,
                          ActiveTheme::getColour(ActiveTheme::BORDER));
        addAndMakeVisible(source_);
        source_.onChange = [this] { chooseSource(source_.getSelectedId()); };

        tap_.setOptions({"Pre-FX", "Post-FX", "Post-Fader"});
        tap_.onChange = [this](int index) {
            magda::TrackManager::getInstance().setSidechainTapPoint(
                deviceId_, kTapPoints[static_cast<std::size_t>(index)]);
            changed();
        };
        addChildComponent(tap_);

        trim_.setRange(-24.0, 24.0, 0.1);
        trim_.setDefaultValue(0.0);
        trim_.setValueFormatter(trimLabel);
        trim_.onValueChanged = [this](double decibels) {
            magda::TrackManager::getInstance().setSidechainGainDb(deviceId_,
                                                                  static_cast<float>(decibels));
            changed();
        };
        addChildComponent(trim_);

        listen_.onClick = [this] {
            magda::TrackManager::getInstance().setSidechainListen(deviceId_, !sidechain_.listen);
            changed();
        };
        addChildComponent(listen_);

        for (auto* slider : {&highPassHz_, &lowPassHz_}) {
            slider->setRange(20.0, 20000.0, 1.0);
            slider->setSkewForCentre(630.0);
            slider->setValueFormatter(frequencyLabel);
            slider->setValueParser(parseFrequency);
            addChildComponent(*slider);
        }
        highPassHz_.setDefaultValue(100.0);
        lowPassHz_.setDefaultValue(5000.0);
        addChildComponent(highPassOn_);
        addChildComponent(lowPassOn_);
        highPassOn_.onClick = [this] {
            setHighPass(!sidechain_.highPassEnabled, sidechain_.highPassHz);
        };
        lowPassOn_.onClick = [this] {
            setLowPass(!sidechain_.lowPassEnabled, sidechain_.lowPassHz);
        };
        highPassHz_.onValueChanged = [this](double hz) {
            setHighPass(sidechain_.highPassEnabled, static_cast<float>(hz));
        };
        lowPassHz_.onValueChanged = [this](double hz) {
            setLowPass(sidechain_.lowPassEnabled, static_cast<float>(hz));
        };

        for (auto* slider : {&lowNote_, &highNote_}) {
            slider->setRange(0.0, 127.0, 1.0);
            slider->setValueFormatter(noteLabel);
            addChildComponent(*slider);
        }
        lowNote_.setDefaultValue(0.0);
        highNote_.setDefaultValue(127.0);
        lowNote_.onValueChanged = [this](double note) { setNotes(juce::roundToInt(note), true); };
        highNote_.onValueChanged = [this](double note) { setNotes(juce::roundToInt(note), false); };

        refresh();
    }

    void resized() override {
        auto area = getLocalBounds().reduced(kPadding);
        const auto row = [&area](juce::Label& label) {
            auto line = area.removeFromTop(kRowHeight);
            area.removeFromTop(kGap);
            label.setBounds(line.removeFromLeft(kLabelWidth));
            return line;
        };
        const auto switched = [&](juce::Label& label, ToggleSwitch& toggle, TextSlider& value) {
            auto line = row(label);
            toggle.setBounds(line.removeFromLeft(ToggleSwitch::kWidth));
            line.removeFromLeft(kGap);
            value.setBounds(line.removeFromLeft(kValueWidth));
        };

        source_.setBounds(row(*sourceLabel_));
        if (showsAudio()) {
            tap_.setBounds(row(*tapLabel_));
            trim_.setBounds(row(*trimLabel_).removeFromLeft(kValueWidth));
            listen_.setBounds(row(*listenLabel_).removeFromLeft(ToggleSwitch::kWidth));
            switched(*highPassLabel_, highPassOn_, highPassHz_);
            switched(*lowPassLabel_, lowPassOn_, lowPassHz_);
        } else if (showsMidi()) {
            lowNote_.setBounds(row(*lowNoteLabel_).removeFromLeft(kValueWidth));
            highNote_.setBounds(row(*highNoteLabel_).removeFromLeft(kValueWidth));
        }
    }

  private:
    static constexpr int kWidth = 260;
    static constexpr int kLabelWidth = 84;
    static constexpr int kValueWidth = 72;
    static constexpr int kRowHeight = 22;
    static constexpr int kGap = 6;
    static constexpr int kPadding = 10;

    bool showsAudio() const {
        return sidechain_.isActive() && sidechain_.type == Type::Audio;
    }
    bool showsMidi() const {
        return sidechain_.isActive() && sidechain_.type == Type::MIDI;
    }

    std::unique_ptr<juce::Label> makeLabel(const juce::String& text) {
        auto label = std::make_unique<juce::Label>(text, text);
        label->setFont(FontManager::getInstance().getUIFont(12.0f));
        label->setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        addChildComponent(*label);
        return label;
    }

    /// Combo ids are 1-based indices into sources_: a ComboBox reports 0 for no selection.
    void buildSources(bool canAudio, bool canMidi) {
        sources_.push_back({});
        source_.addItem("None", 1);

        std::vector<const magda::TrackInfo*> tracks;
        for (const auto& track : magda::TrackManager::getInstance().getTracks())
            if (track.id != nodePath_.trackId && track.carriesSignal())
                tracks.push_back(&track);

        const auto addSection = [&](Type type, const char* heading) {
            source_.addSectionHeading(heading);
            for (const auto* track : tracks) {
                sources_.push_back({type, track->id});
                source_.addItem(track->name, static_cast<int>(sources_.size()));
            }
        };
        if (canAudio)
            addSection(Type::Audio, "Audio");
        if (canMidi)
            addSection(Type::MIDI, "MIDI");
    }

    void chooseSource(int id) {
        if (id <= 0 || id > static_cast<int>(sources_.size()))
            return;
        const auto& entry = sources_[static_cast<std::size_t>(id - 1)];
        auto& tracks = magda::TrackManager::getInstance();
        if (entry.type == Type::None)
            tracks.clearSidechain(deviceId_);
        else
            tracks.setSidechainSource(deviceId_, entry.trackId, entry.type);
        changed();
    }

    void setHighPass(bool enabled, float hz) {
        magda::TrackManager::getInstance().setSidechainHighPass(deviceId_, enabled, hz);
        changed();
    }

    void setLowPass(bool enabled, float hz) {
        magda::TrackManager::getInstance().setSidechainLowPass(deviceId_, enabled, hz);
        changed();
    }

    /// Moving one end past the other drags the other along.
    void setNotes(int note, bool movedLow) {
        auto low = sidechain_.noteLow;
        auto high = sidechain_.noteHigh;
        if (movedLow) {
            low = note;
            high = std::max(high, note);
        } else {
            high = note;
            low = std::min(low, note);
        }
        magda::TrackManager::getInstance().setSidechainNoteRange(deviceId_, low, high);
        changed();
    }

    void changed() {
        refresh();
        if (onChanged_)
            onChanged_();
    }

    /// Re-reads the model, so every control shows what the edit actually left there.
    void refresh() {
        if (const auto* device =
                magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
            sidechain_ = device->sidechain;

        int selected = 1;
        for (std::size_t i = 1; i < sources_.size(); ++i)
            if (sidechain_.isActive() && sources_[i].type == sidechain_.type &&
                sources_[i].trackId == sidechain_.sourceTrackId)
                selected = static_cast<int>(i + 1);
        source_.setSelectedId(selected, juce::dontSendNotification);

        const auto* const tap = std::ranges::find(kTapPoints, sidechain_.tapPoint);
        tap_.setSelectedIndex(static_cast<int>(std::distance(std::begin(kTapPoints), tap)));
        trim_.setValue(sidechain_.gainDb, juce::dontSendNotification);
        listen_.setOn(sidechain_.listen);
        highPassOn_.setOn(sidechain_.highPassEnabled);
        lowPassOn_.setOn(sidechain_.lowPassEnabled);
        highPassHz_.setValue(sidechain_.highPassHz, juce::dontSendNotification);
        lowPassHz_.setValue(sidechain_.lowPassHz, juce::dontSendNotification);
        lowNote_.setValue(sidechain_.noteLow, juce::dontSendNotification);
        highNote_.setValue(sidechain_.noteHigh, juce::dontSendNotification);

        const bool audio = showsAudio();
        const bool midi = showsMidi();
        sourceLabel_->setVisible(true);
        for (auto* control : std::initializer_list<juce::Component*>{
                 tapLabel_.get(), &tap_, trimLabel_.get(), &trim_, listenLabel_.get(), &listen_,
                 highPassLabel_.get(), &highPassOn_, &highPassHz_, lowPassLabel_.get(), &lowPassOn_,
                 &lowPassHz_})
            control->setVisible(audio);
        for (auto* control : std::initializer_list<juce::Component*>{
                 lowNoteLabel_.get(), &lowNote_, highNoteLabel_.get(), &highNote_})
            control->setVisible(midi);

        // The callout follows its content's size, so a change of source type reshapes it.
        const int rows = 1 + (audio ? 5 : 0) + (midi ? 2 : 0);
        setSize(kWidth, kPadding * 2 + rows * kRowHeight + (rows - 1) * kGap);
        resized();
    }

    magda::DeviceId deviceId_;
    magda::ChainNodePath nodePath_;
    std::function<void()> onChanged_;
    magda::SidechainConfig sidechain_;
    std::vector<SourceEntry> sources_;

    juce::ComboBox source_;
    magda::SegmentedChoice tap_;
    TextSlider trim_;
    ToggleSwitch listen_;
    ToggleSwitch highPassOn_;
    ToggleSwitch lowPassOn_;
    TextSlider highPassHz_;
    TextSlider lowPassHz_;
    TextSlider lowNote_;
    TextSlider highNote_;

    std::unique_ptr<juce::Label> sourceLabel_, tapLabel_, trimLabel_, listenLabel_, highPassLabel_,
        lowPassLabel_, lowNoteLabel_, highNoteLabel_;
};

}  // namespace

void showDeviceSlotSidechainPanel(const magda::DeviceInfo& device,
                                  const magda::ChainNodePath& nodePath, juce::Button* targetButton,
                                  std::function<void()> onSidechainChanged) {
    if (targetButton == nullptr)
        return;

    bool canAudio = device.sidechainPort.takesAudio();
    bool canMidi = supportsMidiSidechainSource(device);
    if (auto* current = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath)) {
        canAudio = current->sidechainPort.takesAudio();
        canMidi = supportsMidiSidechainSource(*current);
    }

    juce::CallOutBox::launchAsynchronously(
        std::make_unique<SidechainPanel>(device.id, nodePath, canAudio, canMidi,
                                         std::move(onSidechainChanged)),
        targetButton->getScreenBounds(), nullptr);
}

void updateDeviceSlotSidechainButtonState(magda::SvgButton* button,
                                          const magda::SidechainConfig& sidechain) {
    if (button == nullptr)
        return;

    // The icon highlights (orange, via its active state) when a sidechain is
    // routed; the tooltip distinguishes the MIDI vs audio source.
    const bool active = sidechain.isActive();
    button->setActive(active);
    if (active) {
        // Listening is worth saying: a slot putting out its key instead of its
        // own output looks like a broken device otherwise (#2329).
        const auto source = sidechain.type == magda::SidechainConfig::Type::MIDI
                                ? juce::String("Sidechain: MIDI")
                                : juce::String("Sidechain: audio");
        button->setTooltip(sidechain.listen ? source + " (listening)" : source);
    } else {
        button->setTooltip("Sidechain source");
    }
}

}  // namespace magda::daw::ui
