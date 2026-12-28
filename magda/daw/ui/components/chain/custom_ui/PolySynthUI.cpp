// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/PolySynthUI.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>

#include "audio/plugins/compiled/MagdaPolySynthCompiledPlugin.hpp"
#include "core/RangesHelpers.hpp"
#include "custom_ui/EnvelopeHelp.hpp"
#include "custom_ui/OscWaveIcons.hpp"
#include "custom_ui/SamplerTiles.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kPanelGap = 8;
constexpr int kPanelPadX = 10;
constexpr int kPanelPadY = 8;
/// Less under the last tiles than over the header: the footer frames them (#3144).
constexpr int kPanelPadBottom = 4;
constexpr int kHeaderH = 22;
constexpr int kTileGap = 6;
constexpr int kCaptionH = 14;
constexpr int kChoiceH = 20;
constexpr int kColumnHeadsH = 12;
constexpr int kCellGap = 3;
constexpr int kMinTileH = 26;
constexpr int kMaxTileH = 46;
constexpr int kDot = 6;
// The panels' widths at the faceplate's 960px with all three shown.
constexpr int kOscPanelW = 358;
constexpr int kFilterPanelW = 339;
constexpr int kEnvelopePanelW = 231;
// In the order of the oscillators' wave values.
constexpr std::array kWaveShapes{osc_wave::Shape::Sine, osc_wave::Shape::Saw,
                                 osc_wave::Shape::Square, osc_wave::Shape::Triangle};

juce::Colour colour(magda::ColourRole role) {
    return ActiveTheme::getColour(role);
}

juce::Font titleFont() {
    return FontManager::getInstance().getMonoFont(10.0f).withExtraKerningFactor(0.12f);
}

juce::Font captionFont() {
    return FontManager::getInstance().getUIFont(10.5f);
}

/// A one-line tile's caption beside its value, as sampler_tiles::layoutCaptioned sets it.
juce::Font oneLineCaptionFont() {
    return FontManager::getInstance().getUIFont(8.5f);
}

// The oscillator rows' tiles, which take the compact sizes.
std::vector<int> compactSlots() {
    std::vector<int> slots;
    for (int osc = 0; osc < 4; ++osc)
        for (int p = 1; p < 4; ++p)
            slots.push_back(osc * 4 + p);
    return slots;
}

// The SVF's Q (0.5 + 9.5 r) as the curve view's resonance (Q = 0.5 * 80^r).
float curveResonance(float resonance) {
    return std::log(1.0f + 19.0f * resonance) / std::log(80.0f);
}

juce::String oscPrefix(int osc) {
    return "0" + juce::String(osc + 1) + " ";
}

// A tab title with its on/off dot in front, at the start of @p row.
juce::Rectangle<int> takeTab(juce::Rectangle<int>& row, const juce::String& title, bool withDot) {
    const int textW = juce::GlyphArrangement::getStringWidthInt(titleFont(), title);
    auto tab = row.removeFromLeft((withDot ? kDot + 6 : 0) + textW);
    row.removeFromLeft(18);
    return tab;
}
}  // namespace

PolySynthUI::PolySynthUI() {
    std::array<juce::String, kNumParams> captions;
    for (int osc = 0; osc < kNumOscillators; ++osc) {
        const auto base = static_cast<size_t>(osc * kOscSlotCount);
        captions[base + 1] = oscPrefix(osc) + "Lvl";
        captions[base + 2] = oscPrefix(osc) + "Crs";
        captions[base + 3] = oscPrefix(osc) + "Fine";
    }
    for (const auto& f : kFilterSlots) {
        captions[static_cast<size_t>(f.cutoff)] = "Cutoff";
        captions[static_cast<size_t>(f.resonance)] = "Reso";
        captions[static_cast<size_t>(f.envAmt)] = "Env Amt";
        captions[static_cast<size_t>(f.drive)] = "Drive";
    }
    for (int base : {kFilterAttackSlot, kAmpAttackSlot}) {
        captions[static_cast<size_t>(base)] = "Attack";
        captions[static_cast<size_t>(base + 1)] = "Decay";
        captions[static_cast<size_t>(base + 2)] = "Sustain";
        captions[static_cast<size_t>(base + 3)] = "Release";
    }
    captions[kGlideSlot] = "Glide";
    captions[kBendRangeSlot] = "Bend";
    captions[kVelAmpSlot] = "Vel>Amp";
    captions[kVelFilterSlot] = "Vel>Cut";
    captions[kOutputGainSlot] = "Output";
    captions[kFilterBlendSlot] = "Blend";
    captions[kUnisonDetuneSlot] = "Detune";
    captions[kUnisonSpreadSlot] = "Spread";

    for (int i = 0; i < kNumParams; ++i) {
        auto& c = controls_[static_cast<size_t>(i)];

        c.label = std::make_unique<juce::Label>();
        c.label->setText(captions[static_cast<size_t>(i)], juce::dontSendNotification);
        c.label->setBorderSize({});
        c.label->setJustificationType(juce::Justification::centredLeft);
        c.label->setInterceptsMouseClicks(false, false);
        addChildComponent(*c.label);

        c.slider = std::make_unique<LinkableTextSlider>();
        c.slider->setParamIndex(i);
        c.slider->onValueChanged = [this, i](double v) {
            if (onParameterChanged)
                onParameterChanged(i, static_cast<float>(v));
            syncGraphFromParam(i, static_cast<float>(v));
            syncChoiceFromParam(i, static_cast<float>(v));
        };
        // Shown only once placed in a tile; choices, toggles and combos keep theirs hidden.
        addChildComponent(*c.slider);
    }

    // Dragging an envelope handle writes the plugin value AND keeps the matching
    // value box in sync, so the boxes stay authoritative for linking/automation.
    auto wireGraph = [this](AdsrGraph& graph) {
        graph.onStageChanged = [this](int paramIndex, float value) {
            if (onParameterChanged)
                onParameterChanged(paramIndex, value);
            if (paramIndex >= 0 && paramIndex < kNumParams)
                controls_[static_cast<size_t>(paramIndex)].slider->setValue(
                    value, juce::dontSendNotification);
        };
    };
    ampGraph_ = std::make_unique<AdsrGraph>();
    filterGraph_ = std::make_unique<AdsrGraph>();
    wireGraph(*ampGraph_);
    wireGraph(*filterGraph_);
    addChildComponent(*ampGraph_);
    addChildComponent(*filterGraph_);

    filterCurve_ = std::make_unique<CompiledFilterCurveView>("magda_polysynth");
    addAndMakeVisible(*filterCurve_);

    for (size_t wave = 0; wave < kWaveShapes.size(); ++wave)
        waveIcons_[wave] = osc_wave::loadIcon(kWaveShapes[wave]);

    routingChoice_.setOptions({"Serial", "Parallel"});
    routingChoice_.onChange = [this](int index) { setChoiceSlot(kFilterRoutingSlot, index); };
    typeChoice_.setOptions({"LP", "HP", "BP", "Notch"});  // drawn as their responses
    typeChoice_.onChange = [this](int index) {
        setChoiceSlot(kFilterSlots[static_cast<size_t>(selectedFilter_)].type, index);
    };
    polesChoice_.setOptions({"2", "4", "6"});
    polesChoice_.onChange = [this](int index) {
        setChoiceSlot(kFilterSlots[static_cast<size_t>(selectedFilter_)].poles, index);
    };
    voicesChoice_.setOptions({"1", "2", "4", "8"});
    voicesChoice_.onChange = [this](int index) { setChoiceSlot(kUnisonVoicesSlot, index); };
    voiceModeChoice_.setOptions({"Poly", "Mono", "Legato"});
    voiceModeChoice_.onChange = [this](int index) { setChoiceSlot(kVoiceModeSlot, index); };
    for (auto* choice :
         {&routingChoice_, &typeChoice_, &polesChoice_, &voicesChoice_, &voiceModeChoice_})
        addAndMakeVisible(*choice);

    setHelpTexts();
    styleControls();
    refreshOscRows();
    refreshOscPanel();
    refreshFilterPanel();
    refreshEnvelopePanel();
}

