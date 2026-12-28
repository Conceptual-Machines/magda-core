// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/MateriaUI.hpp"

#include <cmath>

#include "custom_ui/SamplerTiles.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
const ThemedColour kBg{ActiveTheme::INSTRUMENT_BACKGROUND};
const ThemedColour kPanel{ActiveTheme::INSTRUMENT_PANEL};
const ThemedColour kBorder{ActiveTheme::INSTRUMENT_BORDER};
const ThemedColour kText{ActiveTheme::INSTRUMENT_TEXT};
const ThemedColour kDim{ActiveTheme::INSTRUMENT_TEXT_DIM};
const juce::Colour cBow{0xffc9c9d0};
const juce::Colour cBlow{0xffe0556f};
const juce::Colour cStrike{0xff45c8d0};
const juce::Colour kReso{0xff5b8fd0};

constexpr int kPanelGap = 8;
constexpr int kPanelPadY = 8;
/// Less under the last row than over the title: the slot's edge frames it (#3144).
constexpr int kPanelPadBottom = 4;
constexpr int kTitleH = 18;
constexpr int kVoicePanelW = 200;
constexpr int kExciterPanelW = 420;
constexpr int kResonatorPanelW = 200;
constexpr int kResponsePanelW = 300;

constexpr int kTileGap = 6;

bool isPitch(int i) {
    return i == 15;
}
bool isFine(int i) {
    return i == 16;
}
bool isLevel(int i) {
    return i == 17;
}

void titleStrip(juce::Graphics& g, juce::Rectangle<int> area, const juce::String& title,
                const juce::String& subtitle) {
    g.setColour(kText);
    g.setFont(FontManager::getInstance().getUIFontBold(10.5f));
    g.drawText(title, area.removeFromLeft(area.getWidth() / 2), juce::Justification::topLeft);
    g.setColour(kDim);
    g.setFont(FontManager::getInstance().getUIFont(9.5f));
    g.drawText(subtitle, area, juce::Justification::topRight);
}
}  // namespace

MateriaUI::MateriaUI() {
    auto add = [this](int idx, const juce::String& name, juce::Colour accent) {
        auto& c = controls_[static_cast<size_t>(idx)];
        c.label = std::make_unique<juce::Label>();
        c.label->setText(name, juce::dontSendNotification);
        c.label->setColour(juce::Label::textColourId, kDim);
        addAndMakeVisible(*c.label);

        c.slider = std::make_unique<LinkableTextSlider>(TextSlider::Format::Decimal);
        sampler_tiles::styleValue(*c.slider);
        c.slider->setParamIndex(idx);
        c.slider->setTextColour(accent);
        if (isPitch(idx)) {
            c.slider->setRange(-24.0, 24.0, 0.0);
            c.slider->setValueFormatter(
                [](double v) { return juce::String(static_cast<int>(std::lround(v))) + " st"; });
        } else if (isFine(idx)) {
            c.slider->setRange(-100.0, 100.0, 0.0);
            c.slider->setValueFormatter(
                [](double v) { return juce::String(static_cast<int>(std::lround(v))) + " ct"; });
        } else if (isLevel(idx)) {
            c.slider->setRange(-60.0, 12.0, 0.0);
            c.slider->setValueFormatter([](double v) { return juce::String(v, 1) + " dB"; });
        } else {
            c.slider->setRange(0.0, 1.0, 0.0);
            c.slider->setValueFormatter([](double v) {
                return juce::String(static_cast<int>(std::lround(v * 100.0))) + "%";
            });
        }
        c.slider->onValueChanged = [this, idx](double v) {
            if (onParameterChanged)
                onParameterChanged(idx, static_cast<float>(v));
            repaint();  // blend dot + modal response track knob edits live
        };
        addAndMakeVisible(*c.slider);
    };

    add(kContour, "Contour", kText);
    add(kSignature, "Signature", kText);
    add(kPitch, "Coarse", kText);
    add(kFine, "Fine", kText);
    add(kLevel, "Level", kText);
    add(kVelAmp, "Vel>Amp", kText);

    add(kBow, "Level", cBow);
    add(kBowTimbre, "Timbre", cBow);
    add(kBlow, "Level", cBlow);
    add(kBlowFlow, "Flow", cBlow);
    add(kBlowTimbre, "Timbre", cBlow);
    add(kStrike, "Level", cStrike);
    add(kStrikeMallet, "Mallet", cStrike);
    add(kStrikeTimbre, "Timbre", cStrike);

    add(kGeometry, "Geometry", kReso);
    add(kBrightness, "Brightness", kReso);
    add(kDamping, "Damping", kReso);
    add(kPosition, "Position", kReso);
    add(kSpace, "Space", kReso);

    const auto help = [this](int index, const juce::String& text) {
        auto& control = controls_[static_cast<size_t>(index)];
        control.label->setTooltip(text);
        control.slider->setTooltip(text);
    };
    help(kContour,
         "Contour: the envelope of the note, from short and percussive to slow and sustained");
    help(kSignature, "Signature: adds irregularities to the blow and strike sounds");
    help(kPitch, "Coarse: shifts every note, in semitones");
    help(kFine, "Fine: shifts every note, in cents. 100 cents is one semitone");
    help(kLevel, "Level: the output level of the device");
    help(kVelAmp, "Velocity to amp: how much the note velocity changes the level");
    help(kBow, "Bow level: how much a bow drives the sound");
    help(kBowTimbre, "Bow timbre: the brightness of the bow");
    help(kBlow, "Blow level: how much breath drives the sound");
    help(kBlowFlow, "Flow: the character of the breath noise");
    help(kBlowTimbre, "Blow timbre: the brightness of the breath");
    help(kStrike, "Strike level: how hard a hit drives the sound");
    help(kStrikeMallet, "Mallet: the type of hit, from a single hit to many small scattered hits");
    help(kStrikeTimbre, "Strike timbre: the brightness of the hit");
    help(kGeometry, "Geometry: the shape of the object that rings, which spaces its overtones");
    help(kBrightness, "Brightness: the level of the high overtones");
    help(kDamping, "Damping: how long the sound rings. Higher values ring longer");
    help(kPosition, "Position: where the object is struck, which changes the overtones");
    help(kSpace, "Space: widens the stereo image. Above 60%, it also adds reverb");
}

