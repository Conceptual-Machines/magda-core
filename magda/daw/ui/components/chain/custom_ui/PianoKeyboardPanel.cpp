// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "custom_ui/PianoKeyboardPanel.hpp"

#include <algorithm>
#include <cmath>

#include "devices/keys/KeysTelemetry.hpp"
#include "plugins/MagdaDevice.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {

using devices::keys::KeysTelemetry;

constexpr int kLowest = 21, kHighest = 108;  // A0 to C8
constexpr int kWhiteKeys = 52;
constexpr int kHighestDamped = 88;  // A grand's top strings have no dampers.
constexpr float kKeysHeight = 64.0f;
constexpr float kPedalRow = 26.0f;
constexpr float kMinStringsHeight = 30.0f;

using ColourId = std::remove_const_t<decltype(ActiveTheme::DEVICE_TEXT)>;

juce::Colour colour(ColourId id) {
    return ActiveTheme::getColour(id);
}

bool isBlack(int note) {
    const int pc = note % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

/** @brief Calls @p visit(note, x) for every key: a white key's left edge, a black key's centre. */
template <typename Visit> void forEachKey(juce::Rectangle<float> keys, Visit&& visit) {
    const float w = keys.getWidth() / static_cast<float>(kWhiteKeys);
    float x = keys.getX();
    for (int note = kLowest; note <= kHighest; ++note) {
        visit(note, x);
        if (!isBlack(note))
            x += w;
    }
}

juce::Rectangle<float> blackKeyBounds(juce::Rectangle<float> keys, float centre) {
    const float w = keys.getWidth() / static_cast<float>(kWhiteKeys);
    return {centre - w * 0.32f, keys.getY(), w * 0.64f, keys.getHeight() * 0.62f};
}

}  // namespace

PianoKeyboardPanel::PianoKeyboardPanel(Strings strings) : showsStrings_(strings == Strings::Shown) {
    startTimerHz(30);
}

juce::String PianoKeyboardPanel::getTooltip() {
    return "Click or drag to play; click the pedal to hold or lift it";
}

void PianoKeyboardPanel::bindDevice(std::shared_ptr<daw::audio::MagdaDevice> device) {
    // The slot unbinds as it goes away, with the mouse perhaps still on a key.
    if (device == nullptr)
        playNote(-1);
    device_ = std::move(device);
}

void PianoKeyboardPanel::send(const juce::MidiMessage& message) const {
    if (audition_)
        audition_(message);
}

int PianoKeyboardPanel::noteAt(juce::Point<float> position) const {
    if (!keys_.contains(position))
        return -1;
    const float w = keys_.getWidth() / static_cast<float>(kWhiteKeys);
    int white = -1, black = -1;
    forEachKey(keys_, [&](int note, float x) {
        if (isBlack(note)) {
            if (blackKeyBounds(keys_, x).contains(position))
                black = note;
        } else if (position.x >= x && position.x < x + w) {
            white = note;
        }
    });
    return black >= 0 ? black : white;
}

void PianoKeyboardPanel::playNote(int note) {
    constexpr juce::uint8 kVelocity = 100;  // As the piano roll's keys.
    if (note == playedNote_)
        return;
    if (playedNote_ >= 0)
        send(juce::MidiMessage::noteOff(1, playedNote_));
    playedNote_ = note;
    if (note >= 0)
        send(juce::MidiMessage::noteOn(1, note, kVelocity));
}

void PianoKeyboardPanel::mouseDown(const juce::MouseEvent& event) {
    if (!event.mods.isLeftButtonDown() || event.mods.isPopupMenu())
        return;
    if (pedal_.contains(event.position)) {
        constexpr int kSustainPedal = 64;
        send(juce::MidiMessage::controllerEvent(1, kSustainPedal, sustain_ < 0.5f ? 127 : 0));
        return;
    }
    playing_ = keys_.contains(event.position);
    if (playing_)
        playNote(noteAt(event.position));
}

void PianoKeyboardPanel::mouseDrag(const juce::MouseEvent& event) {
    if (playing_)
        playNote(noteAt(event.position));
}

void PianoKeyboardPanel::mouseUp(const juce::MouseEvent&) {
    playing_ = false;
    playNote(-1);
}

void PianoKeyboardPanel::resized() {
    // Keys of a set height with the pedal under them: centred, or at the foot of their strings.
    auto area = getLocalBounds().reduced(8, 8).toFloat();
    const float height = std::min(kKeysHeight, area.getHeight() - kPedalRow);
    strings_ = {};
    if (showsStrings_ && area.getHeight() - height - kPedalRow >= kMinStringsHeight)
        strings_ = area.removeFromTop(area.getHeight() - height - kPedalRow).withTrimmedBottom(3);
    auto column = area.withSizeKeepingCentre(area.getWidth(), height + kPedalRow);
    keys_ = column.removeFromTop(height);
    column.removeFromTop(6.0f);
    pedal_ = column.removeFromLeft(46.0f);
}

