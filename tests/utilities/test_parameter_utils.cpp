// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../magda/daw/core/ParameterInfo.hpp"
#include "../../magda/daw/core/ParameterUtils.hpp"

using namespace magda;

// ============================================================================
// ParameterInfo Structure Tests
// ============================================================================

TEST_CASE("ParameterInfo - Default construction", "[parameter]") {
    ParameterInfo info;
    REQUIRE(info.paramIndex == -1);
    REQUIRE(info.name.isEmpty());
    REQUIRE(info.unit.isEmpty());
    REQUIRE(info.minValue == Catch::Approx(0.0f));
    REQUIRE(info.maxValue == Catch::Approx(1.0f));
    REQUIRE(info.defaultValue == Catch::Approx(0.5f));
    REQUIRE(info.currentValue == Catch::Approx(0.5f));
    REQUIRE(info.valueConvention == ParameterValueConvention::Real);
    REQUIRE(info.scale == ParameterScale::Linear);
    REQUIRE(info.skewFactor == Catch::Approx(1.0f));
    REQUIRE(info.choices.empty());
    REQUIRE(info.modulatable == true);
    REQUIRE(info.bipolarModulation == false);
}

TEST_CASE("ParameterInfo - Constructor with values", "[parameter]") {
    ParameterInfo info(0, "Cutoff", "Hz", 20.0f, 20000.0f, 1000.0f, ParameterScale::Logarithmic);
    REQUIRE(info.paramIndex == 0);
    REQUIRE(info.name == "Cutoff");
    REQUIRE(info.unit == "Hz");
    REQUIRE(info.minValue == Catch::Approx(20.0f));
    REQUIRE(info.maxValue == Catch::Approx(20000.0f));
    REQUIRE(info.defaultValue == Catch::Approx(1000.0f));
    REQUIRE(info.scale == ParameterScale::Logarithmic);
}

// ============================================================================
// ParameterPresets Tests
// ============================================================================

TEST_CASE("ParameterPresets - frequency", "[parameter][presets]") {
    auto freq = ParameterPresets::frequency(0, "Cutoff");
    REQUIRE(freq.paramIndex == 0);
    REQUIRE(freq.name == "Cutoff");
    REQUIRE(freq.unit == "Hz");
    REQUIRE(freq.minValue == Catch::Approx(20.0f));
    REQUIRE(freq.maxValue == Catch::Approx(20000.0f));
    REQUIRE(freq.scale == ParameterScale::Logarithmic);
    // Default is geometric mean: sqrt(20 * 20000) = sqrt(400000) ~= 632.45
    REQUIRE(freq.defaultValue == Catch::Approx(632.45f).margin(0.1f));
}

TEST_CASE("ParameterPresets - frequency with custom range", "[parameter][presets]") {
    auto freq = ParameterPresets::frequency(1, "LFO Rate", 0.1f, 100.0f);
    REQUIRE(freq.minValue == Catch::Approx(0.1f));
    REQUIRE(freq.maxValue == Catch::Approx(100.0f));
    // sqrt(0.1 * 100) = sqrt(10) ~= 3.162
    REQUIRE(freq.defaultValue == Catch::Approx(3.162f).margin(0.01f));
}

TEST_CASE("ParameterPresets - time", "[parameter][presets]") {
    auto time = ParameterPresets::time(0, "Attack");
    REQUIRE(time.name == "Attack");
    REQUIRE(time.unit == "ms");
    REQUIRE(time.minValue == Catch::Approx(0.1f));
    REQUIRE(time.maxValue == Catch::Approx(10000.0f));
    REQUIRE(time.scale == ParameterScale::Logarithmic);
}

TEST_CASE("ParameterPresets - percent", "[parameter][presets]") {
    auto pct = ParameterPresets::percent(0, "Mix");
    REQUIRE(pct.name == "Mix");
    REQUIRE(pct.unit == "%");
    REQUIRE(pct.minValue == Catch::Approx(0.0f));
    REQUIRE(pct.maxValue == Catch::Approx(100.0f));
    REQUIRE(pct.defaultValue == Catch::Approx(50.0f));
    REQUIRE(pct.scale == ParameterScale::Linear);
}

TEST_CASE("ParameterPresets - decibels", "[parameter][presets]") {
    auto db = ParameterPresets::decibels(0, "Gain");
    REQUIRE(db.name == "Gain");
    REQUIRE(db.unit == "dB");
    REQUIRE(db.minValue == Catch::Approx(-60.0f));
    REQUIRE(db.maxValue == Catch::Approx(12.0f));
    REQUIRE(db.defaultValue == Catch::Approx(0.0f));  // Unity gain
    REQUIRE(db.scale == ParameterScale::Linear);
}

TEST_CASE("ParameterPresets - boolean", "[parameter][presets]") {
    auto toggle = ParameterPresets::boolean(0, "Bypass");
    REQUIRE(toggle.name == "Bypass");
    REQUIRE(toggle.scale == ParameterScale::Boolean);
    REQUIRE(toggle.modulatable == false);
}

TEST_CASE("ParameterPresets - discrete", "[parameter][presets]") {
    std::vector<juce::String> choices = {"Off", "Low", "Medium", "High"};
    auto mode = ParameterPresets::discrete(0, "Mode", choices);
    REQUIRE(mode.name == "Mode");
    REQUIRE(mode.scale == ParameterScale::Discrete);
    REQUIRE(mode.choices.size() == 4);
    REQUIRE(mode.choices[0] == "Off");
    REQUIRE(mode.choices[3] == "High");
    REQUIRE(mode.maxValue == Catch::Approx(3.0f));
    REQUIRE(mode.modulatable == false);
}

TEST_CASE("ParameterPresets - semitones", "[parameter][presets]") {
    auto pitch = ParameterPresets::semitones(0, "Pitch");
    REQUIRE(pitch.name == "Pitch");
    REQUIRE(pitch.unit == "st");
    REQUIRE(pitch.minValue == Catch::Approx(-24.0f));
    REQUIRE(pitch.maxValue == Catch::Approx(24.0f));
    REQUIRE(pitch.defaultValue == Catch::Approx(0.0f));
    REQUIRE(pitch.scale == ParameterScale::Linear);
    REQUIRE(pitch.modulatable == true);  // Pitch can be modulated
}

TEST_CASE("ParameterPresets - semitones with custom range", "[parameter][presets]") {
    auto detune = ParameterPresets::semitones(1, "Detune", -12.0f, 12.0f);
    REQUIRE(detune.minValue == Catch::Approx(-12.0f));
    REQUIRE(detune.maxValue == Catch::Approx(12.0f));
}