MateriaUI::~MateriaUI() = default;

void MateriaUI::lookAndFeelChanged() {
    for (auto& control : controls_)
        if (control.label)
            control.label->setColour(juce::Label::textColourId, kDim);
    repaint();
}

void MateriaUI::updateFromParameters(const std::vector<magda::ParameterInfo>& params) {
    for (int i = 0; i < kNumParams; ++i) {
        auto& c = controls_[static_cast<size_t>(i)];
        if (c.slider == nullptr)
            continue;
        if (i < static_cast<int>(params.size()))
            c.slider->setValue(params[static_cast<size_t>(i)].currentValue,
                               juce::dontSendNotification);
    }
    repaint();  // refresh blend dot + modal response from live values
}

std::vector<LinkableTextSlider*> MateriaUI::getLinkableSliders() {
    std::vector<LinkableTextSlider*> out;
    for (auto& c : controls_)
        if (c.slider != nullptr)
            out.push_back(c.slider.get());
    return out;
}

void MateriaUI::paint(juce::Graphics& g) {
    g.fillAll(kBg);

    auto panel = [&](juce::Rectangle<int> r) {
        g.setColour(kPanel);
        g.fillRoundedRectangle(r.toFloat(), 6.0f);
        g.setColour(kBorder);
        g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 6.0f, 1.0f);
    };

    if (voiceShown_) {
        panel(voiceArea_);
        titleStrip(g, voiceArea_.reduced(14, kPanelPadY), "VOICE", "");
    }
    panel(exciterArea_);
    titleStrip(g, exciterArea_.reduced(14, kPanelPadY), "EXCITER", "");
    {
        // Label the bow / blow / strike columns in their accent colours, with
        // vertical dividers between them.
        const auto z = exciterColsArea_;
        const int colW = z.getWidth() / 3;
        g.setColour(kBorder);
        g.fillRect(z.getX() + colW, z.getY(), 1, z.getHeight());
        g.fillRect(z.getX() + 2 * colW, z.getY(), 1, z.getHeight());
        g.setFont(FontManager::getInstance().getUIFontBold(9.0f));
        auto cap = [&](const juce::String& s, int col, juce::Colour c) {
            g.setColour(c);
            g.drawText(s, juce::Rectangle<int>(z.getX() + col * colW, z.getY(), colW, 13),
                       juce::Justification::centred);
        };
        cap("BOW", 0, cBow);
        cap("BLOW", 1, cBlow);
        cap("STRIKE", 2, cStrike);
    }
    panel(resonatorArea_);
    titleStrip(g, resonatorArea_.reduced(14, kPanelPadY), "RESONATOR", "");
    if (responseShown_) {
        panel(responseArea_);
        titleStrip(g, responseArea_.reduced(14, kPanelPadY), "MODAL RESPONSE", "64 partials");
    }

    for (const auto& c : controls_)
        if (c.slider != nullptr && !c.tile.isEmpty())
            sampler_tiles::paint(g, c.tile, 4.0f);

    // Excitation-blend triangle: the dot is the barycentre of the live
    // bow/blow/strike levels; drag it to set the three at once.
    g.setColour(kBorder);
    g.drawRoundedRectangle(blendArea_.toFloat().reduced(0.5f), 4.0f, 1.0f);
    {
        const auto c = triangleCorners();
        const auto& bow = c[0];
        const auto& blow = c[1];
        const auto& strike = c[2];
        g.setColour(kDim.withAlpha(0.5f));
        g.drawLine({bow, blow}, 1.0f);
        g.drawLine({bow, strike}, 1.0f);
        g.drawLine({blow, strike}, 1.0f);
        g.setColour(cBow);
        g.fillEllipse(juce::Rectangle<float>(8, 8).withCentre(bow));
        g.setColour(cBlow);
        g.fillEllipse(juce::Rectangle<float>(8, 8).withCentre(blow));
        g.setColour(cStrike);
        g.fillEllipse(juce::Rectangle<float>(8, 8).withCentre(strike));

        const auto wBow = static_cast<float>(controls_[kBow].slider->getValue());
        const auto wBlow = static_cast<float>(controls_[kBlow].slider->getValue());
        const auto wStrike = static_cast<float>(controls_[kStrike].slider->getValue());
        const float sum = wBow + wBlow + wStrike;
        juce::Point<float> dot = sum > 1.0e-4f
                                     ? (bow * wBow + blow * wBlow + strike * wStrike) / sum
                                     : (bow + blow + strike) / 3.0f;
        const juce::Colour dotCol = sum > 1.0e-4f ? cBow.withMultipliedAlpha(wBow / sum)
                                                        .interpolatedWith(cBlow, wBlow / sum)
                                                        .interpolatedWith(cStrike, wStrike / sum)
                                                  : kText;
        g.setColour(kBg);
        g.fillEllipse(juce::Rectangle<float>(14, 14).withCentre(dot));
        g.setColour(dotCol.withAlpha(1.0f));
        g.fillEllipse(juce::Rectangle<float>(11, 11).withCentre(dot));
        g.setColour(kText);
        g.drawEllipse(juce::Rectangle<float>(11, 11).withCentre(dot), 1.2f);

        g.setColour(kDim);
        g.setFont(FontManager::getInstance().getUIFont(10.0f));
        g.drawText("EXCITATION BLEND", blendArea_.reduced(10, 8), juce::Justification::topLeft);
    }

    // Modal response: partial amplitudes shaped by the resonator controls.
    // Brightness tilts the spectrum, Position combs it, Geometry adds the
    // inharmonic structure, Damping sets the overall level.
    if (responseShown_ && modalVizArea_.getHeight() >= 40) {
        g.setColour(kBorder);
        g.drawRoundedRectangle(modalVizArea_.toFloat().reduced(0.5f), 4.0f, 1.0f);
        auto b = modalVizArea_.reduced(12, 16);
        const auto geometry = static_cast<float>(controls_[kGeometry].slider->getValue());
        const auto brightness = static_cast<float>(controls_[kBrightness].slider->getValue());
        const auto damping = static_cast<float>(controls_[kDamping].slider->getValue());
        const auto position = static_cast<float>(controls_[kPosition].slider->getValue());

        const float rolloff = juce::jmap(brightness, 0.0f, 1.0f, 0.80f, 0.985f);
        const float level = juce::jmap(damping, 0.0f, 1.0f, 0.45f, 1.0f);
        const int n = 40;
        const float bw = b.getWidth() / static_cast<float>(n);
        g.setColour(kReso.withAlpha(0.6f));
        for (int i = 0; i < n; ++i) {
            const auto harmonic = static_cast<float>(i + 1);
            const float comb = std::abs(
                std::sin(juce::MathConstants<float>::pi * harmonic * (0.02f + 0.48f * position)));
            const float structure =
                0.55f + 0.45f * std::abs(std::sin(harmonic * (1.0f + 3.0f * geometry)));
            const float amp = std::pow(rolloff, static_cast<float>(i)) * comb * structure * level;
            const float h = b.getHeight() * juce::jlimit(0.0f, 1.0f, amp);
            g.fillRect(juce::Rectangle<float>(b.getX() + i * bw + 1, b.getBottom() - h, bw - 2, h));
        }
        g.setColour(kDim);
        g.setFont(FontManager::getInstance().getUIFont(10.0f));
    }
}

