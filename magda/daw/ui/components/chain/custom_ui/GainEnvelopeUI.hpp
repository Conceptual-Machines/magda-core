// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <vector>

#include "core/DeviceInfo.hpp"
#include "slot/DeviceFaceplateRegistry.hpp"
#include "ui/components/chain/modulation/LFOCurveEditor.hpp"
#include "ui/components/common/LinkableTextSlider.hpp"

namespace magda::daw::ui {

/**
 * @brief The Gain Envelope faceplate (#3720): the gain curve over a scope of the signal, a meter
 *        of the applied gain, and one row of controls.
 *
 * The curve is the device's own modulator, DeviceInfo::mods[0], edited through TrackManager. The
 * scope plots input and output against the curve's own phase, so each trigger draws over the
 * last. The slot's sidechain button chooses the trigger (showCurveTriggerMenu).
 */
class GainEnvelopeUI : public DeviceFaceplate, private juce::Timer {
  public:
    GainEnvelopeUI();
    ~GainEnvelopeUI() override;

    /// Asked at each use: the slot's path can change after creation.
    std::function<magda::ChainNodePath()> getNodePath;

    void updateFromDevice(const magda::DeviceInfo& device);
    void updateFromParameters(const std::vector<magda::ParameterInfo>& params) override;

    /// Binds the curve and the controls to the live model again. The slot calls it once its
    /// path is valid, which is after creation.
    void refreshFromModel();

    std::vector<LinkableTextSlider*> getLinkableSliders() override;
    int preferredWidth() const override {
        return 500;
    }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;

  private:
    /// The signal over one of the plot's columns.
    struct Column {
        float inLow = 0.0f, inHigh = 0.0f, outLow = 0.0f, outHigh = 0.0f;
    };

    void timerCallback() override;
    void addFrame(const float* frame);
    void setupControls();
    void applyColours();
    void paintScale(juce::Graphics& g) const;
    void paintSignal(juce::Graphics& g) const;
    void paintMeter(juce::Graphics& g) const;
    /// Where a gain sits on the curve's own scale.
    float yForGain(float gain) const;

    magda::ChainNodePath currentPath() const;
    magda::DeviceInfo* liveDevice() const;
    magda::ModInfo* liveCurve() const;
    /// Writes the trigger settings the controls show.
    void writeTrigger();

    magda::LFOCurveEditor curveEditor_;

    std::array<juce::Label, 9> captions_;
    TextSlider depthSlider_, divisionSlider_, thresholdSlider_, holdSlider_;
    juce::TextButton modeButton_, retriggerButton_, stereoButton_, sidesButton_;
    LinkableTextSlider fallSlider_, riseSlider_;

    juce::Rectangle<int> graphArea_, plotArea_, meterArea_;
    std::vector<Column> columns_;
    std::vector<float> frames_;
    int lastColumn_ = -1;
    std::size_t lastPosition_ = 0;
    float gain_ = 1.0f;
    bool audioTriggered_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GainEnvelopeUI)
};

}  // namespace magda::daw::ui