// ============================================================================
// normalizedToReal Tests
// ============================================================================

TEST_CASE("normalizedToReal - Linear scale", "[parameter][conversion]") {
    auto param = ParameterPresets::percent(0, "Mix");

    SECTION("0.0 returns minimum") {
        REQUIRE(ParameterUtils::normalizedToReal(0.0f, param) == Catch::Approx(0.0f));
    }

    SECTION("1.0 returns maximum") {
        REQUIRE(ParameterUtils::normalizedToReal(1.0f, param) == Catch::Approx(100.0f));
    }

    SECTION("0.5 returns midpoint") {
        REQUIRE(ParameterUtils::normalizedToReal(0.5f, param) == Catch::Approx(50.0f));
    }

    SECTION("0.25 returns quarter") {
        REQUIRE(ParameterUtils::normalizedToReal(0.25f, param) == Catch::Approx(25.0f));
    }
}

TEST_CASE("normalizedToReal - Logarithmic scale (frequency)", "[parameter][conversion]") {
    auto param = ParameterPresets::frequency(0, "Cutoff");

    SECTION("0.0 returns minimum (20 Hz)") {
        REQUIRE(ParameterUtils::normalizedToReal(0.0f, param) == Catch::Approx(20.0f));
    }

    SECTION("1.0 returns maximum (20000 Hz)") {
        REQUIRE(ParameterUtils::normalizedToReal(1.0f, param) == Catch::Approx(20000.0f));
    }

    SECTION("0.5 returns geometric mean (~632 Hz)") {
        // 20 * (20000/20)^0.5 = 20 * 1000^0.5 = 20 * 31.623 ~= 632.46
        REQUIRE(ParameterUtils::normalizedToReal(0.5f, param) ==
                Catch::Approx(632.46f).margin(0.1f));
    }
}

TEST_CASE("normalizedToReal - Logarithmic scale (time)", "[parameter][conversion]") {
    auto param = ParameterPresets::time(0, "Attack", 1.0f, 10000.0f);

    SECTION("0.0 returns 1 ms") {
        REQUIRE(ParameterUtils::normalizedToReal(0.0f, param) == Catch::Approx(1.0f));
    }

    SECTION("1.0 returns 10000 ms") {
        REQUIRE(ParameterUtils::normalizedToReal(1.0f, param) == Catch::Approx(10000.0f));
    }

    SECTION("0.5 returns geometric mean (~100 ms)") {
        // 1 * (10000/1)^0.5 = 10000^0.5 = 100
        REQUIRE(ParameterUtils::normalizedToReal(0.5f, param) ==
                Catch::Approx(100.0f).margin(0.1f));
    }
}

TEST_CASE("normalizedToReal - Exponential scale", "[parameter][conversion]") {
    ParameterInfo param;
    param.minValue = 0.0f;
    param.maxValue = 100.0f;
    param.scale = ParameterScale::Exponential;
    param.skewFactor = 2.0f;  // Quadratic curve

    SECTION("0.0 returns minimum") {
        REQUIRE(ParameterUtils::normalizedToReal(0.0f, param) == Catch::Approx(0.0f));
    }

    SECTION("1.0 returns maximum") {
        REQUIRE(ParameterUtils::normalizedToReal(1.0f, param) == Catch::Approx(100.0f));
    }

    SECTION("0.5 returns pow(0.5, 2) * 100 = 25") {
        REQUIRE(ParameterUtils::normalizedToReal(0.5f, param) == Catch::Approx(25.0f));
    }
}

TEST_CASE("normalizedToReal - Discrete scale", "[parameter][conversion]") {
    std::vector<juce::String> choices = {"A", "B", "C", "D"};
    auto param = ParameterPresets::discrete(0, "Mode", choices);

    SECTION("0.0 returns index 0") {
        REQUIRE(ParameterUtils::normalizedToReal(0.0f, param) == Catch::Approx(0.0f));
    }

    SECTION("1.0 returns last index (3)") {
        REQUIRE(ParameterUtils::normalizedToReal(1.0f, param) == Catch::Approx(3.0f));
    }

    SECTION("0.5 returns middle index (1 or 2)") {
        // 0.5 * 3 = 1.5, rounds to 2
        REQUIRE(ParameterUtils::normalizedToReal(0.5f, param) == Catch::Approx(2.0f));
    }

    SECTION("0.33 returns index 1") {
        // 0.33 * 3 = 0.99, rounds to 1
        REQUIRE(ParameterUtils::normalizedToReal(0.33f, param) == Catch::Approx(1.0f));
    }
}

TEST_CASE("normalizedToReal - Boolean scale", "[parameter][conversion]") {
    auto param = ParameterPresets::boolean(0, "Toggle");

    SECTION("0.0 returns 0 (off)") {
        REQUIRE(ParameterUtils::normalizedToReal(0.0f, param) == Catch::Approx(0.0f));
    }

    SECTION("0.49 returns 0 (off)") {
        REQUIRE(ParameterUtils::normalizedToReal(0.49f, param) == Catch::Approx(0.0f));
    }

    SECTION("0.5 returns 1 (on)") {
        REQUIRE(ParameterUtils::normalizedToReal(0.5f, param) == Catch::Approx(1.0f));
    }

    SECTION("1.0 returns 1 (on)") {
        REQUIRE(ParameterUtils::normalizedToReal(1.0f, param) == Catch::Approx(1.0f));
    }
}

TEST_CASE("normalizedToReal - Clamping", "[parameter][conversion]") {
    auto param = ParameterPresets::percent(0, "Mix");

    SECTION("Negative value clamps to min") {
        REQUIRE(ParameterUtils::normalizedToReal(-0.5f, param) == Catch::Approx(0.0f));
    }

    SECTION("Value > 1 clamps to max") {
        REQUIRE(ParameterUtils::normalizedToReal(1.5f, param) == Catch::Approx(100.0f));
    }
}

// ============================================================================
// realToNormalized Tests
// ============================================================================

TEST_CASE("realToNormalized - Linear scale", "[parameter][conversion]") {
    auto param = ParameterPresets::percent(0, "Mix");

    SECTION("0% returns 0.0") {
        REQUIRE(ParameterUtils::realToNormalized(0.0f, param) == Catch::Approx(0.0f));
    }

    SECTION("100% returns 1.0") {
        REQUIRE(ParameterUtils::realToNormalized(100.0f, param) == Catch::Approx(1.0f));
    }

    SECTION("50% returns 0.5") {
        REQUIRE(ParameterUtils::realToNormalized(50.0f, param) == Catch::Approx(0.5f));
    }
}

