// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>

#include "../../themes/ActiveTheme.hpp"
#include "ValueLabelControl.hpp"
#include "core/AutomationInfo.hpp"
#include "core/AutomationManager.hpp"
#include "core/TimeSignatureMap.hpp"

namespace magda {

/**
 * A compact label that displays a value and allows:
 * - Mouse drag to adjust the value
 * - Double-click to reset to the default value
 * - Alt/Option+click to enter edit mode for keyboard input
 * - Shift+double-click or Shift+right-click to enter edit mode (legacy)
 *
 * Supports different value formats: dB, pan (L/C/R), percentage, etc.
 */
class DraggableValueLabel : public juce::Component,
                            public juce::SettableTooltipClient,
                            public AutomationManagerListener {
  public:
    enum class Format {
        Decibels,    // -60.0 dB to +6.0 dB, shows "-inf" at minimum
        Pan,         // -1.0 to 1.0, shows "L100" to "C" to "R100"
        Percentage,  // 0.0 to 1.0, shows "0%" to "100%"
        Raw,         // Shows raw value with specified precision
        Integer,     // Shows integer value
        MidiNote,    // Shows MIDI note name (C4, D#5, etc.)
        Beats,       // Shows beats with decimal (1.00, 2.25, etc.)
        BarsBeats    // Shows bars.beats.ticks (1.1.000, 2.3.240, etc.)
    };

    DraggableValueLabel(Format format = Format::Raw);
    ~DraggableValueLabel() override;

    // Value range
    void setRange(double min, double max, double defaultValue = 0.0);
    void setValue(double newValue, juce::NotificationType notification = juce::sendNotification);
    double getValue() const {
        return value_;
    }

    // Reset to default on double-click (instead of edit mode)
    void setDoubleClickResetsValue(bool shouldReset) {
        doubleClickResets_ = shouldReset;
    }

    // Sensitivity for drag (pixels per full range)
    void setDragSensitivity(double pixelsPerFullRange) {
        dragSensitivity_ = pixelsPerFullRange;
    }

    // Format
    void setFormat(Format format) {
        format_ = format;
        syncValueControl();
    }
    Format getFormat() const {
        return format_;
    }

    // Time signature for BarsBeats format; beats are the signature's beats
    void setTimeSignature(int numerator, int denominator) {
        setTimeSignatures(TimeSignatureMap(numerator, denominator));
    }
    // The same for a position in the arrangement, whose time signature may change
    void setTimeSignatures(const TimeSignatureMap& signatures) {
        signatures_ = signatures;
        syncValueControl();
    }

    // Whether BarsBeats displays as 1-indexed position (true) or 0-indexed duration (false)
    void setBarsBeatsIsPosition(bool isPosition) {
        barsBeatsIsPosition_ = isPosition;
        syncValueControl();
    }

    /// Integer format: the text shown at the range's minimum, such as "Off".
    void setMinimumText(const juce::String& text) {
        minimumText_ = text;
        syncValueControl();
    }

    // Suffix for Raw format
    void setSuffix(const juce::String& suffix) {
        suffix_ = suffix;
        syncValueControl();
    }

    // Decimal places for display
    void setDecimalPlaces(int places) {
        decimalPlaces_ = places;
        syncValueControl();
    }

    // Snap to integer values on drag/wheel (shift = fine fractional control)
    void setSnapToInteger(bool snap) {
        snapToInteger_ = snap;
    }

    // Custom text colour (overrides default TEXT_PRIMARY)
    void setTextColour(juce::Colour colour) {
        customTextColour_ = colour;
        valueControl_.setTextColour(colour);
    }

    // Whether to show the fill/level indicator bar
    void setShowFillIndicator(bool show) {
        showFillIndicator_ = show;
        valueControl_.setShowFillIndicator(show);
    }

    // Curve the fill (pow(linearNorm, exponent)) so it lines up with a
    // non-linear scale such as a level meter's power curve. 1.0 = linear.
    void setFillExponent(double exponent) {
        valueControl_.setFillExponent(exponent);
    }

    void setFillProportionMapper(std::function<double(double)> mapper) {
        valueControl_.setFillProportionMapper(std::move(mapper));
    }

    void clearFillProportionMapper() {
        valueControl_.clearFillProportionMapper();
    }

    /// Drags move the value along a 0-1 proportion, for a skewed range; the fill follows it.
    void setDragProportion(std::function<double(double)> toProportion,
                           std::function<double(double)> fromProportion) {
        valueControl_.setFillProportionMapper(toProportion);
        toProportion_ = std::move(toProportion);
        fromProportion_ = std::move(fromProportion);
    }

    // Font size for display text
    void setFontSize(float size) {
        fontSize_ = size;
        customFont_.reset();
        valueControl_.setFontSize(size);
    }

    /** Draws the value in @p font instead of the UI font at the set size. */
    void setFont(const juce::Font& font) {
        customFont_ = font;
        valueControl_.setFont(font);
    }

    // Whether to draw the background fill
    void setDrawBackground(bool draw) {
        drawBackground_ = draw;
        valueControl_.setDrawBackground(draw);
    }

    void setJustification(juce::Justification j) {
        justification_ = j;
        valueControl_.setJustification(j);
    }

    // Vertical mode: fill grows bottom-to-top, text rendered rotated 90 degrees CCW
    void setVertical(bool vertical);

    // Hide the value text entirely; the fill / border / interaction stay.
    // Used to render a "naked" fader where the readout sits in a separate label.
    void setShowText(bool show) {
        showText_ = show;
        valueControl_.setShowText(show);
    }

    // Whether to draw the border
    void setDrawBorder(bool draw) {
        drawBorder_ = draw;
        valueControl_.setDrawBorder(draw);
    }

    /** @brief A unit drawn dim after the value, which then sits right-aligned. */
    void setUnit(const juce::String& unit) {
        valueControl_.setUnitText(unit);
    }

    /** Marks the fill's leading edge with a brighter 2px line. */
    void setShowFillMarker(bool show) {
        valueControl_.setShowFillMarker(show);
    }

    // Custom fill indicator colour (defaults to the theme value fill if not set). Theme
    // colours take the ColourRole overload, which follows live theme changes.
    void setFillColour(juce::Colour colour) {
        fillColourRole_.reset();
        customFillColour_ = colour;
        valueControl_.setFillColour(colour);
    }
    void setFillColour(ColourRole role, float alpha = 1.0f) {
        fillColourRole_ = role;
        fillColourAlpha_ = alpha;
        customFillColour_ = ActiveTheme::getColour(role).withAlpha(alpha);
        valueControl_.setFillColour(*customFillColour_);
    }

    // Bind this label to an automation target. The label subscribes to
    // AutomationManager and refreshes its own visual state whenever lanes
    // are added/removed or a lane's properties change — no caller needs to
    // push updates. Pass an invalid target to detach.
    void setAutomationTarget(const AutomationTarget& target) {
        if (automationGestureActive_ && target != automationTarget_)
            endAutomationGesture();
        automationTarget_ = target;
        const bool nowHas = target.isValid();
        if (nowHas && !listeningToAutomation_) {
            AutomationManager::getInstance().addListener(this);
            listeningToAutomation_ = true;
        } else if (!nowHas && listeningToAutomation_) {
            AutomationManager::getInstance().removeListener(this);
            listeningToAutomation_ = false;
        }
        hasAutomationTarget_ = nowHas;
        refreshAutomationVisualState();
    }
    void clearAutomationTarget() {
        setAutomationTarget({});
    }
    AutomationVisualState automationVisualState() const {
        return automationVisualState_;
    }
    bool isAutomated() const {
        return automationVisualState_ != AutomationVisualState::None;
    }

    // AutomationManagerListener
    void automationLanesChanged() override {
        refreshAutomationVisualState();
    }
    void automationLanePropertyChanged(AutomationLaneId /*laneId*/) override {
        refreshAutomationVisualState();
    }

    // Text override: when set, displays this text instead of the formatted value
    void setTextOverride(const juce::String& text) {
        textOverride_ = text;
        valueControl_.setTextOverride(text);
    }
    void clearTextOverride() {
        textOverride_.clear();
        valueControl_.clearTextOverride();
    }

    // Format a value exactly as this control would display it (units, decimals),
    // for building read-outs such as a multi-selection range.
    juce::String formatForDisplay(double val) const {
        return formatValue(val);
    }

    // Callback when value changes (fires on every drag pixel, wheel tick, or edit commit)
    std::function<void()> onValueChange;

    // Callback when a drag gesture begins (fires from mouseDown for a left-
    // button gesture, before any value change). Pairs with onDragEnd. Useful
    // for setting up multi-track edit visuals before the user actually moves.
    std::function<void()> onDragStart;

    // Callback when a drag gesture ends (fired from mouseUp after dragging)
    // Parameter is the value before the drag started.
    std::function<void(double startValue)> onDragEnd;

    // Callback for right-click (e.g. context menu)
    std::function<void()> onRightClick;

    /// A press and release without a move.
    std::function<void()> onClick;

    // Component overrides
    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

  private:
    Format format_;
    double value_ = 0.0;
    double minValue_ = 0.0;
    double maxValue_ = 1.0;
    double defaultValue_ = 0.0;
    double dragSensitivity_ = 200.0;  // pixels for full range
    std::function<double(double)> toProportion_;
    std::function<double(double)> fromProportion_;
    int decimalPlaces_ = 1;
    TimeSignatureMap signatures_;
    bool barsBeatsIsPosition_ = true;
    juce::String suffix_;
    juce::String minimumText_;
    bool doubleClickResets_ = true;
    bool snapToInteger_ = false;
    bool vertical_ = false;
    bool showText_ = true;
    std::optional<juce::Colour> customTextColour_;
    std::optional<juce::Colour> customFillColour_;
    std::optional<ColourRole> fillColourRole_;
    float fillColourAlpha_ = 1.0f;
    bool showFillIndicator_ = true;
    bool drawBackground_ = true;
    bool drawBorder_ = true;
    float fontSize_ = 10.0f;
    std::optional<juce::Font> customFont_;
    juce::Justification justification_ = juce::Justification::centred;
    juce::String textOverride_;

    // Automation state (see setAutomationTarget)
    AutomationTarget automationTarget_;
    bool hasAutomationTarget_ = false;
    bool listeningToAutomation_ = false;
    AutomationVisualState automationVisualState_ = AutomationVisualState::None;

    void refreshAutomationVisualState() {
        auto newState = hasAutomationTarget_
                            ? AutomationManager::getInstance().getVisualState(automationTarget_)
                            : AutomationVisualState::None;
        if (automationVisualState_ == newState)
            return;
        automationVisualState_ = newState;
        syncValueControl();
    }

    // Override used by internal mouseDown path to flip visual state
    // synchronously — the listener callback fires afterwards and settles on
    // the same result.
    void setAutomationVisualState(AutomationVisualState state) {
        if (automationVisualState_ == state)
            return;
        automationVisualState_ = state;
        syncValueControl();
    }

  public:
    bool isDragging() const {
        return isDragging_;
    }
    /// True while a typed value is being entered; a refresh must not replace it.
    bool isEditing() const {
        return valueControl_.isEditing();
    }
    /** @brief Open the text editor, as a double-click does. */
    void startEditing();

    // Mark this label as being edited indirectly because another label in a
    // multi-selection group is being dragged. Paints the same drag-active
    // border so the user can see which other tracks are being affected. Has
    // no effect on input handling — purely a visual cue.
    void setCoEditing(bool shouldShow) {
        if (coEditing_ == shouldShow)
            return;
        coEditing_ = shouldShow;
        valueControl_.setCoEditing(shouldShow);
    }
    bool isCoEditing() const {
        return coEditing_;
    }

  private:
    // Drag state
    bool isDragging_ = false;
    bool coEditing_ = false;  // see setCoEditing
    bool automationGestureActive_ = false;
    double dragStartValue_ = 0.0;
    int dragStartY_ = 0;

    void beginAutomationGesture(double baselineValue);
    void endAutomationGesture();

    // Edit mode
    daw::ui::ValueLabelControl valueControl_;

    juce::String formatValue(double val) const;
    double parseValue(const juce::String& text) const;
    void syncValueControl();
    void finishEditing(const juce::String& text);
    void cancelEditing();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DraggableValueLabel)
};

}  // namespace magda
