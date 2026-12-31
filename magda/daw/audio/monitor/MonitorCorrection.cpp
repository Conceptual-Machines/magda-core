// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MonitorCorrection.hpp"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <optional>

namespace magda::daw::audio::monitor {

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;

/// Zero crossings each side of the resampling kernel, and the table's steps between two.
constexpr int kSincHalfWidth = 32;
constexpr int kSincSteps = 512;

/// The band loudness is matched over, and how finely responses are scanned.
constexpr double kLowestHz = 20.0;
constexpr double kHighestHz = 20000.0;
constexpr int kScanPoints = 2048;

double besselI0(double x) {
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 40; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

/// A Kaiser-windowed sinc, sampled from its centre outwards.
const std::vector<double>& sincTable() {
    static const std::vector<double> table = [] {
        constexpr double beta = 9.0;
        constexpr int size = kSincHalfWidth * kSincSteps;
        std::vector<double> values(static_cast<std::size_t>(size) + 2, 0.0);
        for (int i = 0; i <= size; ++i) {
            const double x = static_cast<double>(i) / kSincSteps;
            const double edge = x / kSincHalfWidth;
            const double window =
                besselI0(beta * std::sqrt(std::max(0.0, 1.0 - (edge * edge)))) / besselI0(beta);
            const double sinc =
                i == 0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
            values[static_cast<std::size_t>(i)] = sinc * window;
        }
        return values;
    }();
    return table;
}

double windowedSinc(double x) {
    const double position = std::abs(x) * kSincSteps;
    const auto index = static_cast<std::size_t>(position);
    const auto& table = sincTable();
    if (index + 1 >= table.size())
        return 0.0;
    const double fraction = position - static_cast<double>(index);
    return table[index] + (fraction * (table[index + 1] - table[index]));
}

/// Output samples the kernel reaches before a tap.
int resamplingPreRoll(double fromRate, double toRate) {
    return static_cast<int>(std::ceil(kSincHalfWidth * std::max(1.0, toRate / fromRate)));
}

int peakIndex(const std::vector<float>& taps) {
    const auto peak =
        std::ranges::max_element(taps, {}, [](float value) { return std::abs(value); });
    return static_cast<int>(std::distance(taps.begin(), peak));
}

/** @brief The magnitude response of a set of taps, read between the bins of one transform. */
class TapSpectrum {
  public:
    TapSpectrum(std::span<const float> taps, double sampleRate) {
        const int order = std::max(
            12,
            static_cast<int>(std::ceil(std::log2(2.0 * std::max<std::size_t>(1, taps.size())))));
        const auto size = std::size_t{1} << order;
        std::vector<float> data(size * 2, 0.0f);
        std::ranges::copy(taps, data.begin());
        juce::dsp::FFT(order).performFrequencyOnlyForwardTransform(data.data(), true);
        data.resize((size / 2) + 1);
        bins_ = std::move(data);
        binsPerHz_ = static_cast<double>(size) / sampleRate;
    }

    double at(double frequency) const {
        const double position =
            std::clamp(frequency * binsPerHz_, 0.0, static_cast<double>(bins_.size() - 1));
        const auto index = std::min(static_cast<std::size_t>(position), bins_.size() - 2);
        const double fraction = position - static_cast<double>(index);
        return bins_[index] + (fraction * (bins_[index + 1] - bins_[index]));
    }

    double peak() const {
        return *std::ranges::max_element(bins_);
    }

  private:
    std::vector<float> bins_;
    double binsPerHz_ = 1.0;
};

double sectionsMagnitude(const std::vector<Biquad>& sections, double frequency, double sampleRate) {
    double magnitude = 1.0;
    for (const auto& section : sections)
        magnitude *= section.magnitude(kTwoPi * frequency / sampleRate);
    return magnitude;
}

/// ITU-R BS.1770's weighting, whose coefficients are given at 48 kHz.
double loudnessWeight(double frequency) {
    static constexpr Biquad shelf{1.53512485958697, -2.69169618940638, 1.19839281085285,
                                  -1.69065929318241, 0.73248077421585};
    static constexpr Biquad highPass{1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621};
    const double radians = kTwoPi * frequency / 48000.0;
    return shelf.magnitude(radians) * highPass.magnitude(radians);
}

double scanFrequency(int point, double top) {
    return kLowestHz * std::pow(top / kLowestHz, point / static_cast<double>(kScanPoints - 1));
}

struct Loudness {
    double peak = 0.0;   ///< Highest magnitude at any frequency.
    double power = 0.0;  ///< Weighted mean power over pink noise.
};

Loudness measure(const PreparedCorrection::Speaker& speaker, std::span<const double> centres,
                 double sampleRate) {
    const double nyquist = sampleRate * 0.5;
    const std::optional<TapSpectrum> spectrum =
        speaker.taps.empty() ? std::nullopt
                             : std::optional<TapSpectrum>(std::in_place, speaker.taps, sampleRate);
    const auto magnitudeAt = [&](double frequency) {
        return (spectrum ? spectrum->at(frequency) : 1.0) *
               sectionsMagnitude(speaker.sections, frequency, sampleRate);
    };

    Loudness result;
    double weights = 0.0;
    const double top = std::min(kHighestHz, nyquist * 0.98);
    // Evenly spaced octaves are evenly weighted in pink noise.
    for (int point = 0; point < kScanPoints; ++point) {
        const double frequency = scanFrequency(point, top);
        const double magnitude = magnitudeAt(frequency);
        const double weight = std::pow(loudnessWeight(frequency), 2.0);
        result.peak = std::max(result.peak, magnitude);
        result.power += weight * magnitude * magnitude;
        weights += weight;
    }
    result.power /= weights;

    for (const double centre : centres)
        if (centre < nyquist)
            result.peak = std::max(result.peak, magnitudeAt(centre));
    for (const double edge : {0.0, 5.0, 10.0, nyquist * 0.999})
        result.peak = std::max(result.peak, magnitudeAt(edge));
    if (spectrum && speaker.sections.empty())
        result.peak = std::max(result.peak, spectrum->peak());
    return result;
}

}  // namespace

double Biquad::magnitude(double radiansPerSample) const {
    const auto z = std::polar(1.0, -radiansPerSample);
    return std::abs((b0 + (z * (b1 + (z * b2)))) / (1.0 + (z * (a1 + (z * a2)))));
}

// Robert Bristow-Johnson's Audio EQ Cookbook.
Biquad biquadFor(const Band& band, double sampleRate) {
    if (band.frequency <= 0.0 || band.frequency >= sampleRate * 0.5)
        return {};

    const double w = kTwoPi * band.frequency / sampleRate;
    const double cosine = std::cos(w);
    const double alpha = std::sin(w) / (2.0 * band.q);
    const double amp = std::pow(10.0, band.gainDb / 40.0);
    const double shelfSlope = 2.0 * std::sqrt(amp) * alpha;
    const double tangent = std::tan(w * 0.5);

    const auto normalised = [](double b0, double b1, double b2, double a0, double a1, double a2) {
        return Biquad{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
    };

    switch (band.type) {
        case BandType::Peak:
            return normalised(1.0 + (alpha * amp), -2.0 * cosine, 1.0 - (alpha * amp),
                              1.0 + (alpha / amp), -2.0 * cosine, 1.0 - (alpha / amp));
        case BandType::LowPass:
            return normalised((1.0 - cosine) * 0.5, 1.0 - cosine, (1.0 - cosine) * 0.5, 1.0 + alpha,
                              -2.0 * cosine, 1.0 - alpha);
        case BandType::HighPass:
            return normalised((1.0 + cosine) * 0.5, -(1.0 + cosine), (1.0 + cosine) * 0.5,
                              1.0 + alpha, -2.0 * cosine, 1.0 - alpha);
        case BandType::LowPassFirstOrder:
            return normalised(tangent, tangent, 0.0, 1.0 + tangent, tangent - 1.0, 0.0);
        case BandType::HighPassFirstOrder:
            return normalised(1.0, -1.0, 0.0, 1.0 + tangent, tangent - 1.0, 0.0);
        case BandType::LowShelf:
            return normalised(amp * ((amp + 1.0) - ((amp - 1.0) * cosine) + shelfSlope),
                              2.0 * amp * ((amp - 1.0) - ((amp + 1.0) * cosine)),
                              amp * ((amp + 1.0) - ((amp - 1.0) * cosine) - shelfSlope),
                              (amp + 1.0) + ((amp - 1.0) * cosine) + shelfSlope,
                              -2.0 * ((amp - 1.0) + ((amp + 1.0) * cosine)),
                              (amp + 1.0) + ((amp - 1.0) * cosine) - shelfSlope);
        case BandType::HighShelf:
            return normalised(amp * ((amp + 1.0) + ((amp - 1.0) * cosine) + shelfSlope),
                              -2.0 * amp * ((amp - 1.0) + ((amp + 1.0) * cosine)),
                              amp * ((amp + 1.0) + ((amp - 1.0) * cosine) - shelfSlope),
                              (amp + 1.0) - ((amp - 1.0) * cosine) + shelfSlope,
                              2.0 * ((amp - 1.0) - ((amp + 1.0) * cosine)),
                              (amp + 1.0) - ((amp - 1.0) * cosine) - shelfSlope);
        case BandType::Notch:
            return normalised(1.0, -2.0 * cosine, 1.0, 1.0 + alpha, -2.0 * cosine, 1.0 - alpha);
        case BandType::AllPass:
            return normalised(1.0 - alpha, -2.0 * cosine, 1.0 + alpha, 1.0 + alpha, -2.0 * cosine,
                              1.0 - alpha);
    }
    return {};
}

std::vector<float> resampleTaps(std::span<const float> taps, double fromRate, double toRate,
                                int preRoll) {
    const double ratio = toRate / fromRate;
    // The kernel's cutoff is the lower of the two Nyquists, and 1/ratio keeps the DC gain.
    const double cutoff = std::min(1.0, ratio);
    const double scale = cutoff / ratio;
    const double reach = kSincHalfWidth / cutoff;
    const int tail = resamplingPreRoll(fromRate, toRate);
    const auto length =
        preRoll + static_cast<int>(std::ceil(static_cast<double>(taps.size()) * ratio)) + tail;

    std::vector<float> result(static_cast<std::size_t>(length), 0.0f);
    for (int n = 0; n < length; ++n) {
        const double centre = (n - preRoll) / ratio;
        const auto first = std::max(0, static_cast<int>(std::ceil(centre - reach)));
        const auto last = std::min(static_cast<int>(taps.size()) - 1,
                                   static_cast<int>(std::floor(centre + reach)));
        double sum = 0.0;
        for (int k = first; k <= last; ++k)
            sum += taps[static_cast<std::size_t>(k)] * windowedSinc((centre - k) * cutoff);
        result[static_cast<std::size_t>(n)] = static_cast<float>(sum * scale);
    }
    return result;
}

PreparedCorrection prepareCorrection(const Correction& correction, double sampleRate) {
    PreparedCorrection prepared;
    if (correction.isEmpty() || sampleRate <= 0.0)
        return prepared;

    // One pre-roll for both speakers, so the delay between them is the designed one.
    int preRoll = 0;
    for (const auto& speaker : correction.speakers)
        if (speaker.hasTaps() && !juce::approximatelyEqual(speaker.tapRate, sampleRate))
            preRoll = std::max(preRoll, resamplingPreRoll(speaker.tapRate, sampleRate));

    int latency = std::numeric_limits<int>::max();
    for (std::size_t i = 0; i < kSpeakers; ++i) {
        const auto& from = correction.speakers[i];
        auto& to = prepared.speakers[i];
        if (!from.hasTaps()) {
            for (const auto& band : from.bands)
                to.sections.push_back(biquadFor(band, sampleRate));
            continue;
        }
        if (juce::approximatelyEqual(from.tapRate, sampleRate)) {
            to.taps.assign(static_cast<std::size_t>(preRoll), 0.0f);
            to.taps.insert(to.taps.end(), from.taps.begin(), from.taps.end());
        } else {
            to.taps = resampleTaps(from.taps, from.tapRate, sampleRate, preRoll);
        }
        latency = std::min(latency, peakIndex(to.taps));
    }

    if (latency != std::numeric_limits<int>::max()) {
        prepared.latencySamples = latency;
        // A speaker with no impulse response is delayed to meet the one that has.
        for (auto& speaker : prepared.speakers)
            if (speaker.taps.empty()) {
                speaker.taps.assign(static_cast<std::size_t>(latency) + 1, 0.0f);
                speaker.taps.back() = 1.0f;
            }
    }

    double peak = 0.0;
    double power = 0.0;
    for (std::size_t i = 0; i < kSpeakers; ++i) {
        std::vector<double> centres;
        for (const auto& band : correction.speakers[i].bands)
            centres.push_back(band.frequency);
        const auto loudness = measure(prepared.speakers[i], centres, sampleRate);
        peak = std::max(peak, loudness.peak);
        power += loudness.power / static_cast<double>(kSpeakers);
    }
    const double trim = peak > 1.0 ? 1.0 / peak : 1.0;
    prepared.trim = static_cast<float>(trim);
    prepared.bypassGain = static_cast<float>(trim * std::sqrt(power));
    return prepared;
}

std::vector<float> responseDb(const SpeakerCorrection& speaker,
                              std::span<const float> frequencies) {
    // High enough that the bands' curves are not bent by Nyquist within the audible range.
    constexpr double kBandDisplayRate = 192000.0;

    std::optional<TapSpectrum> spectrum;
    if (speaker.hasTaps())
        spectrum.emplace(speaker.taps, speaker.tapRate);
    std::vector<Biquad> sections;
    if (!spectrum)
        for (const auto& band : speaker.bands)
            sections.push_back(biquadFor(band, kBandDisplayRate));

    std::vector<float> result;
    result.reserve(frequencies.size());
    for (const float frequency : frequencies) {
        const double magnitude = spectrum
                                     ? spectrum->at(frequency)
                                     : sectionsMagnitude(sections, frequency, kBandDisplayRate);
        result.push_back(static_cast<float>(20.0 * std::log10(std::max(magnitude, 1.0e-6))));
    }
    return result;
}

}  // namespace magda::daw::audio::monitor
