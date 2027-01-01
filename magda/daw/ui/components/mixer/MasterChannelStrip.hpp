// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "../chain/custom_ui/OscilloscopeUI.hpp"
#include "../chain/custom_ui/SpectrumAnalyzerUI.hpp"
#include "../common/SvgButton.hpp"
#include "../common/TextSlider.hpp"
#include "ClickableLabel.hpp"
#include "LevelMeter.hpp"
#include "MonitorCorrectionButton.hpp"
#include "RoutingSelector.hpp"
#include "core/TrackManager.hpp"

namespace magda {

class HardwareChannels;

namespace daw::audio {
class MagdaDevice;
}

/**
 * @brief Reusable master channel strip component
 *
 * Can be added to any view to display and control the master channel.
 * Syncs with TrackManager's master channel state.
 */
class MasterChannelStrip : public juce::Component,
                           public juce::SettableTooltipClient,
                           public TrackManagerListener {
  public:
    // Orientation options
    enum class Orientation { Vertical, Horizontal };

    MasterChannelStrip(Orientation orientation = Orientation::Vertical);
    ~MasterChannelStrip() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void lookAndFeelChanged() override;

    // TrackManagerListener
    void tracksChanged() override;
    void trackPropertyChanged(int trackId) override;
    void masterChannelChanged() override;

    /// The device the output selector lists pairs from; null lists none.
    void setHardware(const HardwareChannels* hardware);

    /// Re-read the device's pairs and the master's output (#3424).
    void refreshOutputSelector();

    // Set meter levels (for audio engine integration)
    void setPeakLevels(const MasterLevels& reading);

    // Clear the held peak value (resets the readout to -inf).
    void resetPeak();

    void setSelected(bool shouldBeSelected);

    // Called when the send area resize handle is dragged
    std::function<void()> onSendAreaResized;
    std::function<std::vector<TrackId>()> allVisibleLayoutTargetsProvider;

  private:
    bool selected_ = false;
    Orientation orientation_;

    // UI Components
    std::unique_ptr<juce::Label> titleLabel;
    std::unique_ptr<daw::ui::TextSlider> volumeSlider;
    std::unique_ptr<magda::SvgButton> speakerButton;  // Speaker on/off toggle
    std::unique_ptr<MonitorCorrectionButton> correctionButton_;

    std::unique_ptr<RoutingSelector> outputSelector_;
    const HardwareChannels* hardware_ = nullptr;
    std::map<int, TrackId> outputTrackMapping_;
    std::map<int, TrackId> midiOutputTrackMapping_;
    std::map<int, juce::String> outputChannelMapping_;

    std::unique_ptr<LevelMeter> peakMeter;
    std::unique_ptr<ClickableLabel> peakValueLabel;
    void updatePeakReadout();
    float truePeak_ = 0.0f;  // held until reset

    // dB scale component
    class DbScale;
    std::unique_ptr<DbScale> dbScale_;

    // Send area resize handle
    class ResizeHandle;
    std::unique_ptr<ResizeHandle> resizeHandle_;

    // Mini Oscilloscope / Spectrum — driven by the mixer rail toggles and
    // bound to a MixerAnalysis device on the master track.
    std::unique_ptr<daw::ui::OscilloscopeUI> miniOscilloscopeUI_;
    std::unique_ptr<daw::ui::SpectrumAnalyzerUI> miniSpectrumUI_;
    std::shared_ptr<daw::ui::OscilloscopeTelemetrySource> miniOscilloscopeTelemetry_;
    std::shared_ptr<daw::ui::SpectrumTelemetrySource> miniSpectrumTelemetry_;
    /// Which device each faceplate last read its settings off. Compared only.
    const daw::audio::MagdaDevice* miniOscilloscopeDevice_ = nullptr;
    const daw::audio::MagdaDevice* miniSpectrumDevice_ = nullptr;

  public:
    void refreshMiniAnalyzers();

    /// Re-read the analyser controls when the device behind them changes: the
    /// model's notification comes before the plan that holds it (#2663).
    void refreshAnalyserSettings();

  private:
    // Layout regions for fader area
    juce::Rectangle<int> faderRegion_;
    juce::Rectangle<int> faderArea_;
    juce::Rectangle<int> peakMeterArea_;

    std::vector<TrackId> faderHeightResizeTargets_;
    std::unordered_map<TrackId, int> faderHeightResizeStartValues_;
    std::unordered_map<TrackId, int> faderHeightResizeStartEffective_;
    int faderHeightResizeClickedStartInset_ = 0;

    void setupControls();
    void updateFromMasterState();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MasterChannelStrip)
};

}  // namespace magda
