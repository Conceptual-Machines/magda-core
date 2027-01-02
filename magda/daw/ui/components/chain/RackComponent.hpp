// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "ChainSelectorControl.hpp"
#include "MultibandControls.hpp"
#include "NodeComponent.hpp"
#include "RackVariationRows.hpp"
#include "ZoneBar.hpp"
#include "core/RackInfo.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"
#include "layout/DashedAddButton.hpp"
#include "layout/DeviceShellPainter.hpp"
#include "ui/components/common/PresetSelector.hpp"
#include "ui/components/common/SvgButton.hpp"
#include "ui/components/mixer/LevelMeter.hpp"
#include "ui/state/RackViewExtensions.hpp"

namespace magda::daw::ui {

class ChainRowComponent;
class ChainPanel;

/**
 * @brief A rack of parallel chains in the v1 device shell.
 *
 * [header over sidebar and chain list | selected chain's devices | strip]: the devices take the
 * full height, so their headers share the rack header's row (#3201).
 * Works recursively: a chain's devices can include a nested rack, located by ChainNodePath.
 */
class RackComponent : public NodeComponent, public juce::Timer {
  public:
    /// The chain list's tabs (#1808).
    enum class ChainView { Mix, Key, Velocity, Variation, Fade, Time };

    // Constructor for top-level rack (in track)
    RackComponent(magda::TrackId trackId, const magda::RackInfo& rack);

    // Constructor for nested rack (in chain) - with full path context
    RackComponent(const magda::ChainNodePath& rackPath, const magda::RackInfo& rack);
    ~RackComponent() override;

    int getPreferredHeight() const;
    int getPreferredWidth() const override;
    int getMinimumWidth() const override;  // Width with the device viewport at its narrowest
    void setAvailableWidth(int width) override;
    magda::RackId getRackId() const {
        return rackId_;
    }

    void updateFromRack(const magda::RackInfo& rack);
    void rebuildChainRows();
    void childLayoutChanged();
    void clearChainSelection();
    void clearDeviceSelection();  // Clear device selection in chain panel

    // Chain panel management (shown within rack when chain is selected)
    void showChainPanel(magda::ChainId chainId);
    void hideChainPanel();
    bool isChainPanelVisible() const;
    magda::ChainId getSelectedChainId() const {
        return selectedChainId_;
    }

    // Callback when a chain row is selected (still called, but panel shown internally)
    std::function<void(magda::TrackId, magda::RackId, magda::ChainId)> onChainSelected;
    // Callback when a device in the chain panel is selected (or deselected with INVALID_DEVICE_ID)
    std::function<void(magda::DeviceId)> onDeviceSelected;