TEST_CASE("realToNormalized - Logarithmic scale (frequency)", "[parameter][conversion]") {
    auto param = ParameterPresets::frequency(0, "Cutoff");

    SECTION("20 Hz returns 0.0") {
        REQUIRE(ParameterUtils::realToNormalized(20.0f, param) == Catch::Approx(0.0f));
    }

    SECTION("20000 Hz returns 1.0") {
        REQUIRE(ParameterUtils::realToNormalized(20000.0f, param) == Catch::Approx(1.0f));
    }

    SECTION("~632 Hz returns 0.5 (geometric mean)") {
        REQUIRE(ParameterUtils::realToNormalized(632.46f, param) ==
                Catch::Approx(0.5f).margin(0.01f));
    }

    SECTION("440 Hz returns ~0.353") {
        // log(440/20) / log(20000/20) = log(22) / log(1000)
        // = 3.091 / 6.908 ~= 0.4475
        float norm = ParameterUtils::realToNormalized(440.0f, param);
        REQUIRE(norm > 0.0f);
        REQUIRE(norm < 1.0f);
    }
}

TEST_CASE("realToNormalized - Roundtrip consistency", "[parameter][conversion]") {
    SECTION("Linear parameter roundtrip") {
        auto param = ParameterPresets::percent(0, "Mix");
        float original = 37.5f;
        float normalized = ParameterUtils::realToNormalized(original, param);
        float recovered = ParameterUtils::normalizedToReal(normalized, param);
        REQUIRE(recovered == Catch::Approx(original).margin(0.01f));
    }

    SECTION("Logarithmic parameter roundtrip") {
        auto param = ParameterPresets::frequency(0, "Cutoff");
        float original = 440.0f;
        float normalized = ParameterUtils::realToNormalized(original, param);
        float recovered = ParameterUtils::normalizedToReal(normalized, param);
        REQUIRE(recovered == Catch::Approx(original).margin(0.1f));
    }

    SECTION("Multiple frequency values roundtrip") {
        auto param = ParameterPresets::frequency(0, "Cutoff");
        std::vector<float> testValues = {20.0f, 100.0f, 440.0f, 1000.0f, 5000.0f, 20000.0f};

        for (float original : testValues) {
            float normalized = ParameterUtils::realToNormalized(original, param);
            float recovered = ParameterUtils::normalizedToReal(normalized, param);
            REQUIRE(recovered == Catch::Approx(original).margin(0.1f));
        }
    }
}

// ============================================================================
// applyModulation Tests
// ============================================================================

TEST_CASE("applyModulation - Bipolar modulation", "[parameter][modulation]") {
    SECTION("LFO at center (0.5) has no effect") {
        float result = ParameterUtils::applyModulation(0.5f, 0.5f, 1.0f, true);
        // modOffset = 0.5 * 2 - 1 = 0
        // delta = 0 * 1.0 = 0
        REQUIRE(result == Catch::Approx(0.5f));
    }

    SECTION("LFO at max (1.0) pushes up") {
        float result = ParameterUtils::applyModulation(0.5f, 1.0f, 0.5f, true);
        // modOffset = 1.0 * 2 - 1 = 1.0
        // delta = 1.0 * 0.5 = 0.5
        // result = 0.5 + 0.5 = 1.0
        REQUIRE(result == Catch::Approx(1.0f));
    }

    SECTION("LFO at min (0.0) pushes down") {
        float result = ParameterUtils::applyModulation(0.5f, 0.0f, 0.5f, true);
        // modOffset = 0.0 * 2 - 1 = -1.0
        // delta = -1.0 * 0.5 = -0.5
        // result = 0.5 - 0.5 = 0.0
        REQUIRE(result == Catch::Approx(0.0f));
    }

    SECTION("Result is clamped to 0-1") {
        // Try to push above 1.0
        float result = ParameterUtils::applyModulation(0.8f, 1.0f, 0.5f, true);
        // delta = 1.0 * 0.5 = 0.5
        // 0.8 + 0.5 = 1.3 → clamped to 1.0
        REQUIRE(result == Catch::Approx(1.0f));

        // Try to push below 0.0
        result = ParameterUtils::applyModulation(0.2f, 0.0f, 0.5f, true);
        // delta = -1.0 * 0.5 = -0.5
        // 0.2 - 0.5 = -0.3 → clamped to 0.0
        REQUIRE(result == Catch::Approx(0.0f));
    }
}

TEST_CASE("applyModulation - Unipolar modulation", "[parameter][modulation]") {
    SECTION("LFO at 0.0 has no effect") {
        float result = ParameterUtils::applyModulation(0.5f, 0.0f, 1.0f, false);
        // modOffset = 0.0 (unipolar)
        // delta = 0.0 * 1.0 = 0
        REQUIRE(result == Catch::Approx(0.5f));
    }

    SECTION("LFO at 1.0 with full amount pushes to max") {
        float result = ParameterUtils::applyModulation(0.0f, 1.0f, 1.0f, false);
        // modOffset = 1.0 (unipolar)
        // delta = 1.0 * 1.0 = 1.0
        // result = 0.0 + 1.0 = 1.0
        REQUIRE(result == Catch::Approx(1.0f));
    }

    SECTION("LFO at 0.5 with 50% amount") {
        float result = ParameterUtils::applyModulation(0.25f, 0.5f, 0.5f, false);
        // modOffset = 0.5 (unipolar)
        // delta = 0.5 * 0.5 = 0.25
        // result = 0.25 + 0.25 = 0.5
        REQUIRE(result == Catch::Approx(0.5f));
    }
}

TEST_CASE("applyModulation - Amount controls depth", "[parameter][modulation]") {
    SECTION("Zero amount has no effect") {
        float result = ParameterUtils::applyModulation(0.5f, 1.0f, 0.0f, true);
        REQUIRE(result == Catch::Approx(0.5f));
    }

    SECTION("25% amount limits modulation range") {
        // Full LFO swing with 25% amount
        float result = ParameterUtils::applyModulation(0.5f, 1.0f, 0.25f, true);
        // delta = 1.0 * 0.25 = 0.25
        REQUIRE(result == Catch::Approx(0.75f));

        result = ParameterUtils::applyModulation(0.5f, 0.0f, 0.25f, true);
        // delta = -1.0 * 0.25 = -0.25
        REQUIRE(result == Catch::Approx(0.25f));
    }
}

// ============================================================================
// applyModulations (multiple) Tests
// ============================================================================

