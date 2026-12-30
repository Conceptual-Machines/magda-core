// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compiled/CompiledEqCurveView.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

#include "../../../utils/CurveLabelLayout.hpp"
#include "audio/plugins/compiled/MagdaEqCompiledPlugin.hpp"
#include "compiled/CompiledEqBandLayout.hpp"
#include "core/GestureRouter.hpp"
#include "layout/DeviceShellPainter.hpp"
#include "ui/state/ExpandedFaceplate.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {

constexpr float kPlotPadX = 8.0f;
constexpr float kPlotPadY = 8.0f;
constexpr int kPollMs = 50;
constexpr int kPathSamples = 200;

constexpr float kFreqMinHz = 20.0f;
constexpr float kFreqMaxHz = 20000.0f;
constexpr float kGainAxisDb = 24.0f;  // ±24 dB display range

constexpr float kTwoPi = 6.28318530717958647692f;

// Visualisation-only sample rate. The biquad magnitudes are slightly rate-
// dependent near Nyquist; 48 kHz is close enough to what the user hears.
constexpr float kVisualSampleRate = 48000.0f;

float valueForSlot(const magda::DeviceInfo& device, int slotIndex, float fallback) {
    for (const auto& param : device.parameters)
        if (param.paramIndex == slotIndex)
            return param.currentValue;
    return fallback;
}

// Magnitude squared of H(e^{jω}) for a normalised biquad (a0 = 1).
float magnitudeSquaredAt(const magda::devices::faust::Eq::Coeffs& c, float freqHz,
                         float sampleRate) {
    const float w = kTwoPi * freqHz / sampleRate;
    const float cw = std::cos(w);
    const float c2w = std::cos(2.0f * w);
    const float sw = std::sin(w);
    const float s2w = std::sin(2.0f * w);

    const float numR = c.b0 + c.b1 * cw + c.b2 * c2w;
    const float numI = c.b1 * sw + c.b2 * s2w;
    const float denR = 1.0f + c.a1 * cw + c.a2 * c2w;
    const float denI = c.a1 * sw + c.a2 * s2w;

    const float num = numR * numR + numI * numI;
    const float den = denR * denR + denI * denI;
    if (den < 1.0e-20f)
        return 0.0f;
    return num / den;
}

/// A band's cascade at @p freqHz, in dB.
float stagesDb(const magda::devices::faust::Eq::Stages& stages, float freqHz) {
    float db = 0.0f;
    for (int stage = 0; stage < stages.count; ++stage)
        db += 10.0f * std::log10(std::max(
                          1.0e-12f, magnitudeSquaredAt(stages.coeffs[static_cast<size_t>(stage)],
                                                       freqHz, kVisualSampleRate)));
    return db;
}

juce::String noteNameForFrequency(float freqHz) {
    if (freqHz <= 0.0f || !std::isfinite(freqHz))
        return {};

    static constexpr const char* kNames[] = {"C",  "C#", "D",  "D#", "E",  "F",
                                             "F#", "G",  "G#", "A",  "A#", "B"};
    const int midi = juce::jlimit(
        0, 127, static_cast<int>(std::round(69.0f + 12.0f * std::log2(freqHz / 440.0f))));
    const int octave = midi / 12 - 1;
    return juce::String(kNames[midi % 12]) + juce::String(octave);
}

juce::String frequencyReadout(float freqHz) {
    return juce::String(freqHz, freqHz >= 1000.0f ? 0 : 1) + " Hz " + noteNameForFrequency(freqHz);
}

float logFreqToX(float freq, juce::Rectangle<float> area) {
    const float logMin = std::log10(kFreqMinHz);
    const float logMax = std::log10(kFreqMaxHz);
    const float u =
        (std::log10(juce::jlimit(kFreqMinHz, kFreqMaxHz, freq)) - logMin) / (logMax - logMin);
    return area.getX() + u * area.getWidth();
}

float dbToY(float db, juce::Rectangle<float> area) {
    const float u = 0.5f - juce::jlimit(-kGainAxisDb, kGainAxisDb, db) / (2.0f * kGainAxisDb);
    return area.getY() + u * area.getHeight();
}

float xToLogFreq(float x, juce::Rectangle<float> area) {
    const float logMin = std::log10(kFreqMinHz);
    const float logMax = std::log10(kFreqMaxHz);
    const float u = juce::jlimit(0.0f, 1.0f, (x - area.getX()) / std::max(1.0f, area.getWidth()));
    return std::pow(10.0f, logMin + u * (logMax - logMin));
}

float yToLinearDb(float y, juce::Rectangle<float> area) {
    const float u = juce::jlimit(0.0f, 1.0f, (y - area.getY()) / std::max(1.0f, area.getHeight()));
    return (0.5f - u) * 2.0f * kGainAxisDb;
}

// True if a click at (px, py) should grab band `b`. We hit-test against the
// dot's centre with a generous radius; for HP/LP/Notch the dot sits at 0 dB
// so the "hot zone" is a vertical column rather than a point.
constexpr float kHitRadiusPx = 12.0f;

