// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "view_api.hpp"

namespace magda {

/** @brief ViewApi over hooks the main window installs; empty until it does. */
class ViewApiLive : public ViewApi {
  public:
    using TimelineFn = std::function<std::optional<TimelineImage>(const TimelineImageRequest&)>;
    using CaptureFn = std::function<std::optional<WindowCapture>(bool, int)>;

    void setHooks(TimelineFn timeline, CaptureFn capture) {
        timeline_ = std::move(timeline);
        capture_ = std::move(capture);
    }

    std::optional<TimelineImage> timelineImage(const TimelineImageRequest& request) override {
        return timeline_ ? timeline_(request) : std::nullopt;
    }
    std::optional<WindowCapture> captureWindows(bool allWindows, int maxWidth) override {
        return capture_ ? capture_(allWindows, maxWidth) : std::nullopt;
    }

  private:
    TimelineFn timeline_;
    CaptureFn capture_;
};

}  // namespace magda