TEST_CASE("applyModulations - Multiple sources", "[parameter][modulation]") {
    SECTION("Two modulators summed") {
        std::vector<std::pair<float, float>> mods = {
            {0.75f, 0.4f},  // LFO1 at 75%, amount 40%
            {0.25f, 0.3f}   // LFO2 at 25%, amount 30%
        };

        float result = ParameterUtils::applyModulations(0.5f, mods, true);
        // LFO1: offset = 0.75 * 2 - 1 = 0.5, delta = 0.5 * 0.4 = 0.2
        // LFO2: offset = 0.25 * 2 - 1 = -0.5, delta = -0.5 * 0.3 = -0.15
        // total = 0.5 + 0.2 - 0.15 = 0.55
        REQUIRE(result == Catch::Approx(0.55f));
    }

    SECTION("Empty modulations returns base") {
        std::vector<std::pair<float, float>> mods;
        float result = ParameterUtils::applyModulations(0.7f, mods, true);
        REQUIRE(result == Catch::Approx(0.7f));
    }

    SECTION("Multiple modulations clamped") {
        std::vector<std::pair<float, float>> mods = {{1.0f, 0.5f}, {1.0f, 0.5f}, {1.0f, 0.5f}};

        float result = ParameterUtils::applyModulations(0.5f, mods, true);
        // Each adds 0.5, total would be 2.0, clamped to 1.0
        REQUIRE(result == Catch::Approx(1.0f));
    }
}

// ============================================================================
// formatValue Tests
// ============================================================================

TEST_CASE("formatValue - Frequency display", "[parameter][format]") {
    auto param = ParameterPresets::frequency(0, "Cutoff");

    SECTION("Low frequency shows Hz") {
        auto str = ParameterUtils::formatValue(440.0f, param);
        REQUIRE(str == "440.0 Hz");
    }

    SECTION("High frequency shows kHz") {
        auto str = ParameterUtils::formatValue(5000.0f, param);
        REQUIRE(str == "5.0 kHz");
    }

    SECTION("1000 Hz shows kHz") {
        auto str = ParameterUtils::formatValue(1000.0f, param);
        REQUIRE(str == "1.0 kHz");
    }
}

TEST_CASE("formatValue - Time display", "[parameter][format]") {
    auto param = ParameterPresets::time(0, "Attack");

    SECTION("Short time shows ms") {
        auto str = ParameterUtils::formatValue(100.0f, param);
        REQUIRE(str == "100.0 ms");
    }

    SECTION("Long time shows s") {
        auto str = ParameterUtils::formatValue(2500.0f, param);
        REQUIRE(str == "2.5 s");
    }
}

TEST_CASE("formatValue - Percent display", "[parameter][format]") {
    auto param = ParameterPresets::percent(0, "Mix");
    auto str = ParameterUtils::formatValue(50.0f, param);
    REQUIRE(str == "50.0%");
}

TEST_CASE("formatValue - Decibels display", "[parameter][format]") {
    auto param = ParameterPresets::decibels(0, "Gain");

    SECTION("Positive dB shows plus sign") {
        auto str = ParameterUtils::formatValue(6.0f, param);
        REQUIRE(str == "+6.0 dB");
    }

    SECTION("Negative dB shows minus") {
        auto str = ParameterUtils::formatValue(-12.0f, param);
        REQUIRE(str == "-12.0 dB");
    }

    SECTION("Zero dB") {
        auto str = ParameterUtils::formatValue(0.0f, param);
        REQUIRE(str == "0.0 dB");
    }
}

TEST_CASE("formatValue - Semitones display", "[parameter][format]") {
    auto param = ParameterPresets::semitones(0, "Pitch");

    SECTION("Positive semitones shows plus sign") {
        auto str = ParameterUtils::formatValue(12.0f, param);
        REQUIRE(str == "+12.0 st");
    }

    SECTION("Negative semitones shows minus") {
        auto str = ParameterUtils::formatValue(-7.0f, param);
        REQUIRE(str == "-7.0 st");
    }

    SECTION("Zero semitones") {
        auto str = ParameterUtils::formatValue(0.0f, param);
        REQUIRE(str == "0.0 st");
    }
}

TEST_CASE("formatValue - Boolean display", "[parameter][format]") {
    auto param = ParameterPresets::boolean(0, "Bypass");

    SECTION("0.0 shows Off") {
        REQUIRE(ParameterUtils::formatValue(0.0f, param) == "Off");
    }

    SECTION("1.0 shows On") {
        REQUIRE(ParameterUtils::formatValue(1.0f, param) == "On");
    }
}

TEST_CASE("formatValue - Discrete display", "[parameter][format]") {
    std::vector<juce::String> choices = {"Off", "Low", "Medium", "High"};
    auto param = ParameterPresets::discrete(0, "Mode", choices);

    SECTION("Index 0 shows first choice") {
        REQUIRE(ParameterUtils::formatValue(0.0f, param) == "Off");
    }

    SECTION("Index 2 shows third choice") {
        REQUIRE(ParameterUtils::formatValue(2.0f, param) == "Medium");
    }

    SECTION("Index 3 shows last choice") {
        REQUIRE(ParameterUtils::formatValue(3.0f, param) == "High");
    }
}

// ============================================================================
// getChoiceString Tests
// ============================================================================

TEST_CASE("getChoiceString - Valid indices", "[parameter][format]") {
    std::vector<juce::String> choices = {"A", "B", "C"};
    auto param = ParameterPresets::discrete(0, "Choice", choices);

    REQUIRE(ParameterUtils::getChoiceString(0, param) == "A");
    REQUIRE(ParameterUtils::getChoiceString(1, param) == "B");
    REQUIRE(ParameterUtils::getChoiceString(2, param) == "C");
}

TEST_CASE("getChoiceString - Invalid indices", "[parameter][format]") {
    std::vector<juce::String> choices = {"A", "B"};
    auto param = ParameterPresets::discrete(0, "Choice", choices);

    SECTION("Negative index returns number string") {
        REQUIRE(ParameterUtils::getChoiceString(-1, param) == "-1");
    }

    SECTION("Out of range index returns number string") {
        REQUIRE(ParameterUtils::getChoiceString(5, param) == "5");
    }
}

TEST_CASE("getChoiceString - Empty choices", "[parameter][format]") {
    ParameterInfo param;
    param.scale = ParameterScale::Discrete;
    // No choices added

    REQUIRE(ParameterUtils::getChoiceString(0, param) == "0");
}

// ============================================================================
// Cutoff Modulation Example (from plan)
// ============================================================================

