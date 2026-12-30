// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TimelineImage.hpp"

#include <algorithm>
#include <cmath>
#include <map>

#include "../../interaction/ArrangementHitTester.hpp"
#include "../../state/TimelineState.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../clips/ClipNotePainter.hpp"
#include "../waveform/ClipWaveformPainter.hpp"
#include "LoopStripRenderer.hpp"
#include "audio/AraTracks.hpp"
#include "audio/AudioThumbnailManager.hpp"
#include "core/ClipManager.hpp"
#include "core/ClipOcclusion.hpp"
#include "core/TrackManager.hpp"

namespace magda {

namespace {

constexpr int kHeaderWidth = 190;
constexpr int kRulerHeight = 36;
constexpr int kLoopStripHeight = 6;
constexpr int kMaxHeight = 8000;

juce::String trackFlags(const TrackInfo& track) {
    auto flags = juce::String(juce::Decibels::gainToDecibels(track.volume), 1) + " dB";
    if (track.muted)
        flags << "  M";
    if (track.soloed)
        flags << "  S";
    if (track.recordArmed)
        flags << "  REC";
    if (track.frozen)
        flags << "  FRZ";
    return flags;
}

int depthOf(const TrackInfo& track) {
    int depth = 0;
    for (auto parent = track.parentId; parent != INVALID_TRACK_ID && depth < 16; ++depth) {
        const auto* up = TrackManager::getInstance().getTrack(parent);
        parent = up != nullptr ? up->parentId : INVALID_TRACK_ID;
    }
    return depth;
}

}  // namespace

TimelineImage drawTimelineImage(const TimelineImageRequest& request, const TimelineState& state) {
    const auto signatures = state.tempo.timeSignatures();
    // Bottom to top, as the arrange view stacks overlapping clips (#3664).
    auto clips = ClipManager::getInstance().getArrangementClips();
    std::ranges::sort(clips, clipSitsBelow);
    double lastBeat = signatures.barStart(8);
    for (const auto& clip : clips)
        lastBeat = std::max(lastBeat, clip.placement.endBeat());

    TimelineImage result;
    result.startBeat = std::max(0.0, request.startBeat);
    lastBeat = std::max(lastBeat, result.startBeat);
    result.endBeat = request.endBeat.value_or(lastBeat + signatures.at(lastBeat).barLength());

    auto& tracks = TrackManager::getInstance();
    std::vector<const TrackInfo*> rows;
    const int width = juce::jlimit(400, 4000, request.width);
    const int rowHeight = juce::jlimit(24, 200, request.trackHeight);
    for (const auto id : tracks.getVisibleTracks(ViewMode::Arrange))
        if (const auto* track = tracks.getTrack(id);
            track != nullptr &&
            kRulerHeight + (static_cast<int>(rows.size()) + 1) * rowHeight <= kMaxHeight)
            rows.push_back(track);
    result.trackRows = static_cast<int>(rows.size());
    const int height = kRulerHeight + std::max(1, result.trackRows) * rowHeight;

    result.image = juce::Image(juce::Image::RGB, width, height, true, juce::SoftwareImageType());
    juce::Graphics g(result.image);
    g.fillAll(ActiveTheme::getColour(ActiveTheme::TIMELINE_BACKGROUND));
    const auto lane = juce::Rectangle<int>(kHeaderWidth, kRulerHeight, width - kHeaderWidth,
                                           height - kRulerHeight);
    const double span = result.endBeat - result.startBeat;
    const auto xOf = [&](double beat) {
        return static_cast<float>(lane.getX() + (beat - result.startBeat) / span * lane.getWidth());
    };

    // Ruler: bar lines and numbers, the loop strip, markers.
    g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND_ALT));
    g.fillRect(0, 0, width, kRulerHeight);
    const auto text = ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);
    const auto separator = ActiveTheme::getColour(ActiveTheme::TRACK_SEPARATOR);
    const int firstBar = signatures.barAt(result.startBeat);
    const int lastBar = signatures.firstBarFrom(result.endBeat);
    const int labelEvery = std::max(1, (lastBar - firstBar + 31) / 32);
    g.setFont(juce::FontOptions(11.0f));
    for (int bar = firstBar; bar <= lastBar; ++bar) {
        const double beat = signatures.barStart(bar);
        if (beat < result.startBeat || beat > result.endBeat)
            continue;
        const auto x = static_cast<int>(xOf(beat));
        g.setColour(separator);
        g.drawVerticalLine(x, 18.0f, static_cast<float>(height));
        if (bar % labelEvery == 0) {
            g.setColour(text.withAlpha(0.8f));
            g.drawText(juce::String(bar + 1), x + 2, 19, 40, 14, juce::Justification::left);
        }
    }
    if (state.loop.isValid()) {
        const float x0 = xOf(state.loop.startBeats);
        const float x1 = xOf(state.loop.endBeats);
        LoopStripRenderer::draw(g, x0, x1, kRulerHeight - kLoopStripHeight, kLoopStripHeight, width,
                                state.loop.enabled);
        if (state.loop.enabled) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::LOOP_MARKER).withAlpha(0.08f));
            g.fillRect(juce::Rectangle<float>(x0, static_cast<float>(lane.getY()), x1 - x0,
                                              static_cast<float>(lane.getHeight())));
        }
    }
    g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    for (const auto& marker : state.markers) {
        if (marker.positionBeats < result.startBeat || marker.positionBeats > result.endBeat)
            continue;
        const auto x = static_cast<int>(xOf(marker.positionBeats));
        g.setColour(marker.colour.withAlpha(1.0f));
        g.drawVerticalLine(x, 2.0f, static_cast<float>(height));
        g.drawText(marker.name, x + 3, 2, 160, 14, juce::Justification::left);
    }

    // Track headers and lanes.
    std::map<TrackId, int> rowOf;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& track = *rows[i];
        rowOf[track.id] = static_cast<int>(i);
        const int y = kRulerHeight + static_cast<int>(i) * rowHeight;
        g.setColour(ActiveTheme::getColour(ActiveTheme::TRACK_BACKGROUND));
        g.fillRect(0, y, kHeaderWidth, rowHeight);
        g.setColour(deriveTrackSwatch(track.colour));
        g.fillRect(0, y + 1, 4, rowHeight - 2);
        const int indent = 8 + depthOf(track) * 12;
        g.setColour(text);
        g.setFont(juce::FontOptions(12.0f, juce::Font::bold));
        g.drawText(juce::String(track.id) + "  " + track.name, indent, y + 3,
                   kHeaderWidth - indent - 4, 14, juce::Justification::left, true);
        g.setColour(ActiveTheme::getColour(track.muted ? ActiveTheme::TEXT_DIM
                                                       : ActiveTheme::TEXT_SECONDARY));
        g.setFont(juce::FontOptions(10.5f));
        g.drawText(trackFlags(track), indent, y + 18, kHeaderWidth - indent - 4, 12,
                   juce::Justification::left);
        g.setColour(separator);
        g.drawHorizontalLine(y + rowHeight - 1, 0.0f, static_cast<float>(width));
    }

    // Clips, through the painters the arrangement's ClipComponent uses.
    g.reduceClipRegion(lane);
    auto& thumbnails = AudioThumbnailManager::getInstance();
    for (const auto& clip : clips) {
        const auto row = rowOf.find(clip.trackId);
        if (row == rowOf.end() || clip.placement.endBeat() < result.startBeat ||
            clip.placement.startBeat > result.endBeat)
            continue;
        ++result.clipCount;
        const int y = kRulerHeight + row->second * rowHeight;
        const auto x0 = juce::roundToInt(xOf(clip.placement.startBeat));
        const auto x1 = juce::roundToInt(xOf(clip.placement.endBeat()));
        const auto bounds = juce::Rectangle<int>(x0, y + 1, std::max(1, x1 - x0), rowHeight - 3);
        const auto colour = clip.enabled ? clip.colour : juce::Colour(0xFF707070);
        const int header = interaction::ClipMetrics::headerHeightFor(bounds.getHeight());

        g.setColour(deriveClipTint(colour));
        g.fillRect(bounds);
        const auto ink = deriveClipInk(colour);
        if (clip.isAudio()) {
            const auto path = audioEventRef(clip).sourceFilePath();
            if (auto* thumbnail = thumbnails.getThumbnail(path);
                thumbnail != nullptr && !thumbnail->isFullyLoaded())
                result.clipsWithoutWaveform.push_back(clip.id);
            daw::ui::ClipWaveformSpec spec;
            spec.tempo = state.tempo.bpm;
            spec.raw = araPluginForClip(clip.id).has_value();
            spec.colour = spec.raw ? ink.withAlpha(0.4f) : ink;
            const auto area = bounds.reduced(2, 0).withTrimmedTop(header + 2).withTrimmedBottom(2);
            daw::ui::paintClipWaveform(g, clip, clip.id,
                                       area.reduced(0, std::max(1, area.getHeight() / 14)),
                                       clip.placement.lengthBeats, spec);
        } else if (!clip.midiNotes.empty()) {
            daw::ui::paintClipMidiNotes(
                g, clip, bounds.withTrimmedTop(header + 3).withTrimmedBottom(3).reduced(1, 0), ink,
                clip.placement.lengthBeats, clip.midiFold());
        }
        g.setColour(deriveTrackSwatch(colour, 0.9f));
        g.drawRect(bounds, 1);
        g.setColour(text.withAlpha(clip.enabled ? 0.95f : 0.5f));
        g.setFont(juce::FontOptions(10.5f, juce::Font::bold));
        g.drawText(juce::String(clip.id) + " " + clip.name, bounds.reduced(3, 1).withHeight(12),
                   juce::Justification::left, true);
    }
    return result;
}

}  // namespace magda
