// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/StruckInstrumentUI.hpp"

#include <algorithm>
#include <cmath>

#include "audio/plugins/compiled/MagdaCompiledPolyInstrument.hpp"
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
const juce::Colour kExc{0xffd6a24c};   // exciter accent (amber)
const juce::Colour kReso{0xff5b8fd0};  // resonator accent (blue)

constexpr int kColumnPanelW = 150;
constexpr int kBodyPanelW = 240;
constexpr int kRowH = 44;
constexpr int kGap = 6;
constexpr int kPanelGap = 8;
/// Less under the last row than over the section title: the slot's edge frames it (#3144).
constexpr int kPanelPadBottom = 4;

constexpr const char* kDevices[] = {"magda_marimba", "magda_djembe", "magda_bell"};

// UI label from the host slot name ("strike_position" -> "Position",
// "decay" -> "Decay", "inharmonicity" -> "Inharmonicity").
juce::String displayLabel(const juce::String& hostName) {
    juce::String role = hostName.startsWith("strike_")
                            ? hostName.fromFirstOccurrenceOf("_", false, false)
                            : hostName;
    auto words = juce::StringArray::fromTokens(role.replaceCharacter('_', ' '), " ", "");
    for (auto& w : words)
        if (w.isNotEmpty())
            w = w.substring(0, 1).toUpperCase() + w.substring(1);
    return words.joinIntoString(" ");
}
}  // namespace

bool StruckInstrumentUI::handles(const juce::String& pluginId) {
    const auto matchesPluginId = [&pluginId](const char* id) {
        return pluginId.equalsIgnoreCase(id);
    };
    return std::ranges::any_of(kDevices, matchesPluginId);
}

StruckInstrumentUI::StruckInstrumentUI(const juce::String& pluginId)
    : kind_(pluginId.equalsIgnoreCase("magda_djembe") ? Kind::Djembe
            : pluginId.equalsIgnoreCase("magda_bell") ? Kind::Bell
                                                      : Kind::Marimba) {
    // Slot membership matches each device's voiceSlotInfos() order, with Gain
    // appended by MagdaCompiledPolyInstrument.
    if (kind_ == Kind::Djembe) {
        exciterSlots_ = {0, 1};       // Position, Sharpness
        resonatorSlots_ = {2, 3, 4};  // Decay, Spacing, Inharmonicity
        gainSlot_ = 5;
    } else {                        // Marimba / Bell
        exciterSlots_ = {0, 1, 2};  // Position, Tone, Sharpness
        resonatorSlots_ = {3};      // Decay
        gainSlot_ = 4;
    }
    ensureControls(gainSlot_ + 1);

    const auto help = [this](int index, const juce::String& text) {
        auto& control = controls_[static_cast<size_t>(index)];
        control.label->setTooltip(text);
        control.slider->setTooltip(text);
    };
    help(kPositionSlot, kind_ == Kind::Djembe
                            ? "Position: where the hit lands. 0 is the centre, 1 is the edge"
                            : "Position: where the hit lands, which changes the overtones");
    if (kind_ == Kind::Djembe) {
        help(1, "Sharpness: how hard the hit is. Higher values make a sharper attack");
        help(2, "Decay: how long the drum rings");
        help(3, "Spacing: the distance between the overtones. Higher values sound more metallic");
        help(4, "Inharmonicity: spreads the high overtones further apart");
    } else {
        help(1, "Tone: the brightness of the hit");
        help(2, "Sharpness: how hard the hit is. Higher values make a sharper attack");
        help(3, kind_ == Kind::Bell ? "Decay: how long the bell rings"
                                    : "Decay: how long the bar rings");
    }
    help(gainSlot_, "Gain: the output level of the device");
}

StruckInstrumentUI::~StruckInstrumentUI() {
    stopTimer();
}

void StruckInstrumentUI::lookAndFeelChanged() {
    for (auto& control : controls_) {
        if (control.label)
            control.label->setColour(juce::Label::textColourId, kDim);
        if (control.slider)
            control.slider->setTextColour(ActiveTheme::getColour(ActiveTheme::DEVICE_VALUE_TEXT));
    }
    repaint();
}

