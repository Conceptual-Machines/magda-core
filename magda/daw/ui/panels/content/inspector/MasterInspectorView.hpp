// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "../../../components/common/CollapsibleSectionHeader.hpp"
#include "../../../components/common/DraggableValueLabel.hpp"
#include "../../../components/common/SvgButton.hpp"
#include "../../../components/mixer/LevelMeter.hpp"
#include "../../../components/mixer/MiniChainList.hpp"
#include "../../../components/mixer/MonitorCorrectionButton.hpp"
#include "../../../components/mixer/RoutingSelector.hpp"
#include "../../../components/tracks/TrackControlsLayout.hpp"
#include "ModulationSection.hpp"

namespace magda {
class AudioEngine;
}

namespace magda::daw::ui {

/**
 * @brief The inspector for the master track: header, Output (volume and live peak meter),
 *        Routing (the device pair it plays to), FX (the compact master chain), Latency (the
 *        chain's total and its largest
 *        contributors) and the master's own mods and macros.
 *
 * Shown by TrackInspector over its own controls while the master is selected.
 */
class MasterInspectorView : public juce::Component, private juce::Timer {
  public:
    MasterInspectorView();
    ~MasterInspectorView() override;

    void setAudioEngine(magda::AudioEngine* engine) {
        audioEngine_ = engine;
    }

    /// Re-read the master channel and chain: after any master or device change.
    void refresh();

    ModulationSection& modulation() {
        return modulation_;
    }

    /// The height the content needs with the FX list at its least.
    int getPreferredHeight() const {
        return preferredHeight_;
    }
    std::function<void()> onPreferredHeightChanged;

    /// Re-entrant from an FX row's own bypass toggle: repaints, never rebuilds.
    void syncBypass(magda::DeviceId deviceId, bool bypassed) {
        fxList_.syncBypass(deviceId, bypassed);
    }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void lookAndFeelChanged() override;
    void mouseUp(const juce::MouseEvent& e) override;

  private:
    struct Contributor {
        juce::String name;
        double ms = 0.0;
    };

    void timerCallback() override;
    void refreshLatency();
    /** Lays the sections out in @p areaHeight, the FX list at its least if @p fxAtLeast;
     *  returns where the content ends. */
    int layoutSections(int areaHeight, bool fxAtLeast);
    void applyColours();

    magda::AudioEngine* audioEngine_ = nullptr;

    juce::Label nameLabel_;
    juce::Label summaryLabel_;
    std::unique_ptr<SvgButton> muteButton_;
    magda::MonitorCorrectionButton correctionButton_{
        magda::MonitorCorrectionButton::WithoutDevice::Add};

    CollapsibleSectionHeader outputHeader_{tr("inspector.output"), "master.output"};
    juce::Label volumeCaption_;
    std::unique_ptr<magda::DraggableValueLabel> volume_;
    magda::LevelMeter meter_;
    float truePeak_ = 0.0f;  // held until reset or the next take
    std::uint32_t take_ = magda::LevelMeter::currentTake();
    std::uint64_t masterCursor_ = 0;
    juce::Label peakLabel_;

    CollapsibleSectionHeader routingHeader_{"Routing", "master.routing"};
    magda::track_controls::IOColumnLabel audioColumnLabel_{false};
    std::unique_ptr<magda::RoutingSelector> deviceOutput_;
    std::map<int, magda::TrackId> outputTrackMapping_;
    std::map<int, magda::TrackId> midiOutputTrackMapping_;
    std::map<int, juce::String> outputChannelMapping_;

    CollapsibleSectionHeader fxHeader_{"FX", "master.fx", /*startCollapsed=*/true};
    juce::Label noFxLabel_;
    juce::Viewport fxViewport_;
    magda::MiniChainList fxList_;

    CollapsibleSectionHeader latencyHeader_{tr("inspector.latency"), "master.latency",
                                            /*startCollapsed=*/true};
    double totalMs_ = 0.0;
    int totalSamples_ = 0;
    double sampleRate_ = 0.0;
    std::vector<Contributor> contributors_;

    // Painted areas placed by resized().
    juce::Rectangle<int> headerArea_;
    juce::Rectangle<int> meterScaleArea_;
    juce::Rectangle<int> latencyTotalArea_;
    juce::Rectangle<int> contributorsArea_;
    std::vector<int> separatorYs_;

    ModulationSection modulation_{magda::inspector_sections::Section::MasterMods,
                                  magda::inspector_sections::Section::MasterMacros};
    int preferredHeight_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MasterInspectorView)
};

}  // namespace magda::daw::ui