// The active band's live readout owns a strip along the top of the plot. The
// per-band number rides above its dot and must stay out of that strip, so both
// are laid out from the same numbers.
constexpr float kReadoutTopInset = 2.0f;
constexpr float kReadoutHeight = 14.0f;
constexpr float kReadoutWidth = 120.0f;
constexpr float kBandNumberWidth = 10.0f;
constexpr float kBandNumberHeight = 12.0f;
constexpr float kBandNumberGap = 6.0f;

float readoutStripBottom(juce::Rectangle<float> plotArea) {
    return plotArea.getY() + kReadoutTopInset + kReadoutHeight;
}

bool bandGainAffectsCurve(magda::daw::audio::compiled::MagdaEqCompiledPlugin::BandType t) {
    using BandType = magda::daw::audio::compiled::MagdaEqCompiledPlugin::BandType;
    return t == BandType::Bell || t == BandType::LowShelf || t == BandType::HighShelf;
}

}  // namespace

namespace {

using EqBandType = magda::daw::audio::compiled::MagdaEqCompiledPlugin::BandType;

/// The six shapes in the order the editor offers them, low cut to high cut.
constexpr std::array<EqBandType, 6> kShapeOrder{{
    EqBandType::Highpass,
    EqBandType::LowShelf,
    EqBandType::Bell,
    EqBandType::Notch,
    EqBandType::HighShelf,
    EqBandType::Lowpass,
}};

bool isSteep(EqBandType type) {
    return type == EqBandType::Highpass24 || type == EqBandType::Lowpass24;
}

bool isCut(EqBandType type) {
    return type == EqBandType::Highpass || type == EqBandType::Lowpass || isSteep(type);
}

/// The 12 dB/oct shape a type is drawn as in the type strip.
EqBandType shapeOf(EqBandType type) {
    if (type == EqBandType::Highpass24)
        return EqBandType::Highpass;
    if (type == EqBandType::Lowpass24)
        return EqBandType::Lowpass;
    return type;
}

/// @p shape at 24 dB/oct when @p steep and it is a cut; any other shape as it is.
EqBandType withSlope(EqBandType shape, bool steep) {
    if (!steep)
        return shape;
    if (shape == EqBandType::Highpass)
        return EqBandType::Highpass24;
    if (shape == EqBandType::Lowpass)
        return EqBandType::Lowpass24;
    return shape;
}

/// A typed note such as "C3", "F#1" or "Bb-1" as Hz; nothing when it does not parse.
std::optional<float> frequencyForNoteName(juce::String text) {
    text = text.removeCharacters(" ").toUpperCase();
    if (text.isEmpty())
        return std::nullopt;
    static constexpr int kPitchClass[] = {9, 11, 0, 2, 4, 5, 7};  // A..G
    const auto letter = text[0];
    if (letter < 'A' || letter > 'G')
        return std::nullopt;
    int pitch = kPitchClass[letter - 'A'];
    int at = 1;
    if (at < text.length() && (text[at] == '#' || text[at] == 'B')) {
        pitch += text[at] == '#' ? 1 : -1;
        ++at;
    }
    const auto octave = text.substring(at);
    if (!octave.containsOnly("-0123456789") || !octave.containsAnyOf("0123456789"))
        return std::nullopt;
    const int midi = (octave.getIntValue() + 1) * 12 + pitch;
    return 440.0f * std::pow(2.0f, static_cast<float>(midi - 69) / 12.0f);
}

juce::String compactFrequency(float hz) {
    if (hz >= 1000.0f) {
        const float k = hz / 1000.0f;
        return (k >= 10.0f || std::abs(k - std::round(k)) < 0.05f
                    ? juce::String(juce::roundToInt(k))
                    : juce::String(k, 1)) +
               "k";
    }
    return juce::String(juce::roundToInt(hz));
}

}  // namespace

