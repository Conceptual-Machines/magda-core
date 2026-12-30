// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "../core/ClipInfo.hpp"
#include "../project/ProjectInfo.hpp"
#include "clip_api.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_handlers.hpp"
#include "view_api.hpp"

namespace magda::remote::handlers {

namespace {

juce::var object() {
    return juce::var(new juce::DynamicObject());
}

void put(juce::var& target, const juce::Identifier& key, const juce::var& value) {
    target.getDynamicObject()->setProperty(key, value);
}

/// PNG when @p jpegQuality is zero, else JPEG; the data is base64 for MCP image content.
juce::var imageJson(const juce::Image& image, float jpegQuality) {
    juce::MemoryOutputStream encoded;
    if (jpegQuality > 0.0f) {
        juce::JPEGImageFormat jpeg;
        jpeg.setQuality(jpegQuality);
        jpeg.writeImageToStream(image, encoded);
    } else {
        juce::PNGImageFormat().writeImageToStream(image, encoded);
    }
    auto result = object();
    put(result, "mimeType", jpegQuality > 0.0f ? "image/jpeg" : "image/png");
    put(result, "width", image.getWidth());
    put(result, "height", image.getHeight());
    put(result, "data", juce::Base64::toBase64(encoded.getData(), encoded.getDataSize()));
    return result;
}

/// ViewMode under the names the view buttons show.
constexpr std::array<std::pair<ViewMode, const char*>, 4> kViewNames{{
    {ViewMode::Live, "session"},
    {ViewMode::Arrange, "arrange"},
    {ViewMode::Mix, "mix"},
    {ViewMode::Master, "master"},
}};

juce::var viewJson(MagdaApi& api) {
    auto result = object();
    const auto mode = api.view().viewMode();
    for (const auto& [candidate, name] : kViewNames)
        if (candidate == mode)
            put(result, "view", name);
    return result;
}

juce::var position(double beat, double beatsPerBar) {
    const auto bar = static_cast<int>(std::floor(beat / beatsPerBar));
    auto result = object();
    put(result, "beat", beat);
    put(result, "bar", bar + 1);
    put(result, "beatInBar", beat - bar * beatsPerBar + 1.0);
    return result;
}

HandlerResult noUi() {
    return HandlerResult::fail(ErrorCode::Conflict, "MAGDA's window is not open, so there is "
                                                    "nothing to draw or capture");
}

/// One arrangement audio clip drawn over the beats of it in range (#3750).
HandlerResult clipImage(MagdaApi& api, const juce::var& input, ClipImageKind kind) {
    const auto clipId = static_cast<ClipId>(static_cast<int>(input["clipId"]));
    const auto* clip = api.clips().getClip(clipId);
    if (clip == nullptr)
        return HandlerResult::fail(ErrorCode::NotFound,
                                   "clip " + juce::String(clipId) + " not found");
    if (!clip->isAudio())
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "clip " + juce::String(clipId) + " is not an audio clip");
    if (clip->view != ClipView::Arrangement)
        return HandlerResult::fail(ErrorCode::Conflict, "only arrangement clips are drawn");
    if (kind == ClipImageKind::Spectrogram) {
        // Each stretch of the file is drawn where it plays once, forwards.
        if (clip->loopEnabled)
            return HandlerResult::fail(ErrorCode::Conflict,
                                       "clip " + juce::String(clipId) +
                                           " is looped; turn its loop off first");
        for (const auto& event : clip->events())
            if (event.reversed)
                return HandlerResult::fail(ErrorCode::Conflict,
                                           "clip " + juce::String(clipId) +
                                               " plays its audio backwards; un-reverse it first");
    }
    ClipImageRequest request{.clipId = clipId, .kind = kind};
    request.startBeat = std::max(clip->placement.startBeat,
                                 static_cast<double>(input.getProperty("startBeat", 0.0)));
    request.endBeat = clip->placement.endBeat();
    if (input.hasProperty("endBeat"))
        request.endBeat = std::min(request.endBeat, static_cast<double>(input["endBeat"]));
    if (request.endBeat <= request.startBeat)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "the clip does not play in that range");
    request.width = input.getProperty("width", request.width);
    request.height = input.getProperty("height", request.height);