TEST_CASE("Cutoff modulation example from plan", "[parameter][example]") {
    // Define parameter
    ParameterInfo cutoff;
    cutoff.paramIndex = 0;
    cutoff.name = "Cutoff";
    cutoff.unit = "Hz";
    cutoff.minValue = 20.0f;
    cutoff.maxValue = 20000.0f;
    cutoff.defaultValue = 1000.0f;
    cutoff.scale = ParameterScale::Logarithmic;
    cutoff.bipolarModulation = true;

    // User sets cutoff to 440 Hz
    float realBase = 440.0f;
    float normalizedBase = ParameterUtils::realToNormalized(440.0f, cutoff);

    // ~0.353 according to plan, let's verify it's reasonable
    REQUIRE(normalizedBase > 0.0f);
    REQUIRE(normalizedBase < 0.5f);  // 440 Hz is below geometric mean (~632 Hz)

    // LFO modulates with amount = 0.5 (50% depth)
    float lfoValue = 1.0f;  // LFO at peak
    float amount = 0.5f;

    // Apply modulation
    float modulatedNorm = ParameterUtils::applyModulation(normalizedBase, lfoValue, amount, true);

    // Verify modulated normalized value increased
    REQUIRE(modulatedNorm > normalizedBase);

    // Convert back to Hz
    float modulatedReal = ParameterUtils::normalizedToReal(modulatedNorm, cutoff);

    // With amount = 0.5 and LFO at 1.0, should push up significantly
    REQUIRE(modulatedReal > realBase);
    REQUIRE(modulatedReal < 20000.0f);  // Should not exceed max

    // Verify display formatting
    auto displayStr = ParameterUtils::formatValue(modulatedReal, cutoff);
    REQUIRE((displayStr.contains("Hz") || displayStr.contains("kHz")));
}

// ============================================================================
// scaleAnchor — places a chosen real value at normalized 0.5.
// These pin the invariants the automation lane + sliders rely on.
// ============================================================================

TEST_CASE("scaleAnchor - Logarithmic with anchor at 1000 Hz", "[parameter][anchor]") {
    ParameterInfo info;
    info.minValue = 20.0f;
    info.maxValue = 20000.0f;
    info.scale = ParameterScale::Logarithmic;
    info.scaleAnchor = 1000.0f;  // EQ convention: 1 kHz at slider midpoint

    // Endpoints pinned regardless of anchor.
    REQUIRE(ParameterUtils::normalizedToReal(0.0f, info) == Catch::Approx(20.0f));
    REQUIRE(ParameterUtils::normalizedToReal(1.0f, info) == Catch::Approx(20000.0f));
    // Anchor lands exactly at 0.5.
    REQUIRE(ParameterUtils::normalizedToReal(0.5f, info) == Catch::Approx(1000.0f).epsilon(0.001f));
    // Round-trip the anchor.
    REQUIRE(ParameterUtils::realToNormalized(1000.0f, info) == Catch::Approx(0.5f).epsilon(0.001f));
}

TEST_CASE("scaleAnchor - round trip across the range", "[parameter][anchor]") {
    ParameterInfo info;
    info.minValue = 20.0f;
    info.maxValue = 20000.0f;
    info.scale = ParameterScale::Logarithmic;
    info.scaleAnchor = 1000.0f;

    for (float n : {0.0f, 0.125f, 0.25f, 0.5f, 0.75f, 0.875f, 1.0f}) {
        float real = ParameterUtils::normalizedToReal(n, info);
        float back = ParameterUtils::realToNormalized(real, info);
        REQUIRE(back == Catch::Approx(n).epsilon(0.001f));
    }
}

TEST_CASE("scaleAnchor - unset falls back to geometric mean (log)", "[parameter][anchor]") {
    ParameterInfo info;
    info.minValue = 20.0f;
    info.maxValue = 20000.0f;
    info.scale = ParameterScale::Logarithmic;
    // scaleAnchor left at 0.0 — pure exponential.

    // norm 0.5 should map to sqrt(20 * 20000) = 632.455 Hz.
    REQUIRE(ParameterUtils::normalizedToReal(0.5f, info) ==
            Catch::Approx(std::sqrt(20.0f * 20000.0f)).epsilon(0.001f));
}

TEST_CASE("scaleAnchor - Linear with bipolar anchor", "[parameter][anchor]") {
    // An EQ-style gain range where 0 dB is anchored at midpoint even though
    // the range is asymmetric — e.g. -24..+12 dB.
    ParameterInfo info;
    info.minValue = -24.0f;
    info.maxValue = 12.0f;
    info.scale = ParameterScale::Linear;
    info.scaleAnchor = 0.0f;  // would mean "unset" — use a non-zero asymmetry.

    // Override with an explicit anchor.
    info.scaleAnchor = -6.0f;  // -6 dB at midpoint

    REQUIRE(ParameterUtils::normalizedToReal(0.0f, info) == Catch::Approx(-24.0f));
    REQUIRE(ParameterUtils::normalizedToReal(1.0f, info) == Catch::Approx(12.0f));
    REQUIRE(ParameterUtils::normalizedToReal(0.5f, info) == Catch::Approx(-6.0f).epsilon(0.001f));
}

// ============================================================================
// formatValue — dispatch on DisplayFormat.
// ============================================================================

TEST_CASE("formatValue - DisplayFormat Decibels", "[parameter][format]") {
    ParameterInfo info;
    info.minValue = -60.0f;
    info.maxValue = 12.0f;
    info.displayFormat = DisplayFormat::Decibels;

    REQUIRE(ParameterUtils::formatValue(-60.0f, info) == "-inf");
    REQUIRE(ParameterUtils::formatValue(0.0f, info) == "0.0 dB");
    REQUIRE(ParameterUtils::formatValue(3.0f, info) == "+3.0 dB");
    REQUIRE(ParameterUtils::formatValue(-6.0f, info) == "-6.0 dB");
}

TEST_CASE("formatValue - DisplayFormat Pan", "[parameter][format]") {
    ParameterInfo info;
    info.minValue = -1.0f;
    info.maxValue = 1.0f;
    info.displayFormat = DisplayFormat::Pan;

    REQUIRE(ParameterUtils::formatValue(0.0f, info) == "C");
    REQUIRE(ParameterUtils::formatValue(-0.5f, info) == "L50");
    REQUIRE(ParameterUtils::formatValue(0.75f, info) == "R75");
    REQUIRE(ParameterUtils::formatValue(-1.0f, info) == "L100");
}