CompiledEqCurveView::CompiledEqCurveView(juce::String /*pluginId*/) {
    // The curve and the editor's backdrop take the clicks; the view only holds them.
    setInterceptsMouseClicks(false, true);
    setWantsKeyboardFocus(true);
    addAndMakeVisible(curve_);
    addAndMakeVisible(editorBackdrop_);
    typeChoice_.setOptions({"LC", "LS", "Bell", "Notch", "HS", "HC"});
    typeChoice_.onChange = [this](int index) {
        const auto current = bands_[static_cast<size_t>(selectedBand_)].type;
        setBandType(selectedBand_,
                    withSlope(kShapeOrder[static_cast<size_t>(index)], isSteep(current)));
        syncTypeChoice();
        redraw();
    };
    addAndMakeVisible(typeChoice_);

    slopeChoice_.setOptions({"12", "24"});
    slopeChoice_.onChange = [this](int index) {
        const auto current = bands_[static_cast<size_t>(selectedBand_)].type;
        setBandType(selectedBand_, withSlope(shapeOf(current), index == 1));
        redraw();
    };
    addChildComponent(slopeChoice_);

    // The Note tile's value takes a typed note; the tile paints the value itself.
    noteInput_.setEditable(true, true, false);
    noteInput_.setTooltip("Type a note, e.g. C3 or F#1");
    noteInput_.setColour(juce::Label::textColourId, juce::Colours::transparentBlack);
    noteInput_.setFont(FontManager::getInstance().getUIFontMedium(13.5f));
    noteInput_.setBorderSize({});
    noteInput_.setColour(juce::Label::backgroundWhenEditingColourId,
                         ActiveTheme::getColour(ActiveTheme::DEVICE_FIELD));
    noteInput_.setColour(juce::Label::textWhenEditingColourId,
                         ActiveTheme::getColour(ActiveTheme::DEVICE_VALUE_TEXT));
    noteInput_.setColour(juce::Label::outlineWhenEditingColourId, juce::Colours::transparentBlack);
    noteInput_.onEditorShow = [this] {
        if (auto* editor = noteInput_.getCurrentTextEditor()) {
            editor->setText(noteNameForFrequency(bands_[static_cast<size_t>(selectedBand_)].freq),
                            false);
            editor->selectAll();
        }
    };
    noteInput_.onTextChange = [this] {
        const auto hz = frequencyForNoteName(noteInput_.getText());
        noteInput_.setText({}, juce::dontSendNotification);
        if (!hz)
            return;
        const float freq = juce::jlimit(kFreqMinHz, kFreqMaxHz, *hz);
        bands_[static_cast<size_t>(selectedBand_)].freq = freq;
        writeBandParam(selectedBand_, Plugin::kBandFreqOffset, freq);
        redraw();
    };
    addAndMakeVisible(noteInput_);
    startTimer(kPollMs);
}

void CompiledEqCurveView::setCompiledPlugin(
    std::shared_ptr<magda::daw::audio::compiled::MagdaEqCompiledPlugin> plugin) {
    if (compiledPlugin_ == plugin)
        return;

    compiledPlugin_ = std::move(plugin);
    spectrum_.reset();
}

void CompiledEqCurveView::bindDevice(std::shared_ptr<magda::daw::audio::MagdaDevice> device) {
    setCompiledPlugin(std::dynamic_pointer_cast<magda::daw::audio::compiled::MagdaEqCompiledPlugin>(
        std::move(device)));
}

void CompiledEqCurveView::updateFromDevice(const magda::DeviceInfo& device) {
    deviceSnapshot_ = device;
    resampleFromDevice();
    redraw();
}

void CompiledEqCurveView::resampleFromDevice() {
    using Eq = magda::daw::audio::compiled::MagdaEqCompiledPlugin;

    for (int band = 0; band < Eq::kBandCount; ++band) {
        // Every slot falls back to what is already cached, never to a fixed
        // default: a snapshot that omits a slot must leave the view showing
        // the last known state rather than silently reading the band as
        // disabled (or as a Bell).
        BandSnapshot snap;
        snap.enabled = valueForSlot(deviceSnapshot_, Eq::bandSlot(band, Eq::kBandEnabledOffset),
                                    bands_[band].enabled ? 1.0f : 0.0f) >= 0.5f;
        const int typeIndex =
            juce::jlimit(0, Eq::kBandTypeCount - 1,
                         static_cast<int>(std::round(
                             valueForSlot(deviceSnapshot_, Eq::bandSlot(band, Eq::kBandTypeOffset),
                                          static_cast<float>(bands_[band].type)))));
        snap.type = static_cast<BandType>(typeIndex);
        snap.freq = valueForSlot(deviceSnapshot_, Eq::bandSlot(band, Eq::kBandFreqOffset),
                                 bands_[band].freq);
        snap.gainDb = valueForSlot(deviceSnapshot_, Eq::bandSlot(band, Eq::kBandGainOffset),
                                   bands_[band].gainDb);
        snap.q =
            valueForSlot(deviceSnapshot_, Eq::bandSlot(band, Eq::kBandQOffset), bands_[band].q);
        bands_[band] = snap;
    }
    outputDb_ = valueForSlot(deviceSnapshot_, Eq::kOutputSlot, outputDb_);
}

void CompiledEqCurveView::timerCallback() {
    if (compiledPlugin_ != nullptr) {
        for (int band = 0; band < Plugin::kBandCount; ++band)
            bands_[band] = compiledPlugin_->getBandSnapshot(band);
        outputDb_ = compiledPlugin_->getOutputDb();
        spectrum_.update(compiledPlugin_->getPreSpectrumTapBuffer(),
                         compiledPlugin_->getPostSpectrumTapBuffer());
        syncTypeChoice();
    }
    redraw();
}