PolySynthUI::~PolySynthUI() {
    stopTimer();
}

void PolySynthUI::setHelpTexts() {
    const auto help = [this](int slot, const juce::String& text) {
        controls_[static_cast<size_t>(slot)].slider->setTooltip(text);
    };
    for (int osc = 0; osc < kNumOscillators; ++osc) {
        const int base = osc * kOscSlotCount;
        help(base + 1, "Level: how loud the oscillator is");
        help(base + 2, "Coarse: shifts the oscillator's pitch, in semitones");
        help(base + 3, "Fine: shifts the oscillator's pitch, in cents. 100 cents is one semitone");
    }
    for (const auto& slots : kFilterSlots) {
        help(slots.cutoff, "Cutoff: the frequency where the filter acts");
        help(slots.resonance, "Resonance: boosts the frequencies around the cutoff");
        help(slots.envAmt,
             "Envelope amount: how far the filter envelope moves the cutoff, in octaves. "
             "Negative values move it down");
        help(slots.drive, "Drive: adds distortion before the filter");
    }
    help(kFilterBlendSlot, "Blend: the mix of the two filters when the routing is Parallel. "
                           "0 is Filter 1 only, 1 is Filter 2 only");
    for (int stage = 0; stage < AdsrGraph::kNumStages; ++stage) {
        help(kAmpAttackSlot + stage, envelope_help::stage(stage, "amp envelope"));
        help(kFilterAttackSlot + stage, envelope_help::stage(stage, "filter envelope"));
    }
    help(kUnisonDetuneSlot,
         "Detune: how far apart the voices are in pitch. Needs more than one voice");
    help(kUnisonSpreadSlot,
         "Spread: how far apart the voices are in stereo. Needs more than one voice");
    help(kGlideSlot,
         "Glide: the time the pitch takes to slide to a new note, in Mono and Legato modes");
    help(kBendRangeSlot, "Bend: how far the pitch wheel moves the pitch, in semitones");
    help(kVelAmpSlot, "Velocity to amp: how much the note velocity changes the level");
    help(kVelFilterSlot, "Velocity to cutoff: how much harder notes raise the cutoff");
    help(kOutputGainSlot, "Output: the output level of the synth");

    routingChoice_.setHelp({},
                           {"Serial: Filter 1 feeds Filter 2",
                            "Parallel: both filters receive the oscillators. Blend mixes them"});
    typeChoice_.setHelp({}, {"Low-pass: keeps the frequencies below the cutoff",
                             "High-pass: keeps the frequencies above the cutoff",
                             "Band-pass: keeps the frequencies around the cutoff",
                             "Notch: removes the frequencies around the cutoff"});
    polesChoice_.setHelp("Poles: how steeply the filter cuts. More poles make a steeper cut");
    voicesChoice_.setHelp("Voices: how many copies of each note play together");
    voiceModeChoice_.setHelp(
        {}, {"Poly: plays several notes at the same time",
             "Mono: plays one note at a time. Each note restarts the envelopes",
             "Legato: plays one note at a time. Notes that overlap do not restart the envelopes"});
}

