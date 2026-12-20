// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <memory>

#include "compiled/CompiledPluginPresentation.hpp"

namespace magda::daw::ui {

/**
 * @brief Key's faceplate: one octave from C, the scale's keys lit, the root dotted, and the notes
 *        the device is sounding marked (#3756).
 */
class MidiKeyKeyboardPanel final : public juce::Component, public CompiledDevicePanel {
  public:
    MidiKeyKeyboardPanel() = default;

    juce::Component& component() override {
        return *this;
    }
    void updateFromDevice(const magda::DeviceInfo& device) override;
    void bindDevice(std::shared_ptr<magda::daw::audio::MagdaDevice> device) override;
    void setOnParameterChanged(std::function<void(int, float)>) override {}
    int preferredHeight() const override {
        return 140;
    }

    void paint(juce::Graphics& g) override;

    /// The pitch classes, as bits 0 (C) to 11 (B), of @p scaleIndex's scale from @p root.
    static std::uint16_t scalePitchClasses(int root, int scaleIndex);

  private:
    int root_ = 0;
    std::uint16_t scale_ = 0;
    std::uint16_t sounding_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiKeyKeyboardPanel)
};

}  // namespace magda::daw::ui