void CompiledEqCurveView::resized() {
    // Lent, the editor always shows, where it would stand beside the curve.
    geometry_ = EqBandEditorGeometry::of(getLocalBounds(), typeChoice_.getPreferredWidth(),
                                         slopeChoice_.getPreferredWidth(), overlayOpen());
    const bool editorShown = !geometry_.editor.isEmpty();
    for (juce::Component* control :
         std::initializer_list<juce::Component*>{&typeChoice_, &noteInput_})
        control->setVisible(editorShown);
    slopeChoice_.setVisible(editorShown && isCut(bands_[static_cast<size_t>(selectedBand_)].type));
    editorBackdrop_.setBounds(geometry_.editor);
    editorBackdrop_.setVisible(editorShown);
    if (!curveLent()) {
        curve_.setBounds(geometry_.plot.getUnion(geometry_.chips));
        layoutCurve();
    }
    typeChoice_.setBounds(geometry_.types);
    slopeChoice_.setBounds(geometry_.slope);
    noteInput_.setBounds(geometry_.noteValue);
}

void CompiledEqCurveView::selectBand(int band) {
    if (band < 0 || band >= Plugin::kBandCount)
        return;
    selectedBand_ = band;
    syncTypeChoice();
    if (onPageRequested_)
        onPageRequested_(band);
    redraw();
}

void CompiledEqCurveView::syncTypeChoice() {
    const auto type = bands_[static_cast<size_t>(selectedBand_)].type;
    for (int i = 0; i < static_cast<int>(kShapeOrder.size()); ++i)
        if (kShapeOrder[static_cast<size_t>(i)] == shapeOf(type))
            typeChoice_.setSelectedIndex(i);
    slopeChoice_.setVisible(!geometry_.editor.isEmpty() && isCut(type));
    slopeChoice_.setSelectedIndex(isSteep(type) ? 1 : 0);
}

juce::Rectangle<float> CompiledEqCurveView::chipBounds(int band) const {
    return EqBandEditorGeometry::chip(chipsArea_, band, Plugin::kBandCount);
}

int CompiledEqCurveView::chipAt(juce::Point<float> p) const {
    for (int band = 0; band < Plugin::kBandCount; ++band)
        if (chipBounds(band).contains(p))
            return band;
    return -1;
}

juce::Rectangle<float> CompiledEqCurveView::chipDotBounds(int band) const {
    const auto chip = chipBounds(band);
    return juce::Rectangle<float>(8.0f, 8.0f).withCentre({chip.getX() + 12.0f, chip.getCentreY()});
}

juce::Rectangle<float> CompiledEqCurveView::chipSoloBounds(int band) const {
    return EqBandEditorGeometry::chipSolo(chipBounds(band));
}

int CompiledEqCurveView::soloBand() const {
    return compiledPlugin_ != nullptr ? compiledPlugin_->soloBand() : Plugin::kNoSolo;
}

void CompiledEqCurveView::toggleSolo(int band) {
    if (compiledPlugin_ == nullptr)
        return;
    compiledPlugin_->setSoloBand(soloBand() == band ? Plugin::kNoSolo : band);
    redraw();
}

juce::String CompiledEqCurveView::curveTooltip(juce::Point<float> p) const {
    const int band = chipAt(p);
    if (band < 0 || !chipSoloBounds(band).contains(p))
        return {};
    return "Solo: hear only what this band works on";
}

void CompiledEqCurveView::paint(juce::Graphics& g) {
    if (!curveLent())
        return;
    // Where the plot was, above the editor when it lies over the plot.
    auto vacated = geometry_.plot;
    if (vacated.intersects(geometry_.editor))
        vacated.setBottom(geometry_.editor.getY());
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
    g.setFont(FontManager::getInstance().getUIFont(12.0f));
    g.drawText("The curve is in the arrangement", vacated, juce::Justification::centred, false);
}

