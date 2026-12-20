// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipImage.hpp"

#include <algorithm>
#include <cmath>

#include "../../state/TimelineState.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../waveform/ClipWaveformPainter.hpp"
#include "audio/AraTracks.hpp"
#include "audio/AudioThumbnailManager.hpp"
#include "audio/SpectrogramCache.hpp"
#include "core/ClipManager.hpp"
#include "core/ClipOperations.hpp"

namespace magda {

namespace {

constexpr int kRulerHeight = 22;
/// Columns of spectrogram drawn from one stretch of the file; a warped clip bends between them.
constexpr int kSliceWidth = 4;
/// The SDK spectrogram's lowest band (SpectrogramConfig::lowHz).
constexpr double kLowHz = 30.0;

/// The source second @p event plays at @p beat; the beat rises with the source, so bisect.
double sourceSecondsAt(const ClipInfo& clip, const AudioEvent& event, double beat, double bpm,
                       const TempoMap* tempoMap) {
    const auto beatOf = [&](double seconds) {
        return ClipOperations::unloopedTimelineBeat(clip, event, seconds, bpm, tempoMap);
    };
    double low = 0.0;
    double high = event.sourceDurationSeconds();
    if (beatOf(low) >= beat)
        return low;
    if (beatOf(high) <= beat)
        return high;
    for (int i = 0; i < 60; ++i) {
        const double middle = 0.5 * (low + high);
        (beatOf(middle) < beat ? low : high) = middle;
    }
    return 0.5 * (low + high);
}

/// The spectrogram of each event, a slice at a time, so warp and tempo changes stay in place.
void paintSpectrogram(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> body,
                      double startBeat, double endBeat, double bpm, const TempoMap* tempoMap,
                      ClipImage& result) {
    auto& cache = SpectrogramCache::getInstance();
    const double beatsPerPixel = (endBeat - startBeat) / body.getWidth();
    for (const auto& event : clip.events()) {
        const auto path = event.sourceFilePath();
        const double from = std::max(startBeat, clip.placement.startBeat + event.startBeat);
        const double to = std::min(endBeat, clip.placement.startBeat + event.endBeat());
        for (double beat = from; beat < to; beat += kSliceWidth * beatsPerPixel) {
            const double next = std::min(to, beat + kSliceWidth * beatsPerPixel);
            const double first = sourceSecondsAt(clip, event, beat, bpm, tempoMap);
            const double last = sourceSecondsAt(clip, event, next, bpm, tempoMap);
            const auto x0 = juce::roundToInt(body.getX() + (beat - startBeat) / beatsPerPixel);
            const auto x1 = juce::roundToInt(body.getX() + (next - startBeat) / beatsPerPixel);
            if (last <= first || x1 <= x0)
                continue;
            auto state = SpectrogramState::Unknown;
            cache.draw(g, body.withX(x0).withWidth(x1 - x0), path, first, last, &state);
            result.unreadable |= state == SpectrogramState::Unreadable;
            result.pending |= state != SpectrogramState::Complete;
        }
    }
}

/// Faint lines at 100 Hz, 1 kHz and 10 kHz on the spectrogram's log axis.
void paintFrequencyAxis(juce::Graphics& g, juce::Rectangle<int> body, double fileRate) {
    const double highHz = std::min(20000.0, fileRate * 0.5);
    g.setFont(juce::FontOptions(10.0f));
    for (const auto [hz, label] :
         {std::pair{100.0, "100 Hz"}, std::pair{1000.0, "1 kHz"}, std::pair{10000.0, "10 kHz"}}) {
        if (hz >= highHz)
            continue;
        const auto y =
            juce::roundToInt(body.getBottom() -
                             std::log(hz / kLowHz) / std::log(highHz / kLowHz) * body.getHeight());
        g.setColour(juce::Colours::white.withAlpha(0.25f));
        g.drawHorizontalLine(y, static_cast<float>(body.getX()),
                             static_cast<float>(body.getRight()));
        g.setColour(juce::Colours::white.withAlpha(0.7f));
        g.drawText(label, body.getX() + 3, y - 12, 60, 11, juce::Justification::left);
    }
}

}  // namespace

ClipImage drawClipImage(const ClipImageRequest& request, const TimelineState& state) {
    ClipImage result;
    const auto* clip = ClipManager::getInstance().getClip(request.clipId);
    if (clip == nullptr || !clip->isAudio() || request.endBeat <= request.startBeat)
        return result;
    const int width = juce::jlimit(200, 4000, request.width);
    const int height = juce::jlimit(80, 1200, request.height);
    result.image = juce::Image(juce::Image::RGB, width, height, true, juce::SoftwareImageType());
    juce::Graphics g(result.image);
    g.fillAll(ActiveTheme::getColour(ActiveTheme::TIMELINE_BACKGROUND));
    const auto body = juce::Rectangle<int>(0, kRulerHeight, width, height - kRulerHeight);
    const double span = request.endBeat - request.startBeat;
    const auto xOf = [&](double beat) {
        return static_cast<float>((beat - request.startBeat) / span * width);
    };
    const double bpm = state.tempoMap != nullptr ? state.tempoMap->bpmAt(clip->placement.startBeat)
                                                 : state.tempo.bpm;

    g.saveState();
    g.reduceClipRegion(body);
    const auto colour = clip->enabled ? clip->colour : juce::Colour(0xFF707070);
    if (request.kind == ClipImageKind::Spectrogram) {
        paintSpectrogram(g, *clip, body, request.startBeat, request.endBeat, bpm, state.tempoMap,
                         result);
        if (const auto* event = clip->primaryEvent())
            paintFrequencyAxis(g, body, event->sourceSampleRate());
    } else {
        // The whole clip, placed so the range fills the image; the painter draws what is visible.
        const auto bounds =
            juce::Rectangle<float>(xOf(clip->placement.startBeat), static_cast<float>(body.getY()),
                                   xOf(clip->placement.endBeat()) - xOf(clip->placement.startBeat),
                                   static_cast<float>(body.getHeight()))
                .getSmallestIntegerContainer();
        g.setColour(deriveClipTint(colour));
        g.fillRect(body);
        daw::ui::ClipWaveformSpec spec;
        spec.tempo = bpm;
        spec.raw = araPluginForClip(clip->id).has_value();
        spec.colour = spec.raw ? deriveClipInk(colour).withAlpha(0.4f) : deriveClipInk(colour);
        daw::ui::paintClipWaveform(g, *clip, clip->id, bounds.reduced(0, 6),
                                   clip->placement.lengthBeats, spec);
        for (const auto& event : clip->events()) {
            const auto* thumbnail =
                AudioThumbnailManager::getInstance().getThumbnail(event.sourceFilePath());
            result.unreadable |= thumbnail == nullptr;
            result.pending |= thumbnail != nullptr && !thumbnail->isFullyLoaded();
        }
    }
    g.restoreState();

    // Ruler, with bar lines through the clip.
    const double beatsPerBar = state.tempo.beatsPerBar();
    g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND_ALT));
    g.fillRect(0, 0, width, kRulerHeight);
    const int firstBar = static_cast<int>(std::ceil(request.startBeat / beatsPerBar));
    const int lastBar = static_cast<int>(std::floor(request.endBeat / beatsPerBar));
    const int labelEvery = std::max(1, (lastBar - firstBar + 32) / 32);
    g.setFont(juce::FontOptions(11.0f));
    for (int bar = firstBar; bar <= lastBar; ++bar) {
        const auto x = static_cast<int>(xOf(bar * beatsPerBar));
        g.setColour(ActiveTheme::getColour(ActiveTheme::TRACK_SEPARATOR).withAlpha(0.8f));
        g.drawVerticalLine(x, 4.0f, static_cast<float>(height));
        if (bar % labelEvery == 0) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY).withAlpha(0.8f));
            g.drawText(juce::String(bar + 1), x + 3, 4, 40, 14, juce::Justification::left);
        }
    }
    result.pending &= !result.unreadable;
    return result;
}

}  // namespace magda