std::array<juce::Point<float>, 3> MateriaUI::triangleCorners() const {
    auto b = blendArea_.reduced(28);
    return {juce::Point<float>(b.getCentreX(), static_cast<float>(b.getY())),  // bow   (top)
            juce::Point<float>(static_cast<float>(b.getX()),
                               static_cast<float>(b.getBottom())),  // blow  (bottom-left)
            juce::Point<float>(static_cast<float>(b.getRight()),
                               static_cast<float>(b.getBottom()))};  // strike(bottom-right)
}

void MateriaUI::applyBlendDrag(juce::Point<int> p) {
    const auto c = triangleCorners();
    const auto A = c[0], B = c[1], C = c[2];  // bow, blow, strike
    const auto P = p.toFloat();

    // Barycentric weights of P within triangle ABC.
    const auto v0 = B - A, v1 = C - A, v2 = P - A;
    const float d00 = v0.x * v0.x + v0.y * v0.y;
    const float d01 = v0.x * v1.x + v0.y * v1.y;
    const float d11 = v1.x * v1.x + v1.y * v1.y;
    const float d20 = v2.x * v0.x + v2.y * v0.y;
    const float d21 = v2.x * v1.x + v2.y * v1.y;
    const float denom = d00 * d11 - d01 * d01;
    if (std::abs(denom) < 1.0e-6f)
        return;
    float beta = (d11 * d20 - d01 * d21) / denom;   // blow
    float gamma = (d00 * d21 - d01 * d20) / denom;  // strike
    float alpha = 1.0f - beta - gamma;              // bow

    alpha = juce::jlimit(0.0f, 1.0f, alpha);
    beta = juce::jlimit(0.0f, 1.0f, beta);
    gamma = juce::jlimit(0.0f, 1.0f, gamma);

    auto set = [this](int idx, float v) {
        controls_[static_cast<size_t>(idx)].slider->setValue(v, juce::dontSendNotification);
        if (onParameterChanged)
            onParameterChanged(idx, v);
    };
    set(kBow, alpha);
    set(kBlow, beta);
    set(kStrike, gamma);
    repaint();
}

