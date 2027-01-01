// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/SamplerUI.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <cmath>

#include "custom_ui/EnvelopeHelp.hpp"
#include "custom_ui/SamplerTiles.hpp"
#include "custom_ui/SequencerFaceplate.hpp"
#include "devices/faust/effects/FilterEngines.hpp"
#include "sampling/SamplerImport.hpp"
#include "ui/components/chain/layout/NodeHeaderStyles.hpp"
#include "ui/components/common/InternalFileDrag.hpp"
#include "ui/state/ExpandedFaceplate.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/themes/SmallButtonLookAndFeel.hpp"
#include "ui/themes/SmallComboBoxLookAndFeel.hpp"
#include "ui/utils/AudioFileTypes.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kSpace = 8;
constexpr int kSampleStripH = 22;
constexpr int kTitleH = 22;
constexpr int kTileW = sampler_tiles::kWidth;
constexpr int kTileGap = sampler_tiles::kGap;
constexpr int kMaxTileH = sampler_tiles::kMaxHeight;
constexpr int kZonePanelW = 220;
constexpr int kSectionW = 2 * kTileW + kTileGap;
constexpr int kFilterW = 3 * kTileW + 2 * kTileGap;
constexpr int kSamplePanelW = 300 + kSpace + kSectionW;  ///< The waveform and the slice boxes.
/// An envelope as wide as the tabs over it, and the widest tab's two columns.
constexpr int kShapePanelW = 190 + kSpace + kFilterW + kSpace + kSectionW;

// The sampler's Filter Type list: Off, then the Filter device's engines.
const juce::StringArray kFilterTypes{"Off",      "SVF",        "Ladder", "Korg 35",
                                     "Oberheim", "Sallen-Key", "Diode",  "Comb"};

/// What a type plays for each Filter Mode step; past its own modes it plays its first.
juce::StringArray filterModeLabels(int type) {
    using magda::devices::faust::FilterFamily;
    if (type <= 0)
        return {"LP", "BP", "HP", "Notch", "Notch+"};
    const auto family = static_cast<FilterFamily>(type - 1);
    if (family == FilterFamily::Comb)
        return {"Comb+", "Comb-"};
    juce::StringArray all{"LP", "BP", "HP", "Notch", "Notch+"};
    all.removeRange(magda::devices::faust::filterModeCount(family), all.size());
    return all;
}
}  // namespace

SamplerUI::FrameBox::FrameBox()
    : up_("up", 0.75f, ActiveTheme::getColour(ActiveTheme::DEVICE_DIM)),
      down_("down", 0.25f, ActiveTheme::getColour(ActiveTheme::DEVICE_DIM)) {
    box_.setFont(FontManager::getInstance().getMonoFont(11.0f));
    box_.setJustification(juce::Justification::centredLeft);
    box_.setInputRestrictions(10, "0123456789");
    box_.setIndents(6, 4);
    box_.setColour(juce::TextEditor::backgroundColourId,
                   ActiveTheme::getColour(ActiveTheme::DEVICE_FIELD));
    box_.setColour(juce::TextEditor::outlineColourId,
                   ActiveTheme::getColour(ActiveTheme::DEVICE_FIELD_BORDER));
    box_.setColour(juce::TextEditor::focusedOutlineColourId,
                   ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE));
    box_.setColour(juce::TextEditor::textColourId,
                   ActiveTheme::getColour(ActiveTheme::DEVICE_VALUE_TEXT));
    box_.onReturnKey = [this] { commit(); };
    box_.onFocusLost = [this] { commit(); };
    box_.onEscapeKey = [this] { setFrames(frames_); };
    addAndMakeVisible(box_);
    // A click on a component that takes no focus hands it to the first editor JUCE finds
    // above it; as a container, the box stays out of that search and only takes a direct click.
    setFocusContainerType(FocusContainerType::keyboardFocusContainer);

    // One frame per click; held, it repeats.
    for (auto [button, step] : {std::pair{&up_, 1}, std::pair{&down_, -1}}) {
        button->setRepeatSpeed(350, 40);
        button->onClick = [this, step = step] {
            frames_ = std::max<juce::int64>(0, frames_ + step);
            setFrames(frames_);
            if (onCommit)
                onCommit(frames_);
        };
        addAndMakeVisible(*button);
    }
}

void SamplerUI::FrameBox::setFrames(juce::int64 frames) {
    frames_ = frames;
    box_.setText(juce::String(frames), false);
}

void SamplerUI::FrameBox::setTooltip(const juce::String& text) {
    box_.setTooltip(text);
    up_.setTooltip("One frame later. Hold to repeat");
    down_.setTooltip("One frame earlier. Hold to repeat");
}

void SamplerUI::FrameBox::commit() {
    const auto typed = box_.getText().getLargeIntValue();
    if (typed == frames_)
        return;
    frames_ = std::max<juce::int64>(0, typed);
    if (onCommit)
        onCommit(frames_);
}

void SamplerUI::FrameBox::resized() {
    auto area = getLocalBounds();
    auto arrows = area.removeFromRight(12).reduced(0, 2);
    up_.setBounds(arrows.removeFromTop(arrows.getHeight() / 2).reduced(1));
    down_.setBounds(arrows.reduced(1));
    area.removeFromRight(2);
    box_.setBounds(area);
}

