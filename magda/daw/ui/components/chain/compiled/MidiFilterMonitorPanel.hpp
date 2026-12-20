// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <deque>
#include <functional>
#include <memory>

#include "audio/plugins/MidiFilterPlugin.hpp"
#include "compiled/CompiledPluginPresentation.hpp"

namespace magda {
class SvgButton;
}

namespace magda::daw::ui {

/**
 * @brief The MIDI Filter's faceplate: the latest messages it saw, newest first, the blocked ones
 *        greyed (#3756).
 *
 * The slot rebinds the live device at its own rate; each bind drains the device's monitor queue.
 */
class MidiFilterMonitorPanel final : public juce::Component, public CompiledDevicePanel {
  public:
    MidiFilterMonitorPanel();
    ~MidiFilterMonitorPanel() override;

    juce::Component& component() override {
        return *this;
    }
    void updateFromDevice(const magda::DeviceInfo&) override {}
    void bindDevice(std::shared_ptr<magda::daw::audio::MagdaDevice> device) override;
    void setOnParameterChanged(std::function<void(int, float)>) override {}
    int preferredHeight() const override {
        return 160;
    }

    void paint(juce::Graphics& g) override;
    void resized() override;

    /// One monitor row's cells, as the panel prints them.
    struct Row {
        juce::String type, channel, data, value;
    };
    static Row describe(const daw::audio::MidiFilterPlugin::MonitorEntry& entry);

  private:
    using Entry = daw::audio::MidiFilterPlugin::MonitorEntry;
    static constexpr int kMaxRows = 64;

    std::weak_ptr<daw::audio::MagdaDevice> device_;
    std::deque<Entry> rows_;  ///< Newest first.
    bool paused_ = false;
    std::unique_ptr<magda::SvgButton> pauseButton_;
    std::unique_ptr<magda::SvgButton> clearButton_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiFilterMonitorPanel)
};

}  // namespace magda::daw::ui