void MateriaUI::mouseDown(const juce::MouseEvent& e) {
    if (blendArea_.contains(e.getPosition()))
        applyBlendDrag(e.getPosition());
}

void MateriaUI::mouseDrag(const juce::MouseEvent& e) {
    if (blendArea_.contains(e.getMouseDownPosition()))
        applyBlendDrag(e.getPosition());
}

juce::String MateriaUI::getTooltip() {
    const auto mouse = getMouseXYRelative();
    if (blendArea_.contains(mouse))
        return "Excitation blend: drag to set the levels of Bow, Blow and Strike together";
    if (responseShown_ && responseArea_.contains(mouse))
        return "Modal response: a sketch of the overtones that the controls produce";
    return {};
}

void MateriaUI::layoutRows(juce::Rectangle<int> area, const std::vector<int>& indices, int rowH,
                           int gap) {
    for (int idx : indices) {
        auto& c = controls_[static_cast<size_t>(idx)];
        c.tile = area.removeFromTop(rowH);
        sampler_tiles::layoutTile(*c.label, *c.slider, c.tile, 7);
        area.removeFromTop(gap);
    }
}

void MateriaUI::setPanelsShown(bool voiceShown, bool responseShown) {
    if (voiceShown == voiceShown_ && responseShown == responseShown_)
        return;
    voiceShown_ = voiceShown;
    responseShown_ = responseShown;
    resized();
    repaint();
}

int MateriaUI::preferredWidth() const {
    return 2 * kPanelGap + kExciterPanelW + kPanelGap + kResonatorPanelW +
           (voiceShown_ ? kVoicePanelW + kPanelGap : 0) +
           (responseShown_ ? kPanelGap + kResponsePanelW : 0);
}

