// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "audio/monitor/CorrectionProfiles.hpp"
#include "ui/components/chain/slot/DeviceFaceplateRegistry.hpp"
#include "ui/components/common/SvgButton.hpp"

namespace magda::daw::ui {

/**
 * @brief The Monitor Correction faceplate (#3831).
 *
 * SPEAKERS loads and removes each speaker's correction, from a click or a dropped file, and
 * RESPONSE draws both. It edits the profile of the output in use rather than the device.
 */
class MonitorCorrectionUI : public DeviceFaceplate,
                            public juce::TooltipClient,
                            public juce::FileDragAndDropTarget,
                            public juce::DragAndDropTarget,
                            private daw::audio::monitor::CorrectionProfiles::Listener {
  public:
    static constexpr const char* kPluginId = "magda_monitor_correction";

    explicit MonitorCorrectionUI(daw::audio::monitor::CorrectionProfiles& profiles =
                                     daw::audio::monitor::CorrectionProfiles::getInstance());
    ~MonitorCorrectionUI() override;

    void updateFromParameters(const std::vector<magda::ParameterInfo>&) override {}
    int preferredWidth() const override;

    /// Loads @p file into the output in use, or shows why it could not.
    void load(const juce::File& file, daw::audio::monitor::ImportTarget target);
    /// Why the last file was not loaded; empty when it was.
    const juce::String& errorText() const {
        return error_;
    }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    juce::String getTooltip() override;

    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragMove(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

  private:
    struct SpeakerRow {
        std::unique_ptr<magda::SvgButton> remove;
        juce::Rectangle<int> tile;
        std::vector<float> responseDb;
    };

    void monitorCorrectionChanged() override;
    void chooseFile(daw::audio::monitor::ImportTarget target);
    void removeSpeaker(std::size_t speaker);
    /// The speaker whose tile is at @p position, or both.
    daw::audio::monitor::ImportTarget targetAt(juce::Point<int> position) const;
    void setDropTarget(std::optional<daw::audio::monitor::ImportTarget> target);
    void paintSpeaker(juce::Graphics& g, std::size_t speaker) const;
    void paintResponse(juce::Graphics& g) const;

    daw::audio::monitor::CorrectionProfiles& profiles_;
    std::array<SpeakerRow, daw::audio::monitor::kSpeakers> rows_;
    juce::TextButton loadBoth_;
    std::unique_ptr<juce::FileChooser> chooser_;
    std::optional<daw::audio::monitor::ImportTarget> dropTarget_;
    juce::String error_;

    juce::Rectangle<int> speakersPanel_, responsePanel_;
    juce::Rectangle<int> speakersTitle_, responseTitle_, message_, curveArea_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MonitorCorrectionUI)
};

}  // namespace magda::daw::ui