SamplerUI::SamplerUI() {
    // Sample name label
    sampleNameLabel_.setText("No sample loaded", juce::dontSendNotification);
    sampleNameLabel_.setFont(FontManager::getInstance().getUIFont(11.0f));
    sampleNameLabel_.setColour(juce::Label::textColourId,
                               ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
    sampleNameLabel_.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(sampleNameLabel_);

    // Load button (folder icon)
    loadButton_ = std::make_unique<magda::SvgButton>("Load Sample", BinaryData::folderopen_svg,
                                                     BinaryData::folderopen_svgSize);
    node_header::applyDeviceIconStyle(*loadButton_, node_header::DeviceIcon::Action);
    loadButton_->setTooltip("Load a sample");
    loadButton_->onClick = [this]() {
        if (onLoadSampleRequested)
            onLoadSampleRequested();
    };
    addAndMakeVisible(*loadButton_);

    // Root note slider (MIDI note 0-127, displayed as note name)
    rootNoteSlider_.setRange(0, 127, 1);
    rootNoteSlider_.setValue(60, juce::dontSendNotification);
    sampler_tiles::styleValue(rootNoteSlider_);
    rootNoteSlider_.setFont(FontManager::getInstance().getMonoFont(11.0f));
    rootNoteSlider_.setValueFormatter([](double v) {
        static const char* noteNames[] = {"C",  "C#", "D",  "D#", "E",  "F",
                                          "F#", "G",  "G#", "A",  "A#", "B"};
        int note = juce::roundToInt(v);
        int octave = (note / 12) - 2;  // C3 = 60
        return juce::String(noteNames[note % 12]) + juce::String(octave);
    });
    rootNoteSlider_.setValueParser([](const juce::String& text) {
        // Parse note names like "C3", "F#4", "Bb2"
        juce::String t = text.trim().toUpperCase();
        if (t.isEmpty())
            return 60.0;
        static const char* noteNames[] = {"C",  "C#", "D",  "D#", "E",  "F",
                                          "F#", "G",  "G#", "A",  "A#", "B"};
        // Try sharp notation first
        int semitone = -1;
        int nameLen = 0;
        for (int i = 0; i < 12; ++i) {
            juce::String nn(noteNames[i]);
            if (t.startsWith(nn) && nn.length() > nameLen) {
                semitone = i;
                nameLen = nn.length();
            }
        }
        // Handle flat (b) as alias for sharp of note below
        if (t.length() >= 2 && t[1] == 'B' && t[0] >= 'A' && t[0] <= 'G') {
            // e.g., "Bb" = A#
            for (int i = 0; i < 12; ++i) {
                juce::String nn(noteNames[i]);
                if (nn.length() == 1 && nn[0] == t[0]) {
                    semitone = (i + 11) % 12;  // one semitone below
                    nameLen = 2;
                    break;
                }
            }
        }
        if (semitone < 0)
            return 60.0;
        juce::String octStr = t.substring(nameLen).trim();
        int octave = octStr.isEmpty() ? 3 : octStr.getIntValue();
        return juce::jlimit(0.0, 127.0, static_cast<double>((octave + 2) * 12 + semitone));
    });
    rootNoteSlider_.onValueChanged = [this](double value) {
        if (zoneList_)
            editSelectedZone([&value](auto& zone) { zone.rootNote = juce::roundToInt(value); });
        else if (onRootNoteChanged)
            onRootNoteChanged(juce::roundToInt(value));
    };
    addAndMakeVisible(rootNoteSlider_);

    setupLabel(rootNoteLabel_, "ROOT");
    rootNoteLabel_.setFont(
        FontManager::getInstance().getMonoFont(10.0f).withExtraKerningFactor(0.12f));
    rootNoteLabel_.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(rootNoteLabel_);

    // --- Time slider setup helper ---
    auto setupTimeSlider = [this](LinkableTextSlider& slider, int paramIndex, double min,
                                  double max, double defaultVal) {
        slider.setRange(min, max, 0.001);
        slider.setValue(defaultVal, juce::dontSendNotification);
        slider.setValueFormatter([](double v) {
            if (v < 0.01)
                return juce::String(v * 1000.0, 1) + " ms";
            if (v < 1.0)
                return juce::String(v * 1000.0, 0) + " ms";
            return juce::String(v, 2) + " s";
        });
        slider.setValueParser([](const juce::String& text) {
            juce::String t = text.trim();
            if (t.endsWithIgnoreCase("ms"))
                return static_cast<double>(t.dropLastCharacters(2).trim().getFloatValue()) / 1000.0;
            if (t.endsWithIgnoreCase("s"))
                return static_cast<double>(t.dropLastCharacters(1).trim().getFloatValue());
            double v = t.getDoubleValue();
            return v > 10.0 ? v / 1000.0 : v;  // assume ms if > 10
        });
        slider.onValueChanged = [this, paramIndex](double value) {
            // A zone of a list keeps its own markers (params 7-10), not the parameters.
            if (zoneList_ && paramIndex >= 7 && paramIndex <= 10)
                editSelectedZone([paramIndex, value](auto& zone) {
                    double* const markers[] = {&zone.region.start, &zone.region.end,
                                               &zone.region.loopStart, &zone.region.loopEnd};
                    *markers[paramIndex - 7] = value;
                });
            else if (onParameterChanged)
                onParameterChanged(paramIndex, static_cast<float>(value));
            repaint();
        };
        sampler_tiles::styleValue(slider);
        addAndMakeVisible(slider);
    };

    // --- Sample start slider (param index 7) ---
    setupTimeSlider(startSlider_, 7, 0.0, 300.0, 0.0);

    // --- Sample end slider (param index 8) ---
    setupTimeSlider(endSlider_, 8, 0.0, 300.0, 0.0);

    // --- Loop start slider (param index 9) ---
    setupTimeSlider(loopStartSlider_, 9, 0.0, 300.0, 0.0);

    // --- Loop end slider (param index 10) ---
    setupTimeSlider(loopEndSlider_, 10, 0.0, 300.0, 0.0);

    // --- Loop toggle button (SVG icon) ---
    loopButton_ =
        std::make_unique<magda::SvgButton>("Loop", BinaryData::loop_svg, BinaryData::loop_svgSize);
    node_header::applyDeviceIconStyle(*loopButton_, node_header::DeviceIcon::Toggle,
                                      juce::Colour(0xFFBCBCBC), ActiveTheme::ACCENT_ATTENTION);
    // An 18 px glyph, at the view choice's height rather than a header icon's 12.
    loopButton_->setIconPadding(3.0f);
    loopButton_->setClickingTogglesState(false);
    loopButton_->setTooltip("Loop between the loop markers");
    loopButton_->onClick = [this]() {
        bool newState = !loopButton_->isActive();
        loopButton_->setActive(newState);
        if (zoneList_)
            editSelectedZone([newState](auto& zone) { zone.region.loop = newState; });
        else if (onLoopEnabledChanged)
            onLoopEnabledChanged(newState);
        lockLoopBoxes();
        repaint();
    };
    addAndMakeVisible(*loopButton_);

    // --- 0-1 shown as a percentage ---
    auto setupPercentSlider = [this](LinkableTextSlider& slider, int paramIndex,
                                     double defaultVal) {
        slider.setRange(0.0, 1.0, 0.01);
        slider.setValue(defaultVal, juce::dontSendNotification);
        slider.setValueFormatter(
            [](double v) { return juce::String(static_cast<int>(v * 100)) + "%"; });
        slider.setValueParser([](const juce::String& text) {
            juce::String t = text.trim();
            if (t.endsWithIgnoreCase("%"))
                t = t.dropLastCharacters(1).trim();
            double v = t.getDoubleValue();
            return v > 1.0 ? v / 100.0 : v;
        });
        slider.onValueChanged = [this, paramIndex](double value) {
            if (onParameterChanged)
                onParameterChanged(paramIndex, static_cast<float>(value));
            repaint();
        };
        sampler_tiles::styleValue(slider);
        addAndMakeVisible(slider);
    };

    // --- Whole semitones ---
    auto setupSemitoneSlider = [this](LinkableTextSlider& slider, int paramIndex, double range) {
        slider.setRange(-range, range, 1.0);
        slider.setValue(0.0, juce::dontSendNotification);
        slider.setValueFormatter(
            [](double v) { return juce::String(static_cast<int>(v)) + " st"; });
        slider.setValueParser([](const juce::String& text) {
            return static_cast<double>(
                text.trim().upToFirstOccurrenceOf(" ", false, false).getIntValue());
        });
        slider.onValueChanged = [this, paramIndex](double value) {
            if (onParameterChanged)
                onParameterChanged(paramIndex, static_cast<float>(value));
            repaint();
        };
        sampler_tiles::styleValue(slider);
        addAndMakeVisible(slider);
    };

    // --- ADSR sliders ---
    setupTimeSlider(attackSlider_, 0, 0.001, 5.0, 0.001);
    setupTimeSlider(decaySlider_, 1, 0.001, 5.0, 0.1);
    setupPercentSlider(sustainSlider_, 2, 1.0);
    setupTimeSlider(releaseSlider_, 3, 0.001, 10.0, 0.1);

    // --- Pitch envelope (params 14-18) ---
    setupTimeSlider(pitchAttackSlider_, 14, 0.001, 5.0, 0.001);
    setupTimeSlider(pitchDecaySlider_, 15, 0.001, 5.0, 0.2);
    setupPercentSlider(pitchSustainSlider_, 16, 0.0);
    setupTimeSlider(pitchReleaseSlider_, 17, 0.001, 10.0, 0.1);
    setupSemitoneSlider(pitchEnvAmountSlider_, 18, 48.0);

    setupSemitoneSlider(pitchSlider_, 4, 24.0);

    // --- Filter (params 19-30) ---
    auto setupChoiceSlider = [this](LinkableTextSlider& slider, int paramIndex, int count,
                                    std::function<juce::String(int)> label) {
        slider.setRange(0.0, static_cast<double>(count - 1), 1.0);
        slider.setValue(0.0, juce::dontSendNotification);
        slider.setValueFormatter([label](double v) { return label(juce::roundToInt(v)); });
        slider.setValueParser([label, count](const juce::String& text) {
            for (int i = 0; i < count; ++i)
                if (label(i).equalsIgnoreCase(text.trim()))
                    return static_cast<double>(i);
            return text.getDoubleValue();
        });
        slider.onValueChanged = [this, paramIndex](double value) {
            if (onParameterChanged)
                onParameterChanged(paramIndex, static_cast<float>(value));
            refreshFilterTiles();
            repaint();
        };
        sampler_tiles::styleValue(slider);
        addAndMakeVisible(slider);
    };
    setupChoiceSlider(filterTypeSlider_, 19, kFilterTypes.size(),
                      [](int i) { return kFilterTypes[i]; });
    setupChoiceSlider(filterModeSlider_, 20, 5, [this](int i) {
        const auto labels = filterModeLabels(juce::roundToInt(filterTypeSlider_.getValue()));
        return labels[i < labels.size() ? i : 0];
    });
    setupChoiceSlider(filterPolesSlider_, 21, 3, [](int i) { return juce::String(2 + 2 * i); });
    for (auto* slider : {&filterTypeSlider_, &filterModeSlider_, &filterPolesSlider_})
        slider->setVisible(false);

    filterTypeBox_.addItemList(kFilterTypes, 1);
    filterTypeBox_.setLookAndFeel(&SmallComboBoxLookAndFeel::getInstance());
    filterTypeBox_.setJustificationType(juce::Justification::centredRight);
    filterTypeBox_.setSelectedId(1, juce::dontSendNotification);
    filterTypeBox_.onChange = [this] {
        filterTypeSlider_.setValue(filterTypeBox_.getSelectedId() - 1, juce::sendNotificationSync);
    };
    addAndMakeVisible(filterTypeBox_);
    lookAndFeelChanged();
    filterModeChoice_.onChange = [this](int index) {
        filterModeSlider_.setValue(index, juce::sendNotificationSync);
    };
    addAndMakeVisible(filterModeChoice_);
    filterPolesChoice_.setOptions({"2", "4", "6"});
    filterPolesChoice_.onChange = [this](int index) {
        filterPolesSlider_.setValue(index, juce::sendNotificationSync);
    };
    addAndMakeVisible(filterPolesChoice_);

    filterCutoffSlider_.setRange(20.0, 20000.0, 1.0);
    filterCutoffSlider_.getSlider().setSkewForCentre(1000.0);
    filterCutoffSlider_.setValue(1000.0, juce::dontSendNotification);
    filterCutoffSlider_.setValueFormatter([](double v) {
        return v < 1000.0 ? juce::String(juce::roundToInt(v)) + " Hz"
                          : juce::String(v / 1000.0, v < 10000.0 ? 2 : 1) + " kHz";
    });
    filterCutoffSlider_.setValueParser([](const juce::String& text) {
        const auto t = text.trim();
        const double v = t.getDoubleValue();
        return t.containsIgnoreCase("k") ? v * 1000.0 : v;
    });
    filterCutoffSlider_.onValueChanged = [this](double value) {
        if (onParameterChanged)
            onParameterChanged(22, static_cast<float>(value));
    };
    sampler_tiles::styleValue(filterCutoffSlider_);
    addAndMakeVisible(filterCutoffSlider_);

    setupPercentSlider(filterResonanceSlider_, 23, 0.0);
    setupPercentSlider(filterKeyTrackSlider_, 24, 0.0);
    setupPercentSlider(filterVelocitySlider_, 25, 0.0);
    setupTimeSlider(filterAttackSlider_, 26, 0.001, 5.0, 0.001);
    setupTimeSlider(filterDecaySlider_, 27, 0.001, 5.0, 0.3);
    setupPercentSlider(filterSustainSlider_, 28, 0.0);
    setupTimeSlider(filterReleaseSlider_, 29, 0.001, 10.0, 0.1);
    setupSemitoneSlider(filterEnvAmountSlider_, 30, 72.0);

    // --- Fine slider (-100 to +100 cents) ---
    fineSlider_.setRange(-100.0, 100.0, 1.0);
    fineSlider_.setValue(0.0, juce::dontSendNotification);
    fineSlider_.setValueFormatter(
        [](double v) { return juce::String(static_cast<int>(v)) + " ct"; });
    fineSlider_.setValueParser([](const juce::String& text) {
        return static_cast<double>(
            text.trim().upToFirstOccurrenceOf(" ", false, false).getIntValue());
    });
    fineSlider_.onValueChanged = [this](double value) {
        if (onParameterChanged)
            onParameterChanged(5, static_cast<float>(value));
    };
    sampler_tiles::styleValue(fineSlider_);
    addAndMakeVisible(fineSlider_);

    // --- Level slider (-60 to +12 dB) ---
    levelSlider_.setRange(-60.0, 12.0, 0.1);
    levelSlider_.setValue(0.0, juce::dontSendNotification);
    levelSlider_.onValueChanged = [this](double value) {
        if (onParameterChanged)
            onParameterChanged(6, static_cast<float>(value));
        // Update waveform scaling to reflect level
        waveformGain_ = juce::Decibels::decibelsToGain(static_cast<float>(value));
        waveformPane_.setGain(waveformGain_);
    };
    sampler_tiles::styleValue(levelSlider_);
    addAndMakeVisible(levelSlider_);

    setupPercentSlider(velAmountSlider_, 11, 1.0);

    // --- Glide (param 13): portamento time ---
    glideSlider_.setRange(0.0, 2000.0, 1.0);
    glideSlider_.setValue(0.0, juce::dontSendNotification);
    glideSlider_.setValueFormatter([](double v) {
        return v < 1000.0 ? juce::String(static_cast<int>(v)) + " ms"
                          : juce::String(v / 1000.0, 2) + " s";
    });
    glideSlider_.setValueParser([](const juce::String& text) {
        juce::String t = text.trim();
        if (t.endsWithIgnoreCase("ms"))
            return static_cast<double>(t.dropLastCharacters(2).trim().getFloatValue());
        if (t.endsWithIgnoreCase("s"))
            return static_cast<double>(t.dropLastCharacters(1).trim().getFloatValue()) * 1000.0;
        return t.getDoubleValue();
    });
    glideSlider_.onValueChanged = [this](double value) {
        if (onParameterChanged)
            onParameterChanged(13, static_cast<float>(value));
    };
    glideSlider_.setParamIndex(13);
    sampler_tiles::styleValue(glideSlider_);
    addAndMakeVisible(glideSlider_);

    // --- Voice Mode (param 12): the VOICE column's switch; this carries its links ---
    voiceModeSlider_.setRange(0.0, 2.0, 1.0);
    voiceModeSlider_.setValue(0.0, juce::dontSendNotification);
    voiceModeSlider_.setParamIndex(12);
    voiceModeSlider_.onValueChanged = [this](double value) {
        voiceModeChoice_.setSelectedIndex(juce::roundToInt(value));
        if (onParameterChanged)
            onParameterChanged(12, static_cast<float>(value));
    };
    addChildComponent(voiceModeSlider_);
    voiceModeChoice_.setOptions({"Poly", "Mono", "Legato"});
    voiceModeChoice_.onChange = [this](int index) {
        voiceModeSlider_.setValue(index, juce::sendNotificationSync);
    };
    addChildComponent(voiceModeChoice_);

    // --- Variation order and cut (params 31 and 32), switches as the voice mode is ---
    const auto setupSwitch = [this](LinkableTextSlider& slider, magda::SegmentedChoice& choice,
                                    int param, const juce::StringArray& options) {
        slider.setRange(0.0, options.size() - 1.0, 1.0);
        slider.setValue(0.0, juce::dontSendNotification);
        slider.setParamIndex(param);
        slider.onValueChanged = [this, &choice, param](double value) {
            choice.setSelectedIndex(juce::roundToInt(value));
            if (onParameterChanged)
                onParameterChanged(param, static_cast<float>(value));
        };
        addChildComponent(slider);
        choice.setOptions(options);
        choice.setSelectedIndex(0);
        choice.onChange = [&slider](int index) {
            slider.setValue(index, juce::sendNotificationSync);
        };
        addChildComponent(choice);
    };
    setupSwitch(orderSlider_, orderChoice_, 31, {"Forward", "Backward", "Random"});
    setupSwitch(cutSlider_, cutChoice_, 32, {"Off", "On"});
    orderSlider_.onValueChanged = [this](double value) {
        showOrder();
        if (onParameterChanged)
            onParameterChanged(31, static_cast<float>(value));
    };
    orderChoice_.onChange = [this](int index) {
        // By keys its one segment stands for no order, and the chosen one is kept.
        if (keysSlider_.getValue() < 0.5)
            orderSlider_.setValue(index, juce::sendNotificationSync);
    };

    keysSlider_.setRange(0.0, 1.0, 1.0);
    keysSlider_.setValue(0.0, juce::dontSendNotification);
    keysSlider_.setParamIndex(33);
    keysSlider_.onValueChanged = [this](double value) {
        showOrder();
        if (onParameterChanged)
            onParameterChanged(33, static_cast<float>(value));
    };
    addChildComponent(keysSlider_);
    zoneListPanel_.keysChoice().onChange = [this](int index) {
        keysSlider_.setValue(index, juce::sendNotificationSync);
    };

    // --- The slice in frames: boxes drive the marker sliders, which stay as the link carriers.
    static constexpr const char* kFrameCaptions[] = {"START", "END", "LOOP IN", "LOOP OUT"};
    LinkableTextSlider* const markerSliders[] = {&startSlider_, &endSlider_, &loopStartSlider_,
                                                 &loopEndSlider_};
    for (size_t i = 0; i < frameBoxes_.size(); ++i) {
        auto& caption = frameCaptions_[i];
        caption.setText(kFrameCaptions[i], juce::dontSendNotification);
        caption.setFont(
            FontManager::getInstance().getMonoFont(10.0f).withExtraKerningFactor(0.08f));
        caption.setColour(juce::Label::textColourId,
                          ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
        addAndMakeVisible(caption);
        frameBoxes_[i].onCommit = [this, slider = markerSliders[i]](juce::int64 frames) {
            // Unrounded: the slider's millisecond step would swallow a one-frame arrow step.
            slider->getSlider().setValueWithInterval(static_cast<double>(frames) / sampleRate_, 0.0,
                                                     juce::sendNotificationSync);
            syncFrameBoxes();
            repaint();
        };
        addAndMakeVisible(frameBoxes_[i]);
        markerSliders[i]->setVisible(false);
    }

    viewChoice_.setOptions({"Pitch", "Filter", "Amp"});
    viewChoice_.setSelectedIndex(static_cast<int>(view_));
    viewChoice_.onChange = [this](int index) { showView(index); };
    addAndMakeVisible(viewChoice_);

    // --- Labels ---
    setupLabel(startLabel_, "Start");
    setupLabel(endLabel_, "End");
    setupLabel(loopStartLabel_, "Loop in");
    setupLabel(loopEndLabel_, "Loop out");
    setupLabel(attackLabel_, "Attack");
    setupLabel(decayLabel_, "Decay");
    setupLabel(sustainLabel_, "Sustain");
    setupLabel(releaseLabel_, "Release");
    setupLabel(pitchLabel_, "Pitch");
    setupLabel(fineLabel_, "Fine");
    setupLabel(levelLabel_, "Level");
    setupLabel(velAmountLabel_, "Velocity");
    setupLabel(glideLabel_, "Glide");
    setupLabel(voiceModeLabel_, "Voice Mode");
    setupLabel(orderLabel_, "Variation Order");
    setupLabel(cutLabel_, "Cut Repeats");
    setupLabel(pitchEnvAmountLabel_, "Env");
    setupLabel(filterModeLabel_, "Mode");
    setupLabel(filterPolesLabel_, "Poles");
    setupLabel(filterCutoffLabel_, "Cutoff");
    setupLabel(filterResonanceLabel_, "Res");
    setupLabel(filterKeyTrackLabel_, "Key");
    setupLabel(filterVelocityLabel_, "Vel");
    setupLabel(filterEnvAmountLabel_, "Env");
    refreshFilterTiles();
    for (auto* label : {&startLabel_, &endLabel_, &loopStartLabel_, &loopEndLabel_})
        label->setVisible(false);

    waveformPane_.markers = [this] { return sliderMarkers(); };
    waveformPane_.onMarkersMoved = [this](const sdk::WaveformMarkers& markers) {
        markersMoved(markers);
    };
    waveformPane_.onEmptyClicked = [this] {
        if (onLoadSampleRequested)
            onLoadSampleRequested();
    };
    waveformPane_.setComponentID("waveform");
    addAndMakeVisible(waveformPane_);
    waveformExpandButton_ = sequencer_faceplate::makeExpandButton();
    waveformExpandButton_->onClick = [this] {
        if (onExpandClicked)
            onExpandClicked(expandablePart());
    };
    addAndMakeVisible(*waveformExpandButton_);
    addAndMakeVisible(envelopeView_);
    showView(static_cast<int>(view_));
    lockLoopBoxes();

    zoneEditor_.onSelect = [this](int index) { selectZone(index); };
    zoneEditor_.onEdit = [this](int index, const daw::audio::SamplerZoneSettings& zone) {
        if (onZoneEdited)
            onZoneEdited(index, zone);
    };
    zoneEditor_.onRemove = [this](int index) {
        if (onZoneRemoved)
            onZoneRemoved(index);
    };
    addChildComponent(zoneEditor_);

    zoneListPanel_.onSelect = [this](int index) { selectZone(index); };
    zoneListPanel_.onEdit = [this](int index, const daw::audio::SamplerZoneSettings& zone) {
        if (onZoneEdited)
            onZoneEdited(index, zone);
    };
    zoneListPanel_.onRemove = [this](int index) {
        if (onZoneRemoved)
            onZoneRemoved(index);
    };
    zoneListPanel_.onAdd = [this] {
        selectAddedZone_ = true;
        if (onEmptyZoneAdded)
            onEmptyZoneAdded();
    };
    auto& keySlider = zoneListPanel_.variationKeySlider();
    keySlider.setParamIndex(34);
    keySlider.getSlider().setFont(FontManager::getInstance().getUIFontMedium(11.0f));
    keySlider.onValueChanged = [this](double value) {
        zoneListPanel_.repaint();
        if (onParameterChanged)
            onParameterChanged(34, static_cast<float>(value));
    };
    addAndMakeVisible(zoneListPanel_);
    setHelpTexts();
}

void SamplerUI::setHelpTexts() {
    const auto setStages = [](const char* envelope,
                              std::initializer_list<LinkableTextSlider*> stages) {
        int index = 0;
        for (auto* slider : stages)
            slider->setTooltip(envelope_help::stage(index++, envelope));
    };
    setStages("amp envelope", {&attackSlider_, &decaySlider_, &sustainSlider_, &releaseSlider_});
    setStages("pitch envelope", {&pitchAttackSlider_, &pitchDecaySlider_, &pitchSustainSlider_,
                                 &pitchReleaseSlider_});
    setStages("filter envelope", {&filterAttackSlider_, &filterDecaySlider_, &filterSustainSlider_,
                                  &filterReleaseSlider_});

    sampleNameLabel_.setTooltip("The sample that plays. Drop another one here to replace it");
    rootNoteSlider_.setTooltip("Root: the note that plays the sample at its original pitch");
    pitchSlider_.setTooltip("Pitch: shifts every note, in semitones");
    fineSlider_.setTooltip("Fine: shifts every note, in cents. 100 cents is one semitone");
    pitchEnvAmountSlider_.setTooltip(
        "Env: how far the pitch envelope moves the pitch, in semitones. "
        "Negative values move it down");
    levelSlider_.setTooltip("Level: the output level of the sampler");
    velAmountSlider_.setTooltip(
        "Velocity: how much the note velocity changes the level. At 0%, velocity has no effect");
    glideSlider_.setTooltip("Glide: the time the pitch takes to slide to a new note");

    filterTypeBox_.setTooltip("Filter type: the filter model, or Off");
    filterModeChoice_.setHelp("Mode: which frequencies the filter keeps");
    filterPolesChoice_.setHelp(
        "Poles: how steeply the SVF filter cuts. More poles make a steeper cut");
    filterCutoffSlider_.setTooltip("Cutoff: the frequency where the filter acts");
    filterResonanceSlider_.setTooltip("Resonance: boosts the frequencies around the cutoff");
    filterKeyTrackSlider_.setTooltip("Key tracking: how much the cutoff follows the note. "
                                     "At 100%, one octave up moves the cutoff one octave up");
    filterVelocitySlider_.setTooltip("Velocity: how much softer notes lower the cutoff");
    filterEnvAmountSlider_.setTooltip(
        "Env: how far the filter envelope moves the cutoff, in semitones. "
        "Negative values move it down");

    voiceModeChoice_.setHelp(
        "Voice mode: how notes that overlap play",
        {"Poly: plays several notes at the same time",
         "Mono: plays one note at a time. Each note restarts the envelopes",
         "Legato: plays one note at a time. Notes that overlap do not restart the envelopes"});
    showOrder();
    cutChoice_.setHelp("Cut repeats: a repeated note stops the one before it",
                       {"Off: the note before rings through its release",
                        "On: the note before fades out in 3 ms. Other notes keep ringing"});
    viewChoice_.setHelp({}, {"Show the pitch and its envelope", "Show the filter and its envelope",
                             "Show the level and its envelope"});

    static constexpr const char* kFrameHelp[] = {
        "Start: the frame where the sample starts to play", "End: the frame where the sample stops",
        "Loop in: the frame where the loop starts", "Loop out: the frame where the loop ends"};
    for (size_t i = 0; i < frameBoxes_.size(); ++i) {
        frameBoxes_[i].setTooltip(kFrameHelp[i]);
        frameCaptions_[i].setTooltip(kFrameHelp[i]);
    }
}

juce::String SamplerUI::getTooltip() {
    const auto mouse = getMouseXYRelative();
    if (panelTabs_[0].contains(mouse))
        return "Zones: show the samples and the keys that play them";
    if (panelTabs_[1].contains(mouse))
        return "Voice: show the voice mode, the glide and the variation order";
    if (rootNoteLabel_.isVisible() &&
        rootNoteLabel_.getBounds().getUnion(rootChip_).contains(mouse))
        return rootNoteSlider_.getTooltip();
    // A tile's caption lets the mouse through, so the tile answers for its control.
    for (size_t i = 0; i < tiles_.size(); ++i)
        if (tiles_[i].contains(mouse))
            if (auto* client = dynamic_cast<juce::TooltipClient*>(tileControls_[i]))
                return client->getTooltip();
    return {};
}

void SamplerUI::selectZone(int index) {
    if (index < 0 || index >= static_cast<int>(zones_.size()))
        return;
    selectedZone_ = index;
    zoneEditor_.setSelected(index);
    showSelectedZone();
    refreshZoneRows();
}

void SamplerUI::setZonesShown(bool shown) {
    if (shown == zonesShown_)
        return;
    zonesShown_ = shown;
    endEmptyExpansion();
    resized();
    repaint();
}

void SamplerUI::setSampleShown(bool shown) {
    if (shown == sampleShown_)
        return;
    sampleShown_ = shown;
    endEmptyExpansion();
    resized();
    repaint();
}

int SamplerUI::preferredWidth() const {
    return sampler_tiles::kSlotFrame + 2 * kSpace + kShapePanelW +
           (zonesShown_ ? kZonePanelW + kSpace : 0) + (sampleShown_ ? kSamplePanelW + kSpace : 0);
}

int SamplerUI::zoneRowAt(juce::Point<int> position) const {
    return zoneListPanel_.isVisible() && zoneListPanel_.getBounds().contains(position)
               ? zoneListPanel_.rowAt(zoneListPanel_.getLocalPoint(this, position))
               : -1;
}

void SamplerUI::refreshZoneRows() {
    std::vector<daw::audio::SamplerZoneSettings> settings;
    for (const auto& zone : zones_)
        settings.push_back(zone.settings);
    zoneListPanel_.setZones(settings, selectedZone_);
}

void SamplerUI::setZones(std::vector<ZoneView> zones, bool list, std::uint64_t generation) {
    if (generation == zoneGeneration_)
        return;
    zoneGeneration_ = generation;
    zones_ = std::move(zones);
    zoneList_ = list;
    if (std::exchange(selectAddedZone_, false))
        selectedZone_ = static_cast<int>(zones_.size()) - 1;
    selectedZone_ =
        juce::jlimit(0, juce::jmax(0, static_cast<int>(zones_.size()) - 1), selectedZone_);
    std::vector<daw::audio::SamplerZoneSettings> settings;
    for (const auto& zone : zones_)
        settings.push_back(zone.settings);
    zoneEditor_.setZones(settings);
    zoneEditor_.setSelected(zones_.empty() ? -1 : selectedZone_);
    showSelectedZone();
    refreshZoneRows();
}

void SamplerUI::showSelectedZone() {
    if (zones_.empty()) {
        shownAudio_.reset();
        setWaveformData(nullptr, 0.0, 0.0);
        return;
    }
    const auto& zone = zones_[static_cast<size_t>(selectedZone_)];
    // A new map that shares this zone's audio keeps the view's zoom and scroll.
    if (zone.audio != shownAudio_) {
        shownAudio_ = zone.audio;
        if (zone.audio != nullptr)
            setWaveformData(&zone.audio->buffer, zone.audio->sourceRate,
                            zone.audio->lengthSeconds(), zone.settings.source);
        else
            setWaveformData(nullptr, 0.0, 0.0);
    }
    rootNoteSlider_.setValue(zone.settings.rootNote, juce::dontSendNotification);
    if (!zoneList_)
        return;

    hasSampleName_ = true;
    sampleNameLabel_.setText(juce::File(zone.settings.source).getFileNameWithoutExtension() +
                                 juce::String::fromUTF8("  ·  zone ") +
                                 juce::String(selectedZone_ + 1) + " of " +
                                 juce::String(zones_.size()),
                             juce::dontSendNotification);
    sampleNameLabel_.setColour(juce::Label::textColourId,
                               ActiveTheme::getColour(ActiveTheme::DEVICE_TEXT));
    const auto& region = zone.settings.region;
    for (auto [slider, value] :
         {std::pair{&startSlider_, region.start}, std::pair{&endSlider_, region.end},
          std::pair{&loopStartSlider_, region.loopStart},
          std::pair{&loopEndSlider_, region.loopEnd}})
        slider->getSlider().setValueWithInterval(value, 0.0, juce::dontSendNotification);
    loopButton_->setActive(region.loop);
    lockLoopBoxes();
    syncFrameBoxes();
    repaint();
}

void SamplerUI::editSelectedZone(
    const std::function<void(daw::audio::SamplerZoneSettings&)>& change) {
    if (zones_.empty())
        return;
    auto zone = zones_[static_cast<size_t>(selectedZone_)].settings;
    change(zone);
    zones_[static_cast<size_t>(selectedZone_)].settings = zone;
    if (onZoneEdited)
        onZoneEdited(selectedZone_, zone);
}

void SamplerUI::showView(int index) {
    view_ = static_cast<View>(juce::jlimit(0, 2, index));
    envelopeView_.setStages(envelopeStages());
    for (auto view : {View::Pitch, View::Filter, View::Amp})
        for (auto* control : controlsFor(view))
            control->setVisible(view == view_);
    resized();
    repaint();
}

std::vector<juce::Component*> SamplerUI::controlsFor(View view) {
    switch (view) {
        case View::Pitch:
            return {&pitchSlider_,       &fineSlider_,       &pitchEnvAmountSlider_,
                    &pitchLabel_,        &fineLabel_,        &pitchEnvAmountLabel_,
                    &pitchAttackSlider_, &pitchDecaySlider_, &pitchSustainSlider_,
                    &pitchReleaseSlider_};
        case View::Filter:
            return {&filterTypeBox_,        &filterModeChoice_,      &filterPolesChoice_,
                    &filterCutoffSlider_,   &filterResonanceSlider_, &filterKeyTrackSlider_,
                    &filterVelocitySlider_, &filterEnvAmountSlider_, &filterModeLabel_,
                    &filterPolesLabel_,     &filterCutoffLabel_,     &filterResonanceLabel_,
                    &filterKeyTrackLabel_,  &filterVelocityLabel_,   &filterEnvAmountLabel_,
                    &filterAttackSlider_,   &filterDecaySlider_,     &filterSustainSlider_,
                    &filterReleaseSlider_};
        case View::Amp:
            return {&attackSlider_, &decaySlider_,     &sustainSlider_, &releaseSlider_,
                    &levelSlider_,  &velAmountSlider_, &levelLabel_,    &velAmountLabel_};
    }
    return {};
}

void SamplerUI::lockLoopBoxes() {
    // frameBoxes_ is START, END, LOOP IN, LOOP OUT.
    const bool loopOn = loopButton_->isActive();
    for (size_t i : {size_t{2}, size_t{3}}) {
        frameBoxes_[i].setEnabled(loopOn);
        frameBoxes_[i].setAlpha(loopOn ? 1.0f : 0.4f);
        frameCaptions_[i].setAlpha(loopOn ? 1.0f : 0.4f);
    }
}

void SamplerUI::syncFrameBoxes() {
    const LinkableTextSlider* const markerSliders[] = {&startSlider_, &endSlider_,
                                                       &loopStartSlider_, &loopEndSlider_};
    for (size_t i = 0; i < frameBoxes_.size(); ++i)
        frameBoxes_[i].setFrames(
            static_cast<juce::int64>(std::llround(markerSliders[i]->getValue() * sampleRate_)));
}

SamplerUI::~SamplerUI() {
    stopTimer();
    filterTypeBox_.setLookAndFeel(nullptr);
    magda::ExpandedFaceplate::getInstance().release(waveformPane_);
}

bool SamplerUI::waveformLent() const {
    return magda::ExpandedFaceplate::getInstance().holds(waveformPane_);
}

bool SamplerUI::isExpandable() const {
    return zonesShown_ || sampleShown_;
}

void SamplerUI::endEmptyExpansion() {
    auto& expanded = magda::ExpandedFaceplate::getInstance();
    if ((waveformLent() && !sampleShown_) || (expanded.holds(*this) && !isExpandable()))
        expanded.collapse();
}

bool SamplerUI::expandablePartReturned() {
    if (waveformPane_.getParentComponent() == this)
        return false;
    addChildComponent(waveformPane_);
    resized();
    repaint();
    return true;
}

void SamplerUI::setupLabel(juce::Label& label, const juce::String& text) {
    label.setText(text, juce::dontSendNotification);
    label.setFont(FontManager::getInstance().getUIFont(10.5f));
    label.setColour(juce::Label::textColourId, ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
    label.setJustificationType(juce::Justification::centredLeft);
    label.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(label);
}

void SamplerUI::lookAndFeelChanged() {
    // Re-apply cached theme colours after a live theme switch.
    sampleNameLabel_.setColour(juce::Label::textColourId,
                               ActiveTheme::getColour(hasSampleName_ ? ActiveTheme::DEVICE_TEXT
                                                                     : ActiveTheme::DEVICE_DIM2));
    filterTypeBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colours::transparentBlack);
    filterTypeBox_.setColour(juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
    filterTypeBox_.setColour(juce::ComboBox::textColourId,
                             ActiveTheme::getColour(ActiveTheme::DEVICE_VALUE_TEXT));
    filterTypeBox_.setColour(juce::ComboBox::arrowColourId,
                             ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
    for (auto* label : {&rootNoteLabel_,
                        &startLabel_,
                        &endLabel_,
                        &loopStartLabel_,
                        &loopEndLabel_,
                        &attackLabel_,
                        &decayLabel_,
                        &sustainLabel_,
                        &releaseLabel_,
                        &pitchLabel_,
                        &fineLabel_,
                        &levelLabel_,
                        &velAmountLabel_,
                        &glideLabel_,
                        &pitchEnvAmountLabel_,
                        &orderLabel_,
                        &cutLabel_,
                        &filterModeLabel_,
                        &filterPolesLabel_,
                        &filterCutoffLabel_,
                        &filterResonanceLabel_,
                        &filterKeyTrackLabel_,
                        &filterVelocityLabel_,
                        &filterEnvAmountLabel_})
        label->setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
    repaint();
}

void SamplerUI::updateParameters(float attack, float decay, float sustain, float release,
                                 float pitch, float fine, float level, float sampleStart,
                                 float sampleEnd, bool loopEnabled, float loopStart, float loopEnd,
                                 float velAmount, const juce::String& sampleName, int rootNote,
                                 float voiceMode, float glide) {
    attackSlider_.setValue(attack, juce::dontSendNotification);
    decaySlider_.setValue(decay, juce::dontSendNotification);
    sustainSlider_.setValue(sustain, juce::dontSendNotification);
    releaseSlider_.setValue(release, juce::dontSendNotification);
    pitchSlider_.setValue(pitch, juce::dontSendNotification);
    fineSlider_.setValue(fine, juce::dontSendNotification);
    levelSlider_.setValue(level, juce::dontSendNotification);
    waveformGain_ = juce::Decibels::decibelsToGain(level);
    waveformPane_.setGain(waveformGain_);
    velAmountSlider_.setValue(velAmount, juce::dontSendNotification);

    glideSlider_.setValue(glide, juce::dontSendNotification);
    voiceModeSlider_.setValue(std::round(voiceMode), juce::dontSendNotification);
    voiceModeChoice_.setSelectedIndex(juce::roundToInt(voiceMode));

    // A zone of a list has its own name, root, markers and loop; showSelectedZone() sets them.
    if (zoneList_) {
        repaint();
        return;
    }

    rootNoteSlider_.setValue(rootNote, juce::dontSendNotification);

    // The markers keep frame precision, as the frame boxes set them.
    for (auto [slider, value] :
         {std::pair{&startSlider_, sampleStart}, std::pair{&endSlider_, sampleEnd},
          std::pair{&loopStartSlider_, loopStart}, std::pair{&loopEndSlider_, loopEnd}})
        slider->getSlider().setValueWithInterval(value, 0.0, juce::dontSendNotification);
    loopButton_->setActive(loopEnabled);
    lockLoopBoxes();

    hasSampleName_ = sampleName.isNotEmpty();
    if (hasSampleName_) {
        sampleNameLabel_.setText(sampleName, juce::dontSendNotification);
        sampleNameLabel_.setColour(juce::Label::textColourId,
                                   ActiveTheme::getColour(ActiveTheme::DEVICE_TEXT));
    } else {
        sampleNameLabel_.setText("No sample loaded", juce::dontSendNotification);
        sampleNameLabel_.setColour(juce::Label::textColourId,
                                   ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
    }
    syncFrameBoxes();
    repaint();
}

void SamplerUI::updateVariations(float order, float cut, float keys, float firstKey) {
    if (auto& first = zoneListPanel_.variationKeySlider();
        first.getValue() != std::round(firstKey)) {
        first.setValue(std::round(firstKey), juce::dontSendNotification);
        zoneListPanel_.repaint();
    }
    orderSlider_.setValue(std::round(order), juce::dontSendNotification);
    keysSlider_.setValue(std::round(keys), juce::dontSendNotification);
    showOrder();
    cutSlider_.setValue(std::round(cut), juce::dontSendNotification);
    cutChoice_.setSelectedIndex(juce::roundToInt(cut));
}

void SamplerUI::showOrder() {
    const bool byKeys = keysSlider_.getValue() >= 0.5;
    zoneListPanel_.setKeysOn(byKeys);
    orderChoice_.setOptions(byKeys ? juce::StringArray{"As Played"}
                                   : juce::StringArray{"Forward", "Backward", "Random"});
    orderChoice_.setSelectedIndex(byKeys ? 0 : juce::roundToInt(orderSlider_.getValue()));
    if (byKeys)
        orderChoice_.setHelp(
            "As played: the last key you played picks the variation. Turn off Keys "
            "in the VAR view to use an order");
    else
        orderChoice_.setHelp("Variation order: which variation the next note plays",
                             {"Forward: plays the variations from the lowest number up",
                              "Backward: plays the variations from the highest number down",
                              "Random: plays any variation but the last one"});
}

std::array<LinkableTextSlider*, SamplerUI::kFilterSlotCount> SamplerUI::filterSliders() {
    return {&filterTypeSlider_,     &filterModeSlider_,      &filterPolesSlider_,
            &filterCutoffSlider_,   &filterResonanceSlider_, &filterKeyTrackSlider_,
            &filterVelocitySlider_, &filterAttackSlider_,    &filterDecaySlider_,
            &filterSustainSlider_,  &filterReleaseSlider_,   &filterEnvAmountSlider_};
}

void SamplerUI::updateFilter(const std::array<float, kFilterSlotCount>& values) {
    const auto sliders = filterSliders();
    for (size_t i = 0; i < sliders.size(); ++i)
        sliders[i]->setValue(values[i], juce::dontSendNotification);
    refreshFilterTiles();
    repaint();
}

void SamplerUI::refreshFilterTiles() {
    using magda::devices::faust::FilterFamily;
    const int type = juce::roundToInt(filterTypeSlider_.getValue());
    const bool on = type > 0;
    const auto family = static_cast<FilterFamily>(juce::jmax(0, type - 1));
    const bool modes = on && magda::devices::faust::filterModeCount(family) > 1;
    const bool poles =
        on && family == FilterFamily::SVF &&
        juce::roundToInt(filterModeSlider_.getValue()) < magda::devices::faust::kNotchPlusMode;
    constexpr float kDim = 0.4f;
    for (auto* slider : filterSliders())
        if (slider != &filterTypeSlider_)
            slider->setAlpha(on ? 1.0f : kDim);
    filterTypeBox_.setSelectedId(type + 1, juce::dontSendNotification);
    const auto modeLabels = filterModeLabels(type);
    const int mode = juce::roundToInt(filterModeSlider_.getValue());
    filterModeChoice_.setOptions(modeLabels);
    filterModeChoice_.setSelectedIndex(mode < modeLabels.size() ? mode : 0);
    filterModeChoice_.setAlpha(modes ? 1.0f : kDim);
    filterPolesChoice_.setSelectedIndex(juce::roundToInt(filterPolesSlider_.getValue()));
    filterPolesChoice_.setAlpha(poles ? 1.0f : kDim);
}

void SamplerUI::updatePitchEnvelope(float attack, float decay, float sustain, float release,
                                    float amount) {
    pitchAttackSlider_.setValue(attack, juce::dontSendNotification);
    pitchDecaySlider_.setValue(decay, juce::dontSendNotification);
    pitchSustainSlider_.setValue(sustain, juce::dontSendNotification);
    pitchReleaseSlider_.setValue(release, juce::dontSendNotification);
    pitchEnvAmountSlider_.setValue(amount, juce::dontSendNotification);
    repaint();
}

void SamplerUI::setWaveformData(const juce::AudioBuffer<float>* buffer, double sampleRate,
                                double sampleLengthSeconds, const juce::String& sourceFile) {
    if (sampleRate > 0.0)
        sampleRate_ = sampleRate;

    if (buffer == nullptr || buffer->getNumSamples() == 0) {
        waveformPane_.setAudio(nullptr, 0.0);
        stopTimer();
        resized();
        repaint();
        return;
    }

    // Update slider ranges to match sample length
    startSlider_.setRange(0.0, sampleLengthSeconds, 0.001);
    endSlider_.setRange(0.0, sampleLengthSeconds, 0.001);
    loopStartSlider_.setRange(0.0, sampleLengthSeconds, 0.001);
    loopEndSlider_.setRange(0.0, sampleLengthSeconds, 0.001);

    // Default end to sample length if not yet set
    if (endSlider_.getValue() < 0.001)
        endSlider_.setValue(sampleLengthSeconds, juce::dontSendNotification);

    waveformPane_.setAudio(buffer, sampleLengthSeconds, sourceFile);

    if (!isTimerRunning())
        startTimerHz(30);

    syncFrameBoxes();
    resized();
    repaint();
}

bool SamplerUI::isInterestedInFileDrag(const juce::StringArray& files) {
    return std::ranges::any_of(files, [](const juce::String& path) {
        const juce::File file(path);
        return isAudioFile(path) || file.isDirectory() || sampler_import::isInstrumentFile(file);
    });
}

void SamplerUI::fileDragEnter(const juce::StringArray& /*files*/, int /*x*/, int /*y*/) {
    dropHover_ = true;
    repaint();
}

void SamplerUI::fileDragExit(const juce::StringArray& /*files*/) {
    dropHover_ = false;
    repaint();
}

void SamplerUI::filesDropped(const juce::StringArray& files, int x, int y) {
    dropHover_ = false;
    repaint();
    // An instrument replaces the zones wherever it lands.
    for (const auto& path : files)
        if (const juce::File file(path); sampler_import::isInstrumentFile(file)) {
            if (onInstrumentChosen)
                onInstrumentChosen(file);
            return;
        }
    juce::Array<juce::File> dropped;
    for (const auto& path : files)
        if (const juce::File file(path); file.isDirectory() || isAudioFile(path))
            dropped.add(file);
    if (dropped.isEmpty())
        return;

    // On a zone's row, one fills that zone; elsewhere on the list each joins the zones;
    // elsewhere several or a folder become a map by name (#3098).
    const int row = zoneRowAt({x, y});
    if (row >= 0 && dropped.size() == 1 && !dropped.getFirst().isDirectory()) {
        if (onZoneSampleChosen)
            onZoneSampleChosen(row, dropped.getFirst());
        return;
    }
    if (zoneListPanel_.isVisible() && zoneListPanel_.getBounds().contains(x, y)) {
        if (onZonesAdded)
            onZonesAdded(dropped);
        return;
    }
    if (dropped.size() > 1 || dropped.getFirst().isDirectory()) {
        if (onFilesDropped)
            onFilesDropped(dropped);
        return;
    }
    // One on the zone map adds a zone on the key under it; anywhere else it replaces.
    const auto onMap = zoneEditor_.getLocalPoint(this, juce::Point<int>(x, y));
    if (zoneEditor_.isVisible() && zoneEditor_.gridContains(onMap)) {
        if (onZoneAdded)
            onZoneAdded(dropped.getFirst(), zoneEditor_.keyAt(static_cast<float>(onMap.x)));
        return;
    }
    if (listZone() >= 0) {
        if (onZoneSampleChosen)
            onZoneSampleChosen(listZone(), dropped.getFirst());
        return;
    }
    if (onFileDropped)
        onFileDropped(dropped.getFirst());
}

// Samples dragged from MAGDA's own browser come through as an internal
// {type:"files"} drag rather than an OS file drag, so route them back into the
// FileDragAndDropTarget handlers above. See InternalFileDrag.hpp.
bool SamplerUI::isInterestedInDragSource(const SourceDetails& details) {
    return magda::dnd::acceptsFilesDrag(*this, details);
}

void SamplerUI::itemDragEnter(const SourceDetails& details) {
    magda::dnd::forwardFilesDragEnter(*this, details);
}

void SamplerUI::itemDragMove(const SourceDetails& details) {
    magda::dnd::forwardFilesDragMove(*this, details);
}

void SamplerUI::itemDragExit(const SourceDetails& details) {
    magda::dnd::forwardFilesDragExit(*this, details);
}

void SamplerUI::itemDropped(const SourceDetails& details) {
    magda::dnd::forwardFilesDrop(*this, details);
}

// =============================================================================
// Coordinate Mapping
// =============================================================================

juce::Rectangle<int> SamplerUI::getWaveformBounds() const {
    return waveArea_;
}

SamplerEnvelopeView::Stages SamplerUI::envelopeStages() {
    if (view_ == View::Filter)
        return {&filterAttackSlider_, &filterDecaySlider_, &filterSustainSlider_,
                &filterReleaseSlider_, &filterEnvAmountSlider_};
    if (view_ == View::Pitch)
        return {&pitchAttackSlider_, &pitchDecaySlider_, &pitchSustainSlider_, &pitchReleaseSlider_,
                &pitchEnvAmountSlider_};
    return {&attackSlider_, &decaySlider_, &sustainSlider_, &releaseSlider_, nullptr};
}

sdk::WaveformMarkers SamplerUI::sliderMarkers() const {
    // The loop's markers while it is on, the start and end's otherwise.
    const bool loopOn = loopButton_->isActive();
    sdk::WaveformMarkers markers;
    markers.start = startSlider_.getValue();
    markers.end = endSlider_.getValue();
    markers.startEnd = !loopOn;
    markers.loop = loopOn;
    markers.loopStart = loopStartSlider_.getValue();
    markers.loopEnd = loopEndSlider_.getValue();
    return markers;
}

void SamplerUI::markersMoved(const sdk::WaveformMarkers& markers) {
    const auto push = [](LinkableTextSlider& slider, double value) {
        // Unrounded, as the frame boxes: the view already puts a marker on a whole sample.
        if (slider.getValue() != value)
            slider.getSlider().setValueWithInterval(value, 0.0, juce::sendNotificationSync);
    };
    push(startSlider_, markers.start);
    push(endSlider_, markers.end);
    push(loopStartSlider_, markers.loopStart);
    push(loopEndSlider_, markers.loopEnd);
    syncFrameBoxes();
}

// =============================================================================
// Timer (Playhead Animation)
// =============================================================================

std::vector<LinkableTextSlider*> SamplerUI::getLinkableSliders() {
    // In MagdaSamplerPlugin::ParamIndex order.
    std::vector<LinkableTextSlider*> sliders{
        &attackSlider_,       &decaySlider_,        &sustainSlider_,       &releaseSlider_,
        &pitchSlider_,        &fineSlider_,         &levelSlider_,         &startSlider_,
        &endSlider_,          &loopStartSlider_,    &loopEndSlider_,       &velAmountSlider_,
        &voiceModeSlider_,    &glideSlider_,        &pitchAttackSlider_,   &pitchDecaySlider_,
        &pitchSustainSlider_, &pitchReleaseSlider_, &pitchEnvAmountSlider_};
    for (auto* slider : filterSliders())
        sliders.push_back(slider);
    sliders.insert(sliders.end(), {&orderSlider_, &cutSlider_, &keysSlider_,
                                   &zoneListPanel_.variationKeySlider()});
    return sliders;
}

void SamplerUI::timerCallback() {
    if (getKeyedVariation)
        zoneListPanel_.setKeyedVariation(getKeyedVariation());
    if (getPlaybackPosition) {
        // The playhead shows on the zone it plays.
        const bool shown = !getPlaybackZone || getPlaybackZone() == selectedZone_;
        waveformPane_.setPlayhead(shown ? getPlaybackPosition() : 0.0);
    }
}

// =============================================================================
// Paint
// =============================================================================

// The zone's name, root and load button over the waveform once it has a sample; an empty well is
// its own load button.
void SamplerUI::layoutSampleStrip() {
    const bool shown = !waveArea_.isEmpty() && hasWaveform();
    sampleStrip_ = shown ? waveArea_.withHeight(kSampleStripH) : juce::Rectangle<int>();
    rootChip_ = {};
    for (auto* control : std::initializer_list<juce::Component*>{
             &sampleNameLabel_, &rootNoteLabel_, &rootNoteSlider_, loadButton_.get()})
        control->setVisible(shown);
    if (!shown)
        return;
    auto row = sampleStrip_.reduced(8, 0);
    loadButton_->setBounds(row.removeFromRight(22).withSizeKeepingCentre(22, 18));
    row.removeFromRight(6);
    rootChip_ = row.removeFromRight(48).withSizeKeepingCentre(48, 18);
    rootNoteSlider_.setBounds(rootChip_.reduced(6, 1));
    row.removeFromRight(4);
    rootNoteLabel_.setBounds(row.removeFromRight(34));
    sampleNameLabel_.setBounds(row);
}

void SamplerUI::mouseDown(const juce::MouseEvent& e) {
    for (size_t i = 0; i < panelTabs_.size(); ++i)
        if (panelTabs_[i].contains(e.getPosition()) && (i == 1) != voiceShown_) {
            voiceShown_ = i == 1;
            resized();
            repaint();
        }
}

void SamplerUI::paint(juce::Graphics& g) {
    auto& fonts = FontManager::getInstance();

    // Tiles behind the value boxes: the grid cell's fill and border.
    for (const auto& tile : tiles_)
        sampler_tiles::paint(g, tile);
    // The sample's strip tops the well, ruled off from the waveform under it.
    if (!sampleStrip_.isEmpty()) {
        juce::Path strip;
        const auto area = sampleStrip_.toFloat();
        strip.addRoundedRectangle(area.getX(), area.getY(), area.getWidth(), area.getHeight(), 4.0f,
                                  4.0f, true, true, false, false);
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_GRAPH_BG));
        g.fillPath(strip);
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
        g.fillRect(area.withTop(area.getBottom() - 1.0f));
    }
    if (!rootChip_.isEmpty())
        sampler_tiles::paint(g, rootChip_, 4.0f);

    g.setFont(fonts.getMonoFont(10.0f).withExtraKerningFactor(0.12f));
    // ZONES / VOICE over the left panel: the shown one lit and underlined, as Poly Synth's tabs.
    for (size_t i = 0; i < panelTabs_.size(); ++i) {
        if (panelTabs_[i].isEmpty())
            continue;
        const bool selected = (i == 1) == voiceShown_;
        g.setColour(
            ActiveTheme::getColour(selected ? ActiveTheme::DEVICE_TITLE : ActiveTheme::DEVICE_DIM));
        g.drawText(i == 0 ? "ZONES" : "VOICE", panelTabs_[i], juce::Justification::centredLeft,
                   false);
        if (selected) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE));
            g.fillRect(panelTabs_[i].withTop(panelTabs_[i].getBottom() - 2));
        }
    }
    // The envelope column is lit, as the plot beside it draws that envelope.
    const std::array<const char*, 3> titles = [this]() -> std::array<const char*, 3> {
        switch (view_) {
            case View::Pitch:
                return {"SAMPLE", "PITCH", "PITCH ENV"};
            case View::Filter:
                return {"SAMPLE", "FILTER", "FILTER ENV"};
            case View::Amp:
                break;
        }
        return {"SAMPLE", "", "AMP"};
    }();
    for (size_t i = 0; i < sectionTitles_.size(); ++i) {
        g.setColour(
            ActiveTheme::getColour(i == 2 ? ActiveTheme::DEVICE_BLUE : ActiveTheme::DEVICE_DIM));
        g.drawText(titles[i], sectionTitles_[i], juce::Justification::centredLeft, false);
    }
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
    g.fillRect(panelRule_);

    if (waveformLent() && !waveArea_.isEmpty()) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
        g.setFont(fonts.getUIFont(12.0f));
        g.drawText("The waveform is in the arrangement",
                   waveArea_.withTrimmedTop(sampleStrip_.getHeight()), juce::Justification::centred,
                   false);
    }
}

