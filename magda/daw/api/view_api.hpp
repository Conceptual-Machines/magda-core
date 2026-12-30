// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_graphics/juce_graphics.h>

#include <optional>
#include <vector>

#include "../core/ClipTypes.hpp"
#include "../core/ViewModeState.hpp"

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

enum class ClipImageKind { Waveform, Spectrogram };

/** @brief One audio clip over a beat range it plays, which the caller has checked (#3750). */
struct ClipImageRequest {
    ClipId clipId = INVALID_CLIP_ID;
    ClipImageKind kind = ClipImageKind::Waveform;
    double startBeat = 0.0;
    double endBeat = 0.0;
    int width = 1200;
    int height = 300;
};

struct ClipImage {
    /// Null when the clip is gone.
    juce::Image image;
    /// Drawn before the clip's peaks or spectrogram had loaded; asking again shows them.
    bool pending = false;
    /// An audio file of the clip is missing or cannot be read, so it never will load.
    bool unreadable = false;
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
 * @brief What the session looks like: the arrangement drawn from the model, the app's
 *        windows as they are on screen (#3699), and which view the main window shows.
 *
 * The images need the app's UI, so they are empty without it (tests, a headless engine).
 */
class ViewApi {
  public:
    virtual ~ViewApi() = default;

    virtual std::optional<TimelineImage> timelineImage(const TimelineImageRequest& request) = 0;
    virtual std::optional<WindowCapture> captureWindows(bool allWindows, int maxWidth) = 0;
    virtual std::optional<ClipImage> clipImage(const ClipImageRequest& request) = 0;

    virtual ViewMode viewMode() const = 0;
    /** @brief False when the current mode has to be left first (ViewModeController::canSwitchTo).
     */
    virtual bool setViewMode(ViewMode mode) = 0;
};

}  // namespace magda