juce::String PolySynthUI::getTooltip() {
    const auto mouse = getMouseXYRelative();
    for (size_t i = 0; i < waveTiles_.size() && showsOsc(); ++i) {
        const auto name = "oscillator " + juce::String(static_cast<int>(i) + 1);
        if (enableDots_[i].contains(mouse))
            return "Click to turn " + name + " on or off";
        if (waveTiles_[i].contains(mouse))
            return "Wave: click to choose the waveform of " + name;
        if (resetTiles_[i].contains(mouse))
            return "Reset: click to restart the waveform of " + name +
                   " on each note. Every note then starts the same way";
    }
    for (size_t i = 0; i < filterTabs_.size(); ++i) {
        const auto name = "Filter " + juce::String(static_cast<int>(i) + 1);
        if (filterDots_[i].contains(mouse))
            return "Click to turn " + name + " on or off. When it is off, the sound passes through";
        if (filterTabs_[i].contains(mouse))
            return "Show the controls of " + name;
    }
    if (oscTabs_[0].contains(mouse))
        return "Osc: show the four oscillators";
    if (oscTabs_[1].contains(mouse))
        return "Voice: show the voice mode, the voices and the output";
    if (envelopeTabs_[0].contains(mouse))
        return "Amp envelope: show how the level changes during a note";
    if (envelopeTabs_[1].contains(mouse))
        return "Filter envelope: show how the cutoff of both filters changes during a note";
    if (polesChoice_.isVisible() && polesCaption_.contains(mouse))
        return polesChoice_.getTooltip();
    if (voicesChoice_.isVisible() && voicesTile_.contains(mouse))
        return voicesChoice_.getTooltip();
    if (filterCurve_->isVisible() && filterCurve_->getBounds().contains(mouse))
        return "Filter curve: the level of each frequency after the selected filter";
    // A tile's caption lets the mouse through, so the tile answers for its value.
    for (const auto& control : controls_)
        if (control.slider->isVisible() && control.tile.contains(mouse))
            return control.slider->getTooltip();
    return {};
}

void PolySynthUI::styleControls() {
    for (int i = 0; i < kNumParams; ++i) {
        auto& c = controls_[static_cast<size_t>(i)];
        c.label->setFont(captionFont());
        c.label->setColour(juce::Label::textColourId, colour(ActiveTheme::DEVICE_DIM));
        sampler_tiles::styleValue(*c.slider);
    }
    // The oscillator rows' tiles are narrow: the v1 text cell's sizes fit "-60.0 dB".
    for (int slot : compactSlots())
        controls_[static_cast<size_t>(slot)].slider->setFont(
            FontManager::getInstance().getUIFontMedium(13.5f));
    filterCurve_->setCurveColour(colour(ActiveTheme::DEVICE_BLUE));
    for (auto* graph : {ampGraph_.get(), filterGraph_.get()})
        graph->setColours(colour(ActiveTheme::DEVICE_GRAPH_BG), colour(ActiveTheme::DEVICE_BLUE));
}

void PolySynthUI::setLivePlugin(magda::daw::audio::compiled::MagdaPolySynthCompiledPlugin* plugin) {
    if (livePlugin_ == plugin)
        return;

    livePlugin_ = plugin;
    liveCurve_.reset();
    liveCurveRefreshPending_ = plugin != nullptr;
    if (livePlugin_ != nullptr) {
        timerCallback();
        startTimerHz(60);
    } else {
        stopTimer();
        pushFilterCurve();
    }
}

void PolySynthUI::setChoiceSlot(int slot, int value) {
    controls_[static_cast<size_t>(slot)].slider->setValue(value, juce::dontSendNotification);
    if (onParameterChanged)
        onParameterChanged(slot, static_cast<float>(value));
    syncChoiceFromParam(slot, static_cast<float>(value));
}

void PolySynthUI::refreshOscRows() {
    for (int osc = 0; osc < kNumOscillators; ++osc) {
        const auto waveSlot = static_cast<size_t>(osc * kOscSlotCount);
        oscWave_[static_cast<size_t>(osc)] = juce::jlimit(
            0, 3, static_cast<int>(std::round(controls_[waveSlot].slider->getValue())));

        // A disabled oscillator's row greys out; its dot stays live to turn it back on.
        const bool on = oscEnabled_[static_cast<size_t>(osc)];
        const float alpha = on ? 1.0f : 0.35f;
        for (int p = 1; p < kOscSlotCount; ++p) {
            auto& c = controls_[waveSlot + static_cast<size_t>(p)];
            c.slider->setEnabled(on);
            c.slider->setAlpha(alpha);
            c.label->setAlpha(alpha);
        }
    }
    repaint();
}

void PolySynthUI::refreshOscPanel() {
    for (int osc = 0; osc < kNumOscillators; ++osc) {
        for (int p = 1; p < kOscSlotCount; ++p) {
            auto& c = controls_[static_cast<size_t>(osc * kOscSlotCount + p)];
            c.slider->setVisible(showsOsc() && !c.tile.isEmpty());
            c.label->setVisible(false);
        }
    }
    for (int slot : {kUnisonDetuneSlot, kUnisonSpreadSlot, kGlideSlot, kBendRangeSlot,
                     kOutputGainSlot, kVelAmpSlot, kVelFilterSlot}) {
        auto& c = controls_[static_cast<size_t>(slot)];
        c.slider->setVisible(showsVoice() && !c.tile.isEmpty());
        c.label->setVisible(showsVoice() && !c.tile.isEmpty());
    }
    voicesChoice_.setVisible(showsVoice());
    voiceModeChoice_.setVisible(showsVoice());
    voiceModeChoice_.setSelectedIndex(
        juce::roundToInt(controls_[kVoiceModeSlot].slider->getValue()));

    // Detune and spread act once there is more than one voice.
    const int voices = juce::roundToInt(controls_[kUnisonVoicesSlot].slider->getValue());
    voicesChoice_.setSelectedIndex(voices);
    const float alpha = voices > 0 ? 1.0f : 0.4f;
    for (int slot : {kUnisonDetuneSlot, kUnisonSpreadSlot}) {
        controls_[static_cast<size_t>(slot)].slider->setAlpha(alpha);
        controls_[static_cast<size_t>(slot)].label->setAlpha(alpha);
    }
    repaint();
}

