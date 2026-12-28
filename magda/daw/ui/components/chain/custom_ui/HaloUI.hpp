// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "core/ParameterInfo.hpp"
#include "ui/components/chain/slot/DeviceFaceplateRegistry.hpp"
#include "ui/components/common/LinkableTextSlider.hpp"

namespace magda::daw::ui {

/**
 * @brief Custom faceplate for Halo (magda_rings), the resonator ported from
 *        Mutable Instruments Rings.
 *
 * Three full-height panels side by side (#3201): PARAMETERS, Structure Brightness Damping
 * Position over Chord Pitch Fine Level; RESONATOR MODEL, six model buttons and the polyphony
 * (1 / 2 / 4 voices); and RESONATOR, the modal-response spectrum, which the sidebar can hide.
 *
 * The continuous controls are LinkableTextSliders carrying their param index, so
 * mod/macro/automation/MIDI-Learn linking is wired by the standard
 * DeviceSlotComponent path. Model and polyphony are discrete and drawn as
 * clickable segments that write their param directly via onParameterChanged.
 *
 * Built through the faceplate registry (#3535), as an extension's faceplate is.
 */
class HaloUI : public DeviceFaceplate, public juce::TooltipClient {
  public:
    static constexpr const char* kPluginId = "magda_rings";

    HaloUI();
    ~HaloUI() override;

    void updateFromParameters(const std::vector<magda::ParameterInfo>& params) override;
    std::vector<LinkableTextSlider*> getLinkableSliders() override;

    /// Show or hide the RESONATOR spectrum; the device's width follows preferredWidth().
    void setSpectrumShown(bool shown);
    void setPanelsShown(const magda::DeviceInfo& device) override;
    int preferredWidth() const override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    juce::String getTooltip() override;
    void lookAndFeelChanged() override;

  private:
    bool spectrumShown_ = true;

    // Param indices — must match MutableRingsPlugin::ParamIndex.
    enum Param {
        kStructure = 0,
        kBrightness,
        kDamping,
        kPosition,
        kModel,
        kPolyphony,
        kChord,
        kPitch,
        kFine,
        kLevel,
        kNumParams
    };

    static constexpr int kNumModels = 6;
    static constexpr int kNumPoly = 3;  // 1 / 2 / 4 voices

    struct Control {
        std::unique_ptr<juce::Label> label;
        std::unique_ptr<LinkableTextSlider> slider;
        juce::Rectangle<int> tile;  ///< The painted cell behind the caption and value.
    };

    void layoutRow(juce::Rectangle<int> row, const std::vector<int>& indices);

    std::array<Control, kNumParams> controls_;

    // Cached discrete-param values (model/polyphony are not sliders).
    int curModel_ = 0;
    int curPoly_ = 1;

    // Section rectangles, cached in resized() for painted titles/placeholders.
    juce::Rectangle<int> resonatorArea_, paramsArea_, modelArea_;
    juce::Rectangle<int> modalVizArea_, polyLabelRect_;
    std::array<juce::Rectangle<int>, kNumModels> modelBtn_;
    std::array<juce::Rectangle<int>, kNumPoly> polyBtn_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HaloUI)
};

}  // namespace magda::daw::ui
