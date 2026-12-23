// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/ui/views/PinnedSectionPolicy.hpp"

namespace {

constexpr int STRIP = 100;

int visibleWidth(int pinned, int available, int chosen = 0) {
    const auto limits = magda::pinned_section::sizeLimits(pinned, available, STRIP, STRIP);
    return magda::pinned_section::visibleSize(limits, available / 4, chosen);
}

// The Arrangement's rows: 30 high, four at most, with the tracks keeping 80.
int visibleHeight(int rows, int available, int chosen = 0) {
    const int tallest = std::min(rows, 4) * 30;
    const auto limits = magda::pinned_section::sizeLimits(tallest, available, 30, 80);
    return magda::pinned_section::visibleSize(limits, tallest, chosen);
}

}  // namespace

TEST_CASE("Aux section takes a quarter of the width until dragged", "[ui][mixer][3778]") {
    CHECK(visibleWidth(800, 900) == 225);
    CHECK(visibleWidth(800, 900, 450) == 450);
}

TEST_CASE("Aux section is never wider than its strips", "[ui][mixer][3778]") {
    CHECK(visibleWidth(100, 900) == 100);
    CHECK(visibleWidth(200, 900, 600) == 200);
    CHECK(visibleWidth(0, 900) == 0);
}

TEST_CASE("A dragged aux width holds between one strip on each side", "[ui][mixer]") {
    CHECK(visibleWidth(1200, 900, 1) == STRIP);
    CHECK(visibleWidth(1200, 900, 5000) == 900 - STRIP);
}

TEST_CASE("A dragged aux width shrinks with the window and comes back", "[ui][mixer]") {
    CHECK(visibleWidth(1200, 900, 600) == 600);
    CHECK(visibleWidth(1200, 400, 600) == 300);
    CHECK(visibleWidth(1200, 900, 600) == 600);
}

TEST_CASE("Aux section stays empty when there is no width to share", "[ui][mixer][3778]") {
    CHECK(visibleWidth(800, 0) == 0);
    CHECK(visibleWidth(800, -16) == 0);
    CHECK(visibleWidth(800, -16, 300) == 0);
}

TEST_CASE("A window narrower than two strips is split in half", "[ui][mixer]") {
    CHECK(visibleWidth(800, 120) == 60);
    CHECK(visibleWidth(800, 120, 500) == 60);
}

TEST_CASE("Arrangement shows at most four aux rows, dragged or not", "[ui][arrangement]") {
    CHECK(visibleHeight(2, 600) == 60);
    CHECK(visibleHeight(9, 600) == 120);
    CHECK(visibleHeight(9, 600, 60) == 60);
    CHECK(visibleHeight(9, 600, 210) == 120);
    CHECK(visibleHeight(9, 600, 1) == 30);
    CHECK(visibleHeight(9, 170) == 90);
    CHECK(visibleHeight(9, 0) == 0);
}

TEST_CASE("Clicks and drops find the aux column where it has scrolled to", "[ui][session][3778]") {
    using magda::pinned_section::columnAt;
    constexpr std::array widths{96, 60, 96};  // 270 with the gaps, 150 of it on screen
    const auto at = [&](int scroll, int x) { return columnAt(widths, 6, 150, scroll, x); };

    CHECK(at(0, 0) == 0);
    CHECK(at(0, 101) == 0);
    CHECK(at(0, 102) == 1);
    CHECK(at(50, 51) == 0);
    CHECK(at(50, 52) == 1);
    CHECK(at(120, 0) == 1);
    CHECK(at(120, 149) == 2);

    // Columns scrolled out of the area do not answer beside it.
    CHECK(at(50, -1) == -1);
    CHECK(at(0, 150) == -1);
    CHECK(columnAt(widths, 6, 400, 0, 270) == -1);
}

TEST_CASE("A drop beside the Mixer's channels never finds a hidden one", "[ui][mixer][3788]") {
    using magda::pinned_section::columnAt;
    constexpr std::array channels{100, 100, 100, 100};  // 250 of them on screen
    CHECK(columnAt(channels, 0, 250, 0, 249) == 2);
    CHECK(columnAt(channels, 0, 250, 0, 250) == -1);
    CHECK(columnAt(channels, 0, 250, 0, 350) == -1);
    CHECK(columnAt(channels, 0, 250, 150, 249) == 3);
}

TEST_CASE("Aux scroll stays within the columns", "[ui][session][3778]") {
    using magda::pinned_section::clampScroll;
    CHECK(clampScroll(-5, 270, 150) == 0);
    CHECK(clampScroll(60, 270, 150) == 60);
    CHECK(clampScroll(500, 270, 150) == 120);
    CHECK(clampScroll(60, 150, 150) == 0);
}

TEST_CASE("The dragged aux sizes are saved with the settings", "[ui][mixer][config]") {
    auto& config = magda::Config::getInstance();
    const auto before = config.toVar();

    config.setAuxSectionWidth(420);
    config.setAuxSectionHeight(210);
    const auto saved = config.toVar();
    config.setAuxSectionWidth(0);
    config.setAuxSectionHeight(0);
    config.fromVar(saved);
    CHECK(config.getAuxSectionWidth() == 420);
    CHECK(config.getAuxSectionHeight() == 210);

    config.fromVar(before);
}