void CompiledEqCurveView::paintCurve(juce::Graphics& g) {
    auto& fonts = FontManager::getInstance();
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_GRAPH_BG));
    g.fillRoundedRectangle(plotArea_, 4.0f);
    if (plotArea_.getWidth() < 8.0f || plotArea_.getHeight() < 8.0f)
        return;

    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_GRAPH_GRID));
    for (float db : {-12.0f, -6.0f, 0.0f, 6.0f, 12.0f})
        g.drawHorizontalLine(juce::roundToInt(dbToY(db, plotArea_)), plotArea_.getX(),
                             plotArea_.getRight());
    for (float hz : {50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f})
        g.drawVerticalLine(juce::roundToInt(logFreqToX(hz, plotArea_)), plotArea_.getY(),
                           plotArea_.getBottom());
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
    g.setFont(fonts.getMonoFont(9.0f));
    for (float db : {12.0f, 6.0f, -6.0f})
        g.drawText((db > 0.0f ? "+" : "") + juce::String(juce::roundToInt(db)),
                   juce::Rectangle<float>(plotArea_.getRight() - 34.0f,
                                          dbToY(db, plotArea_) - 13.0f, 28.0f, 12.0f),
                   juce::Justification::centredRight, false);

    if (compiledPlugin_ != nullptr)
        spectrum_.draw(g, plotArea_, compiledPlugin_->getSampleRate(), kFreqMinHz, kFreqMaxHz,
                       [this](float hz) { return logFreqToX(hz, plotArea_); });

    // The total response, and the selected band's own share of it, shaded in its colour.
    juce::Path curve;
    juce::Path selectedShare;
    const float zeroY = dbToY(0.0f, plotArea_);
    const auto& selected = bands_[static_cast<size_t>(selectedBand_)];
    std::array<Plugin::Stages, Plugin::kBandCount> designs{};
    for (size_t b = 0; b < designs.size(); ++b)
        designs[b] = Plugin::designBand(bands_[b].type, bands_[b].freq, bands_[b].gainDb,
                                        bands_[b].q, kVisualSampleRate);
    for (int i = 0; i <= kPathSamples; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kPathSamples);
        const float freq = kFreqMinHz * std::pow(kFreqMaxHz / kFreqMinHz, u);
        float totalDb = outputDb_;
        for (size_t b = 0; b < designs.size(); ++b)
            if (bands_[b].enabled)
                totalDb += stagesDb(designs[b], freq);
        const float ownDb = stagesDb(designs[static_cast<size_t>(selectedBand_)], freq);
        const float x = plotArea_.getX() + u * plotArea_.getWidth();
        // Unclamped and clipped below, so a cut leaves the plot instead of riding its floor.
        const auto belowFloor = [this](float db) {
            const float u =
                0.5f - juce::jlimit(-4.0f * kGainAxisDb, kGainAxisDb, db) / (2.0f * kGainAxisDb);
            return plotArea_.getY() + u * plotArea_.getHeight();
        };
        const float y = belowFloor(totalDb);
        const float ownY = belowFloor(ownDb);
        if (i == 0) {
            curve.startNewSubPath(x, y);
            selectedShare.startNewSubPath(x, zeroY);
        } else {
            curve.lineTo(x, y);
        }
        selectedShare.lineTo(x, ownY);
    }
    selectedShare.lineTo(plotArea_.getRight(), zeroY);
    selectedShare.closeSubPath();
    const auto bandColour = [](int band) { return device_shell::chainColour(band); };
    {
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(plotArea_.toNearestInt());
        if (selected.enabled) {
            g.setColour(bandColour(selectedBand_).withAlpha(0.18f));
            g.fillPath(selectedShare);
        }
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_TEXT).withAlpha(0.9f));
        g.strokePath(curve, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::rounded));
    }

    // Nodes: numbered, in their band's colour; a band that is off is a grey ring.
    g.setFont(fonts.getMonoFont(10.0f).boldened());
    for (int b = 0; b < Plugin::kBandCount; ++b) {
        const auto& band = bands_[static_cast<size_t>(b)];
        const float nodeDb = bandGainAffectsCurve(band.type) ? band.gainDb : 0.0f;
        const auto centre =
            juce::Point<float>(logFreqToX(band.freq, plotArea_), dbToY(nodeDb, plotArea_));
        const auto node = juce::Rectangle<float>(18.0f, 18.0f).withCentre(centre);
        if (b == selectedBand_ || b == draggedBand_ || b == hoveredBand_) {
            g.setColour(bandColour(b).withAlpha(0.25f));
            g.fillEllipse(node.expanded(5.0f));
        }
        if (band.enabled) {
            g.setColour(bandColour(b));
            g.fillEllipse(node);
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_BG));
        } else {
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_GRAPH_BG));
            g.fillEllipse(node);
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
            g.drawEllipse(node.reduced(0.75f), 1.5f);
        }
        g.drawText(juce::String(b + 1), node, juce::Justification::centred, false);
    }

    paintChips(g);
}

void CompiledEqCurveView::paintChips(juce::Graphics& g) {
    auto& fonts = FontManager::getInstance();
    for (int b = 0; b < Plugin::kBandCount; ++b) {
        const auto& band = bands_[static_cast<size_t>(b)];
        const auto chip = chipBounds(b);
        const auto colour = device_shell::chainColour(b);
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_FIELD));
        g.fillRoundedRectangle(chip, 4.0f);
        if (b == selectedBand_) {
            g.setColour(colour);
            g.drawRoundedRectangle(chip.reduced(0.75f), 4.0f, 1.5f);
        }
        const auto soloButton = chipSoloBounds(b);
        auto inner = chip.withTrimmedLeft(21.0f).withRight(soloButton.getX() - 2.0f);
        const auto dot = chipDotBounds(b);
        if (band.enabled) {
            g.setColour(colour);
            g.fillEllipse(dot);
        } else {
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
            g.drawEllipse(dot, 1.2f);
        }
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_TEXT));
        g.setFont(fonts.getMonoFont(11.0f).boldened());
        g.drawText(juce::String(b + 1), inner, juce::Justification::centredLeft, false);
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
        g.setFont(fonts.getMonoFont(10.0f));
        g.drawText(compactFrequency(band.freq), inner, juce::Justification::centredRight, false);

        const bool soloed = b == soloBand();
        if (soloed) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_AMBER));
            g.fillRoundedRectangle(soloButton, 3.0f);
        }
        g.setColour(ActiveTheme::getColour(soloed ? ActiveTheme::DEVICE_BG
                                                  : ActiveTheme::DEVICE_ICON_INACTIVE));
        g.setFont(fonts.getMonoFont(10.0f).boldened());
        g.drawText("S", soloButton, juce::Justification::centred, false);
    }
}