// The well lights up under a sample being dragged in; while the sample is hidden, what is beside
// it.
void SamplerUI::paintOverChildren(juce::Graphics& g) {
    const auto& beside = expanded_ ? static_cast<const juce::Component&>(zoneEditor_)
                                   : static_cast<const juce::Component&>(envelopeView_);
    const auto target = waveArea_.isEmpty() ? beside.getBounds() : waveArea_;
    if (!dropHover_ || target.isEmpty())
        return;
    const auto well = target.toFloat();
    const auto accent = ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE);
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_GRAPH_BG).withAlpha(0.7f));
    g.fillRoundedRectangle(well, 4.0f);
    g.setColour(accent.withAlpha(0.12f));
    g.fillRoundedRectangle(well, 4.0f);
    g.setColour(accent);
    g.drawRoundedRectangle(well.reduced(0.75f), 4.0f, 1.5f);
    g.setFont(FontManager::getInstance().getMonoFont(11.0f));
    g.drawText(hasWaveform() ? "Drop to replace the sample" : "Drop to load", target,
               juce::Justification::centred);
}

void SamplerUI::setExpanded(bool expanded) {
    if (expanded == expanded_)
        return;
    expanded_ = expanded;
    if (expanded) {
        for (auto* child : getChildren())
            if (child->isVisible()) {
                hiddenWhileExpanded_.push_back(child);
                child->setVisible(false);
            }
        tiles_.clear();
        tileControls_.clear();
        sectionTitles_ = {};
        panelTabs_ = {};
        panelRule_ = {};
    } else {
        for (auto* child : hiddenWhileExpanded_)
            child->setVisible(true);
        hiddenWhileExpanded_.clear();
        zoneEditor_.setVisible(false);
    }
}