void StruckInstrumentUI::ensureControls(int count) {
    while (static_cast<int>(controls_.size()) < count) {
        const int idx = static_cast<int>(controls_.size());
        Control c;
        c.label = std::make_unique<juce::Label>();
        c.label->setColour(juce::Label::textColourId, kDim);
        c.label->setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(*c.label);

        c.slider = std::make_unique<LinkableTextSlider>();
        sampler_tiles::styleValue(*c.slider);
        c.slider->setParamIndex(idx);
        c.slider->onValueChanged = [this, idx](double v) {
            if (onParameterChanged)
                onParameterChanged(idx, static_cast<float>(v));
            repaint();  // body strike dot tracks the Position knob
        };
        addAndMakeVisible(*c.slider);
        controls_.push_back(std::move(c));
    }
    slotMin_.resize(controls_.size(), 0.0f);
    slotMax_.resize(controls_.size(), 1.0f);
}

void StruckInstrumentUI::updateFromParameters(const std::vector<magda::ParameterInfo>& params) {
    for (const auto& info : params) {
        if (info.paramIndex < 0 || info.paramIndex >= static_cast<int>(controls_.size()))
            continue;
        auto& c = controls_[static_cast<size_t>(info.paramIndex)];
        c.label->setText(displayLabel(info.name), juce::dontSendNotification);
        c.slider->setParameterInfo(info);
        c.slider->setValue(info.currentValue, juce::dontSendNotification);
        slotMin_[static_cast<size_t>(info.paramIndex)] = info.minValue;
        slotMax_[static_cast<size_t>(info.paramIndex)] = info.maxValue;
    }
    resized();
    repaint();
}

std::vector<LinkableTextSlider*> StruckInstrumentUI::getLinkableSliders() {
    std::vector<LinkableTextSlider*> out;
    out.reserve(controls_.size());
    for (auto& c : controls_)
        out.push_back(c.slider.get());
    return out;
}

int StruckInstrumentUI::preferredContentWidth() const {
    return kPanelGap + (controlsShown_ ? 2 * (kColumnPanelW + kPanelGap) : 0) +
           (bodyShown_ ? kBodyPanelW + kPanelGap : 0);
}

void StruckInstrumentUI::setPanelsShown(bool controlsShown, bool bodyShown) {
    if (controlsShown == controlsShown_ && bodyShown == bodyShown_)
        return;
    controlsShown_ = controlsShown;
    bodyShown_ = bodyShown;
    resized();
    repaint();
}

void StruckInstrumentUI::setLivePlugin(
    magda::daw::audio::compiled::MagdaCompiledPolyInstrument* plugin) {
    plugin_ = plugin;
    if (plugin_ != nullptr) {
        lastStrikePulse_ = plugin_->strikePulse();
        startTimerHz(30);
    } else {
        stopTimer();
    }
}

void StruckInstrumentUI::timerCallback() {
    if (plugin_ != nullptr) {
        const auto pulse = plugin_->strikePulse();
        if (pulse != lastStrikePulse_) {
            lastStrikePulse_ = pulse;
            flash_ = 1.0f;
        }
    }
    if (flash_ > 0.01f) {
        flash_ *= 0.82f;
        repaint(bodyArea_);
    } else if (flash_ != 0.0f) {
        flash_ = 0.0f;
        repaint(bodyArea_);
    }
}

float StruckInstrumentUI::positionValue() const {
    if (kPositionSlot >= static_cast<int>(controls_.size()))
        return 0.0f;
    return juce::jlimit(0.0f, 1.0f,
                        static_cast<float>(controls_[kPositionSlot].slider->getValue()));
}