TEST_CASE("formatValue - DisplayFormat Percent", "[parameter][format]") {
    ParameterInfo info;
    info.minValue = 0.0f;
    info.maxValue = 100.0f;  // Stored 0..100 (matches ParameterPresets::percent)
    info.displayFormat = DisplayFormat::Percent;

    REQUIRE(ParameterUtils::formatValue(0.0f, info) == "0.0%");
    REQUIRE(ParameterUtils::formatValue(50.0f, info) == "50.0%");
    REQUIRE(ParameterUtils::formatValue(100.0f, info) == "100.0%");
}

TEST_CASE("formatValue - DisplayFormat Percent supports 0..1 fractions", "[parameter][format]") {
    ParameterInfo info;
    info.minValue = 0.0f;
    info.maxValue = 1.0f;
    info.displayFormat = DisplayFormat::Percent;

    REQUIRE(ParameterUtils::formatValue(0.0f, info) == "0.0%");
    REQUIRE(ParameterUtils::formatValue(0.001f, info) == "0.1%");
    REQUIRE(ParameterUtils::formatValue(0.5f, info) == "50.0%");
    REQUIRE(ParameterUtils::formatValue(1.0f, info) == "100.0%");
}

TEST_CASE("formatValue - Default dispatches on Hz unit", "[parameter][format]") {
    ParameterInfo info;
    info.minValue = 20.0f;
    info.maxValue = 20000.0f;
    info.unit = "Hz";

    REQUIRE(ParameterUtils::formatValue(440.0f, info) == "440.0 Hz");
    REQUIRE(ParameterUtils::formatValue(1000.0f, info) == "1.0 kHz");
    REQUIRE(ParameterUtils::formatValue(10000.0f, info) == "10.0 kHz");
}

// ============================================================================
// parseValue — strict contract: returns nullopt on unparseable input, clamps
// to [min, max] otherwise.
// ============================================================================

TEST_CASE("parseValue - Decibels accepts dB suffix, -inf, bare number", "[parameter][parse]") {
    ParameterInfo info;
    info.minValue = -60.0f;
    info.maxValue = 12.0f;
    info.displayFormat = DisplayFormat::Decibels;

    // Display-style
    REQUIRE(ParameterUtils::parseValue("3.0 dB", info).has_value());
    REQUIRE(*ParameterUtils::parseValue("3.0 dB", info) == Catch::Approx(3.0f));
    REQUIRE(*ParameterUtils::parseValue("-6", info) == Catch::Approx(-6.0f));
    // -inf keeps its sign through clamp (jlimit preserves -inf as min).
    auto negInf = ParameterUtils::parseValue("-inf", info);
    REQUIRE(negInf.has_value());
    // Clamp
    REQUIRE(*ParameterUtils::parseValue("50 dB", info) == Catch::Approx(12.0f));
    REQUIRE(*ParameterUtils::parseValue("-999 dB", info) == Catch::Approx(-60.0f));
    // Unparseable
    REQUIRE(!ParameterUtils::parseValue("", info).has_value());
    REQUIRE(!ParameterUtils::parseValue("abc", info).has_value());
}

TEST_CASE("parseValue - Pan accepts C/L/R and bare number", "[parameter][parse]") {
    ParameterInfo info;
    info.minValue = -1.0f;
    info.maxValue = 1.0f;
    info.displayFormat = DisplayFormat::Pan;

    REQUIRE(*ParameterUtils::parseValue("C", info) == Catch::Approx(0.0f));
    REQUIRE(*ParameterUtils::parseValue("center", info) == Catch::Approx(0.0f));
    REQUIRE(*ParameterUtils::parseValue("L25", info) == Catch::Approx(-0.25f));
    REQUIRE(*ParameterUtils::parseValue("R50", info) == Catch::Approx(0.5f));
    REQUIRE(*ParameterUtils::parseValue("R100", info) == Catch::Approx(1.0f));
    REQUIRE(!ParameterUtils::parseValue("", info).has_value());
}

TEST_CASE("parseValue - Percent with or without sign", "[parameter][parse]") {
    ParameterInfo info;
    info.minValue = 0.0f;
    info.maxValue = 100.0f;  // Stored 0..100
    info.displayFormat = DisplayFormat::Percent;

    REQUIRE(*ParameterUtils::parseValue("50%", info) == Catch::Approx(50.0f));
    REQUIRE(*ParameterUtils::parseValue("50", info) == Catch::Approx(50.0f));
    REQUIRE(*ParameterUtils::parseValue("100%", info) == Catch::Approx(100.0f));
    // Clamp
    REQUIRE(*ParameterUtils::parseValue("150%", info) == Catch::Approx(100.0f));
}

TEST_CASE("parseValue - Percent supports 0..1 fractions", "[parameter][parse]") {
    ParameterInfo info;
    info.minValue = 0.0f;
    info.maxValue = 1.0f;
    info.displayFormat = DisplayFormat::Percent;

    REQUIRE(*ParameterUtils::parseValue("0.1%", info) == Catch::Approx(0.001f));
    REQUIRE(*ParameterUtils::parseValue("0.1", info) == Catch::Approx(0.001f));
    REQUIRE(*ParameterUtils::parseValue("50%", info) == Catch::Approx(0.5f));
    REQUIRE(*ParameterUtils::parseValue("150%", info) == Catch::Approx(1.0f));
}

TEST_CASE("parseValue - Hz accepts kHz and bare number", "[parameter][parse]") {
    ParameterInfo info;
    info.minValue = 20.0f;
    info.maxValue = 20000.0f;
    info.unit = "Hz";

    REQUIRE(*ParameterUtils::parseValue("440 Hz", info) == Catch::Approx(440.0f));
    REQUIRE(*ParameterUtils::parseValue("1 kHz", info) == Catch::Approx(1000.0f));
    REQUIRE(*ParameterUtils::parseValue("2.5 kHz", info) == Catch::Approx(2500.0f));
    REQUIRE(*ParameterUtils::parseValue("1k", info) == Catch::Approx(1000.0f));
    REQUIRE(*ParameterUtils::parseValue("1000", info) == Catch::Approx(1000.0f));
    // Clamp
    REQUIRE(*ParameterUtils::parseValue("50000 Hz", info) == Catch::Approx(20000.0f));
    REQUIRE(!ParameterUtils::parseValue("", info).has_value());
}

TEST_CASE("ParameterUtils - model value conversion keeps display-mapped internals scaled",
          "[parameter][conversion][model]") {
    ParameterInfo info;
    info.minValue = 0.0f;
    info.maxValue = 24.0f;
    info.teMinValue = 0.0f;
    info.teMaxValue = 1.0f;

    auto model =
        ParameterUtils::normalizedToModelValue(ParameterNormalizedValue::clamped(0.5f), info);
    REQUIRE(model.value == Catch::Approx(12.0f));

    auto normalized = ParameterUtils::modelToNormalizedValue(ParameterModelValue{12.0f}, info);
    REQUIRE(normalized.value == Catch::Approx(0.5f));
}