void SamplerUI::resized() {
    // Expanded into the arrangement, the faceplate is the zone map over the selected zone's sample,
    // each unless the sidebar hides it.
    setExpanded(magda::ExpandedFaceplate::getInstance().holds(*this));
    if (expanded_) {
        auto area = getLocalBounds().reduced(kSpace);
        zoneEditor_.setVisible(zonesShown_);
        if (zonesShown_) {
            zoneEditor_.setBounds(
                sampleShown_ ? area.removeFromTop(juce::jmax(140, area.getHeight() * 2 / 5))
                             : area);
            area.removeFromTop(kSpace);
        }
        layoutSample(sampleShown_ ? area : juce::Rectangle<int>());
        return;
    }

    auto area = getLocalBounds().reduced(kSpace);

    // The zone list down the left, as a rack's chains, or the voice under its own tab.
    juce::Rectangle<int> voiceArea;
    panelTabs_ = {};
    if (zonesShown_) {
        auto panel = area.removeFromLeft(kZonePanelW);
        area.removeFromLeft(kSpace);
        auto tabs = panel.removeFromTop(kTitleH);
        const auto font =
            FontManager::getInstance().getMonoFont(10.0f).withExtraKerningFactor(0.12f);
        for (size_t i = 0; i < panelTabs_.size(); ++i) {
            panelTabs_[i] = tabs.removeFromLeft(
                juce::GlyphArrangement::getStringWidthInt(font, i == 0 ? "ZONES" : "VOICE"));
            tabs.removeFromLeft(18);
        }
        panel.removeFromTop(4);
        zoneListPanel_.setBounds(panel);
        if (voiceShown_)
            voiceArea = panel;
    }
    zoneListPanel_.setVisible(zonesShown_ && !voiceShown_);

    tiles_.clear();
    tileControls_.clear();
    panelRule_ = {};
    juce::Rectangle<int> sample;
    if (sampleShown_) {
        sample = area.removeFromLeft(area.getWidth() - kShapePanelW - kSpace);
        panelRule_ = area.removeFromLeft(kSpace).withSizeKeepingCentre(1, area.getHeight());
    }
    layoutSample(sample);
    layoutShape(area);

    // The VOICE tab's tiles, in the panel the zone list leaves.
    const bool voice = voiceShown_ && !voiceArea.isEmpty();
    for (auto* control : std::initializer_list<juce::Component*>{
             &voiceModeChoice_, &voiceModeLabel_, &glideSlider_, &glideLabel_, &orderChoice_,
             &orderLabel_, &cutChoice_, &cutLabel_})
        control->setVisible(voice);
    if (voice) {
        const int voiceTileH = std::min(kMaxTileH, (voiceArea.getHeight() - 2 * kTileGap) / 3);
        placeTile(voiceArea.removeFromTop(voiceTileH), voiceModeLabel_, voiceModeChoice_);
        voiceArea.removeFromTop(kTileGap);
        placeTile(voiceArea.removeFromTop(voiceTileH), orderLabel_, orderChoice_);
        voiceArea.removeFromTop(kTileGap);
        auto last = voiceArea.removeFromTop(voiceTileH);
        placeTile(last.removeFromLeft((last.getWidth() - kTileGap) / 2), glideLabel_, glideSlider_);
        placeTile(last.withTrimmedLeft(kTileGap), cutLabel_, cutChoice_);
    }
}

