// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cmath>

#include "../project/ProjectInfo.hpp"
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

}  // namespace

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

}  // namespace magda::remote::handlers
