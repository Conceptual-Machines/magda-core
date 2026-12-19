// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace magda {

/**
 * @brief Coverage mask for min/max envelopes: filled per pixel, drawn in one blit.
 *
 * Filling an envelope as a path measured 15.6 ms per stereo clip at 2x scale; this is 0.35 ms.
 */
class EnvelopeMask {
  public:
    EnvelopeMask(const juce::Graphics& g, juce::Rectangle<int> bounds)
        : scale_(juce::jlimit(1.0f, 4.0f, g.getInternalContext().getPhysicalPixelScaleFactor())) {
        // Peaks boosted past the bounds still show, up to the damaged region.
        const auto clip = g.getClipBounds();
        area_ = clip.getIntersection(bounds.withTop(clip.getY()).withBottom(clip.getBottom()));
        if (!area_.isEmpty())
            image_ = juce::Image(juce::Image::SingleChannel,
                                 juce::roundToInt(std::ceil(area_.getWidth() * scale_)),
                                 juce::roundToInt(std::ceil(area_.getHeight() * scale_)), true);
    }

    /**
     * @brief Adds the shape between two edges, one value per pixel column from @p firstX.
     * @param top Upper edge y per column; @p bottom the lower edge, never above it.
     */
    void add(int firstX, const std::vector<float>& top, const std::vector<float>& bottom) {
        if (!image_.isValid() || top.empty())
            return;

        juce::Image::BitmapData pixels(image_, juce::Image::BitmapData::readWrite);
        const int height = image_.getHeight();
        // Every column is covered, so slices drawn side by side leave no gap (#3691).
        const auto columns = static_cast<float>(top.size());
        const auto lastColumn = top.size() - 1;
        const auto originY = static_cast<float>(area_.getY());
        const auto edgeAt = [&](const std::vector<float>& edge, float x) {
            const auto i = juce::jmin(static_cast<std::size_t>(x), lastColumn);
            const auto next = juce::jmin(i + 1, lastColumn);
            const float y = edge[i] + (x - static_cast<float>(i)) * (edge[next] - edge[i]);
            return (y - originY) * scale_;
        };

        for (int px = 0; px < image_.getWidth(); ++px) {
            const float left =
                static_cast<float>(area_.getX() - firstX) + static_cast<float>(px) / scale_;
            const float right = juce::jmin(left + 1.0f / scale_, columns);
            if (right <= 0.0f || left >= columns)
                continue;
            const float from = juce::jmax(left, 0.0f);

            // Coverage ramps over the rows an edge crosses within the column.
            const auto [topLo, topHi] = std::minmax({edgeAt(top, from), edgeAt(top, right)});
            const auto [botLo, botHi] = std::minmax({edgeAt(bottom, from), edgeAt(bottom, right)});
            const float topSlope = 1.0f / (topHi - topLo + 1.0f);
            const float botSlope = 1.0f / (botHi - botLo + 1.0f);

            const int firstRow = juce::jmax(0, static_cast<int>(std::floor(topLo)));
            const int endRow = juce::jmin(height, static_cast<int>(std::ceil(botHi)));
            for (int y = firstRow; y < endRow; ++y) {
                const auto row = static_cast<float>(y);
                const float below = juce::jmin(1.0f, (row + 1.0f - topLo) * topSlope);
                const float above = juce::jmin(1.0f, (botHi - row) * botSlope);
                const float coverage = below + above - 1.0f;
                if (coverage <= 0.0f)
                    continue;
                auto* pixel = pixels.getPixelPointer(px, y);
                *pixel = static_cast<juce::uint8>(
                    juce::jmin(255, *pixel + juce::roundToInt(coverage * 255.0f)));
            }
        }
    }

    /** @brief Composites the mask over itself one point lower, the selected clip's heavier ink. */
    void thicken() {
        if (!image_.isValid())
            return;
        juce::Image::BitmapData pixels(image_, juce::Image::BitmapData::readWrite);
        const int shift = juce::roundToInt(scale_);
        for (int y = image_.getHeight() - 1; y >= shift; --y) {
            auto* row = pixels.getLinePointer(y);
            const auto* above = pixels.getLinePointer(y - shift);
            for (int x = 0; x < image_.getWidth(); ++x)
                row[x] = static_cast<juce::uint8>(row[x] + above[x] * (255 - row[x]) / 255);
        }
    }

    /** @brief Draws the mask in the context's current colour. */
    void draw(juce::Graphics& g) const {
        if (image_.isValid())
            g.drawImageTransformed(
                image_,
                juce::AffineTransform::scale(1.0f / scale_)
                    .translated(static_cast<float>(area_.getX()), static_cast<float>(area_.getY())),
                true);
    }

  private:
    float scale_;
    juce::Rectangle<int> area_;
    juce::Image image_;
};

}  // namespace magda
