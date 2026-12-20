// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <optional>

#include "core/LinkModeManager.hpp"
#include "core/MacroInfo.hpp"
#include "core/ModInfo.hpp"
#include "core/ParameterInfo.hpp"
#include "core/SelectionManager.hpp"
#include "core/TypeIds.hpp"
#include "core/controllers/ControllerRegistry.hpp"
#include "core/controllers/MidiLearnCoordinator.hpp"
#include "params/MomentaryParamButton.hpp"
#include "params/ParamControlStyle.hpp"
#include "params/ParamLinkResolver.hpp"
#include "params/ParamLinksPopover.hpp"
#include "ui/components/common/TextSlider.hpp"

namespace magda::daw::ui {

/**
 * @brief A parameter slot with modulation indicator and linking support
 *
 * Displays a parameter name and value, with visual indicators for any
 * mods/macros linked to this parameter.
 *
 * Supports drag-and-drop: drop a ModKnobComponent here to create a link.
 * Supports link mode: when a mod/macro is in link mode, clicking this param creates a link.
 */
class ParamSlotComponent : public juce::Component,
                           public juce::SettableTooltipClient,
                           public juce::DragAndDropTarget,
                           public magda::LinkModeManagerListener,
                           public magda::MidiLearnCoordinatorListener,
                           public magda::BindingRegistryListener,
                           public magda::ControllerRegistryListener,
                           private juce::Timer {
  public:
    ParamSlotComponent(int paramIndex);
    ~ParamSlotComponent() override;

    void setParamName(const juce::String& name);
    /// @p modelValue in model units, which is what DeviceInfo carries.
    void setParamValue(double modelValue);

    /**
     * @brief Show what the parameter was observed to hold, in model units.
     *
     * Held while the slot is dragged, so readback cannot move a knob under the
     * mouse, and shown when the drag ends unless an edit is still outstanding.
     */
    void setObservedValue(double modelValue);
    void setParameterInfo(const magda::ParameterInfo& info);  // Set full param info for formatting
    void cancelGesture();
    void setShowEmptyText(bool show);  // Show "-" instead of value for empty slots
    void setFonts(const juce::Font& labelFont, const juce::Font& valueFont);
    bool isBeingDragged() const;  // Check if user is actively dragging this parameter
    void setOverlayOnly(bool overlayOnly);
    /** Text keeps the bordered value field; Knobs and Sliders paint a tile with
     *  a knob or a bar, the value slider still taking every drag. */
    void setControlStyle(ParamControlStyle style);
    /// Smaller name and value fonts in the Text style, for narrow cells (#3201).
    void setCompactText(bool compact);
    /// A small value chip nested in another cell, with a curve glyph and no name (#3201).
    void setChip(bool chip);
    /// The shortest cell that still shows its name, value and mod row in @p style: 13px name over
    /// a 14px value in Text and Sliders, a 24px knob in Knobs, each in 10px of padding (#3201).
    static constexpr int minimumHeight(ParamControlStyle style) {
        return style == ParamControlStyle::Knobs ? 70 : 46;
    }
    void setLinkOverlayVertical(bool vertical) {
        linkOverlayVertical_ = vertical;
    }
    void refreshLinkModeState();

    // Set the actual parameter index (mapped from visibility filter)
    void setParamIndex(int paramIndex) {
        paramIndex_ = paramIndex;
        refreshAutomationTarget();
        refreshMidiBindingState();
    }
    int getParamIndex() const {
        return paramIndex_;
    }

    // Set the device this param belongs to (for mod/macro lookups)
    void setDeviceId(magda::DeviceId deviceId) {
        deviceId_ = deviceId;
    }

    // Set the device path (for param selection)
    void setDevicePath(const magda::ChainNodePath& path) {
        devicePath_ = path;
        linkOwnerPath_ = path;
        refreshAutomationTarget();
        refreshMidiBindingState();
    }
    void setLinkOwnerPath(const magda::ChainNodePath& path) {
        linkOwnerPath_ = path;
        refreshLinkModeState();
    }

  private:
    // Wire the underlying TextSlider's automation target so the slot paints
    // the purple "automated" tint when a lane exists for this (device,
    // param), and drag gestures trigger the touch/override bookkeeping.
    // Idempotent — safe to call whenever the device path or param index
    // changes.
    void refreshAutomationTarget();

  public:
    // Set available mods and macros for linking
    void setAvailableMods(const magda::ModArray* mods) {
        availableMods_ = mods;
    }
    void setAvailableMacros(const magda::MacroArray* macros) {
        availableMacros_ = macros;
    }
    void setAvailableRackMacros(const magda::MacroArray* rackMacros) {
        availableRackMacros_ = rackMacros;
    }
    void setAvailableRackMods(const magda::ModArray* rackMods) {
        availableRackMods_ = rackMods;
    }
    void setAvailableTrackMods(const magda::ModArray* trackMods) {
        availableTrackMods_ = trackMods;
    }
    void setAvailableTrackMacros(const magda::MacroArray* trackMacros) {
        availableTrackMacros_ = trackMacros;
    }

    // Contextual selection - when set, only shows this mod's/macro's link
    void setSelectedModIndex(int modIndex) {
        selectedModIndex_ = modIndex;
        repaint();
    }
    void clearSelectedMod() {
        selectedModIndex_ = -1;
        repaint();
    }
    int getSelectedModIndex() const {
        return selectedModIndex_;
    }

    void setSelectedMacroIndex(int macroIndex) {
        selectedMacroIndex_ = macroIndex;
        repaint();
    }
    void clearSelectedMacro() {
        selectedMacroIndex_ = -1;
        repaint();
    }
    int getSelectedMacroIndex() const {
        return selectedMacroIndex_;
    }

    // Selection state (this param cell is selected)
    void setSelected(bool selected) {
        selected_ = selected;
        repaint();
    }
    bool isSelected() const {
        return selected_;
    }

    // Callbacks
    std::function<void(double)> onValueChanged;
    std::function<void(int modIndex, magda::ControlTarget target)> onModLinked;
    std::function<void(int modIndex, magda::ControlTarget target, float amount)>
        onModLinkedWithAmount;
    std::function<void(int modIndex, magda::ControlTarget target)> onModUnlinked;
    std::function<void(int modIndex, magda::ControlTarget target)> onRackModUnlinked;
    std::function<void(int modIndex, magda::ControlTarget target)> onTrackModUnlinked;
    std::function<void(int modIndex, magda::ControlTarget target, float amount)> onModAmountChanged;
    std::function<void(int macroIndex, magda::ControlTarget target)> onMacroLinked;
    std::function<void(int macroIndex, magda::ControlTarget target, float amount)>
        onMacroLinkedWithAmount;
    std::function<void(int macroIndex, magda::ControlTarget target)> onMacroUnlinked;
    std::function<void(int macroIndex, magda::ControlTarget target)> onRackMacroLinked;
    std::function<void(int macroIndex, magda::ControlTarget target)> onTrackMacroLinked;
    std::function<void(int macroIndex, magda::ControlTarget target)> onRackMacroUnlinked;
    std::function<void(int macroIndex, magda::ControlTarget target)> onTrackMacroUnlinked;
    std::function<void(int macroIndex, magda::ControlTarget target, float amount)>
        onMacroAmountChanged;
    std::function<void(int macroIndex, float value)> onMacroValueChanged;
    std::function<void()> onShowAutomationLane;

    // MIDI Learn callbacks (wired to MidiLearnCoordinator by this component)
    std::function<void(magda::ChainNodePath, int paramIndex, juce::String paramName)> onMidiLearn;
    std::function<void(magda::ChainNodePath, int paramIndex)> onMidiClear;
    /// Set on a hosted plugin's knob, which offers a Unit submenu (#3218).
    std::function<void(const juce::String& unit)> onUnitChosen;

    // Show the standard param context menu (link to mod/macro, show automation
    // lane, MIDI learn). Public so hosts that overlay this slot on their own
    // control (e.g. the Utility gain fader) can route a right-click here and
    // get the exact same menu as a regular device param.
    void showContextMenu();

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void enablementChanged() override;
    void resized() override;
    void lookAndFeelChanged() override;
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void modifierKeysChanged(const juce::ModifierKeys& modifiers) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    // DragAndDropTarget
    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

  private:
    // Build a ParamLinkContext from current state
    ParamLinkContext buildLinkContext() const;

    // Lays the label, value and knob or bar out inside the tile for the
    // Knobs and Sliders styles. False when the widget keeps the text layout.
    bool layoutStyled(juce::Rectangle<int> bounds);
    void paintKnob(juce::Graphics& g, float normalised) const;
    void paintBar(juce::Graphics& g, float normalised) const;
    void paintBooleanValue(juce::Graphics& g) const;
    void applyControlStyleToWidgets();

    // Create/refresh the segmented row for a discrete param. Reuses the
    // existing buttons when the choice count is unchanged so a value echo
    // doesn't churn child components on every refresh.
    void rebuildChoiceButtons(const magda::ParameterInfo& info,
                              const std::function<void(double)>& onValueChanged);
    void hideChoiceButtons();
    // A column when the descriptor asks for one or the labels don't fit a row @p width wide.
    bool choicesStacked(int width) const;
    void layoutChoiceButtons(juce::Rectangle<int> area, bool column);
    // Point whichever discrete widget is live at the choice `value` selects.
    // Called from setParamValue so automation echoes move the widget, not just
    // the underlying slider.
    void syncDiscreteSelection(double value);
    // Same for the boolean toggle: its tick is set once when the widget is
    // configured, so without this a write from anywhere else (a device's own
    // curve view, automation, a macro) leaves the checkbox showing the old
    // state until the parameter list is rebuilt.
    void syncBooleanToggle(double value);
    // Push a param's help text onto every widget that can own the mouse, since
    // JUCE resolves tooltips from the component under the pointer only.
    void applyTooltip(const juce::String& tooltip);

    // LinkModeManagerListener implementation
    void modLinkModeChanged(bool active, const magda::ModSelection& selection) override;
    void macroLinkModeChanged(bool active, const magda::MacroSelection& selection) override;

    // MidiLearnCoordinatorListener implementation
    void midiLearnStateChanged(const magda::ChainNodePath& path, int paramIndex,
                               magda::ControlTarget::Kind owner, bool learning) override;
    void midiLearnCompleted(const magda::ChainNodePath& path, int paramIndex,
                            magda::ControlTarget::Kind owner, const magda::Binding&) override;
    void midiLearnCleared(const magda::ChainNodePath& path, int paramIndex,
                          magda::ControlTarget::Kind owner, int numRemoved) override;

    // BindingRegistryListener implementation
    void bindingRegistryChanged(magda::BindingScope scope) override;

    // ControllerRegistryListener — toggling a controller's enabled state flips
    // whether its bindings count as active, so the indicator must refresh.
    void controllerRegistryChanged() override {
        refreshMidiBindingState();
    }

    // Refresh hasMidiBinding_ from the registry + repaint if changed.
    void refreshMidiBindingState();

    // Timer callback for animating LFO modulation bars and MIDI learn pulsing
    void timerCallback() override;

    // Update timer state based on whether there are active mod links
    void updateModTimerState();

    int paramIndex_;
    magda::DeviceId deviceId_ = magda::INVALID_DEVICE_ID;
    magda::ChainNodePath devicePath_;                          // For param selection
    magda::ChainNodePath linkOwnerPath_;                       // Scope that owns macro/mod links
    const magda::ModArray* availableMods_ = nullptr;           // Device-level mods
    const magda::ModArray* availableRackMods_ = nullptr;       // Rack-level mods
    const magda::MacroArray* availableMacros_ = nullptr;       // Device-level macros
    const magda::MacroArray* availableRackMacros_ = nullptr;   // Rack-level macros
    const magda::ModArray* availableTrackMods_ = nullptr;      // Track-level mods
    const magda::MacroArray* availableTrackMacros_ = nullptr;  // Track-level macros
    int selectedModIndex_ = -1;    // -1 means no mod selected (show all)
    int selectedMacroIndex_ = -1;  // -1 means no macro selected (show all)
    bool selected_ = false;        // This param cell is selected

    juce::Label nameLabel_;
    TextSlider valueSlider_{TextSlider::Format::Decimal};
    std::unique_ptr<juce::ComboBox> discreteCombo_;   // For discrete/choice parameters
    std::unique_ptr<juce::ToggleButton> boolToggle_;  // For boolean parameters
    std::unique_ptr<MomentaryParamButton> momentaryButton_;
    // For discrete params whose author asked for visible buttons — one segment
    // per choice. Empty when the cell renders a dropdown instead.
    std::vector<std::unique_ptr<juce::TextButton>> choiceButtons_;
    magda::ParameterInfo paramInfo_;  // Parameter metadata for formatting

    /// The latest observation that arrived during a drag.
    std::optional<double> heldObservation_;

    void releaseHeldObservation();

    // Shift+drag state for mod amount editing
    bool isModAmountDrag_ = false;
    int modAmountDragModIndex_ = -1;

    // Amount label shown during Shift+drag
    juce::Label amountLabel_;

    // Drag-and-drop state
    bool isDragOver_ = false;

    // Link mode state
    bool isInLinkMode_ = false;
    magda::ModSelection activeMod_;
    magda::MacroSelection activeMacro_;

    // MIDI Learn state
    bool isInMidiLearnMode_ = false;
    bool hasMidiBinding_ = false;  // Persistent badge for already-mapped params
    bool overlayOnly_ = false;
    ParamControlStyle style_ = ParamControlStyle::Text;
    bool compactText_ = false;
    bool chip_ = false;
    /// A chip has room for whole numbers only: "-12", not "-12.0".
    void applyChipFormatter();
    /// The Text style's value font, compact or not.
    juce::Font textValueFont() const;
    juce::Rectangle<int> tileArea_, knobArea_, barArea_, valueArea_;
    // The row at the foot of the cell that holds the macro and mod bars.
    juce::Rectangle<int> modRowArea_;
    static constexpr int kModRowHeight = 7;
    bool linkOverlayVertical_ = false;

    // Link mode drag state (for setting modulation amount via drag)
    bool isLinkModeDrag_ = false;
    float linkModeDragStartAmount_ = 0.0f;
    float linkModeDragCurrentAmount_ = 0.0f;
    int linkModeDragStartY_ = 0;

    // Overlay slider for link mode
    std::unique_ptr<juce::Slider> linkModeSlider_;

    /// The links popover, open while Alt is held over the cell (or the mouse is in it).
    std::unique_ptr<ParamLinksPopover> linksPopover_;
    void showLinksPopover();
    void hideLinksPopover();
    void showLinkModeSlider(bool isNewLink, float initialAmount);
    void hideLinkModeSlider();
    void handleLinkModeClick();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ParamSlotComponent)
};

}  // namespace magda::daw::ui