void PolySynthUI::refreshFilterPanel() {
    const auto& state = filterState_[static_cast<size_t>(selectedFilter_)];
    const bool enabled = filterEnabled_[static_cast<size_t>(selectedFilter_)];
    typeChoice_.setSelectedIndex(state.type);
    polesChoice_.setSelectedIndex(state.poles);
    routingChoice_.setSelectedIndex(filterRouting_);

    const float alpha = enabled ? 1.0f : 0.4f;
    for (juce::Component* c :
         {static_cast<juce::Component*>(&typeChoice_), static_cast<juce::Component*>(&polesChoice_),
          static_cast<juce::Component*>(filterCurve_.get())})
        c->setAlpha(alpha);
    for (int f = 0; f < kNumFilters; ++f) {
        const auto& slots = kFilterSlots[static_cast<size_t>(f)];
        for (int slot : {slots.cutoff, slots.resonance, slots.envAmt, slots.drive}) {
            auto& c = controls_[static_cast<size_t>(slot)];
            const bool shown = filterShown_ && f == selectedFilter_ && !c.tile.isEmpty();
            c.slider->setVisible(shown);
            c.label->setVisible(shown);
            c.slider->setAlpha(alpha);
            c.label->setAlpha(alpha);
        }
    }
    for (juce::Component* c :
         {static_cast<juce::Component*>(&typeChoice_), static_cast<juce::Component*>(&polesChoice_),
          static_cast<juce::Component*>(&routingChoice_),
          static_cast<juce::Component*>(filterCurve_.get()),
          static_cast<juce::Component*>(controls_[kFilterBlendSlot].slider.get()),
          static_cast<juce::Component*>(controls_[kFilterBlendSlot].label.get())})
        c->setVisible(filterShown_);
    // Blend mixes the two only in parallel.
    const float blendAlpha = filterRouting_ == 1 ? 1.0f : 0.4f;
    controls_[kFilterBlendSlot].slider->setAlpha(blendAlpha);
    controls_[kFilterBlendSlot].label->setAlpha(blendAlpha);

    liveCurve_.reset();
    if (livePlugin_ != nullptr)
        liveCurveRefreshPending_ = true;
    else
        pushFilterCurve();
    repaint();
}

void PolySynthUI::refreshEnvelopePanel() {
    ampGraph_->setVisible(envelopeShown_ && !showFilterEnvelope_);
    filterGraph_->setVisible(envelopeShown_ && showFilterEnvelope_);
    for (int stage = 0; stage < AdsrGraph::kNumStages; ++stage) {
        for (auto [base, shown] : {std::pair{kAmpAttackSlot, !showFilterEnvelope_},
                                   std::pair{kFilterAttackSlot, showFilterEnvelope_}}) {
            auto& c = controls_[static_cast<size_t>(base + stage)];
            c.slider->setVisible(envelopeShown_ && shown && !c.tile.isEmpty());
            c.label->setVisible(envelopeShown_ && shown && !c.tile.isEmpty());
        }
    }
    repaint();
}

void PolySynthUI::pushFilterCurve() {
    pushFilterCurve(filterState_[static_cast<size_t>(selectedFilter_)]);
}

void PolySynthUI::pushFilterCurve(const CurveState& state) {
    if (!filterCurve_)
        return;
    // Synth filter Type order (0=LP 1=HP 2=BP 3=Notch) -> the curve view's order
    // (0=LP 1=BP 2=HP 3=Notch).
    static constexpr int kTypeToViewMode[4] = {0, 2, 1, 3};
    const int mode = kTypeToViewMode[juce::jlimit(0, 3, state.type)];
    // Engine 0 = SVF (the synth's only filter family).
    filterCurve_->setRawState(0, mode, state.cutoffHz, curveResonance(state.resonance), state.drive,
                              state.poles + 1);
}

void PolySynthUI::timerCallback() {
    if (livePlugin_ == nullptr)
        return;

    const auto readDisplayValue = [this](int slot, float fallback) {
        if (auto parameter = livePlugin_->getSlotParameter(slot)) {
            return livePlugin_->nativeValueToDisplayValue(slot, parameter.currentValue());
        }
        return fallback;
    };

    const auto& slots = kFilterSlots[static_cast<size_t>(selectedFilter_)];
    const auto& base = filterState_[static_cast<size_t>(selectedFilter_)];
    CurveState live;
    live.type =
        static_cast<int>(std::round(readDisplayValue(slots.type, static_cast<float>(base.type))));
    live.cutoffHz = readDisplayValue(slots.cutoff, base.cutoffHz);
    live.resonance = readDisplayValue(slots.resonance, base.resonance);
    live.drive = readDisplayValue(slots.drive, base.drive);
    live.poles =
        static_cast<int>(std::round(readDisplayValue(slots.poles, static_cast<float>(base.poles))));

    if (live == liveCurve_ && !liveCurveRefreshPending_)
        return;
    liveCurve_ = live;
    liveCurveRefreshPending_ = false;
    pushFilterCurve(live);
}

