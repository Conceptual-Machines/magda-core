// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PhaseAlignment.hpp"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <complex>

namespace magda::audio {
namespace {

constexpr int kBlock = 1 << 15;

double energyOf(const std::vector<float>& signal) {
    double sum = 0.0;
    for (const float x : signal)
        sum += static_cast<double>(x) * x;
    return sum;
}

/// The correlation at one whole lag, summed directly; the FFT's scale differs per backend.
double correlationAt(const std::vector<float>& reference, const std::vector<float>& other,
                     int lag) {
    const auto size = static_cast<int>(reference.size());
    double sum = 0.0;
    for (int n = std::max(0, -lag); n < size && n + lag < size; ++n)
        sum += static_cast<double>(reference[static_cast<std::size_t>(n)]) *
               other[static_cast<std::size_t>(n + lag)];
    return sum;
}

}  // namespace

PhaseAlignment findPhaseAlignment(const std::vector<float>& reference,
                                  const std::vector<float>& other, int maxLagSamples) {
    PhaseAlignment result;
    const auto size = static_cast<int>(std::min(reference.size(), other.size()));
    const int maxLag = std::clamp(maxLagSamples, 1, std::max(1, size - 1));
    const double referenceEnergy = energyOf(reference);
    const double otherEnergy = energyOf(other);
    if (size < 2 || referenceEnergy < 1.0e-12 || otherEnergy < 1.0e-12)
        return result;

    int order = 1;
    while ((1 << order) < kBlock + 2 * maxLag)
        ++order;
    const int fftSize = 1 << order;
    juce::dsp::FFT fft(order);
    std::vector<float> x(2 * static_cast<std::size_t>(fftSize));
    std::vector<float> y(2 * static_cast<std::size_t>(fftSize));
    std::vector<std::complex<double>> sum(static_cast<std::size_t>(fftSize));

    // Each block of the reference against the other from maxLag before it to maxLag after it.
    for (int start = 0; start < size; start += kBlock) {
        std::ranges::fill(x, 0.0f);
        std::ranges::fill(y, 0.0f);
        for (int n = 0; n < kBlock && start + n < size; ++n)
            x[static_cast<std::size_t>(n)] = reference[static_cast<std::size_t>(start + n)];
        for (int j = 0; j < kBlock + 2 * maxLag; ++j)
            if (const int at = start - maxLag + j; at >= 0 && at < size)
                y[static_cast<std::size_t>(j)] = other[static_cast<std::size_t>(at)];
        fft.performRealOnlyForwardTransform(x.data());
        fft.performRealOnlyForwardTransform(y.data());
        for (int bin = 0; bin < fftSize; ++bin) {
            const auto b = static_cast<std::size_t>(bin);
            const std::complex<double> a(x[2 * b], x[2 * b + 1]);
            const std::complex<double> c(y[2 * b], y[2 * b + 1]);
            sum[b] += std::conj(a) * c;
        }
    }
    for (std::size_t b = 0; b < sum.size(); ++b) {
        x[2 * b] = static_cast<float>(sum[b].real());
        x[2 * b + 1] = static_cast<float>(sum[b].imag());
    }
    fft.performRealOnlyInverseTransform(x.data());

    // x[m] is the correlation at lag m - maxLag.
    const auto magnitude = [&](int m) { return std::abs(x[static_cast<std::size_t>(m)]); };
    const int lags = 2 * maxLag + 1;
    int peak = 0;
    for (int m = 1; m < lags; ++m)
        if (magnitude(m) > magnitude(peak))
            peak = m;
    float second = 0.0f;
    for (int m = 0; m < lags; ++m) {
        if (m == peak)
            continue;
        const bool risesFromLeft = m == 0 || magnitude(m) >= magnitude(m - 1);
        const bool fallsToRight = m == lags - 1 || magnitude(m) >= magnitude(m + 1);
        if (risesFromLeft && fallsToRight && std::abs(m - peak) > 1)
            second = std::max(second, magnitude(m));
    }

    double fraction = 0.0;
    if (peak > 0 && peak < lags - 1) {
        const double left = magnitude(peak - 1);
        const double centre = magnitude(peak);
        const double right = magnitude(peak + 1);
        const double curve = left - 2.0 * centre + right;
        if (curve < 0.0)
            fraction = std::clamp(0.5 * (left - right) / curve, -0.5, 0.5);
        result.confidence = 1.0 - static_cast<double>(second) / centre;
    }
    const int lag = peak - maxLag;
    const double at = correlationAt(reference, other, lag);
    result.offsetSamples = lag + fraction;
    result.inverted = at < 0.0;
    result.correlation = std::clamp(at / std::sqrt(referenceEnergy * otherEnergy), -1.0, 1.0);
    result.valid = true;
    return result;
}

}  // namespace magda::audio
