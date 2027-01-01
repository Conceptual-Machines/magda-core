// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "core/VariationKeys.hpp"
#include "core/VariationPicker.hpp"

/** Keys held to pick a variation (#3918). */

using namespace magda;

TEST_CASE("Without a first key every key is a note", "[core][variations][3918]") {
    VariationKeys keys;
    for (int note = 0; note < 128; ++note)
        CHECK_FALSE(keys.press(note, VariationPicker::kMaxVariations));
    CHECK(keys.held(128) == 0);
}

TEST_CASE("Keys from the first one up pick the variations there are", "[core][variations][3918]") {
    VariationKeys keys;
    keys.setFirst(24);
    CHECK_FALSE(keys.press(23, 3));
    CHECK(keys.press(26, 3));
    CHECK(keys.held(3) == 3);
    CHECK_FALSE(keys.press(27, 3));
    CHECK(keys.held(3) == 3);
    keys.setFirst(126);
    CHECK(keys.variationOf(127, 128) == 2);
    CHECK(keys.variationOf(128, 128) == 0);
}

TEST_CASE("The last key pressed counts, then the one still held", "[core][variations][3918]") {
    VariationKeys keys;
    keys.setFirst(0);
    keys.press(0, 4);
    keys.press(1, 4);
    keys.press(2, 4);
    CHECK(keys.held(4) == 3);
    CHECK(keys.release(1));
    CHECK(keys.held(4) == 3);
    // Pressed again without a release in between, it is still one key.
    keys.press(0, 4);
    CHECK(keys.held(4) == 1);
    CHECK(keys.release(0));
    CHECK(keys.held(4) == 3);
    CHECK_FALSE(keys.release(0));
    keys.clear();
    CHECK(keys.held(4) == 0);
}

TEST_CASE("A held key is still released after the first key moves", "[core][variations][3918]") {
    VariationKeys keys;
    keys.setFirst(0);
    keys.press(1, 4);
    keys.setFirst(VariationKeys::kNoKey);
    CHECK(keys.held(4) == 0);
    CHECK(keys.release(1));
}

TEST_CASE("A variation taken out of turn needs an offer, and the turns go on from it",
          "[core][variations][3918]") {
    VariationPicker picker;
    std::uint32_t stamps[4] = {};
    const auto hit = [&](int wanted) {
        picker.begin();
        for (int i = 0; i < 4; ++i)
            picker.offer(i + 1, stamps[i]);
        const int playing = picker.take(wanted) ? wanted : picker.pick(VariationOrder::Forward);
        stamps[playing - 1] = picker.stamp();
        return playing;
    };
    CHECK(hit(0) == 1);
    CHECK(hit(3) == 3);
    CHECK(hit(3) == 3);
    CHECK(hit(5) == 4);
    CHECK(hit(200) == 1);
}