void SamplerUI::placeTile(juce::Rectangle<int> bounds, juce::Label& label,
                          juce::Component& slider) {
    tiles_.push_back(bounds);
    tileControls_.push_back(&slider);
    auto inner = bounds.reduced(10, 6);
    label.setBounds(inner.removeFromTop(14));
    slider.setBounds(inner);
}

// The waveform under its title and switches, and a frame box per marker beside it. Hidden, @p area
// is empty.
void SamplerUI::layoutSample(juce::Rectangle<int> area) {
    const bool shown = !area.isEmpty();
    loopButton_->setVisible(shown);
    waveformExpandButton_->setVisible(shown && !expanded_);
    for (size_t i = 0; i < frameBoxes_.size(); ++i) {
        frameBoxes_[i].setVisible(shown);
        frameCaptions_[i].setVisible(shown);
    }

    auto frames = area.removeFromRight(shown ? kSectionW : 0);
    area.removeFromRight(kSpace);
    auto titleRow = area.removeFromTop(kTitleH);
    sectionTitles_[0] = titleRow.removeFromLeft(54);
    loopButton_->setBounds(titleRow.removeFromLeft(24).withSizeKeepingCentre(24, 24));
    waveformExpandButton_->setBounds(titleRow.removeFromLeft(24).withSizeKeepingCentre(22, 18));
    waveformExpandButton_->setToggleState(waveformLent(), juce::dontSendNotification);
    area.removeFromTop(4);
    waveArea_ = area;
    layoutSampleStrip();

    frames.removeFromTop(kTitleH);
    for (size_t i = 0; i < frameBoxes_.size(); ++i) {
        auto row = frames.removeFromTop(22);
        frames.removeFromTop(kTileGap);
        frameCaptions_[i].setBounds(row.removeFromLeft(56));
        frameBoxes_[i].setBounds(row);
    }

    // Out in the arrangement, the waveform is the host's to place.
    if (!waveformLent()) {
        waveformPane_.setBounds(waveArea_.withTrimmedTop(sampleStrip_.getHeight()));
        waveformPane_.setVisible(shown);
    }
}