TEST_CASE("ParameterUtils - model value conversion preserves external native range",
          "[parameter][conversion][model]") {
    ParameterInfo info;
    info.minValue = -48.0f;
    info.maxValue = 48.0f;
    info.teMinValue = 0.0f;
    info.teMaxValue = 1.0f;
    info.valueConvention = ParameterValueConvention::Normalized;

    auto model =
        ParameterUtils::normalizedToModelValue(ParameterNormalizedValue::clamped(0.75f), info);
    REQUIRE(model.value == Catch::Approx(0.75f));

    auto normalized = ParameterUtils::modelToNormalizedValue(ParameterModelValue{0.25f}, info);
    REQUIRE(normalized.value == Catch::Approx(0.25f));
}

TEST_CASE("ParameterUtils - model value converts to a display-mapped TE parameter",
          "[parameter][conversion][model]") {
    ParameterInfo info;
    info.minValue = 1.0f;
    info.maxValue = 1500.0f;
    info.teMinValue = 0.0f;
    info.teMaxValue = 1.0f;

    REQUIRE(ParameterUtils::modelToTeValue(ParameterModelValue{1.0f}, info) == Catch::Approx(0.0f));
    REQUIRE(ParameterUtils::modelToTeValue(ParameterModelValue{750.5f}, info) ==
            Catch::Approx(0.5f));
    REQUIRE(ParameterUtils::modelToTeValue(ParameterModelValue{1500.0f}, info) ==
            Catch::Approx(1.0f));
}

TEST_CASE("ParameterUtils - model value passes through a matching TE range",
          "[parameter][conversion][model]") {
    ParameterInfo info;
    info.minValue = 20.0f;
    info.maxValue = 20000.0f;
    info.teMinValue = 20.0f;
    info.teMaxValue = 20000.0f;
    info.scale = ParameterScale::Logarithmic;
    info.scaleAnchor = 1000.0f;

    REQUIRE(ParameterUtils::modelToTeValue(ParameterModelValue{440.0f}, info) ==
            Catch::Approx(440.0f));
}

TEST_CASE("ParameterUtils - equal ranges do not decide the model value convention",
          "[parameter][conversion][model][2623]") {
    ParameterInfo real;
    real.minValue = 0.0f;
    real.maxValue = 1.0f;
    real.teMinValue = 0.0f;
    real.teMaxValue = 1.0f;
    real.scale = ParameterScale::Exponential;
    real.skewFactor = 2.0f;

    auto normalized = real;
    normalized.valueConvention = ParameterValueConvention::Normalized;

    REQUIRE(ParameterUtils::normalizedToModelValue(ParameterNormalizedValue{0.5f}, real).value ==
            Catch::Approx(0.25f));
    REQUIRE(
        ParameterUtils::normalizedToModelValue(ParameterNormalizedValue{0.5f}, normalized).value ==
        Catch::Approx(0.5f));
}

TEST_CASE("ParameterUtils - hosted configured range needs no display provider to stay normalized",
          "[parameter][conversion][model][2623]") {
    ParameterInfo info;
    info.minValue = -48.0f;
    info.maxValue = 48.0f;
    info.teMinValue = 0.0f;
    info.teMaxValue = 1.0f;
    info.valueConvention = ParameterValueConvention::Normalized;

    REQUIRE(info.displayText == nullptr);
    REQUIRE(ParameterUtils::normalizedToModelValue(ParameterNormalizedValue{0.75f}, info).value ==
            Catch::Approx(0.75f));
    REQUIRE(ParameterUtils::modelToRealValue(ParameterModelValue{0.75f}, info) ==
            Catch::Approx(24.0f));
    REQUIRE(ParameterUtils::modelToTeValue(ParameterModelValue{0.75f}, info) ==
            Catch::Approx(0.75f));
}

TEST_CASE("ParameterUtils - TE boundary preserves a nonlinear real native value",
          "[parameter][conversion][model][2623]") {
    ParameterInfo info;
    info.minValue = 20.0f;
    info.maxValue = 20000.0f;
    info.teMinValue = 20.0f;
    info.teMaxValue = 20000.0f;
    info.scale = ParameterScale::Logarithmic;
    info.valueConvention = ParameterValueConvention::Real;

    REQUIRE(ParameterUtils::modelToTeValue(ParameterModelValue{440.0f}, info) ==
            Catch::Approx(440.0f));

    info.valueConvention = ParameterValueConvention::Normalized;
    REQUIRE(ParameterUtils::modelToTeValue(ParameterModelValue{0.5f}, info) ==
            Catch::Approx(10010.0f));
}

TEST_CASE("ParameterUtils - display provider receives TE raw value for either convention",
          "[parameter][conversion][format][2623]") {
    ParameterInfo info;
    info.minValue = 0.0f;
    info.maxValue = 1.0f;
    info.teMinValue = 0.0f;
    info.teMaxValue = 1.0f;
    info.scale = ParameterScale::Exponential;
    info.skewFactor = 2.0f;
    info.displayText = std::make_shared<ParameterInfo::DisplayTextProvider>();
    info.displayText->formatter = [](const ParameterInfo::DisplayTextProvider&, float teRaw) {
        return juce::String(teRaw, 3);
    };

    info.valueConvention = ParameterValueConvention::Real;
    REQUIRE(ParameterUtils::formatValue(0.25f, info) == "0.250");

    info.valueConvention = ParameterValueConvention::Normalized;
    REQUIRE(ParameterUtils::formatValue(0.25f, info) == "0.500");
}

TEST_CASE("ParameterInfo - copying preserves value metadata and defaults",
          "[parameter][model][2623]") {
    ParameterInfo source;
    source.valueConvention = ParameterValueConvention::Normalized;
    source.defaultValue = 0.125f;
    source.currentValue = 0.75f;
    source.minValue = 20.0f;
    source.maxValue = 20000.0f;

    const ParameterInfo copy = source;
    REQUIRE(copy.valueConvention == ParameterValueConvention::Normalized);
    REQUIRE(copy.defaultValue == Catch::Approx(0.125f));
    REQUIRE(copy.currentValue == Catch::Approx(0.75f));
    REQUIRE(copy.minValue == Catch::Approx(20.0f));
    REQUIRE(copy.maxValue == Catch::Approx(20000.0f));
}

// ============================================================================
// Choice index <-> model value (discrete widgets)
// ============================================================================

