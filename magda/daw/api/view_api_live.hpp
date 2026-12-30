// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "../core/ViewModeController.hpp"
#include "view_api.hpp"

namespace magda {

/** @brief ViewApi over ViewModeController and the image hooks the main window installs. */
class ViewApiLive : public ViewApi {
  public:
    using TimelineFn = std::function<std::optional<TimelineImage>(const TimelineImageRequest&)>;
    using CaptureFn = std::function<std::optional<WindowCapture>(bool, int)>;
    using ClipImageFn = std::function<std::optional<ClipImage>(const ClipImageRequest&)>;

    void setHooks(TimelineFn timeline, CaptureFn capture) {
        timeline_ = std::move(timeline);
        capture_ = std::move(capture);
    }
    void setClipImageHook(ClipImageFn clipImage) {
        clipImage_ = std::move(clipImage);
    }

    std::optional<TimelineImage> timelineImage(const TimelineImageRequest& request) override {
        return timeline_ ? timeline_(request) : std::nullopt;
    }
    std::optional<WindowCapture> captureWindows(bool allWindows, int maxWidth) override {
        return capture_ ? capture_(allWindows, maxWidth) : std::nullopt;
    }
    std::optional<ClipImage> clipImage(const ClipImageRequest& request) override {
        return clipImage_ ? clipImage_(request) : std::nullopt;
    }

    ViewMode viewMode() const override {
        return ViewModeController::getInstance().getViewMode();
    }
    bool setViewMode(ViewMode mode) override {
        auto& controller = ViewModeController::getInstance();
        if (!controller.canSwitchTo(mode))
            return false;
        controller.setViewMode(mode);
        return true;
    }

  private:
    TimelineFn timeline_;
    CaptureFn capture_;
    ClipImageFn clipImage_;
};

}  // namespace magda