void MateriaUI::resized() {
    // The visualisations absorb the slack while the control stacks sit centred in their
    // columns, shrinking only when the panel is short.
    constexpr int kRowH = 44;
    constexpr int kGap = 6;

    // Padded at the sides only: the header above and the slot's edge below frame the panels.
    auto body = getLocalBounds().reduced(kPanelGap, 0);
    const auto take = [&body](bool shown, int width) {
        if (!shown)
            return juce::Rectangle<int>();
        auto panel = body.removeFromLeft(width);
        body.removeFromLeft(kPanelGap);
        return panel;
    };
    voiceArea_ = take(voiceShown_, kVoicePanelW);
    exciterArea_ = take(true, kExciterPanelW);
    resonatorArea_ = take(true, kResonatorPanelW);
    responseArea_ = responseShown_ ? body : juce::Rectangle<int>();

    // Centre a stack of `rows` rows (rowH + gap each) within `col`, keeping a
    // common top across columns so the grid stays aligned.
    auto rowStack = [](juce::Rectangle<int> col, int rows, int rowH) {
        const int stackH = rows * rowH + (rows - 1) * kGap;
        const int top = col.getY() + juce::jmax(0, (col.getHeight() - stackH) / 2);
        return juce::Rectangle<int>(col.getX(), top, col.getWidth(), stackH);
    };

    auto bodyPanel = [](juce::Rectangle<int> panel) {
        auto a = panel.reduced(12, kPanelPadY).withTrimmedBottom(kPanelPadBottom - kPanelPadY);
        a.removeFromTop(kTitleH);
        return a;
    };

    // Value boxes in pairs, three rows centred in @p panel; -1 leaves a cell empty.
    const auto pairGrid = [&](juce::Rectangle<int> panel,
                              const std::array<std::array<int, 2>, 3>& rows) {
        auto a = bodyPanel(panel);
        const int rowH = juce::jmin(kRowH, (a.getHeight() - 2 * kGap) / 3);
        const int colW = (a.getWidth() - kTileGap) / 2;
        auto stack = rowStack(a, 3, rowH);
        for (const auto& row : rows) {
            auto line = stack.removeFromTop(rowH);
            stack.removeFromTop(kGap);
            for (int idx : row) {
                auto cell = line.removeFromLeft(colW);
                line.removeFromLeft(kTileGap);
                if (idx < 0)
                    continue;
                auto& c = controls_[static_cast<size_t>(idx)];
                c.tile = cell;
                sampler_tiles::layoutTile(*c.label, *c.slider, c.tile, 7);
            }
        }
    };

    // VOICE: a row each for the contour, the pitch and the output.
    for (int idx : {kContour, kSignature, kPitch, kFine, kLevel, kVelAmp}) {
        auto& c = controls_[static_cast<size_t>(idx)];
        c.label->setVisible(voiceShown_);
        c.slider->setVisible(voiceShown_);
        c.tile = {};
    }
    if (voiceShown_)
        pairGrid(voiceArea_, {{{kContour, kSignature}, {kPitch, kFine}, {kLevel, kVelAmp}}});

    // EXCITER: blend pad on the LEFT, Bow/Blow/Strike columns beside it. The pad
    // fills the full height; the columns centre their rows against a 3-row grid.
    {
        auto a = bodyPanel(exciterArea_);
        blendArea_ = a.removeFromLeft(juce::jmax(110, a.getWidth() * 3 / 8));
        a.removeFromLeft(10);
        exciterColsArea_ = a;  // caption strip + the three columns
        a.removeFromTop(15);   // column-label strip
        int colW = a.getWidth() / 3;
        bowCol_ = a.removeFromLeft(colW).reduced(3, 0);
        blowCol_ = a.removeFromLeft(colW).reduced(3, 0);
        strikeCol_ = a.reduced(3, 0);
        // Three rows shrink to the column rather than spill under the panel.
        const int rowH = juce::jmin(kRowH, (strikeCol_.getHeight() - 2 * kGap) / 3);
        layoutRows(rowStack(bowCol_, 3, rowH), {kBow, kBowTimbre}, rowH, kGap);
        layoutRows(rowStack(blowCol_, 3, rowH), {kBlow, kBlowFlow, kBlowTimbre}, rowH, kGap);
        layoutRows(rowStack(strikeCol_, 3, rowH), {kStrike, kStrikeMallet, kStrikeTimbre}, rowH,
                   kGap);
    }

    pairGrid(resonatorArea_, {{{kGeometry, kBrightness}, {kDamping, kPosition}, {kSpace, -1}}});

    modalVizArea_ = {};
    if (responseShown_)
        modalVizArea_ = bodyPanel(responseArea_);
}

}  // namespace magda::daw::ui