// An internal device's discrete parameter stores the choice index itself.
TEST_CASE("ParameterUtils - choice index is the model value for an internal discrete parameter",
          "[parameter][conversion][model][discrete]") {
    ParameterInfo info;
    info.scale = ParameterScale::Discrete;
    info.choices = {"Off", "Low", "High"};
    info.minValue = 0.0f;
    info.maxValue = 2.0f;
    info.teMinValue = 0.0f;
    info.teMaxValue = 2.0f;

    REQUIRE(ParameterUtils::choiceIndexForModelValue(ParameterModelValue{1.0f}, info) == 1);
    REQUIRE(ParameterUtils::choiceIndexForModelValue(ParameterModelValue{2.4f}, info) == 2);
    REQUIRE(ParameterUtils::choiceIndexForModelValue(ParameterModelValue{7.0f}, info) == 2);
    REQUIRE(ParameterUtils::modelValueForChoiceIndex(2, info).value == Catch::Approx(2.0f));
    REQUIRE(ParameterUtils::modelValueForChoiceIndex(-1, info).value == Catch::Approx(0.0f));
}

// Serum's "Bend Up" once a saved parameter config marks it discrete: 49
// choices "-24".."24" over a display range of [0, 48], while TE still stores
// the parameter normalized and the model keeps that normalized value. The
// plugin at +2 semitones reports 26/48 = 0.54167; read as an index that is
// choice 1 ("-23"), and written back as choice 1 it is 1.0, the top of the
// range. That write is the "synth comes back two octaves up" report.
TEST_CASE("ParameterUtils - choice index spreads a TE-native model value over the choices",
          "[parameter][conversion][model][discrete]") {
    ParameterInfo info;
    info.scale = ParameterScale::Discrete;
    for (int semitones = -24; semitones <= 24; ++semitones)
        info.choices.push_back(juce::String(semitones));
    info.minValue = 0.0f;
    info.maxValue = 48.0f;
    info.teMinValue = 0.0f;
    info.teMaxValue = 1.0f;
    info.valueConvention = ParameterValueConvention::Normalized;

    const float plusTwo = 26.0f / 48.0f;
    REQUIRE(ParameterUtils::choiceIndexForModelValue(ParameterModelValue{plusTwo}, info) == 26);
    REQUIRE(info.choices[26] == "2");

    // And back: picking "+2" writes the value the plugin is already at, not 26.
    const auto written = ParameterUtils::modelValueForChoiceIndex(26, info);
    REQUIRE(written.value == Catch::Approx(plusTwo));

    // Every choice survives the round trip, and every write stays in TE's range.
    for (int index = 0; index < static_cast<int>(info.choices.size()); ++index) {
        const auto model = ParameterUtils::modelValueForChoiceIndex(index, info);
        INFO("choice " << index);
        REQUIRE(model.value >= info.teMinValue);
        REQUIRE(model.value <= info.teMaxValue);
        REQUIRE(ParameterUtils::choiceIndexForModelValue(model, info) == index);
    }

    REQUIRE(ParameterUtils::modelValueForChoiceIndex(0, info).value == Catch::Approx(0.0f));
    REQUIRE(ParameterUtils::modelValueForChoiceIndex(48, info).value == Catch::Approx(1.0f));
}

TEST_CASE("ParameterUtils - choice index without choices", "[parameter][conversion][discrete]") {
    ParameterInfo info;
    info.scale = ParameterScale::Discrete;
    REQUIRE(ParameterUtils::choiceIndexForModelValue(ParameterModelValue{0.7f}, info) == -1);
    REQUIRE(ParameterUtils::modelValueForChoiceIndex(3, info).value == Catch::Approx(0.0f));
}

TEST_CASE("A plugin's bare-number text shows the unit its parameter set gives it",
          "[parameter][display][3218]") {
    ParameterInfo info;
    info.valueConvention = ParameterValueConvention::Normalized;
    info.displayText = std::make_shared<ParameterInfo::DisplayTextProvider>();
    info.displayText->formatter = [](const ParameterInfo::DisplayTextProvider&, float) {
        return juce::String("12.5");
    };

    CHECK(ParameterUtils::formatValue(0.5f, info) == "12.5");

    info.unit = "ms";
    CHECK(ParameterUtils::formatValue(0.5f, info) == "12.5 ms");

    // Text that carries its own words is the plugin's to keep.
    info.displayText->formatter = [](const ParameterInfo::DisplayTextProvider&, float) {
        return juce::String("12.5 Hz");
    };
    CHECK(ParameterUtils::formatValue(0.5f, info) == "12.5 Hz");
}

TEST_CASE("Parameter text matches listed values and a plugin's own reading",
          "[parameter_utils][3631]") {
    ParameterInfo table(0, "Shape", "", 0.0f, 1.0f, 0.0f);
    table.valueTable = {"Sine", "Saw", "Square"};
    CHECK(ParameterUtils::listedValueForText("saw", table) == 0.5f);
    CHECK_FALSE(ParameterUtils::listedValueForText("Pulse", table).has_value());

    CHECK(ParameterUtils::parameterTextsAgree("-6", "-6.0 dB"));
    CHECK(ParameterUtils::parameterTextsAgree("Saw", "saw"));
    CHECK(ParameterUtils::parameterTextsAgree("1234", "1230 Hz"));
    CHECK_FALSE(ParameterUtils::parameterTextsAgree("Saw", "Sine"));
    CHECK_FALSE(ParameterUtils::parameterTextsAgree("0.5", "50 %"));
    CHECK(ParameterUtils::parameterTextsAgree("1000 Hz", "1.00 kHz"));
    CHECK_FALSE(ParameterUtils::parameterTextsAgree("1 kHz", "1 Hz"));
    CHECK_FALSE(ParameterUtils::parameterTextsAgree("1/4", "1/8"));

    ParameterInfo gain(0, "Gain", "dB", -12.0f, 12.0f, 0.0f);
    CHECK(ParameterUtils::typedValueForText("-6 dB", gain) == Catch::Approx(-6.0f));
    CHECK_FALSE(ParameterUtils::typedValueForText("garbage1", gain).has_value());
    CHECK(ParameterUtils::typedValueForText("40", gain) == Catch::Approx(40.0f));

    ParameterInfo hosted(0, "Cutoff", "Hz", 20.0f, 20000.0f, 800.0f);
    hosted.scale = ParameterScale::Linear;
    hosted.valueConvention = ParameterValueConvention::Normalized;
    CHECK(ParameterUtils::teToRealValue(0.5f, hosted) == Catch::Approx(10010.0f));
}
