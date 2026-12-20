// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "core/DeviceInfo.hpp"
#include "core/ParameterDetector.hpp"

namespace magda::daw::audio {
struct InternalPluginSpec;
}

namespace magda::daw::ui {

/**
 * @brief Mock parameter info for UI mockup
 */
struct MockParameterInfo {
    juce::String name;
    /// The parameter's own id, carried from the scan so the config this dialog
    /// writes is addressed by identity rather than by row.
    juce::String stableId;
    float defaultValue = 0.5f;
    bool isVisible = true;
    /// The knob's place as saved; a row ticked here goes after the saved ones (#3218).
    std::optional<int> knobOrder;
    juce::String unit;  // Hz, dB, ms, %, semitones, custom
    float rangeMin = 0.0f;
    float rangeMax = 1.0f;
    float rangeCenter = 0.5f;
    magda::ParameterScale scale = magda::ParameterScale::Linear;
    std::vector<juce::String> choices;     // For discrete params
    std::vector<juce::String> valueTable;  // Full getText() lookup table
    bool inMiniMixer = false;              // Surfaced in the mixer mini-chain row
    bool inAiSoundDesigner = false;        // Included in the generic AI agent prompt
};

/**
 * @brief Dialog for configuring plugin parameters
 *
 * Shows a table with columns:
 * - Parameter name
 * - Visible toggle
 * - Mini toggle (surface this param in the mixer mini-chain row)
 * - AI Agent toggle (include this param in third-party sound design)
 * - Custom unit
 * - Custom range (min/max/center)
 */
class ParameterConfigDialog : public juce::Component,
                              public juce::TableListBoxModel,
                              private juce::Timer {
  public:
    ParameterConfigDialog(juce::String pluginName);
    ~ParameterConfigDialog() override;

    void paint(juce::Graphics& g) override;

    // The hosting window's background is a colour override handed over once at
    // construction, so it does not follow a live theme switch on its own.
    void lookAndFeelChanged() override;
    void resized() override;

    // TableListBoxModel interface
    int getNumRows() override;
    void paintRowBackground(juce::Graphics& g, int rowNumber, int width, int height,
                            bool rowIsSelected) override;
    void paintCell(juce::Graphics& g, int rowNumber, int columnId, int width, int height,
                   bool rowIsSelected) override;
    Component* refreshComponentForCell(int rowNumber, int columnId, bool isRowSelected,
                                       Component* existingComponentToUpdate) override;

    // A click on a checkbox column's header picks the column Select All acts on.
    void mouseUp(const juce::MouseEvent& event) override;

    // Show dialog modally
    static void show(const juce::String& pluginName, juce::Component* parent);

    // Show dialog for a specific plugin (loads real parameters)
    static void showForPlugin(const juce::String& uniqueId, const juce::String& pluginName,
                              juce::Component* parent);

  private:
    juce::String pluginName_;
    juce::String pluginUniqueId_;  // For saving/loading parameter configuration
    // True for MAGDA internal devices: their params are scanned live (not mock)
    // and the dialog hides the Visible column, exposing only the Mini FX choice.
    bool isInternalPlugin_ = false;
    std::vector<MockParameterInfo> parameters_;
    std::vector<int> filteredIndices_;  // Indices of filtered parameters
    juce::String currentSearchText_;

    juce::TableListBox table_;
    juce::TextButton okButton_;
    juce::TextButton cancelButton_;
    juce::TextButton applyButton_;
    juce::TextButton selectAllButton_;
    juce::TextButton deselectAllButton_;
    // The checkbox column Select All and Deselect All act on, highlighted in the table.
    int bulkColumn_ = 0;
    juce::TextButton detectButton_;
    juce::TextButton aiDetectButton_;
    juce::TextButton resetButton_;
    juce::Label aiStatusLabel_;
    juce::Rectangle<int> aiSpinnerBounds_;
    juce::TextButton aiPromptButton_;
    juce::String aiCustomPrompt_;
    bool detecting_ = false;
    float aiSpinnerPhase_ = 0.0f;
    int aiTotal_ = 0;
    int aiResolved_ = 0;
    std::shared_ptr<std::atomic<bool>> cancelFlag_;
    juce::Label titleLabel_;
    juce::TextEditor searchBox_;
    juce::Label searchLabel_;

    // Column IDs
    enum ColumnIds { ParamName = 1, Visible, Mini, AI, Unit, Range };

    // Scan inputs cached from loadParameters for detection
    std::vector<magda::ParameterScanInput> scanInputs_;

    void timerCallback() override;
    void setDetecting(bool detecting);
    void showAiPromptEditor();
    void updateAiPromptButtonText();
    void updateTitle();
    void buildMockParameters();
    void loadParameters(const juce::String& uniqueId);
    // Scan a MAGDA device's live automatable parameters (internal-registry or
    // compiled-Faust) into parameters_/scanInputs_. Returns false if the
    // engine/edit/plugin is unavailable so the caller can fall back to mock.
    bool scanInternalParameters(const juce::String& pluginId);
    void runHeuristicDetection();
    void runDetection();
    void applyDetectionResults(const std::vector<magda::DetectedParameterInfo>& results);
    void saveParameterConfiguration();
    void loadParameterConfiguration();
    void selectAllParameters();
    void deselectAllParameters();
    void setBulkColumn(int columnId);
    void setBulkColumnState(bool enabled);
    void resetParameterConfiguration();
    void filterParameters(const juce::String& searchText);
    void rebuildFilteredList();
    int getParamIndexForRow(int row) const;

    // Custom cell components
    class ToggleCell;
    class ComboCell;
    class RangeCell;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ParameterConfigDialog)
};

}  // namespace magda::daw::ui