float StruckInstrumentUI::decayNorm() const {
    const int s = resonatorSlots_.empty() ? -1 : resonatorSlots_[0];  // Decay is first reso slot
    if (s < 0 || s >= static_cast<int>(controls_.size()))
        return 0.0f;
    const float lo = slotMin_[static_cast<size_t>(s)];
    const float hi = slotMax_[static_cast<size_t>(s)];
    if (hi <= lo)
        return 0.0f;
    return juce::jlimit(
        0.0f, 1.0f,
        (static_cast<float>(controls_[static_cast<size_t>(s)].slider->getValue()) - lo) /
            (hi - lo));
}

// The body graphic occupies the body panel minus padding and a caption strip.
namespace {
juce::Rectangle<float> graphicRect(juce::Rectangle<int> bodyArea) {
    return bodyArea.reduced(18).withTrimmedBottom(14).toFloat();
}
}  // namespace

juce::Point<float> StruckInstrumentUI::strikePoint() const {
    const auto gr = graphicRect(bodyArea_);
    const float pos = positionValue();
    switch (kind_) {
        case Kind::Marimba: {
            const float y = gr.getY() + gr.getHeight() * 0.40f;  // bar centre
            return {gr.getX() + pos * gr.getWidth(), y};
        }
        case Kind::Djembe: {
            const auto c = gr.getCentre();
            const float maxR = juce::jmin(gr.getWidth(), gr.getHeight()) * 0.45f;
            const float r = pos * maxR;
            return {c.x + std::cos(djembeAngle_) * r, c.y + std::sin(djembeAngle_) * r};
        }
        case Kind::Bell:
        default:
            return {gr.getCentreX(), gr.getBottom() - pos * gr.getHeight()};
    }
}

void StruckInstrumentUI::setPositionFromPoint(juce::Point<int> p) {
    const auto gr = graphicRect(bodyArea_);
    const auto pf = p.toFloat();
    float pos = 0.0f;
    switch (kind_) {
        case Kind::Marimba:
            pos = (pf.x - gr.getX()) / juce::jmax(1.0f, gr.getWidth());
            break;
        case Kind::Djembe: {
            const auto c = gr.getCentre();
            const float maxR = juce::jmin(gr.getWidth(), gr.getHeight()) * 0.45f;
            const auto v = pf - c;
            pos = v.getDistanceFromOrigin() / juce::jmax(1.0f, maxR);
            // Track the drag direction so the dot follows the mouse rather than
            // snapping to a fixed axis; ignore the angle near the centre where it
            // is ill-defined (avoids jitter / sudden flips).
            if (v.getDistanceFromOrigin() > 3.0f)
                djembeAngle_ = std::atan2(v.y, v.x);
            break;
        }
        case Kind::Bell:
            pos = (gr.getBottom() - pf.y) / juce::jmax(1.0f, gr.getHeight());
            break;
    }
    pos = juce::jlimit(0.0f, 1.0f, pos);
    if (kPositionSlot < static_cast<int>(controls_.size())) {
        controls_[kPositionSlot].slider->setValue(pos, juce::dontSendNotification);
        if (onParameterChanged)
            onParameterChanged(kPositionSlot, pos);
        repaint();
    }
}