// The tab's envelope, then its columns: a module tab has its own and its envelope's, Amp has one.
void SamplerUI::layoutShape(juce::Rectangle<int> area) {
    const int firstW = view_ == View::Filter ? kFilterW : view_ == View::Pitch ? kSectionW : 0;
    auto columns = area.removeFromRight(firstW + (firstW > 0 ? kSpace : 0) + kSectionW);
    area.removeFromRight(kSpace);
    viewChoice_.setBounds(
        area.removeFromTop(kTitleH).removeFromLeft(180).withSizeKeepingCentre(180, 20));
    area.removeFromTop(4);
    envelopeView_.setBounds(area);

    const int tileH = std::min(kMaxTileH, (columns.getHeight() - kTitleH - 2 * kTileGap) / 3);
    const auto tile = [&](juce::Rectangle<int> column, int col, int row) {
        return juce::Rectangle<int>(column.getX() + col * (kTileW + kTileGap),
                                    column.getY() + row * (tileH + kTileGap), kTileW, tileH);
    };
    // [0] the module's own column, empty on Amp; [1] the envelope's.
    std::array<juce::Rectangle<int>, 2> column;
    column[0] = columns.removeFromLeft(firstW);
    if (firstW > 0)
        columns.removeFromLeft(kSpace);
    column[1] = columns;
    for (size_t i = 0; i < column.size(); ++i)
        sectionTitles_[i + 1] = column[i].removeFromTop(kTitleH);

    const auto placeStages = [&](LinkableTextSlider& attack, LinkableTextSlider& decay,
                                 LinkableTextSlider& sustain, LinkableTextSlider& release) {
        placeTile(tile(column[1], 0, 0), attackLabel_, attack);
        placeTile(tile(column[1], 1, 0), decayLabel_, decay);
        placeTile(tile(column[1], 0, 1), sustainLabel_, sustain);
        placeTile(tile(column[1], 1, 1), releaseLabel_, release);
    };

    switch (view_) {
        case View::Pitch:
            placeTile(tile(column[0], 0, 0), pitchLabel_, pitchSlider_);
            placeTile(tile(column[0], 1, 0), fineLabel_, fineSlider_);
            placeTile(tile(column[0], 0, 1), pitchEnvAmountLabel_, pitchEnvAmountSlider_);
            placeStages(pitchAttackSlider_, pitchDecaySlider_, pitchSustainSlider_,
                        pitchReleaseSlider_);
            break;
        case View::Filter:
            // The type picks the model, so it sits in the title row beside the section's name.
            filterTypeBox_.setBounds(sectionTitles_[1].withTrimmedLeft(70).withSizeKeepingCentre(
                sectionTitles_[1].getWidth() - 70, 20));
            placeTile(tile(column[0], 0, 0).getUnion(tile(column[0], 2, 0)), filterModeLabel_,
                      filterModeChoice_);
            placeTile(tile(column[0], 0, 1), filterCutoffLabel_, filterCutoffSlider_);
            placeTile(tile(column[0], 1, 1), filterResonanceLabel_, filterResonanceSlider_);
            placeTile(tile(column[0], 2, 1), filterPolesLabel_, filterPolesChoice_);
            placeTile(tile(column[0], 0, 2), filterKeyTrackLabel_, filterKeyTrackSlider_);
            placeTile(tile(column[0], 1, 2), filterVelocityLabel_, filterVelocitySlider_);
            placeTile(tile(column[0], 2, 2), filterEnvAmountLabel_, filterEnvAmountSlider_);
            placeStages(filterAttackSlider_, filterDecaySlider_, filterSustainSlider_,
                        filterReleaseSlider_);
            break;
        case View::Amp:
            placeStages(attackSlider_, decaySlider_, sustainSlider_, releaseSlider_);
            placeTile(tile(column[1], 0, 2), levelLabel_, levelSlider_);
            placeTile(tile(column[1], 1, 2), velAmountLabel_, velAmountSlider_);
            break;
    }
}

}  // namespace magda::daw::ui
