// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "magda/daw/ui/components/chain/layout/ChainInsertSlot.hpp"

// Where a chain's insert strip shows (#3635).

namespace {

using magda::daw::ui::findChainInsertSlot;
namespace chain_insert = magda::daw::ui::chain_insert;

constexpr int kHeader = 28;

// Three devices 200 tall with the track chain's 12px gaps.
const std::vector<juce::Rectangle<int>> kNodes{
    {0, 0, 150, 200}, {162, 0, 190, 200}, {364, 0, 150, 200}};

}  // namespace

TEST_CASE("A gap offers the index of the device after it, the strip centred once it opens",
          "[ui][chain][3635]") {
    const auto slot = findChainInsertSlot(kNodes, {156, 100}, kHeader);
    REQUIRE(slot);
    CHECK(slot->index == 1);
    // The gap runs from 150 to 162 + kOpenWidth once the devices after it slide.
    CHECK(slot->strip == juce::Rectangle<int>(156, chain_insert::kStripInset,
                                              chain_insert::kOpenWidth,
                                              200 - 2 * chain_insert::kStripInset));

    CHECK(findChainInsertSlot(kNodes, {360, 100}, kHeader)->index == 2);
}

TEST_CASE("The open gap keeps the strip from the edge before it to past the slid device's edge",
          "[ui][chain][3635]") {
    const auto slot = findChainInsertSlot(kNodes, {156, 100}, kHeader);
    REQUIRE(slot);
    CHECK(slot->openZone.getX() == 150 - chain_insert::kEdgeReach);
    CHECK(slot->openZone.getRight() == 162 + chain_insert::kOpenWidth + chain_insert::kEdgeReach);
    CHECK(slot->openZone.getY() == kHeader);
    CHECK(slot->openZone.contains(slot->strip.getCentre().withY(100)));
}

TEST_CASE("A gap's zone reaches a few pixels into the devices beside it and no further",
          "[ui][chain][3635]") {
    CHECK(findChainInsertSlot(kNodes, {150 - chain_insert::kEdgeReach, 100}, kHeader));
    CHECK_FALSE(findChainInsertSlot(kNodes, {150 - chain_insert::kEdgeReach - 1, 100}, kHeader));
    CHECK(findChainInsertSlot(kNodes, {162 + chain_insert::kEdgeReach - 1, 100}, kHeader));
    CHECK_FALSE(findChainInsertSlot(kNodes, {162 + chain_insert::kEdgeReach, 100}, kHeader));
}

TEST_CASE("The first device's left edge and the margin beside it offer index 0",
          "[ui][chain][3635][3804]") {
    const auto slot = findChainInsertSlot(kNodes, {3, 100}, kHeader);
    REQUIRE(slot);
    CHECK(slot->index == 0);
    CHECK(slot->strip.getX() == 0);
    CHECK(findChainInsertSlot(kNodes, {-chain_insert::kFirstLeadIn, 100}, kHeader) == slot);
    CHECK(findChainInsertSlot(kNodes, {chain_insert::kFirstEdgeReach - 1, 100}, kHeader) == slot);
    CHECK_FALSE(findChainInsertSlot(kNodes, {-chain_insert::kFirstLeadIn - 1, 100}, kHeader));
    CHECK_FALSE(findChainInsertSlot(kNodes, {chain_insert::kFirstEdgeReach, 100}, kHeader));
    // Open, it still holds the pointer where it opened the gap, in the margin too.
    CHECK(slot->openZone.contains(-chain_insert::kFirstLeadIn, 100));
}

TEST_CASE("The last device's right edge and the space past it offer the index after it",
          "[ui][chain][3912]") {
    const auto slot = findChainInsertSlot(kNodes, {514, 100}, kHeader);
    REQUIRE(slot);
    CHECK(slot->index == 3);
    CHECK(slot->strip.getX() == 514 + chain_insert::kLastLead);
    CHECK(slot->openZone.contains(slot->strip.getCentre().withY(100)));
    CHECK(findChainInsertSlot(kNodes, {514 - chain_insert::kEdgeReach, 100}, kHeader) == slot);
    CHECK(findChainInsertSlot(kNodes, {514 + chain_insert::kLastReach - 1, 100}, kHeader) == slot);
    CHECK_FALSE(findChainInsertSlot(kNodes, {514 - chain_insert::kEdgeReach - 1, 100}, kHeader));
    CHECK_FALSE(findChainInsertSlot(kNodes, {514 + chain_insert::kLastReach, 100}, kHeader));
}

TEST_CASE("No slot over a device header, a device body, or well past the last device",
          "[ui][chain][3635]") {
    CHECK_FALSE(findChainInsertSlot(kNodes, {156, kHeader - 1}, kHeader));
    CHECK(findChainInsertSlot(kNodes, {156, kHeader}, kHeader));
    CHECK_FALSE(findChainInsertSlot(kNodes, {250, 100}, kHeader));
    CHECK_FALSE(findChainInsertSlot(kNodes, {540, 100}, kHeader));
    CHECK_FALSE(findChainInsertSlot({}, {0, 100}, kHeader));
}

TEST_CASE("An open slot is found again from the devices laid out with its gap open",
          "[ui][chain][3635]") {
    using magda::daw::ui::openChainInsertSlot;
    const auto closed = findChainInsertSlot(kNodes, {156, 100}, kHeader);
    REQUIRE(closed);

    auto open = kNodes;
    for (std::size_t i = 1; i < open.size(); ++i)
        open[i].translate(chain_insert::kOpenWidth, 0);
    CHECK(openChainInsertSlot(open, 1, kHeader) == closed);
    // Nothing slides for the slot after the last device.
    CHECK(openChainInsertSlot(kNodes, 3, kHeader) ==
          findChainInsertSlot(kNodes, {514, 100}, kHeader));
    CHECK_FALSE(openChainInsertSlot(open, 4, kHeader));
    CHECK_FALSE(openChainInsertSlot({}, 0, kHeader));
}

TEST_CASE("The margin beside the view counts only while the chain is not scrolled",
          "[ui][chain][3635][3804]") {
    using magda::daw::ui::isChainPointInView;
    const juce::Rectangle<int> view(0, 0, 400, 200);

    CHECK(isChainPointInView(view, {0, 0}, {-chain_insert::kFirstLeadIn, 100}));
    CHECK_FALSE(isChainPointInView(view, {0, 0}, {-chain_insert::kFirstLeadIn - 1, 100}));
    CHECK_FALSE(isChainPointInView(view, {0, 0}, {400, 100}));

    // Scrolled 4px: the first device's edge is cut off at the view's left.
    CHECK_FALSE(isChainPointInView(view, {-4, 0}, {-2, 100}));
    CHECK_FALSE(isChainPointInView(view, {-4, 0}, {3, 100}));
    CHECK(isChainPointInView(view, {-4, 0}, {4, 100}));
}
