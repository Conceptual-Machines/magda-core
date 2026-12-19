// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/audio/EnvelopeMask.hpp"

namespace {

/// Draws a full-height envelope across @p columns pixel columns from @p x, as one waveform slice.
void drawSlice(juce::Graphics& g, int x, int columns) {
    const juce::Rectangle<int> bounds(x, 0, columns, 20);
    magda::EnvelopeMask mask(g, bounds);
    mask.add(x, std::vector<float>(static_cast<std::size_t>(columns), 2.0f),
             std::vector<float>(static_cast<std::size_t>(columns), 18.0f));
    g.setColour(juce::Colours::white);
    mask.draw(g);
}

bool columnHasInk(const juce::Image& image, int x) {
    return image.getPixelAt(x, 10).getAlpha() > 0;
}

}  // namespace

TEST_CASE("Waveform slices drawn side by side leave no gap between them (#3691)",
          "[waveform][warp]") {
    juce::Image image(juce::Image::ARGB, 8, 20, true);
    {
        juce::Graphics g(image);
        drawSlice(g, 0, 3);
        drawSlice(g, 3, 1);
        drawSlice(g, 4, 4);
    }

    for (int x = 0; x < 8; ++x) {
        INFO("column " << x);
        CHECK(columnHasInk(image, x));
    }
}