void PolySynthUI::syncChoiceFromParam(int paramIndex, float value) {
    const int choice = static_cast<int>(std::round(value));
    if (paramIndex == kFilterRoutingSlot) {
        filterRouting_ = choice;
        refreshFilterPanel();
        return;
    }
    if (paramIndex == kUnisonVoicesSlot || paramIndex == kVoiceModeSlot) {
        refreshOscPanel();
        return;
    }
    if (paramIndex < kNumOscillators * kOscSlotCount && paramIndex % kOscSlotCount == 0) {
        refreshOscRows();
        return;
    }
    if (paramIndex >= kOscResetBaseSlot && paramIndex < kOscResetBaseSlot + kNumOscillators) {
        oscReset_[static_cast<size_t>(paramIndex - kOscResetBaseSlot)] = choice != 0;
        repaint();
        return;
    }
    if (paramIndex >= kOscEnableBaseSlot && paramIndex < kOscEnableBaseSlot + kNumOscillators) {
        oscEnabled_[static_cast<size_t>(paramIndex - kOscEnableBaseSlot)] = choice != 0;
        refreshOscRows();
        return;
    }
    for (int f = 0; f < kNumFilters; ++f) {
        const auto& slots = kFilterSlots[static_cast<size_t>(f)];
        auto& state = filterState_[static_cast<size_t>(f)];
        if (paramIndex == slots.type)
            state.type = choice;
        else if (paramIndex == slots.cutoff)
            state.cutoffHz = value;
        else if (paramIndex == slots.resonance)
            state.resonance = value;
        else if (paramIndex == slots.drive)
            state.drive = value;
        else if (paramIndex == slots.poles)
            state.poles = choice;
        else if (paramIndex == slots.enable)
            filterEnabled_[static_cast<size_t>(f)] = choice != 0;
        else
            continue;
        if (f == selectedFilter_ || paramIndex == slots.enable)
            refreshFilterPanel();
        return;
    }
}

void PolySynthUI::syncGraphFromParam(int paramIndex, float value) {
    if (paramIndex >= kAmpAttackSlot && paramIndex < kAmpAttackSlot + AdsrGraph::kNumStages)
        ampGraph_->setStageValue(static_cast<AdsrGraph::Stage>(paramIndex - kAmpAttackSlot), value);
    else if (paramIndex >= kFilterAttackSlot &&
             paramIndex < kFilterAttackSlot + AdsrGraph::kNumStages)
        filterGraph_->setStageValue(static_cast<AdsrGraph::Stage>(paramIndex - kFilterAttackSlot),
                                    value);
}

void PolySynthUI::updateFromParameters(const std::vector<magda::ParameterInfo>& params) {
    for (const auto& info : params) {
        if (info.paramIndex < 0 || info.paramIndex >= kNumParams)
            continue;
        const int idx = info.paramIndex;
        auto& c = controls_[static_cast<size_t>(idx)];
        c.slider->setParameterInfo(info);
        // Drop the unit suffix on the osc coarse (st) / fine (cents) boxes so it
        // does not clip in the narrow cells; the caption already names them.
        if (idx < kNumOscillators * kOscSlotCount) {
            const int col = idx % kOscSlotCount;
            if (col == 2 || col == 3)
                c.slider->setValueFormatter(
                    [](double v) { return juce::String(juce::roundToInt(v)); });
        }
        c.slider->setValue(info.currentValue, juce::dontSendNotification);

        syncGraphFromParam(idx, info.currentValue);
        syncChoiceFromParam(idx, info.currentValue);

        // Mirror the ADSR slots into their envelope graphs (carries the range too).
        if (idx >= kAmpAttackSlot && idx < kAmpAttackSlot + AdsrGraph::kNumStages)
            ampGraph_->setStage(static_cast<AdsrGraph::Stage>(idx - kAmpAttackSlot), idx, info,
                                info.currentValue);
        else if (idx >= kFilterAttackSlot && idx < kFilterAttackSlot + AdsrGraph::kNumStages)
            filterGraph_->setStage(static_cast<AdsrGraph::Stage>(idx - kFilterAttackSlot), idx,
                                   info, info.currentValue);
    }
}

std::vector<LinkableTextSlider*> PolySynthUI::getLinkableSliders() {
    const auto sliderOf = [](const auto& control) { return control.slider.get(); };

    return controls_ | std::views::transform(sliderOf) | toStd<std::vector<LinkableTextSlider*>>();
}

// =============================================================================
// Layout
// =============================================================================

void PolySynthUI::placeTile(int slot, juce::Rectangle<int> bounds) {
    auto& c = controls_[static_cast<size_t>(slot)];
    c.tile = bounds;
    // An oscillator's tiles carry the value alone; the header row names their columns (#3201).
    if (std::ranges::contains(compactSlots(), slot)) {
        c.slider->setBounds(bounds.reduced(7, 3));
        c.slider->setFont(FontManager::getInstance().getUIFontMedium(13.5f));
        c.slider->getSlider().setJustification(juce::Justification::centredLeft);
        c.label->setVisible(false);
        c.slider->setVisible(true);
        return;
    }
    sampler_tiles::layoutCaptioned(*c.label, *c.slider, bounds.reduced(9, 4), captionFont(), 15.0f);
    c.label->setVisible(true);
    c.slider->setVisible(true);
}

void PolySynthUI::placeTiles(juce::Rectangle<int> area, const std::vector<int>& slots, int cols) {
    const int n = static_cast<int>(slots.size());
    const int rows = (n + cols - 1) / cols;
    const int tileW = (area.getWidth() - (cols - 1) * kTileGap) / cols;
    const int tileH = (area.getHeight() - (rows - 1) * kTileGap) / rows;
    for (int i = 0; i < n; ++i)
        placeTile(slots[static_cast<size_t>(i)],
                  {area.getX() + (i % cols) * (tileW + kTileGap),
                   area.getY() + (i / cols) * (tileH + kTileGap), tileW, tileH});
}

