// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <initializer_list>
#include <map>
#include <set>
#include <vector>

#include "core/VariationPicker.hpp"

using magda::VariationOrder;
using magda::VariationPicker;

namespace {

/// Sounds by name, each with its variation, and the stamps a caller keeps on them.
struct Sounds {
    VariationPicker picker;
    std::map<char, int> variations;
    std::map<char, std::uint32_t> stamps;

    int hit(std::initializer_list<char> offered, VariationOrder order = VariationOrder::Forward) {
        picker.begin();
        for (const char sound : offered)
            picker.offer(variations.at(sound), stamps[sound]);
        const int picked = picker.pick(order);
        for (const char sound : offered)
            if (variations.at(sound) == picked)
                stamps[sound] = picker.stamp();
        return picked;
    }
};

}  // namespace

TEST_CASE("Variations take turns in order, either way", "[core][variations][3915]") {
    Sounds forward{.variations = {{'a', 1}, {'b', 2}, {'c', 5}}};
    std::vector<int> heard;
    for (int i = 0; i < 4; ++i)
        heard.push_back(forward.hit({'c', 'a', 'b'}));
    CHECK(heard == std::vector{1, 2, 5, 1});

    Sounds backward{.variations = {{'a', 1}, {'b', 2}, {'c', 5}}};
    heard.clear();
    for (int i = 0; i < 4; ++i)
        heard.push_back(backward.hit({'a', 'b', 'c'}, VariationOrder::Backward));
    CHECK(heard == std::vector{5, 2, 1, 5});
}

TEST_CASE("Sounds never offered together keep their own turns", "[core][variations][3915]") {
    Sounds drum{.variations = {{'s', 1}, {'t', 2}, {'h', 1}, {'i', 2}}};
    std::vector<int> soft, hard;
    for (int i = 0; i < 3; ++i) {
        soft.push_back(drum.hit({'s', 't'}));
        hard.push_back(drum.hit({'h', 'i'}));
    }
    CHECK(soft == std::vector{1, 2, 1});
    CHECK(hard == std::vector{1, 2, 1});
}

TEST_CASE("Random plays everything, never one twice in a row, the same after each restart",
          "[core][variations][3915]") {
    Sounds sounds{.variations = {{'a', 1}, {'b', 2}, {'c', 128}}};
    const auto run = [&sounds] {
        std::vector<int> heard;
        for (int i = 0; i < 64; ++i)
            heard.push_back(sounds.hit({'a', 'b', 'c'}, VariationOrder::Random));
        return heard;
    };
    const auto first = run();
    CHECK(std::set<int>(first.begin(), first.end()) == std::set{1, 2, 128});
    for (size_t i = 1; i < first.size(); ++i)
        CHECK(first[i] != first[i - 1]);
    sounds.picker.restart();
    CHECK(run() == first);

    Sounds one{.variations = {{'a', 3}}};
    CHECK(one.hit({'a'}, VariationOrder::Random) == 3);
    CHECK(one.hit({'a'}, VariationOrder::Random) == 3);
}

TEST_CASE("A restart starts the order again", "[core][variations][3915]") {
    Sounds sounds{.variations = {{'a', 1}, {'b', 2}, {'c', 3}}};
    CHECK(sounds.hit({'a', 'b', 'c'}) == 1);
    CHECK(sounds.hit({'a', 'b', 'c'}) == 2);
    sounds.picker.restart();
    CHECK(sounds.hit({'a', 'b', 'c'}) == 1);
    CHECK(sounds.hit({'a', 'b', 'c'}) == 2);
}

TEST_CASE("Nothing offered picks nothing and takes no turn", "[core][variations][3915]") {
    Sounds sounds{.variations = {{'a', 1}, {'b', 2}}};
    CHECK(sounds.hit({'a', 'b'}) == 1);
    CHECK(sounds.hit({}) == 0);
    CHECK(sounds.hit({'a', 'b'}) == 2);
}