    const auto drawn = api.view().clipImage(request);
    if (!drawn)
        return noUi();
    if (!drawn->image.isValid())
        return HandlerResult::fail(ErrorCode::NotFound,
                                   "clip " + juce::String(clipId) + " not found");
    if (drawn->unreadable)
        return HandlerResult::fail(ErrorCode::InternalError,
                                   "clip " + juce::String(clipId) + "'s audio file cannot be read");
    const double beatsPerBar = api.project().getCurrentProjectInfo().beatsPerBar();
    auto result = object();
    put(result, "clipId", clipId);
    put(result, "start", position(request.startBeat, beatsPerBar));
    put(result, "end", position(request.endBeat, beatsPerBar));
    put(result, "pending", drawn->pending);
    put(result, "image", imageJson(drawn->image, 0.0f));
    return HandlerResult::unchanged(result);
}

}  // namespace

HandlerResult clipsWaveformImage(MagdaApi& api, const juce::var& input, const RequestContext&) {
    return clipImage(api, input, ClipImageKind::Waveform);
}

HandlerResult clipsSpectrogramImage(MagdaApi& api, const juce::var& input, const RequestContext&) {
    return clipImage(api, input, ClipImageKind::Spectrogram);
}

HandlerResult timelineImage(MagdaApi& api, const juce::var& input, const RequestContext&) {
    TimelineImageRequest request;
    request.startBeat = input.getProperty("startBeat", 0.0);
    if (input.hasProperty("endBeat")) {
        request.endBeat = static_cast<double>(input["endBeat"]);
        if (*request.endBeat <= request.startBeat)
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       "endBeat must be after startBeat");
    }
    request.width = input.getProperty("width", request.width);
    request.trackHeight = input.getProperty("trackHeight", request.trackHeight);

    const auto drawn = api.view().timelineImage(request);
    if (!drawn)
        return noUi();

    const double beatsPerBar = api.project().getCurrentProjectInfo().beatsPerBar();
    auto result = object();
    put(result, "start", position(drawn->startBeat, beatsPerBar));
    put(result, "end", position(drawn->endBeat, beatsPerBar));
    put(result, "trackRows", drawn->trackRows);
    put(result, "clipCount", drawn->clipCount);
    juce::Array<juce::var> pending;
    for (const auto id : drawn->clipsWithoutWaveform)
        pending.add(id);
    put(result, "clipsWithoutWaveform", pending);
    put(result, "image", imageJson(drawn->image, 0.0f));
    return HandlerResult::unchanged(result);
}

HandlerResult uiScreenshot(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto captured = api.view().captureWindows(input["windows"].toString() == "all",
                                                    input.getProperty("maxWidth", 1600));
    if (!captured)
        return noUi();
    if (captured->windows.empty())
        return HandlerResult::fail(ErrorCode::Conflict, "no MAGDA window could be captured");

    auto result = object();
    juce::Array<juce::var> names;
    juce::Array<juce::var> images;
    for (const auto& window : captured->windows) {
        names.add(window.name);
        images.add(imageJson(window.image, 0.85f));
    }
    juce::Array<juce::var> missed;
    for (const auto& name : captured->uncapturedWindowNames)
        missed.add(name);
    put(result, "windowNames", names);
    put(result, "uncapturedWindowNames", missed);
    put(result, "images", images);
    return HandlerResult::unchanged(result);
}

HandlerResult viewGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(viewJson(api));
}

HandlerResult viewSet(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto name = input["view"].toString();
    const auto entry = std::ranges::find_if(
        kViewNames, [&name](const auto& candidate) { return name == candidate.second; });
    if (!api.view().setViewMode(entry->first))
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the current view has to be closed in MAGDA first");
    // What is on screen is not project state, so the revision stays put.
    return HandlerResult::unchanged(viewJson(api));
}

}  // namespace magda::remote::handlers
