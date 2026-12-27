// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>

#include "compiled/CompiledPluginPresentation.hpp"

namespace magda::daw::ui {

/**
 * @brief A playable 88-key faceplate: keys lit while held and fading as they ring, and the
 * sustain pedal.
 *
 * A press plays a key and a drag each key it reaches; a click on the pedal puts it down or up.
 *
 * Reads the device's KeysTelemetry. With Strings::Shown, each key's string and damper stand over
 * it.
 */
class PianoKeyboardPanel final : public juce::Component,
                                 public juce::TooltipClient,
                                 public CompiledDevicePanel,
                                 private juce::Timer {
  public:
    enum class Strings { Hidden, Shown };

    explicit PianoKeyboardPanel(Strings strings);

    juce::Component& component() override {
        return *this;
    }
    void updateFromDevice(const DeviceInfo&) override {}
    void bindDevice(std::shared_ptr<daw::audio::MagdaDevice> device) override;
    void setOnAudition(std::function<void(const juce::MidiMessage&)> audition) override {
        audition_ = std::move(audition);
    }
    void setOnParameterChanged(std::function<void(int, float)>) override {}
    int preferredHeight() const override {
        return 90;
    }

    juce::String getTooltip() override;
    void resized() override;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

  private:
    void timerCallback() override;
    /// The key under @p position, or -1.
    int noteAt(juce::Point<float> position) const;
    /// Lets go of the key the mouse holds and presses @p note, -1 for none.
    void playNote(int note);
    void send(const juce::MidiMessage& message) const;
    void paintStrings(juce::Graphics& g) const;
    void paintKeys(juce::Graphics& g) const;
    void paintPedal(juce::Graphics& g) const;
    juce::Colour keyColour(int note, juce::Colour base) const;

    const bool showsStrings_;
    std::shared_ptr<daw::audio::MagdaDevice> device_;
    std::array<float, 128> levels_{};
    std::array<bool, 128> down_{};
    float sustain_ = 0.0f;
    std::function<void(const juce::MidiMessage&)> audition_;
    int playedNote_ = -1;
    bool playing_ = false;  ///< The mouse went down on the keys and is still down.
    juce::Rectangle<float> strings_, keys_, pedal_;
};

}  // namespace magda::daw::ui