void PolySynthUI::layoutOscPanel() {
    auto a =
        oscPanel_.reduced(kPanelPadX, kPanelPadY).withTrimmedBottom(kPanelPadBottom - kPanelPadY);
    auto header = a.removeFromTop(kHeaderH);
    oscTabs_[0] = takeTab(header, "OSC", false);
    oscTabs_[1] = takeTab(header, "VOICE", false);
    a.removeFromTop(kTileGap);
    const auto headRow = a.removeFromTop(kColumnHeadsH);
    a.removeFromTop(kCellGap);

    // OSC: a row per oscillator, Wave | Level | Coarse | Fine | Reset, as the mock's columns,
    // under the columns' names.
    static constexpr float kColumns[] = {0.28f, 0.22f, 0.16f, 0.17f};
    const int rowH = juce::jmin(kMaxTileH + 8, (a.getHeight() - 3 * kTileGap) / kNumOscillators);
    const int usableW = a.getWidth() - 4 * kTileGap;
    const auto columnsOf = [&](juce::Rectangle<int> row) {
        std::array<juce::Rectangle<int>, kOscSlotCount + 1> columns;
        for (size_t col = 0; col < kOscSlotCount; ++col) {
            columns[col] = row.removeFromLeft(juce::roundToInt(usableW * kColumns[col]));
            row.removeFromLeft(kTileGap);
        }
        columns[kOscSlotCount] = row;
        return columns;
    };
    const auto heads = columnsOf(headRow);
    for (size_t col = 1; col < heads.size(); ++col)
        oscColumnHeads_[col - 1] = heads[col].withTrimmedLeft(7);
    for (int osc = 0; osc < kNumOscillators; ++osc) {
        const auto columns = columnsOf(a.removeFromTop(rowH));
        a.removeFromTop(kTileGap);
        const auto i = static_cast<size_t>(osc);
        waveTiles_[i] = columns[0];
        auto waveInner = waveTiles_[i].reduced(7, 3);
        enableDots_[i] = waveInner.removeFromLeft(kDot).withSizeKeepingCentre(kDot + 6, kDot + 6);
        waveIconAreas_[i] = waveInner.withTrimmedLeft(2);
        for (int p = 1; p < kOscSlotCount; ++p)
            placeTile(osc * kOscSlotCount + p, columns[static_cast<size_t>(p)]);
        resetTiles_[i] = columns[kOscSlotCount];
    }
}

void PolySynthUI::showWaveMenu(int osc) {
    osc_wave::showMenu(*this, waveIconAreas_[static_cast<size_t>(osc)],
                       {kWaveShapes.begin(), kWaveShapes.end()}, oscWave_[static_cast<size_t>(osc)],
                       [safe = juce::Component::SafePointer(this), osc](int wave) {
                           if (safe != nullptr)
                               safe->setChoiceSlot(osc * kOscSlotCount, wave);
                       });
}

void PolySynthUI::layoutFilterPanel() {
    auto a = filterPanel_.reduced(kPanelPadX, kPanelPadY)
                 .withTrimmedBottom(kPanelPadBottom - kPanelPadY);

    // Tabs on the left, the shared routing and blend on the right.
    auto header = a.removeFromTop(kHeaderH);
    for (int f = 0; f < kNumFilters; ++f) {
        filterTabs_[static_cast<size_t>(f)] =
            takeTab(header, "FILTER " + juce::String(f + 1), true);
        filterDots_[static_cast<size_t>(f)] =
            filterTabs_[static_cast<size_t>(f)].withWidth(kDot).withSizeKeepingCentre(kDot + 6,
                                                                                      kDot + 6);
    }
    routingChoice_.setBounds(header.removeFromRight(routingChoice_.getPreferredWidth()));
    a.removeFromTop(kTileGap);

    auto choiceRow = a.removeFromTop(kHeaderH);
    typeChoice_.setBounds(choiceRow.removeFromLeft(typeChoice_.getPreferredWidth()));
    polesChoice_.setBounds(choiceRow.removeFromRight(polesChoice_.getPreferredWidth()));
    polesCaption_ = choiceRow.removeFromRight(46);
    a.removeFromTop(kTileGap);

    // The curve beside the tiles, as tall as they are (#3201). Both filters' tiles share the 2x2
    // grid; only the selected tab's show.
    filterCurve_->setBounds(a.removeFromRight(a.getWidth() * 2 / 5));
    a.removeFromRight(kTileGap);
    auto grid = a;
    // Blend mixes the two filters, so it stands beside either tab's grid.
    placeTile(kFilterBlendSlot, grid.removeFromRight(grid.getWidth() / 4));
    grid.removeFromRight(kTileGap);
    for (const auto& f : kFilterSlots)
        placeTiles(grid, {f.cutoff, f.resonance, f.envAmt, f.drive}, 2);
}

void PolySynthUI::layoutEnvelopePanel() {
    auto a = envelopePanel_.reduced(kPanelPadX, kPanelPadY)
                 .withTrimmedBottom(kPanelPadBottom - kPanelPadY);
    auto header = a.removeFromTop(kHeaderH);
    envelopeTabs_[0] = takeTab(header, "AMP ENV", false);
    envelopeTabs_[1] = takeTab(header, "FILTER ENV", false);
    a.removeFromTop(kTileGap);

    // Short one-line tiles, so the graph keeps most of the height (#3201).
    const int tileH = juce::jlimit(20, kMaxTileH, a.getHeight() / 6);
    auto grid = a.removeFromBottom(2 * tileH + kTileGap);
    a.removeFromBottom(kTileGap);
    ampGraph_->setBounds(a);
    filterGraph_->setBounds(a);
    for (int base : {kAmpAttackSlot, kFilterAttackSlot})
        placeTiles(grid, {base, base + 1, base + 2, base + 3}, 2);
}