void CompiledEqCurveView::layoutCurve() {
    if (curveLent()) {
        auto area = curve_.getLocalBounds().reduced(EqBandEditorGeometry::kSpace);
        chipsArea_ = area.removeFromBottom(EqBandEditorGeometry::kChipHeight);
        area.removeFromBottom(EqBandEditorGeometry::kSpace);
        plotArea_ = area.toFloat();
    } else {
        const auto origin = curve_.getPosition();
        plotArea_ = geometry_.plot.translated(-origin.x, -origin.y).toFloat();
        chipsArea_ = geometry_.chips.translated(-origin.x, -origin.y);
    }
}

void CompiledEqCurveView::editorClicked(juce::Point<int> position) {
    if (!curveLent() && geometry_.close.contains(position))
        setEditorOpen(false);
}

bool CompiledEqCurveView::curveLent() const {
    return magda::ExpandedFaceplate::getInstance().holds(curve_);
}

juce::Component* CompiledEqCurveView::lentPart() const {
    return curveLent() ? const_cast<Curve*>(&curve_) : nullptr;
}

void CompiledEqCurveView::expandablePartReturned() {
    if (curve_.getParentComponent() != this) {
        addAndMakeVisible(curve_);
        curve_.toBack();
    }
    resized();
    redraw();
}

void CompiledEqCurveView::redraw() {
    repaint();
    curve_.repaint();
}

void CompiledEqCurveView::setEditorOpen(bool open) {
    if (open == editorOpen_)
        return;
    editorOpen_ = open;
    if (open)
        grabKeyboardFocus();
    resized();
    redraw();
    if (onLayoutChanged_)
        onLayoutChanged_();
}

bool CompiledEqCurveView::keyPressed(const juce::KeyPress& key) {
    if (key != juce::KeyPress::escapeKey || !editorOpen_)
        return false;
    setEditorOpen(false);
    return true;
}

void CompiledEqCurveView::paintEditor(juce::Graphics& g) {
    if (geometry_.editor.isEmpty())
        return;
    const auto editor = geometry_.editor.toFloat();
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_WELL));
    g.fillRoundedRectangle(editor, 4.0f);

    paintNoteTile(g, bands_[static_cast<size_t>(selectedBand_)].freq);

    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
    g.fillRect(geometry_.controlsDivider);
    g.fillRect(geometry_.divider);

    if (!geometry_.close.isEmpty() && !curveLent()) {
        const auto cross = geometry_.close.toFloat().reduced(4.0f);
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
        g.drawLine({cross.getTopLeft(), cross.getBottomRight()}, 1.5f);
        g.drawLine({cross.getBottomLeft(), cross.getTopRight()}, 1.5f);
    }
}

void CompiledEqCurveView::paintNoteTile(juce::Graphics& g, float freqHz) {
    // Drawn as ParamSlotComponent's text tile, so it reads as one of the knobs beside it.
    auto& fonts = FontManager::getInstance();
    const auto tile = geometry_.note.toFloat();
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_FIELD));
    g.fillRoundedRectangle(tile, 5.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_FIELD_BORDER));
    g.drawRoundedRectangle(tile.reduced(0.5f), 5.0f, 1.0f);

    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
    g.setFont(fonts.getUIFont(10.5f));
    g.drawText("Note", geometry_.noteLabel, juce::Justification::centredLeft, false);
    if (noteInput_.isBeingEdited())
        return;
    const auto inner = geometry_.noteValue;

    const auto note = noteNameForFrequency(freqHz);
    if (note.isEmpty())
        return;
    const float midi = 69.0f + 12.0f * std::log2(freqHz / 440.0f);
    const int cents = juce::roundToInt((midi - std::round(midi)) * 100.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_VALUE_TEXT));
    g.setFont(fonts.getUIFontMedium(13.5f));
    g.drawText(note, inner, juce::Justification::centredLeft, false);
    if (cents != 0) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
        g.setFont(fonts.getMonoFont(10.0f));
        g.drawText((cents > 0 ? "+" : "") + juce::String(cents) +
                       juce::String::fromUTF8("\xc2\xa2"),
                   inner, juce::Justification::centredRight, false);
    }
}

// ============================================================================
// Interaction
// ============================================================================

