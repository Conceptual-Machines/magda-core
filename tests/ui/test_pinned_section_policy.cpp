// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/views/PinnedSectionPolicy.hpp"

using magda::pinned_section::visibleWidth;

TEST_CASE("Aux section leaves the tracks half the width when both need it", "[ui][mixer][3778]") {
    CHECK(visibleWidth(800, 800, 900) == 450);
    CHECK(visibleWidth(800, 5000, 900) == 450);
}

TEST_CASE("Aux section uses the room the tracks leave free", "[ui][mixer][3778]") {
    CHECK(visibleWidth(800, 200, 900) == 700);
    CHECK(visibleWidth(800, 100, 900) == 800);
    CHECK(visibleWidth(800, 0, 900) == 800);
    CHECK(visibleWidth(1200, 0, 900) == 900);
}

TEST_CASE("Aux section is never wider than its strips", "[ui][mixer][3778]") {
    CHECK(visibleWidth(100, 800, 900) == 100);
    CHECK(visibleWidth(450, 5000, 900) == 450);
    CHECK(visibleWidth(0, 800, 900) == 0);
}

TEST_CASE("Aux section stays empty when there is no width to share", "[ui][mixer][3778]") {
    CHECK(visibleWidth(800, 800, 0) == 0);
    CHECK(visibleWidth(800, 800, -16) == 0);
}

TEST_CASE("Resizing a track moves the aux section without a jump", "[ui][mixer][3778]") {
    int previous = visibleWidth(800, 0, 900);
    for (int tracks = 1; tracks <= 1000; ++tracks) {
        const int width = visibleWidth(800, tracks, 900);
        CHECK(width <= previous);
        CHECK(previous - width <= 1);
        previous = width;
    }
}