// VOICE: Poly / Mono / Legato across the top, then a line each of one-line tiles: Voices and
// Output, the unison detune and spread with glide, and bend with the velocity amounts.
void PolySynthUI::layoutVoicePanel() {
    auto a =
        oscPanel_.reduced(kPanelPadX, kPanelPadY).withTrimmedBottom(kPanelPadBottom - kPanelPadY);
    a.removeFromTop(kHeaderH + kTileGap);
    const int tileH = juce::jlimit(kMinTileH, kMaxTileH, (a.getHeight() - 3 * kTileGap) / 4);
    const int tileW = (a.getWidth() - 2 * kTileGap) / 3;

    // The modes name themselves, so the row is the buttons alone.
    const auto modeRow = a.removeFromTop(tileH);
    voiceModeChoice_.setBounds(
        modeRow.withSizeKeepingCentre(modeRow.getWidth(), juce::jmin(tileH, kChoiceH)));
    a.removeFromTop(kTileGap);

    auto voicesRow = a.removeFromTop(tileH);
    a.removeFromTop(kTileGap);
    placeTile(kOutputGainSlot, voicesRow.removeFromRight(tileW));
    voicesRow.removeFromRight(kTileGap);
    voicesTile_ = voicesRow;
    // The caption over the buttons when the tile has room, beside them when not, as the value
    // tiles do.
    auto inner = voicesTile_.reduced(9, 4);
    voicesCaptionOnTop_ = inner.getHeight() - kCaptionH >= kChoiceH;
    if (voicesCaptionOnTop_) {
        voicesCaption_ = inner.removeFromTop(kCaptionH);
    } else {
        voicesCaption_ = inner.removeFromLeft(
            juce::GlyphArrangement::getStringWidthInt(oneLineCaptionFont(), "Voices") + 6);
    }
    const int choiceW = juce::jmin(inner.getWidth(), voicesChoice_.getPreferredWidth());
    const int choiceH = juce::jmin(inner.getHeight(), kChoiceH);
    voicesChoice_.setBounds(
        voicesCaptionOnTop_
            ? inner.withSizeKeepingCentre(choiceW, choiceH)
            : inner.removeFromRight(choiceW).withSizeKeepingCentre(choiceW, choiceH));

    placeTiles(a.removeFromTop(2 * tileH + kTileGap),
               {kUnisonDetuneSlot, kUnisonSpreadSlot, kGlideSlot, kBendRangeSlot, kVelAmpSlot,
                kVelFilterSlot},
               3);
}

void PolySynthUI::setPanelsShown(bool oscShown, bool filterShown, bool envelopeShown) {
    if (oscShown == oscShown_ && filterShown == filterShown_ && envelopeShown == envelopeShown_)
        return;
    oscShown_ = oscShown;
    filterShown_ = filterShown;
    envelopeShown_ = envelopeShown;
    resized();
}

int PolySynthUI::preferredWidth() const {
    const int panels = (oscShown_ ? kOscPanelW + kPanelGap : 0) +
                       (filterShown_ ? kFilterPanelW + kPanelGap : 0) +
                       (envelopeShown_ ? kEnvelopePanelW + kPanelGap : 0);
    return juce::jmax(sampler_tiles::kMinFaceplateWidth,
                      sampler_tiles::kSlotFrame + kPanelGap + panels);
}

void PolySynthUI::resized() {
    // Padded at the sides only: the header and the voice-mode footer already frame the panels.
    auto b = getLocalBounds().reduced(kPanelGap, 0);
    oscPanel_ = filterPanel_ = envelopePanel_ = polesCaption_ = {};
    oscTabs_ = filterTabs_ = filterDots_ = envelopeTabs_ = {};
    // The last panel shown takes what is left.
    const auto takePanel = [&b](int width, bool last) {
        const auto panel = last ? b : b.removeFromLeft(width);
        b.removeFromLeft(kPanelGap);
        return panel;
    };
    if (oscShown_)
        oscPanel_ = takePanel(kOscPanelW, !filterShown_ && !envelopeShown_);
    if (filterShown_)
        filterPanel_ = takePanel(kFilterPanelW, !envelopeShown_);
    if (envelopeShown_)
        envelopePanel_ = b;

    if (oscShown_) {
        layoutOscPanel();
        layoutVoicePanel();
    }
    if (filterShown_)
        layoutFilterPanel();
    if (envelopeShown_)
        layoutEnvelopePanel();
    // Placing tiles shows every one; the tabs then hide the unselected ones.
    refreshOscPanel();
    refreshFilterPanel();
    refreshEnvelopePanel();
}

// =============================================================================
// Interaction and paint
// =============================================================================

void PolySynthUI::mouseDown(const juce::MouseEvent& e) {
    const auto p = e.getPosition();
    for (int osc = 0; osc < kNumOscillators && showsOsc(); ++osc) {
        const auto i = static_cast<size_t>(osc);
        if (enableDots_[i].contains(p))
            return setChoiceSlot(kOscEnableBaseSlot + osc, oscEnabled_[i] ? 0 : 1);
        if (waveIconAreas_[i].contains(p) && oscEnabled_[i])
            return showWaveMenu(osc);
        if (resetTiles_[i].contains(p) && oscEnabled_[i])
            return setChoiceSlot(kOscResetBaseSlot + osc, oscReset_[i] ? 0 : 1);
    }
    for (int f = 0; f < kNumFilters; ++f) {
        const auto i = static_cast<size_t>(f);
        if (filterDots_[i].contains(p))
            return setChoiceSlot(kFilterSlots[i].enable, filterEnabled_[i] ? 0 : 1);
        if (filterTabs_[i].contains(p) && f != selectedFilter_) {
            selectedFilter_ = f;
            return refreshFilterPanel();
        }
    }
    for (int tab = 0; tab < 2; ++tab)
        if (oscTabs_[static_cast<size_t>(tab)].contains(p) && (tab == 1) != showVoiceTab_) {
            showVoiceTab_ = tab == 1;
            return refreshOscPanel();
        }
    for (int tab = 0; tab < 2; ++tab)
        if (envelopeTabs_[static_cast<size_t>(tab)].contains(p) &&
            (tab == 1) != showFilterEnvelope_) {
            showFilterEnvelope_ = tab == 1;
            return refreshEnvelopePanel();
        }
}

