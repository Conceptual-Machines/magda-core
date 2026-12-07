// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ClippedPen.hpp
 * @brief Straight path pieces cut to a horizontal window in double (#3569).
 *
 * A deep-zoomed curve has vertices billions of pixels off screen. JUCE rasterises paths in
 * 24.8 fixed point, so a vertex past about 8e6 px overflows; the pen keeps every vertex
 * within the window and interpolates where a piece crosses it.
 */

#pragma once

#include <juce_graphics/juce_graphics.h>

#include <algorithm>

namespace magda {

/** @brief Draws into a path, keeping x within [lo, hi] and the visible part of each piece exact. */
struct ClippedPen {
    juce::Path& path;
    double lo;
    double hi;
    double x = 0.0;  ///< The true pen position, which may lie outside the window.
    double y = 0.0;

    double clampX(double v) const {
        return std::clamp(v, lo, hi);
    }

    bool inWindow(double v) const {
        return v >= lo && v <= hi;
    }

    void moveTo(double nx, double ny) {
        path.startNewSubPath(static_cast<float>(clampX(nx)), static_cast<float>(ny));
        x = nx;
        y = ny;
    }

    /** @brief A straight piece to (@p nx, @p ny); outside the window it runs along the edge. */
    void lineTo(double nx, double ny) {
        const double x1 = x;
        const double y1 = y;
        x = nx;
        y = ny;
        if (inWindow(x1) && inWindow(nx)) {
            line(nx, ny);
            return;
        }
        if (nx == x1 || (x1 < lo && nx < lo) || (x1 > hi && nx > hi)) {
            line(clampX(nx), ny);
            return;
        }
        const double enter = std::clamp(x1, lo, hi);
        const double leave = std::clamp(nx, lo, hi);
        const auto yAt = [&](double px) { return y1 + (ny - y1) * (px - x1) / (nx - x1); };
        if (enter != x1)
            line(enter, yAt(enter));
        if (leave != enter)
            line(leave, yAt(leave));
        if (leave != nx)
            line(leave, ny);
    }

  private:
    void line(double px, double py) {
        path.lineTo(static_cast<float>(px), static_cast<float>(py));
    }
};

}  // namespace magda
