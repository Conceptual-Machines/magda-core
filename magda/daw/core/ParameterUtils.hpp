// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <utility>
#include <vector>

#include "ParameterInfo.hpp"

namespace magda::ParameterUtils {

/**
 * @brief The part of a ParameterInfo that decides what a normalized position means.
 *
 * The SDK's flat domain: the native engine resolves a modulated parameter on the audio
 * thread every block (#2116), where a ParameterInfo cannot go. The conversion is the SDK's
 * and the only one there is; the ParameterInfo overloads below are it under another name.
 */
using ParameterDomain = sdk::ParameterDomain;

/** @brief The conversion domain of @p info. */
ParameterDomain domainOf(const ParameterInfo& info);
using sdk::domainOf;

using sdk::isStepped;

/**
 * @brief Convert normalized value (0-1) to real parameter value
 *
 * @param normalized Normalized value in range [0, 1]
 * @param info Parameter metadata defining the conversion
 * @return Real value (e.g., Hz, ms, dB)
 *
 * Example:
 *   auto cutoff = ParameterPresets::frequency(0, "Cutoff");
 *   float realHz = normalizedToReal(0.5f, cutoff);  // ~632 Hz (geometric mean)
 */
float normalizedToReal(float normalized, const ParameterInfo& info);
using sdk::normalizedToReal;

/**
 * @brief Convert real parameter value to normalized (0-1)
 *
 * @param real Real value (e.g., 440.0 Hz)
 * @param info Parameter metadata defining the conversion
 * @return Normalized value in range [0, 1]
 *
 * Example:
 *   auto cutoff = ParameterPresets::frequency(0, "Cutoff");
 *   float norm = realToNormalized(440.0f, cutoff);  // ~0.353
 */
float realToNormalized(float real, const ParameterInfo& info);
using sdk::realToNormalized;

/**
 * @brief Whether a parameter places a chosen real value at normalized 0.5.
 *
 * An anchor counts when it is strictly inside the range. 0.0 is the unset
 * default, but a range that straddles zero makes 0.0 a real value like any
 * other, and an anchor outside the range is not one -- so neither a sign test
 * nor a comparison against zero answers this.
 */
bool hasScaleAnchor(const ParameterInfo& info);
using sdk::hasScaleAnchor;

/**
 * @brief A normalized fader position as the linear gain `TrackManager` stores.
 *
 * `TrackInfo::volume` and `SendInfo::level` are linear gains, while the fader
 * that drives them is a dB scale, so every writer of one from the other does
 * `pow(10, dB / 20)` after `normalizedToReal`. This is that pair, in one place,
 * because it had grown four copies: the controller writer, its reader, the OSC
 * feedback projection, and the automation playback writeback. An inverse only
 * stays an inverse while both halves are read together.
 */
float gainFromNormalized(float normalized, const ParameterInfo& info);

/**
 * @brief The linear gain as the normalized fader position that produces it.
 *
 * Silence has no dB, so a gain of zero answers the bottom of the parameter's
 * range, which is where a fader at no gain sits.
 */
float normalizedFromGain(float gain, const ParameterInfo& info);

/**
 * @brief Convert a MAGDA-normalized lane/controller value to the model value
 *        stored in DeviceInfo.currentValue and passed through TrackManager.
 *
 * The result follows ParameterInfo::valueConvention.
 */
ParameterModelValue normalizedToModelValue(ParameterNormalizedValue normalized,
                                           const ParameterInfo& info);

/**
 * @brief Inverse of normalizedToModelValue().
 */
ParameterNormalizedValue modelToNormalizedValue(ParameterModelValue model,
                                                const ParameterInfo& info);

/**
 * @brief The real/display-unit value a model value represents.
 *
 * Identity (up to the scale curve round trip) for parameters whose model
 * already carries the scaled value; projects plugin-native external values through
 * the display range. This is the conversion any surface that promises real
 * units must apply before showing `DeviceInfo::currentValue`.
 */
float modelToRealValue(ParameterModelValue model, const ParameterInfo& info);

/**
 * @brief Inverse of modelToRealValue(): the model value that makes the
 *        parameter read `real` display units.
 */
ParameterModelValue realToModelValue(float real, const ParameterInfo& info);

/**
 * @brief Convert a DeviceInfo/model value to the raw value stored by the
 *        owning plugin parameter.
 *
 * The model convention and plugin storage range are independent. A real model
 * value passes through when the plugin uses that same real range; otherwise its
 * normalized position is projected into the plugin range.
 */
float modelToTeValue(ParameterModelValue model, const ParameterInfo& info);

/**
 * @brief The choice a Discrete parameter's model value selects.
 *
 * Real values store the choice index itself. Normalized values are spread over
 * the choice list. Returns -1 when there are no choices.
 */
int choiceIndexForModelValue(ParameterModelValue model, const ParameterInfo& info);

/**
 * @brief The model value that selects choice @p index. Inverse of
 *        choiceIndexForModelValue().
 */
ParameterModelValue modelValueForChoiceIndex(int index, const ParameterInfo& info);

/**
 * @brief What one modulation link adds to a normalized value.
 *
 * The polarity and depth rule on its own, with no base and no clamp, because
 * the clamp belongs after every contribution has been added rather than after
 * each one. Both functions below are this plus a sum plus that clamp, and so is
 * the native engine's per-block resolution (#2116), which cannot call either of
 * them: one clamps too early and the other wants a vector.
 *
 * @param modValue Modulator output (0-1, e.g. LFO value)
 * @param amount   Modulation depth (-1 to 1)
 * @param bipolar  If true, modValue 0-1 maps to -1 to +1 before scaling
 */
float modulationOffset(float modValue, float amount, bool bipolar);

/**
 * @brief Apply modulation to a base normalized value
 *
 * @param baseNormalized Base parameter value (0-1)
 * @param modValue Modulator output (0-1, e.g., LFO value)
 * @param amount Modulation depth (0-1)
 * @param bipolar If true, modValue 0-1 maps to -1 to +1 offset
 * @return Clamped normalized value after modulation
 *
 * Example - Bipolar modulation:
 *   applyModulation(0.5f, 1.0f, 0.5f, true)
 *   // modValue 1.0 → offset +1.0 (bipolar)
 *   // delta = +1.0 * 0.5 = +0.5
 *   // result = 0.5 + 0.5 = 1.0 (clamped)
 *
 * Example - Unipolar modulation:
 *   applyModulation(0.5f, 1.0f, 0.5f, false)
 *   // modValue 1.0 → offset +1.0 (unipolar)
 *   // delta = +1.0 * 0.5 = +0.5
 *   // result = 0.5 + 0.5 = 1.0 (clamped)
 */
float applyModulation(float baseNormalized, float modValue, float amount, bool bipolar = true);

/**
 * @brief Apply multiple modulations to a base normalized value
 *
 * @param baseNormalized Base parameter value (0-1)
 * @param modsAndAmounts Vector of (modValue, amount) pairs
 * @param bipolar If true, modValues 0-1 map to -1 to +1 offsets
 * @return Clamped normalized value after all modulations
 *
 * Example:
 *   std::vector<std::pair<float, float>> mods = {{0.8f, 0.3f}, {0.2f, 0.5f}};
 *   float result = applyModulations(0.5f, mods, true);
 */
float applyModulations(float baseNormalized,
                       const std::vector<std::pair<float, float>>& modsAndAmounts,
                       bool bipolar = true);

/**
 * @brief Format a REAL parameter value for display.
 *
 * Dispatches on `info.displayFormat`:
 *   - Default: dispatch on `info.unit` (Hz/kHz, dB with sign, %, ms/s, bare).
 *   - Decibels: signed dB with "-inf" at minValue ("+3.0 dB", "-6.0 dB").
 *   - Pan: -1..+1 → "C", "L25", "R50".
 *   - Percent: the stored value is treated as a fraction [0..1]; displays "0%".."100%".
 *   - MidiNote: 0..127 → "C-1".."G9".
 *   - Beats: "2.25 beats".
 *   - BarsBeats: "1.1.000" (480 ticks/beat).
 * Discrete/Boolean scales bypass displayFormat and return choice name / "On"/"Off".
 *
 * Never fails — always returns a string.
 */
juce::String formatValue(float realValue, const ParameterInfo& info, int decimalPlaces = 1);

/**
 * @brief Parse user text → REAL parameter value.
 *
 * Accepts both display-style strings (what formatValue produces) AND raw
 * numbers. Clamps the result to [info.minValue, info.maxValue]. Returns
 * nullopt on unparseable input — caller keeps the prior value.
 *
 * Format-specific extras:
 *   - Decibels: "-inf", "inf", trailing "db"/"dB" optional.
 *   - Pan: "C"/"c"/"center", "L25", "R50", or bare number -100..+100.
 *   - Percent: trailing "%" optional; a bare number is interpreted as a percent.
 *   - MidiNote: note names ("C4", "Eb3", "D#5"), or bare MIDI number.
 *   - Default: trailing unit suffix optional (matches info.unit); "kHz" → x1000.
 */
std::optional<float> parseValue(const juce::String& text, const ParameterInfo& info,
                                bool clampToRange = true);

/** @brief The real value whose choice name or sampled text is @p text, ignoring case (#3631). */
std::optional<float> listedValueForText(const juce::String& text, const ParameterInfo& info);

/**
 * @brief Whether @p shown, a plugin's text for the value it read from @p typed, names that value.
 *
 * A plugin that cannot read text answers some value anyway, so its reading is kept only when its
 * own text for it matches what was typed, or leads with the same number ("-6" and "-6.0 dB").
 */
bool parameterTextsAgree(const juce::String& typed, const juce::String& shown);

/**
 * @brief The real value typed @p text names, read as the device panel reads it, or none (#3631).
 *
 * Unclamped, so a value out of range is refused by the caller rather than moved; "-inf" is the
 * range's end. Text that is not a number must be the panel's own name for the value ("C4",
 * "L25"), because the parsers forgive junk around a digit. Falls back to listedValueForText().
 */
std::optional<float> typedValueForText(const juce::String& text, const ParameterInfo& info);

/** @brief Inverse of modelToTeValue() then modelToRealValue(): a plugin-native value in real units.
 */
float teToRealValue(float te, const ParameterInfo& info);

/**
 * @brief Get the choice string for a discrete parameter value
 *
 * @param index Choice index (0-based)
 * @param info Parameter metadata with choices
 * @return Choice string, or empty string if index out of range
 */
juce::String getChoiceString(int index, const ParameterInfo& info);

/**
 * @brief Snap a normalized value (0-1) to the parameter's natural grid.
 *
 * Used by the automation curve editor's value-snap mode. Returns the
 * closest normalized value on the grid the parameter would draw in its
 * UI (dB ticks for fader volume, L/50L/C/50R/R for pan, 10% steps for
 * generic percent, discrete choices). If the parameter has no natural
 * grid, returns the input unchanged.
 */
double snapNormalizedToGrid(double normalized, const ParameterInfo& info);

}  // namespace magda::ParameterUtils