int CompiledEqCurveView::findBandAt(juce::Point<float> p) const {
    int closestBand = -1;
    float closestDist = kHitRadiusPx;
    for (int b = 0; b < Plugin::kBandCount; ++b) {
        const auto& band = bands_[b];
        const float dotDb = bandGainAffectsCurve(band.type) ? band.gainDb : 0.0f;
        const float dx = logFreqToX(band.freq, plotArea_) - p.x;
        const float dy = dbToY(dotDb, plotArea_) - p.y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist < closestDist) {
            closestDist = dist;
            closestBand = b;
        }
    }
    return closestBand;
}

float CompiledEqCurveView::xToFreq(float x) const {
    return xToLogFreq(x, plotArea_);
}

float CompiledEqCurveView::yToDb(float y) const {
    return yToLinearDb(y, plotArea_);
}

void CompiledEqCurveView::writeBandParam(int band, int slotOffset, float displayValue) {
    if (!onParameterChanged || band < 0 || band >= Plugin::kBandCount)
        return;
    onParameterChanged(Plugin::bandSlot(band, slotOffset), displayValue);
}

void CompiledEqCurveView::setBandType(int band, BandType type) {
    if (band < 0 || band >= Plugin::kBandCount)
        return;

    bands_[band].type = type;
    writeBandParam(band, Plugin::kBandTypeOffset, static_cast<float>(type));
}

void CompiledEqCurveView::setBandEnabled(int band, bool enabled) {
    if (band < 0 || band >= Plugin::kBandCount)
        return;

    bands_[band].enabled = enabled;
    writeBandParam(band, Plugin::kBandEnabledOffset, enabled ? 1.0f : 0.0f);
}

void CompiledEqCurveView::mouseMove(const juce::MouseEvent& e) {
    if (draggedBand_ != -1)
        return;
    const int picked = findBandAt(e.position);
    if (picked != hoveredBand_) {
        hoveredBand_ = picked;
        curve_.setMouseCursor(picked == -1 ? juce::MouseCursor::NormalCursor
                                           : juce::MouseCursor::DraggingHandCursor);
        redraw();
    }
}

void CompiledEqCurveView::mouseExit(const juce::MouseEvent&) {
    if (draggedBand_ != -1)
        return;
    bool needsRepaint = false;
    if (hoveredBand_ != -1) {
        hoveredBand_ = -1;
        needsRepaint = true;
    }
    if (needsRepaint) {
        curve_.setMouseCursor(juce::MouseCursor::NormalCursor);
        redraw();
    }
}

void CompiledEqCurveView::mouseDown(const juce::MouseEvent& e) {
    if (const int chip = chipAt(e.position); chip >= 0) {
        // The chip's dot is the band's on/off switch.
        if (chipDotBounds(chip).expanded(6.0f).contains(e.position)) {
            selectBand(chip);
            setBandEnabled(chip, !bands_[static_cast<size_t>(chip)].enabled);
            redraw();
            return;
        }
        if (chipSoloBounds(chip).contains(e.position)) {
            selectBand(chip);
            toggleSolo(chip);
            return;
        }
        // Too short for the editor under the chips, a chip opens it over the plot (#3205).
        const bool reopen = chip != selectedBand_ || !editorOpen_;
        selectBand(chip);
        if (!curveLent() && EqBandEditorGeometry::overlaysEditor(getLocalBounds()))
            setEditorOpen(reopen);
        return;
    }

    const int picked = findBandAt(e.position);
    if (picked == -1)
        return;
    if (picked != selectedBand_)
        selectBand(picked);

    if (e.mods.isRightButtonDown()) {
        showBandMenu(picked);
        return;
    }

    draggedBand_ = picked;
    hoveredBand_ = picked;
    curve_.setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    redraw();
}

void CompiledEqCurveView::mouseDoubleClick(const juce::MouseEvent& e) {
    const int picked = findBandAt(e.position);
    if (picked == -1)
        return;

    setBandEnabled(picked, !bands_[picked].enabled);
    hoveredBand_ = picked;
    redraw();
}

void CompiledEqCurveView::mouseDrag(const juce::MouseEvent& e) {
    if (draggedBand_ == -1)
        return;

    const auto& band = bands_[draggedBand_];
    const float newFreq = juce::jlimit(kFreqMinHz, kFreqMaxHz, xToFreq(e.position.x));
    writeBandParam(draggedBand_, Plugin::kBandFreqOffset, newFreq);

    if (bandGainAffectsCurve(band.type)) {
        const float newGain = juce::jlimit(-kGainAxisDb, kGainAxisDb, yToDb(e.position.y));
        writeBandParam(draggedBand_, Plugin::kBandGainOffset, newGain);
    }

    // Update the local snapshot eagerly so the dot follows the cursor on
    // this frame instead of waiting for the next poll round-trip.
    bands_[draggedBand_].freq = newFreq;
    if (bandGainAffectsCurve(band.type))
        bands_[draggedBand_].gainDb = juce::jlimit(-kGainAxisDb, kGainAxisDb, yToDb(e.position.y));
    redraw();
}