void StruckInstrumentUI::paintBody(juce::Graphics& g) {
    const auto gr = graphicRect(bodyArea_);
    const float decay = decayNorm();
    const auto strike = strikePoint();

    g.setColour(kText.withAlpha(0.85f));
    juce::Path body;
    switch (kind_) {
        case Kind::Marimba: {
            // Tone bar + resonator tube beneath it.
            const float barH = juce::jmin(30.0f, gr.getHeight() * 0.3f);
            juce::Rectangle<float> bar(gr.getX(), gr.getY() + gr.getHeight() * 0.40f - barH * 0.5f,
                                       gr.getWidth(), barH);
            body.addRoundedRectangle(bar, 5.0f);
            const float tubeW = gr.getWidth() * 0.5f;
            juce::Rectangle<float> tube(gr.getCentreX() - tubeW * 0.5f, bar.getBottom() + 6.0f,
                                        tubeW, gr.getHeight() * 0.32f);
            g.setColour(kPanel.brighter(0.18f));
            g.fillRoundedRectangle(tube, 4.0f);
            g.setColour(kBorder);
            g.drawRoundedRectangle(tube.reduced(0.5f), 4.0f, 1.0f);
            g.setColour(kExc.withAlpha(0.20f));
            g.fillPath(body);
            g.setColour(kText.withAlpha(0.85f));
            g.strokePath(body, juce::PathStrokeType(1.4f));
            break;
        }
        case Kind::Djembe: {
            // Top-down membrane: filled disc with concentric rings.
            const auto c = gr.getCentre();
            const float r = juce::jmin(gr.getWidth(), gr.getHeight()) * 0.45f;
            g.setColour(kExc.withAlpha(0.12f));
            g.fillEllipse(juce::Rectangle<float>(2 * r, 2 * r).withCentre(c));
            g.setColour(kBorder);
            for (int i = 1; i <= 4; ++i) {
                const float rr = r * static_cast<float>(i) / 4.0f;
                g.drawEllipse(juce::Rectangle<float>(2 * rr, 2 * rr).withCentre(c), 1.0f);
            }
            g.setColour(kText.withAlpha(0.85f));
            g.drawEllipse(juce::Rectangle<float>(2 * r, 2 * r).withCentre(c), 1.6f);
            break;
        }
        case Kind::Bell: {
            // Bell cross-section: narrow crown flaring to a wide rim.
            const float cx = gr.getCentreX();
            const float top = gr.getY() + gr.getHeight() * 0.06f;
            const float bot = gr.getBottom();
            const float crownW = gr.getWidth() * 0.16f;
            const float rimW = gr.getWidth() * 0.78f;
            body.startNewSubPath(cx - crownW * 0.5f, top);
            body.cubicTo(cx - crownW * 0.5f, top + (bot - top) * 0.35f, cx - rimW * 0.5f,
                         bot - (bot - top) * 0.30f, cx - rimW * 0.5f, bot);
            body.lineTo(cx + rimW * 0.5f, bot);
            body.cubicTo(cx + rimW * 0.5f, bot - (bot - top) * 0.30f, cx + crownW * 0.5f,
                         top + (bot - top) * 0.35f, cx + crownW * 0.5f, top);
            body.closeSubPath();
            g.setColour(kExc.withAlpha(0.16f));
            g.fillPath(body);
            g.setColour(kText.withAlpha(0.85f));
            g.strokePath(body, juce::PathStrokeType(1.4f));
            // Crown cap.
            g.fillEllipse(
                juce::Rectangle<float>(crownW * 0.8f, crownW * 0.5f).withCentre({cx, top}));
            break;
        }
    }

    // Decay cue: a faint resonance ring around the strike point, growing with
    // Decay; and the strike flash on top.
    const float ringR = 8.0f + decay * 26.0f;
    g.setColour(kReso.withAlpha(0.10f + 0.18f * decay));
    g.drawEllipse(juce::Rectangle<float>(2 * ringR, 2 * ringR).withCentre(strike), 1.4f);

    if (flash_ > 0.0f) {
        const float fr = 10.0f + flash_ * 16.0f;
        g.setColour(kExc.withAlpha(0.55f * flash_));
        g.fillEllipse(juce::Rectangle<float>(2 * fr, 2 * fr).withCentre(strike));
    }

    // Strike dot.
    g.setColour(kBg);
    g.fillEllipse(juce::Rectangle<float>(13, 13).withCentre(strike));
    g.setColour(kExc);
    g.fillEllipse(juce::Rectangle<float>(10, 10).withCentre(strike));
    g.setColour(kText);
    g.drawEllipse(juce::Rectangle<float>(10, 10).withCentre(strike), 1.3f);

    // Caption.
    g.setColour(kDim);
    g.setFont(FontManager::getInstance().getUIFont(9.5f));
    g.drawText("STRIKE POSITION", bodyArea_.reduced(10, 6), juce::Justification::bottomLeft, false);
}

