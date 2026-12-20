// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PitchTracker.hpp"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <optional>

namespace magda::audio {
namespace {

/// Fundamentals stay under 1.5 kHz, so 16 kHz keeps long takes cheap.
constexpr double kTrackingRate = 16000.0;
/// About -50 dBFS RMS: too quiet to pitch.
constexpr double kSilentRms = 0.003;
/// YIN's absolute threshold on the cumulative mean normalised difference.
constexpr double kYinThreshold = 0.15;
constexpr double kNewNoteSemitones = 0.7;
constexpr int kGapFrames = 3;

/// Low-passed by a 63-tap windowed sinc, then taken at @p target's spacing.
std::vector<float> resample(const std::vector<float>& in, double rate, double target) {
    if (rate <= target * 1.01)
        return in;
    constexpr int taps = 63;
    const double cutoff = 0.45 * target / rate;
    std::vector<double> kernel(taps);
    for (int i = 0; i < taps; ++i) {
        const double x = i - (taps - 1) / 2.0;
        const double sinc =
            x == 0.0 ? 2.0 * cutoff
                     : std::sin(2.0 * std::numbers::pi * cutoff * x) / (std::numbers::pi * x);
        kernel[static_cast<std::size_t>(i)] =
            sinc * (0.54 - 0.46 * std::cos(2.0 * std::numbers::pi * i / (taps - 1)));
    }
    const double sum = std::accumulate(kernel.begin(), kernel.end(), 0.0);
    for (auto& k : kernel)
        k /= sum;
    const double step = rate / target;
    std::vector<float> out(static_cast<std::size_t>(static_cast<double>(in.size()) / step));
    const auto length = static_cast<long long>(in.size());
    for (std::size_t o = 0; o < out.size(); ++o) {
        const auto base = static_cast<long long>(static_cast<double>(o) * step);
        double acc = 0.0;
        for (int i = 0; i < taps; ++i)
            if (const auto at = base + i - (taps - 1) / 2; at >= 0 && at < length)
                acc += kernel[static_cast<std::size_t>(i)] * in[static_cast<std::size_t>(at)];
        out[o] = static_cast<float>(acc);
    }
    return out;
}

double median(std::vector<double> values) {
    if (values.empty())
        return 0.0;
    std::ranges::nth_element(values, values.begin() + static_cast<long>(values.size() / 2));
    return values[values.size() / 2];
}

/**
 * The period near @p lag (in samples of @p x), at the file's own rate: the raw difference
 * function's minimum, interpolated. Interpolating YIN's normalised curve at 16 kHz read high
 * notes sharp, +2.5 cents at 880 Hz and +6 at 1320 Hz (#3761).
 */
std::optional<double> refinePeriod(const std::vector<float>& x, std::size_t start, int length,
                                   double lag) {
    const int first = static_cast<int>(std::floor(lag)) - 2;
    const int last = static_cast<int>(std::ceil(lag)) + 2;
    if (first < 2 || start + static_cast<std::size_t>(length + last) > x.size())
        return std::nullopt;
    std::vector<double> difference(static_cast<std::size_t>(last - first + 1));
    for (int tau = first; tau <= last; ++tau) {
        double sum = 0.0;
        for (int j = 0; j < length; ++j) {
            const double delta = x[start + static_cast<std::size_t>(j)] -
                                 x[start + static_cast<std::size_t>(j + tau)];
            sum += delta * delta;
        }
        difference[static_cast<std::size_t>(tau - first)] = sum;
    }
    const auto lowest = std::ranges::min_element(difference) - difference.begin();
    if (lowest == 0 || lowest + 1 == static_cast<long>(difference.size()))
        return std::nullopt;
    const auto i = static_cast<std::size_t>(lowest);
    const double denominator = difference[i - 1] - 2.0 * difference[i] + difference[i + 1];
    const double shift =
        denominator > 1e-12 ? 0.5 * (difference[i - 1] - difference[i + 1]) / denominator : 0.0;
    return first + static_cast<double>(lowest) + std::clamp(shift, -0.5, 0.5);
}

int fftOrderFor(int size) {
    int order = 0;
    while ((1 << order) < size)
        ++order;
    return order;
}

}  // namespace

std::string noteName(int midi) {
    static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int octave = static_cast<int>(std::floor(midi / 12.0)) - 1;
    return std::string(names[((midi % 12) + 12) % 12]) + std::to_string(octave);
}

std::vector<PitchFrame> trackPitch(const std::vector<float>& input, double sampleRate, double minHz,
                                   double maxHz) {
    std::vector<PitchFrame> frames;
    if (sampleRate <= 0.0 || minHz <= 0.0 || maxHz <= minHz)
        return frames;
    const double rate = std::min(sampleRate, kTrackingRate);
    const auto mono = resample(input, sampleRate, rate);
    const int maxLag = static_cast<int>(std::ceil(rate / std::max(20.0, minHz)));
    const int minLag = std::max(2, static_cast<int>(std::floor(rate / maxHz)));
    const int half = maxLag + 2;  // YIN's summation length
    const int window = 2 * half;
    const auto hop = static_cast<std::size_t>(std::max(1, static_cast<int>(rate * 0.005)));
    if (static_cast<int>(mono.size()) < window)
        return frames;

    const int order = fftOrderFor(window * 2);
    const int size = 1 << order;
    juce::dsp::FFT fft(order);
    std::vector<float> head(static_cast<std::size_t>(size * 2));
    std::vector<float> whole(static_cast<std::size_t>(size * 2));
    std::vector<double> cmnd(static_cast<std::size_t>(maxLag + 1), 1.0);
    std::vector<double> prefix(static_cast<std::size_t>(window + 1));
    for (std::size_t start = 0; start + static_cast<std::size_t>(window) <= mono.size();
         start += hop) {
        const float* x = mono.data() + start;
        double energy = 0.0;
        for (int i = 0; i < window; ++i) {
            const double square = static_cast<double>(x[i]) * x[i];
            prefix[static_cast<std::size_t>(i + 1)] = prefix[static_cast<std::size_t>(i)] + square;
            if (i < half)
                energy += square;
        }
        PitchFrame frame{.seconds = (static_cast<double>(start) + half * 0.5) / rate};
        if (std::sqrt(energy / half) < kSilentRms) {
            frames.push_back(frame);
            continue;
        }
        // The difference function's cross term, as a correlation by FFT.
        std::ranges::fill(head, 0.0f);
        std::ranges::fill(whole, 0.0f);
        std::copy(x, x + half, head.begin());
        std::copy(x, x + window, whole.begin());
        fft.performRealOnlyForwardTransform(head.data(), true);
        fft.performRealOnlyForwardTransform(whole.data(), true);
        for (int k = 0; k <= size / 2; ++k) {
            const auto re = static_cast<std::size_t>(2 * k);
            const float ar = head[re], ai = head[re + 1], br = whole[re], bi = whole[re + 1];
            head[re] = ar * br + ai * bi;
            head[re + 1] = ar * bi - ai * br;
        }
        fft.performRealOnlyInverseTransform(head.data());
        double running = 0.0;
        for (int tau = 1; tau <= maxLag; ++tau) {
            const auto t = static_cast<std::size_t>(tau);
            const double shifted = prefix[t + static_cast<std::size_t>(half)] - prefix[t];
            const double difference = energy + shifted - 2.0 * head[t];
            running += difference;
            cmnd[t] = running > 0.0 ? difference * tau / running : 1.0;
        }
        int best = -1;
        for (int tau = minLag; tau < maxLag; ++tau) {
            if (cmnd[static_cast<std::size_t>(tau)] >= kYinThreshold)
                continue;
            while (tau + 1 < maxLag &&
                   cmnd[static_cast<std::size_t>(tau + 1)] < cmnd[static_cast<std::size_t>(tau)])
                ++tau;
            best = tau;
            break;
        }
        if (best > 0) {
            const auto b = static_cast<std::size_t>(best);
            const double denominator = cmnd[b - 1] - 2.0 * cmnd[b] + cmnd[b + 1];
            const double shift = std::abs(denominator) > 1e-12
                                     ? 0.5 * (cmnd[b - 1] - cmnd[b + 1]) / denominator
                                     : 0.0;
            const double step = sampleRate / rate;
            const double lag = (best + std::clamp(shift, -0.5, 0.5)) * step;
            const auto period =
                refinePeriod(input, static_cast<std::size_t>(static_cast<double>(start) * step),
                             static_cast<int>(std::lround(half * step)), lag);
            const double hz = sampleRate / period.value_or(lag);
            if (hz >= minHz * 0.95 && hz <= maxHz * 1.05) {
                frame.hz = hz;
                frame.clarity = std::clamp(1.0 - cmnd[b], 0.0, 1.0);
            }
        }
        frames.push_back(frame);
    }
    return frames;
}

std::vector<PitchNote> segmentNotes(const std::vector<PitchFrame>& frames, double referenceHz,
                                    double minNoteSeconds) {
    std::vector<PitchNote> notes;
    std::vector<double> pitches;  // fractional MIDI notes
    std::vector<double> clarities;
    double start = 0.0;
    double last = 0.0;
    int gap = 0;
    const auto flush = [&] {
        if (!pitches.empty() && last - start >= minNoteSeconds) {
            const double centre = median(pitches);
            PitchNote note{.start = start, .end = last};
            note.midi = static_cast<int>(std::lround(centre));
            note.cents = (centre - note.midi) * 100.0;
            note.hz = referenceHz * std::pow(2.0, (centre - 69.0) / 12.0);
            double variance = 0.0;
            for (const double pitch : pitches)
                variance += (pitch - centre) * (pitch - centre);
            note.centsSpread = std::sqrt(variance / static_cast<double>(pitches.size())) * 100.0;
            note.clarity = std::accumulate(clarities.begin(), clarities.end(), 0.0) /
                           static_cast<double>(clarities.size());
            notes.push_back(note);
        }
        pitches.clear();
        clarities.clear();
    };
    for (const auto& frame : frames) {
        if (frame.hz <= 0.0) {
            if (++gap > kGapFrames)
                flush();
            continue;
        }
        const double pitch = 69.0 + 12.0 * std::log2(frame.hz / referenceHz);
        if (!pitches.empty() && std::abs(pitch - median(pitches)) > kNewNoteSemitones)
            flush();
        if (pitches.empty())
            start = frame.seconds;
        pitches.push_back(pitch);
        clarities.push_back(frame.clarity);
        last = frame.seconds;
        gap = 0;
    }
    flush();
    return notes;
}

}  // namespace magda::audio