void PianoKeyboardPanel::paint(juce::Graphics& g) {
    g.setColour(colour(ActiveTheme::DEVICE_GRAPH_BG));
    g.fillRect(getLocalBounds());
    if (!strings_.isEmpty())
        paintStrings(g);
    paintKeys(g);
    paintPedal(g);
}

juce::Colour PianoKeyboardPanel::keyColour(int note, juce::Colour base) const {
    const auto lit = colour(ActiveTheme::DEVICE_AMBER);
    const auto i = static_cast<size_t>(note);
    if (down_[i])
        return lit;
    return levels_[i] > 0.0f ? base.interpolatedWith(lit, 0.25f + 0.75f * levels_[i]) : base;
}

void PianoKeyboardPanel::paintStrings(juce::Graphics& g) const {
    constexpr float kDamperHeight = 5.0f, kDamperLift = 5.0f, kDamperSeat = 9.0f;
    const auto lit = colour(ActiveTheme::DEVICE_AMBER);
    const auto rest = colour(ActiveTheme::DEVICE_DIM2);
    const auto felt = colour(ActiveTheme::DEVICE_DIM);
    const float halfKey = keys_.getWidth() / static_cast<float>(kWhiteKeys) * 0.5f;

    forEachKey(keys_, [&](int note, float x) {
        const auto i = static_cast<size_t>(note);
        const float centre = isBlack(note) ? x : x + halfKey;
        const float pitch = static_cast<float>(note - kLowest) / (kHighest - kLowest);
        const float top = strings_.getY() + strings_.getHeight() * 0.76f * std::pow(pitch, 0.7f);
        const float width = 1.7f - pitch;

        const bool ringing = levels_[i] > 0.0f;
        g.setColour(ringing ? lit.withMultipliedAlpha(0.4f + 0.6f * levels_[i])
                            : rest.withMultipliedAlpha(0.5f + 0.3f * sustain_));
        g.fillRect(centre - width * 0.5f, top, width, strings_.getBottom() - top);

        if (note > kHighestDamped)
            return;
        const float lift = kDamperLift * (down_[i] ? 1.0f : sustain_);
        g.setColour(felt);
        g.fillRect(centre - 1.6f, strings_.getBottom() - kDamperSeat - lift, 3.2f, kDamperHeight);
    });
}

void PianoKeyboardPanel::paintKeys(juce::Graphics& g) const {
    const float w = keys_.getWidth() / static_cast<float>(kWhiteKeys);
    const auto white = colour(ActiveTheme::DEVICE_SLIDER_TRACK).brighter(0.6f);
    const auto black = colour(ActiveTheme::DEVICE_GRAPH_BG);

    // White keys, then the black ones over them.
    forEachKey(keys_, [&](int note, float x) {
        if (isBlack(note))
            return;
        const juce::Rectangle<float> key(x, keys_.getY(), w, keys_.getHeight());
        g.setColour(keyColour(note, white));
        g.fillRect(key.reduced(0.5f, 0.0f));
    });
    forEachKey(keys_, [&](int note, float x) {
        if (!isBlack(note))
            return;
        g.setColour(keyColour(note, black));
        g.fillRect(blackKeyBounds(keys_, x));
    });
}

void PianoKeyboardPanel::paintPedal(juce::Graphics& g) const {
    const auto up = colour(ActiveTheme::DEVICE_SLIDER_TRACK);
    g.setColour(up.interpolatedWith(colour(ActiveTheme::DEVICE_AMBER), sustain_));
    g.fillRoundedRectangle(pedal_, 4.0f);
    g.setColour(sustain_ >= 0.5f ? colour(ActiveTheme::DEVICE_GRAPH_BG)
                                 : colour(ActiveTheme::DEVICE_DIM2));
    g.setFont(FontManager::getInstance().getMonoFont(9.0f));
    g.drawText("PEDAL", pedal_, juce::Justification::centred, false);
}

void PianoKeyboardPanel::timerCallback() {
    const auto* t =
        device_ != nullptr
            ? dynamic_cast<const KeysTelemetry*>(device_->telemetry(KeysTelemetry::kKey))
            : nullptr;
    if (t == nullptr)
        return;
    // Compared against what was last painted, so a slow fade still reaches the screen.
    const auto moved = [](float now, float painted) {
        return std::abs(now - painted) > 0.01f || (now == 0.0f) != (painted == 0.0f);
    };
    bool changed = moved(t->sustain(), sustain_);
    for (int n = kLowest; n <= kHighest && !changed; ++n) {
        const auto i = static_cast<size_t>(n);
        changed = moved(t->level(n), levels_[i]) || t->down(n) != down_[i];
    }
    if (!changed)
        return;
    sustain_ = t->sustain();
    for (int n = kLowest; n <= kHighest; ++n) {
        levels_[static_cast<size_t>(n)] = t->level(n);
        down_[static_cast<size_t>(n)] = t->down(n);
    }
    repaint();
}

}  // namespace magda::daw::ui
