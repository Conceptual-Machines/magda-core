// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <vector>

#include "slot/DeviceFaceplateRegistry.hpp"
#include "ui/components/common/LinkableTextSlider.hpp"

namespace magda::daw::ui {

/**
 * @brief The Transient faceplate (#3721): the last half second of input and output, the attack
 *        and sustain gain under them, and one row of controls.
 */
class TransientUI : public DeviceFaceplate, public juce::TooltipClient, private juce::Timer {
  public:
    static constexpr const char* kPluginId = "magda_transient";

    TransientUI();
    ~TransientUI() override;

    void updateFromParameters(const std::vector<magda::ParameterInfo>& parameters) override;
    std::vector<LinkableTextSlider*> getLinkableSliders() override;
    int preferredWidth() const override {
        return 500;
    }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;
    juce::String getTooltip() override;

  private:
    static constexpr int kControlCount = 6;

    struct Control {
        juce::Label label;
        LinkableTextSlider slider{TextSlider::Format::Decimal};
    };

    void timerCallback() override;
    void applyColours();
    void paintLevels(juce::Graphics& g) const;
    void paintGains(juce::Graphics& g) const;
    float frameValue(int frame, int field) const;

    std::array<Control, kControlCount> controls_;
    bool configured_ = false;

    /// The frames on show, oldest first.
    std::vector<float> frames_;
    std::size_t lastPosition_ = 0;
    juce::Rectangle<int> levelArea_, gainArea_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TransientUI)
};

}  // namespace magda::daw::ui