void StruckInstrumentUI::paint(juce::Graphics& g) {
    g.fillAll(kBg);

    auto panel = [&](juce::Rectangle<int> r) {
        g.setColour(kPanel);
        g.fillRoundedRectangle(r.toFloat(), 6.0f);
        g.setColour(kBorder);
        g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 6.0f, 1.0f);
    };

    for (const auto& area : {bodyArea_, exciterArea_, resonatorArea_})
        if (!area.isEmpty())
            panel(area);

    auto sectionTitle = [&](juce::Rectangle<int> a, const juce::String& s, juce::Colour c) {
        g.setColour(c);
        g.setFont(FontManager::getInstance().getUIFontBold(9.5f));
        g.drawText(s, a.reduced(12, 8).removeFromTop(13), juce::Justification::topLeft, false);
    };
    if (controlsShown_) {
        sectionTitle(exciterArea_, "EXCITER", kExc);
        sectionTitle(resonatorArea_, "RESONATOR", kReso);
    }

    for (const auto& c : controls_)
        if (c.slider != nullptr && !c.tile.isEmpty())
            sampler_tiles::paint(g, c.tile, 4.0f);

    if (bodyShown_)
        paintBody(g);
}

void StruckInstrumentUI::layoutColumn(juce::Rectangle<int> area, const std::vector<int>& slots,
                                      int rowH, int gap) {
    const int rows = static_cast<int>(slots.size());
    if (rows == 0)
        return;
    // A column with more rows than the body has room for shrinks them rather than spilling out.
    rowH = juce::jmin(rowH, (area.getHeight() - (rows - 1) * gap) / rows);
    const int stackH = rows * rowH + (rows - 1) * gap;
    const int top = area.getY() + juce::jmax(0, (area.getHeight() - stackH) / 2);
    juce::Rectangle<int> stack(area.getX(), top, area.getWidth(), stackH);
    for (int slot : slots) {
        if (slot < 0 || slot >= static_cast<int>(controls_.size()))
            continue;
        auto& c = controls_[static_cast<size_t>(slot)];
        c.tile = stack.removeFromTop(rowH);
        sampler_tiles::layoutTile(*c.label, *c.slider, c.tile);
        c.label->setVisible(true);
        c.slider->setVisible(true);
        stack.removeFromTop(gap);
    }
}

void StruckInstrumentUI::resized() {
    // Padded at the sides only: the header above and the slot's edge below frame the panels.
    auto r = getLocalBounds().reduced(kPanelGap, 0);
    exciterArea_ = resonatorArea_ = bodyArea_ = {};
    if (controlsShown_) {
        exciterArea_ = r.removeFromLeft(kColumnPanelW);
        r.removeFromLeft(kPanelGap);
        resonatorArea_ = r.removeFromLeft(kColumnPanelW);
        r.removeFromLeft(kPanelGap);
    }
    if (bodyShown_)
        bodyArea_ = r;

    for (auto& c : controls_) {
        c.tile = {};
        c.label->setVisible(false);
        c.slider->setVisible(false);
    }
    if (!controlsShown_)
        return;

    auto column = [](juce::Rectangle<int> panel) {
        auto a = panel.reduced(12, 8).withTrimmedBottom(kPanelPadBottom - 8);
        a.removeFromTop(18);  // section title
        return a;
    };
    layoutColumn(column(exciterArea_), exciterSlots_, kRowH, kGap);
    layoutColumn(column(resonatorArea_), resonatorSlots_, kRowH, kGap);
}

juce::String StruckInstrumentUI::getTooltip() {
    if (bodyArea_.contains(getMouseXYRelative()))
        return "Drag to set where the hit lands (Position)";
    return {};
}

void StruckInstrumentUI::mouseDown(const juce::MouseEvent& e) {
    if (bodyArea_.contains(e.getPosition()))
        setPositionFromPoint(e.getPosition());
}

void StruckInstrumentUI::mouseDrag(const juce::MouseEvent& e) {
    if (bodyArea_.contains(e.getMouseDownPosition()))
        setPositionFromPoint(e.getPosition());
}

}  // namespace magda::daw::ui
