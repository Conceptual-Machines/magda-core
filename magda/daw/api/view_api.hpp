// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_graphics/juce_graphics.h>

#include <optional>
#include <vector>

#include "../core/ClipTypes.hpp"

namespace magda {

struct TimelineImageRequest {
    double startBeat = 0.0;
    /// Unset: to the end of the last clip, plus a bar.
    std::optional<double> endBeat;
    int width = 1600;
    int trackHeight = 56;
};

struct TimelineImage {
    juce::Image image;
    double startBeat = 0.0;
    double endBeat = 0.0;
    int trackRows = 0;
    int clipCount = 0;
    /// Audio clips drawn before their peaks had loaded; asking again shows them.
    std::vector<ClipId> clipsWithoutWaveform;
};

struct WindowImage {
    juce::String name;
    juce::Image image;
};

struct WindowCapture {
    std::vector<WindowImage> windows;
    juce::StringArray uncapturedWindowNames;
};

/**
 * @brief What the session looks like: the arrangement drawn from the model, and the app's
 *        windows as they are on screen (#3699).
 *
 * Both need the app's UI, so they are empty without it (tests, a headless engine).
 */
class ViewApi {
  public:
    virtual ~ViewApi() = default;

    virtual std::optional<TimelineImage> timelineImage(const TimelineImageRequest& request) = 0;
    virtual std::optional<WindowCapture> captureWindows(bool allWindows, int maxWidth) = 0;
};

}  // namespace magda