    void mouseDown(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    void timerCallback() override;

    // SelectionManagerListener override
    void chainNodeSelectionChanged(const magda::ChainNodePath& path) override;

  protected:
    void paintNodeFrame(juce::Graphics& g, juce::Rectangle<int> bounds, int headerHeight) override;
    void paintContent(juce::Graphics& g, juce::Rectangle<int> contentArea) override;
    void resizedContent(juce::Rectangle<int> contentArea) override;
    void resizedHeaderExtra(juce::Rectangle<int>& headerArea) override;
    void lookAndFeelChanged() override;
    int getHeaderHeight() const override {
        return HEADER_BAR_HEIGHT;
    }
    juce::Rectangle<int> getHeaderInnerArea(juce::Rectangle<int> header) const override;
    int getShellStripWidth() const override {
        return collapsed_ ? 0 : SIDE_STRIP_WIDTH;
    }
    void resizedShellStrip(juce::Rectangle<int> strip) override;
    int getShellLeadingWidth() const override {
        return collapsed_ ? 0 : SIDEBAR_WIDTH + 2;  // the frame's margin, painted over
    }
    void resizedShellLeading(juce::Rectangle<int> strip) override {
        shellRows_.sidebar = strip.withTrimmedLeft(2).reduced(0, 1);
    }
    bool sidePanelsInsideShell() const override {
        return true;
    }
    juce::Point<int> getHeaderButtonSize() const override {
        return {24, 20};
    }
    int getHeaderButtonGap() const override {
        return 4;
    }
    void resizedCollapsed(juce::Rectangle<int>& area) override;
    juce::String getCollapsedName() const override;

    // Get the full path to this rack (for nested context)
    const magda::ChainNodePath& getRackPath() const {
        return rackPath_;
    }

    // Check if this is a nested rack (inside a chain)
    bool isNested() const {
        return rackPath_.steps.size() > 1;
    }

  private:
    /// Every chain row and the Add chain row, with the gaps between them.
    int stackedChainRowsHeight() const;
    /// Width of everything but the device viewport.
    int fixedWidth() const;
    void styleShellControls();
    void showContextMenu();
    /// The header band's width: the rack's own panel when its chain's devices stand beside it,
    /// else 0 for the full width.
    int headerRight() const;
    /// True when nothing but the sidebar stands under the header: no room for the preset box or
    /// the name (#3792).
    bool headerTooNarrow() const;
    void layoutChainList(juce::Rectangle<int> list);
    /// The VAR tab's keys, scroll bar and rules around the rows; returns what is left for them.
    juce::Rectangle<int> layoutVariationControls(juce::Rectangle<int> area);
    /// Lines the cells of every row, and the keys over them, up at the width the rows now have.
    void fitVariationCells();

    /// No KEY inside a pad, which plays one note (#3144), and no VAR where each chain has its own
    /// notes (#3938).
    bool hasChainView(ChainView view) const;
    /// The ticked views.
    std::vector<ChainView> shownChainViews() const;
    juce::Rectangle<int> chainTabBounds(ChainView view) const;
    void setChainView(ChainView view);
    void syncChainTabs(const magda::RackInfo& rack);
    void showChainTabsMenu();
    ChainView chainView_ = ChainView::Mix;
    juce::Rectangle<int> chainTabsArea_;
    /// The rack's saved tabs, or its default when it has none saved.
    int chainTabs_ = magda::chain_tabs::All;

    /// The rack's chain selector, at the foot of the sidebar.
    std::unique_ptr<ChainSelectorControl> selector_;
    void layoutSideStrip(juce::Rectangle<int> strip);
    /// The view toggles down the left, as on a device, over the chain selector (#3144).
    void layoutSidebar(juce::Rectangle<int> bar);

    void initializeCommon(const magda::RackInfo& rack);
    void onAddChainClicked();

    magda::ChainNodePath rackPath_;  // Full path to this rack
    magda::TrackId trackId_;
    magda::RackId rackId_;

    // Header extra controls
    std::unique_ptr<magda::SvgButton> modButton_;     // Modulators toggle
    std::unique_ptr<magda::SvgButton> macroButton_;   // Macros toggle
    std::unique_ptr<PresetSelector> presetSelector_;  // Rack preset box and floppy disk (#3234)
    DashedAddButton addChainButton_{"Add chain"};

    // The rack's RackInfo::presetName, as last read: the "Save as" default and the menu's tick.
    juce::String currentPresetName_;

    // Preset menu wiring (mirrors DeviceSlotComponent's MAGDA preset UX).
    void showPresetMenu();
    void showSaveRackPresetDialog();
    void saveCurrentRackPreset();
    void loadRackPresetByName(const juce::String& presetName);
    void chooseRackPresetFile();
    void applyLoadedRackPreset(const magda::RackInfo& preset);

    // Side strip fader: the gain slider overlays the meter, as on a device.
    magda::LevelMeter levelMeter_;
    std::unique_ptr<juce::Slider> gainSlider_;

    // Shell rows in this component's coordinates; empty when not shown.
    device_shell::ShellRows shellRows_;
    juce::Rectangle<int> viewportArea_;
    device_shell::MidiLed midiLed_;

    // Viewport for chain rows
    juce::Viewport chainViewport_;
    class ChainListDropArea;
    std::unique_ptr<ChainListDropArea> chainRowsContainer_;

    // Chain rows
    std::vector<std::unique_ptr<ChainRowComponent>> chainRows_;

    /// Around the rows on the VAR tab (#3915, #3918).
    std::unique_ptr<RackVariationKeysRow> variationKeys_;
    std::unique_ptr<RackVariationRulesRow> variationRules_;
    VariationCellBar variationBar_;
    /// The numbers the cells show.
    int variations_ = 0;

    /// A multiband rack's faceplate over its bands, and the crossovers between band rows.
    bool multiband_ = false;
    std::unique_ptr<multiband::CrossoverDisplay> crossoverDisplay_;
    std::vector<std::unique_ptr<multiband::CrossoverDivider>> crossoverDividers_;
    juce::Rectangle<int> faceplateArea_;
    /// The sidebar's view toggles: the chain list (a multiband rack's bands), the selected
    /// chain, and a multiband rack's faceplate.
    std::unique_ptr<magda::SvgButton> listToggle_, chainToggle_, faceplateToggle_;
    /// Makes each chain a channel with its own notes (#3938); shown where the rack can be that.
    std::unique_ptr<magda::SvgButton> multichannelToggle_;
    bool multichannel_ = false;
    bool canBeMultichannel_ = false;
    void syncMultichannel(const magda::RackInfo& rack);
    void setMultichannel(bool on);
    bool faceplateShown_ = true;
    bool bandsShown_ = true;
    bool chainShown_ = true;
    /// Extensions' views of this rack, each a panel after the chain list with its own sidebar
    /// toggle under a rule (#3579).
    std::unique_ptr<magda::RackViewHost> viewHost_;
    std::vector<std::unique_ptr<magda::SvgButton>> viewToggles_;
    juce::Rectangle<int> viewRule_;
    juce::Rectangle<int> modulationRule_;  // under the macro and modulator toggles
    void syncExtensionViews();
    void toggleListView(bool faceplate);
    void toggleChainView();
    void syncMultiband(const magda::RackInfo& rack);
    void splitSelectedBand();

    // Chain panel (shown within rack when chain is selected)
    std::unique_ptr<ChainPanel> chainPanel_;
    magda::ChainId selectedChainId_ = magda::INVALID_CHAIN_ID;
    int availableWidth_ = 0;  // 0 = no limit

    // === Virtual data provider overrides ===
    const magda::ModArray* getModsData() const override;
    const magda::MacroArray* getMacrosData() const override;
    std::vector<std::pair<magda::DeviceId, juce::String>> getAvailableDevices() const override;
    std::map<magda::DeviceId, std::vector<juce::String>> getDeviceParamNames() const override;

    // === Virtual callback overrides for mod/macro persistence ===
    void onModTargetChangedInternal(int modIndex, magda::ControlTarget target) override;
    void onModNameChangedInternal(int modIndex, const juce::String& name) override;
    void onModTypeChangedInternal(int modIndex, magda::ModType type) override;
    void onModWaveformChangedInternal(int modIndex, magda::LFOWaveform waveform) override;
    void onModRateChangedInternal(int modIndex, float rate) override;
    void onModPhaseOffsetChangedInternal(int modIndex, float phaseOffset) override;
    void onModTempoSyncChangedInternal(int modIndex, bool tempoSync) override;
    void onModSyncDivisionChangedInternal(int modIndex, magda::SyncDivision division) override;
    void onModTriggerModeChangedInternal(int modIndex, magda::LFOTriggerMode mode) override;
    void onModAudioAttackChangedInternal(int modIndex, float ms) override;
    void onModStartDelayChangedInternal(int modIndex, const magda::ChainNoteDelay& delay) override;
    void onModVelocityDepthChangedInternal(int modIndex, float depth) override;
    void onModVelocityCurveChangedInternal(int modIndex, float curve) override;
    void onModAudioReleaseChangedInternal(int modIndex, float ms) override;
    void onModEnvelopeChangedInternal(int modIndex, const magda::ModInfo& mod) override;
    void onModRandomChangedInternal(int modIndex, const magda::ModInfo& mod) override;
    void onModFollowerChangedInternal(int modIndex, const magda::ModInfo& mod) override;
    void onModCurveChangedInternal(int modIndex) override;
    void onMacroValueChangedInternal(int macroIndex, float value) override;
    void onMacroTargetChangedInternal(int macroIndex, magda::ControlTarget target) override;
    void onMacroNameChangedInternal(int macroIndex, const juce::String& name) override;
    void onModClickedInternal(int modIndex) override;
    void onMacroClickedInternal(int macroIndex) override;
    void onAddModRequestedInternal(int slotIndex, magda::ModType type, magda::LFOWaveform waveform,
                                   const juce::String& extensionType) override;
    void onModRemoveRequestedInternal(int modIndex) override;
    void onModEnableToggledInternal(int modIndex, bool enabled) override;

    // === Virtual callbacks for page management ===
    void onModPageAddRequested(int itemsToAdd) override;
    void onModPageRemoveRequested(int itemsToRemove) override;
    void onMacroPageAddRequested(int itemsToAdd) override;
    void onMacroPageRemoveRequested(int itemsToRemove) override;

    // Override panel widths for rack-specific sizing
    int getParamPanelWidth() const override;
    int getModPanelWidth() const override;
    int getCollapsedMeterWidth() const override {
        return METER_STRIP_WIDTH;
    }

    static constexpr int METER_STRIP_WIDTH = 18;  // collapsed strip meter
    static constexpr int HEADER_BAR_HEIGHT = 28;
    static constexpr int SIDEBAR_WIDTH = 32;
    static constexpr int SIDE_STRIP_WIDTH = 40;
    static constexpr int CHAIN_LIST_WIDTH = 300;
    static constexpr int CHAIN_TABS_HEIGHT = 20;
    static constexpr int ROW_GAP = 6;
    static constexpr int ADD_CHAIN_HEIGHT = 34;
    static constexpr int FACEPLATE_WIDTH = 380;
    static constexpr int FACEPLATE_MIN_HEIGHT = 150;
    /// The chain viewport's floor: its widest device, or the add slot alone.
    int minimumViewportWidth() const;
    static constexpr int MIN_VIEWPORT_WIDTH = 53;  // 1px rule, 6px padding, 40px add slot

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RackComponent)
};

}  // namespace magda::daw::ui