void PolySynthUI::lookAndFeelChanged() {
    styleControls();
    repaint();
}

void PolySynthUI::paint(juce::Graphics& g) {
    g.fillAll(colour(ActiveTheme::DEVICE_BG));

    for (const auto& panel : {oscPanel_, filterPanel_, envelopePanel_}) {
        if (panel.isEmpty())
            continue;
        g.setColour(colour(ActiveTheme::DEVICE_PANEL));
        g.fillRoundedRectangle(panel.toFloat(), 6.0f);
        g.setColour(colour(ActiveTheme::DEVICE_LINE));
        g.drawRoundedRectangle(panel.toFloat().reduced(0.5f), 6.0f, 1.0f);
    }

    const auto field = [&g](juce::Rectangle<int> tile, float alpha) {
        if (tile.isEmpty())
            return;
        g.beginTransparencyLayer(alpha);
        sampler_tiles::paint(g, tile, 4.0f);
        g.endTransparencyLayer();
    };
    const auto dot = [&g](juce::Rectangle<int> hit, bool on) {
        g.setColour(colour(on ? ActiveTheme::DEVICE_BLUE : ActiveTheme::DEVICE_SWITCH_OFF));
        g.fillEllipse(hit.toFloat().withSizeKeepingCentre(kDot, kDot));
    };

    for (const auto& c : controls_)
        if (c.slider->isVisible())
            field(c.tile, c.slider->getAlpha());

    if (showsVoice()) {
        field(voicesTile_, 1.0f);
        g.setFont(voicesCaptionOnTop_ ? captionFont() : oneLineCaptionFont());
        g.setColour(colour(ActiveTheme::DEVICE_DIM));
        g.drawText("Voices", voicesCaption_, juce::Justification::centredLeft, true);
    }

    // Oscillator rows: the wave tile with its enable dot, and the reset checkbox, under their
    // columns' names.
    if (showsOsc()) {
        g.setFont(titleFont());
        g.setColour(colour(ActiveTheme::DEVICE_DIM));
        static constexpr const char* kHeads[] = {"LVL", "CRS", "FINE", "RST"};
        for (size_t col = 0; col < oscColumnHeads_.size(); ++col)
            g.drawText(kHeads[col], oscColumnHeads_[col], juce::Justification::centredLeft, false);
    }
    for (int osc = 0; osc < kNumOscillators && showsOsc(); ++osc) {
        const auto i = static_cast<size_t>(osc);
        const float alpha = oscEnabled_[i] ? 1.0f : 0.35f;
        field(waveTiles_[i], alpha);
        field(resetTiles_[i], alpha);
        if (const auto& icon = waveIcons_[static_cast<size_t>(oscWave_[i])])
            osc_wave::drawIcon(g, *icon, waveIconAreas_[i], alpha);
        const auto box =
            resetTiles_[i].reduced(7, 0).withWidth(12).withSizeKeepingCentre(12, 12).toFloat();
        if (oscReset_[i]) {
            g.setColour(colour(ActiveTheme::DEVICE_BLUE).withMultipliedAlpha(alpha));
            g.fillRoundedRectangle(box, 2.0f);
        }
        g.setColour(
            colour(ActiveTheme::DEVICE_FIELD_BORDER).brighter(0.3f).withMultipliedAlpha(alpha));
        g.drawRoundedRectangle(box.reduced(0.5f), 2.0f, 1.0f);
        dot(enableDots_[i], oscEnabled_[i]);
    }

    // Titles and tabs: the selected tab lit and underlined.
    g.setFont(titleFont());
    const auto tab = [&](juce::Rectangle<int> area, const juce::String& title, bool selected,
                         bool withDot) {
        g.setColour(colour(selected ? ActiveTheme::DEVICE_TITLE : ActiveTheme::DEVICE_DIM));
        g.drawText(title, withDot ? area.withTrimmedLeft(kDot + 6) : area,
                   juce::Justification::centredLeft, false);
        if (selected) {
            g.setColour(colour(ActiveTheme::DEVICE_BLUE));
            g.fillRect(area.withTop(area.getBottom() - 2));
        }
    };
    tab(oscTabs_[0], "OSC", showsOsc(), false);
    tab(oscTabs_[1], "VOICE", showsVoice(), false);
    for (int f = 0; f < kNumFilters && filterShown_; ++f) {
        const auto i = static_cast<size_t>(f);
        tab(filterTabs_[i], "FILTER " + juce::String(f + 1), f == selectedFilter_, true);
        dot(filterDots_[i], filterEnabled_[i]);
    }
    tab(envelopeTabs_[0], "AMP ENV", !showFilterEnvelope_, false);
    tab(envelopeTabs_[1], "FILTER ENV", showFilterEnvelope_, false);
    g.setColour(colour(ActiveTheme::DEVICE_DIM)
                    .withMultipliedAlpha(
                        filterEnabled_[static_cast<size_t>(selectedFilter_)] ? 1.0f : 0.4f));
    g.drawText("POLES", polesCaption_, juce::Justification::centred, false);
}

}  // namespace magda::daw::ui
