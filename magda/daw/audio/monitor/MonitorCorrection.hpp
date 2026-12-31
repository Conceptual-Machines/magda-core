// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <cstddef>
#include <span>
#include <vector>

/**
 * @file MonitorCorrection.hpp
 * @brief A correction for a pair of monitors, and what it becomes at a sample rate (#3831).
 */

namespace magda::daw::audio::monitor {

enum class BandType {
    Peak,
    LowPass,
    HighPass,
    LowPassFirstOrder,
    HighPassFirstOrder,
    LowShelf,
    HighShelf,
    Notch,
    AllPass,
};

/** @brief One EQ band. A shelf's frequency is the middle of its slope. */
struct Band {
    BandType type = BandType::Peak;
    double frequency = 1000.0;
    double gainDb = 0.0;
    double q = 0.7071067811865476;

    bool operator==(const Band&) const = default;
};

/** @brief One speaker's correction: an impulse response, EQ bands, or nothing at all. */
struct SpeakerCorrection {
    juce::String source;  ///< The file it came from, for display.
    std::vector<Band> bands;
    std::vector<float> taps;
    double tapRate = 0.0;

    bool hasTaps() const {
        return !taps.empty() && tapRate > 0.0;
    }
    bool isEmpty() const {
        return bands.empty() && !hasTaps();
    }
    bool operator==(const SpeakerCorrection&) const = default;
};

inline constexpr std::size_t kSpeakers = 2;

/** @brief Both speakers' corrections, left first. */
struct Correction {
    std::array<SpeakerCorrection, kSpeakers> speakers;

    bool isEmpty() const {
        return speakers[0].isEmpty() && speakers[1].isEmpty();
    }
    bool operator==(const Correction&) const = default;
};

/** @brief Second-order section coefficients, normalised so a0 is one. */
struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;

    double magnitude(double radiansPerSample) const;
};

/** @brief @p band as a section at @p sampleRate. One at or above Nyquist passes through. */
Biquad biquadFor(const Band& band, double sampleRate);

/** @brief A correction worked out for one sample rate, ready for a processor to run. */
struct PreparedCorrection {
    struct Speaker {
        std::vector<float> taps;  ///< Empty when no speaker has an impulse response.
        std::vector<Biquad> sections;
    };
    std::array<Speaker, kSpeakers> speakers;
    int latencySamples = 0;
    float trim = 1.0f;        ///< Keeps the loudest frequency of either speaker at or below unity.
    float bypassGain = 1.0f;  ///< The gain that makes the uncorrected signal as loud.

    bool usesConvolution() const {
        return !speakers[0].taps.empty();
    }
};

PreparedCorrection prepareCorrection(const Correction& correction, double sampleRate);

/** @brief @p speaker's designed response in dB at each of @p frequencies, before any trim. */
std::vector<float> responseDb(const SpeakerCorrection& speaker, std::span<const float> frequencies);

/**
 * @brief @p taps at another rate, keeping their frequency response.
 *
 * @p preRoll output samples come before the first tap, room for the interpolation's own onset.
 */
std::vector<float> resampleTaps(std::span<const float> taps, double fromRate, double toRate,
                                int preRoll);

}  // namespace magda::daw::audio::monitor