void CompiledEqCurveView::mouseUp(const juce::MouseEvent& e) {
    draggedBand_ = -1;
    hoveredBand_ = findBandAt(e.position);
    curve_.setMouseCursor(hoveredBand_ == -1 ? juce::MouseCursor::NormalCursor
                                             : juce::MouseCursor::DraggingHandCursor);
    redraw();
}

void CompiledEqCurveView::mouseWheelMove(const juce::MouseEvent& e,
                                         const juce::MouseWheelDetails& wheel) {
    const auto gesture = magda::GestureRouter::getInstance().resolve(
        magda::GestureContext::EqCurveEditor, wheel, e.mods, e.getPosition());
    if (!magda::isValueAdjustmentAction(gesture.type)) {
        juce::Component::mouseWheelMove(e, wheel);
        return;
    }

    // Wheel always targets a band — use the dragged one if any, else the
    // band closest to the cursor regardless of hit radius (a generous gate
    // because the trackpad rarely lands the cursor inside the 12 px dot).
    int band = draggedBand_;
    if (band == -1) {
        float closestDx = std::numeric_limits<float>::max();
        for (int b = 0; b < Plugin::kBandCount; ++b) {
            const float dx = std::abs(logFreqToX(bands_[b].freq, plotArea_) - e.position.x);
            if (dx < closestDx) {
                closestDx = dx;
                band = b;
            }
        }
    }
    if (band == -1)
        return;

    // Q is on a log scale (0.1 .. 10). The router binding turns discrete and
    // smooth wheel deltas into the established log-domain adjustment.
    constexpr float kQMin = 0.1f;
    constexpr float kQMax = 10.0f;
    const float logMin = std::log10(kQMin);
    const float logMax = std::log10(kQMax);
    const float currentLog = std::log10(juce::jlimit(kQMin, kQMax, bands_[band].q));
    const float newLog = juce::jlimit(logMin, logMax, currentLog + gesture.magnitude);
    const float newQ = std::pow(10.0f, newLog);

    bands_[band].q = newQ;
    writeBandParam(band, Plugin::kBandQOffset, newQ);
    redraw();
}

void CompiledEqCurveView::showBandMenu(int band) {
    if (band < 0 || band >= Plugin::kBandCount)
        return;

    juce::PopupMenu menu;
    constexpr int kSoloItem = 100;
    menu.addItem(kSoloItem, "Solo Band", compiledPlugin_ != nullptr, soloBand() == band);
    menu.addSeparator();
    static constexpr int kMenuBandTypeCount = Plugin::kBandTypeCount;
    const std::array<std::pair<BandType, juce::String>, kMenuBandTypeCount> kEntries{{
        {BandType::Highpass, "Highpass"},
        {BandType::LowShelf, "Low Shelf"},
        {BandType::Bell, "Bell"},
        {BandType::HighShelf, "High Shelf"},
        {BandType::Lowpass, "Lowpass"},
        {BandType::Notch, "Notch"},
        {BandType::Highpass24, "Highpass 24 dB"},
        {BandType::Lowpass24, "Lowpass 24 dB"},
    }};
    const BandType currentType = bands_[band].type;
    for (size_t i = 0; i < kEntries.size(); ++i) {
        const auto& [type, label] = kEntries[i];
        menu.addItem(static_cast<int>(i) + 1, label, true, type == currentType);
    }

    juce::Component::SafePointer<CompiledEqCurveView> self(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                       [self, band](int chosen) {
                           if (self == nullptr || chosen <= 0)
                               return;
                           if (chosen == kSoloItem) {
                               self->toggleSolo(band);
                               return;
                           }
                           self->setBandType(band, static_cast<BandType>(chosen - 1));
                           self->redraw();
                       });
}

const CompiledPresentationSpec& getMagdaEqPresentation() {
    static const CompiledPresentationSpec kSpec{
        .pluginId = magda::daw::audio::compiled::MagdaEqCompiledPlugin::xmlTypeName,
        // Show the 40 band slots (8 bands × {Enabled, Type, Freq, Gain, Q})
        // only. Output is host slot 40 but excluded from the grid so rows fit
        // cleanly into 5 × 8 with no sparse trailing row. The Output param
        // remains fully addressable via automation, macros and AI aliases.
        .layoutCellCount = magda::daw::audio::compiled::MagdaEqCompiledPlugin::kBandCount *
                           magda::daw::audio::compiled::MagdaEqCompiledPlugin::kSlotsPerBand,
        .layoutCellsPerRow = 8,
        .createPanel = [](juce::String pluginId) -> std::unique_ptr<CompiledDevicePanel> {
            return std::make_unique<CompiledEqCurveView>(pluginId);
        },
        // The curve, a chip per band, and one band's controls at a time.
        .preferredSlotWidth = 724,
        .columnMajorGrid = true,
        // The header's button lends the curve; the band editor stays (#3205).
        .expandsFromHeader = true,
        .createLayout = []() -> std::unique_ptr<DeviceParamLayout> {
            return std::make_unique<CompiledEqBandLayout>();
        },
    };
    return kSpec;
}

}  // namespace magda::daw::ui
