// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Transport bar layout (#2071 / #2074, one row in #3206). The decision about
// what fits is pure arithmetic over (width, height, measured text, spacing
// density), so it can be asserted without a window. The companion
// test_transport_layout_juce.cpp runs the same assertions against the widths
// the shipped fonts actually produce.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstdlib>
#include <vector>

#include "magda/daw/ui/layout/LayoutConfig.hpp"
#include "magda/daw/ui/panels/TransportLayout.hpp"

using magda::LayoutConfig;
using magda::TransportSlot;
using namespace magda::daw::ui::transport;

namespace {

// Roughly what the shipped Inter measures at the default font scale. The tests
// that matter sweep around these rather than leaning on the exact numbers.
TextWidths nominalText() {
    TextWidths text;
    text.timecodeBox = 104;
    text.headlineTimecodeBox = 141;
    text.clock = 50;
    text.tempo = 49;
    text.timeSigNumerator = 20;
    text.timeSigDenominator = 16;
    text.rangeCaption = 22;
    text.memoryCaption = 19;
    text.memoryTime = 65;
    text.cpuTitle = 17;
    text.cpuValue = 40;
    text.gridDivision = 30;
    text.gridToggle = 26;
    text.banner = 106;
    return text;
}

constexpr int kWide = 2000;

int defaultTransportHeight() {
    return LayoutConfig::getInstance().transportHeight;
}

Layout at(int width, float density = 1.0f) {
    return compute(width, defaultTransportHeight(), nominalText(), density);
}

bool everythingShowing(const Layout& l) {
    for (auto section : kDropOrder)
        if (!l.isVisible(section))
            return false;
    return !l.overflowVisible;
}

// Nothing has gone into the overflow menu; collapsed sections still show.
bool nothingDropped(const Layout& l) {
    return l.navVisible && l.loopVisible && l.punchVisible && l.selLoopTimesVisible &&
           l.gridVisible && l.rightClusterVisible && !l.overflowVisible;
}

// The horizontal extent of every group on screen, in left-to-right order.
std::vector<juce::Rectangle<int>> groupsOf(const Layout& l) {
    juce::Rectangle<int> buttons = l.play;
    for (const auto& r :
         {l.home, l.prev, l.next, l.stop, l.record, l.punchFrame, l.automationWrite, l.loop})
        if (!r.isEmpty())
            buttons = buttons.getUnion(r);

    std::vector<juce::Rectangle<int>> groups{buttons};
    for (const auto& r : {l.tempoFrame, l.cursorFrame, l.selectionFrame, l.loopFrame, l.aiConsole,
                          l.gridFrame, l.memoryFrame, l.qwerty, l.cpu, l.overflow})
        if (!r.isEmpty())
            groups.push_back(r);
    std::sort(groups.begin(), groups.end(),
              [](const auto& a, const auto& b) { return a.getX() < b.getX(); });
    return groups;
}

std::vector<int> gapsBetween(const std::vector<juce::Rectangle<int>>& groups) {
    std::vector<int> gaps;
    for (size_t i = 1; i < groups.size(); ++i)
        gaps.push_back(groups[i].getX() - groups[i - 1].getRight());
    return gaps;
}

}  // namespace

// ---------------------------------------------------------------------------
// What fits. #2071 was the overflow button showing from the first frame.
// ---------------------------------------------------------------------------

TEST_CASE("Nothing drops into the overflow menu at the window MAGDA opens at",
          "[ui][transport-layout]") {
    const auto l = at(LayoutConfig::defaultWindowWidth);
    REQUIRE(nothingDropped(l));
    REQUIRE(l.overflow.isEmpty());
}

TEST_CASE("A wide bar shows everything at full size", "[ui][transport-layout]") {
    const auto l = at(kWide);
    REQUIRE(everythingShowing(l));
    REQUIRE_FALSE(l.memoryMeter.isEmpty());
    REQUIRE_FALSE(l.clock.isEmpty());
    REQUIRE_FALSE(l.selectionEnd.isEmpty());
    REQUIRE_FALSE(l.loopEnd.isEmpty());
}

TEST_CASE("Everything sits on one row", "[ui][transport-layout]") {
    const int height = defaultTransportHeight();
    const auto l = at(kWide);
    for (const auto& r :
         {l.play,        l.punchIn,     l.punchOut,         l.link,           l.tempo,
          l.playhead,    l.clock,       l.selectionCaption, l.selectionStart, l.selectionEnd,
          l.loopCaption, l.loopStart,   l.loopEnd,          l.gridDivision,   l.autoGrid,
          l.snap,        l.memoryMeter, l.capture,          l.qwerty,         l.cpuTitle,
          l.cpuValue}) {
        REQUIRE(r.getY() >= 0);
        REQUIRE(r.getBottom() <= height);
    }
    REQUIRE(l.selectionStart.getY() == l.loopStart.getY());
    REQUIRE(l.selectionEnd.getRight() <= l.loopCaption.getX());
    REQUIRE(l.selectionCaption.getRight() <= l.selectionStart.getX());
    REQUIRE(l.loopStart.getRight() <= l.loopEnd.getX());
    REQUIRE(l.autoGrid.getY() == l.snap.getY());
    REQUIRE(l.playhead.getRight() <= l.clock.getX());
    REQUIRE(l.cpuTitle.getRight() <= l.cpuValue.getX());
}

// ---------------------------------------------------------------------------
// The drop order.
// ---------------------------------------------------------------------------

TEST_CASE("Sections collapse and drop in the declared order as the panel narrows",
          "[ui][transport-layout]") {
    std::vector<Section> dropped;
    for (int width = kWide; width >= 200; --width) {
        const auto l = at(width);
        for (auto section : kDropOrder)
            if (!l.isVisible(section) &&
                std::find(dropped.begin(), dropped.end(), section) == dropped.end())
                dropped.push_back(section);
    }
    REQUIRE(dropped == std::vector<Section>(kDropOrder.begin(), kDropOrder.end()));
}

TEST_CASE("A section that is on stays on as the panel widens", "[ui][transport-layout]") {
    Layout narrower = at(200);
    for (int width = 201; width <= kWide; ++width) {
        const auto wider = at(width);
        INFO("width " << width);
        for (auto section : kDropOrder)
            REQUIRE((wider.isVisible(section) || !narrower.isVisible(section)));
        narrower = wider;
    }
}

TEST_CASE("The overflow button stands in for the right-hand cluster", "[ui][transport-layout]") {
    for (int width = 300; width <= kWide; width += 3) {
        const auto l = at(width);
        INFO("width " << width);
        REQUIRE(l.overflowVisible == !l.rightClusterVisible);
        REQUIRE(l.overflow.isEmpty() == l.rightClusterVisible);
    }
}

TEST_CASE("A dropped section leaves no rectangle behind", "[ui][transport-layout]") {
    const auto l = at(400);

    REQUIRE(l.overflowVisible);
    REQUIRE(l.home.isEmpty());
    REQUIRE(l.loop.isEmpty());
    REQUIRE(l.punchFrame.isEmpty());
    REQUIRE(l.punchIn.isEmpty());
    REQUIRE(l.selectionStart.isEmpty());
    REQUIRE(l.loopStart.isEmpty());
    REQUIRE(l.autoGrid.isEmpty());
    REQUIRE(l.memoryFrame.isEmpty());
    REQUIRE(l.capture.isEmpty());
    REQUIRE(l.cpu.isEmpty());
    REQUIRE(l.qwerty.isEmpty());
    REQUIRE(l.clock.isEmpty());

    // The transport is still a transport.
    REQUIRE_FALSE(l.play.isEmpty());
    REQUIRE_FALSE(l.tempo.isEmpty());
    REQUIRE_FALSE(l.playhead.isEmpty());
}

// ---------------------------------------------------------------------------
// What a collapsed section keeps.
// ---------------------------------------------------------------------------

TEST_CASE("Collapsed sections keep their controls", "[ui][transport-layout]") {
    for (int width = kWide; width >= 400; --width) {
        const auto l = at(width);
        INFO("width " << width);
        if (l.punchVisible) {
            REQUIRE_FALSE(l.punchIn.isEmpty());
            REQUIRE_FALSE(l.punchOut.isEmpty());
        }
        if (l.selLoopTimesVisible) {
            REQUIRE_FALSE(l.selectionStart.isEmpty());
            REQUIRE_FALSE(l.loopStart.isEmpty());
            REQUIRE(l.selectionEnd.isEmpty() == !l.rangeEndVisible);
            REQUIRE(l.loopEnd.isEmpty() == !l.rangeEndVisible);
        }
        REQUIRE(l.clock.isEmpty() == !l.clockVisible);
        REQUIRE_FALSE(l.link.isEmpty());
        const int lettered = link_chip::widthForHeight(l.link.getHeight());
        REQUIRE((l.link.getWidth() >= lettered) == l.linkLetteringVisible);
    }
}

// ---------------------------------------------------------------------------
// Placement: what the fit decision counted is what the groups occupy.
// ---------------------------------------------------------------------------

TEST_CASE("Groups never overlap and stay inside the bar", "[ui][transport-layout]") {
    for (int width = 600; width <= kWide; width += 7) {
        const auto l = at(width);
        INFO("width " << width);
        const auto groups = groupsOf(l);
        REQUIRE(groups.front().getX() >= 0);
        REQUIRE(groups.back().getRight() <= width);
        for (int gap : gapsBetween(groups))
            REQUIRE(gap >= 0);
    }
}

TEST_CASE("The automation-write banner sits in a gap", "[ui][transport-layout]") {
    for (int width = 600; width <= 2400; width += 13) {
        const auto l = at(width);
        INFO("width " << width);
        if (!l.automationWriteLabelFits) {
            REQUIRE(l.automationWriteLabel.isEmpty());
            continue;
        }
        REQUIRE(l.automationWriteLabel.getWidth() >= nominalText().banner);
        for (const auto& group : groupsOf(l))
            REQUIRE_FALSE(group.intersects(l.automationWriteLabel));
    }
}

TEST_CASE("The time and tempo groups are centred in the slack", "[ui][transport-layout]") {
    const auto l = at(kWide);
    const int leftEdge = l.loop.getRight();
    const int centreStart = l.tempoFrame.getX();
    const int centreEnd = l.loopFrame.getRight();
    const int rightEdge = l.aiConsole.getX();
    REQUIRE(std::abs((centreStart - leftEdge) - (rightEdge - centreEnd)) <= 1);
    REQUIRE(centreStart - leftEdge > 20);
}

// ---------------------------------------------------------------------------
// Density.
// ---------------------------------------------------------------------------

TEST_CASE("Spacing density moves the layout with it", "[ui][transport-layout]") {
    const auto compact = at(LayoutConfig::defaultWindowWidth, 0.6f);
    const auto normal = at(LayoutConfig::defaultWindowWidth, 1.0f);
    // The widest spacing needs a wider window than the one MAGDA opens at.
    const auto spacious = at(1400, 1.4f);

    REQUIRE(nothingDropped(compact));
    REQUIRE(nothingDropped(normal));
    REQUIRE(nothingDropped(spacious));

    REQUIRE(compact.home.getX() < normal.home.getX());
    REQUIRE(normal.home.getX() < spacious.home.getX());

    const auto framePad = [](const Layout& l) { return l.link.getX() - l.tempoFrame.getX(); };
    REQUIRE(framePad(compact) < framePad(normal));
    REQUIRE(framePad(normal) < framePad(spacious));
}

TEST_CASE("The Link chip leads the tempo group", "[ui][transport-layout]") {
    const auto l = at(kWide);

    REQUIRE_FALSE(l.link.isEmpty());
    REQUIRE(l.tempoFrame.contains(l.link));
    REQUIRE(l.link.getRight() < l.tempo.getX());
}

TEST_CASE("MEM switches from its dot and caption, not its meter", "[ui][transport-layout]") {
    const auto l = at(kWide);
    const auto target = memorySwitch(l);

    REQUIRE(target.contains(l.memoryDot.getCentre()));
    REQUIRE(target.contains(l.memoryCaption.getCentre()));
    REQUIRE_FALSE(target.intersects(l.memoryMeter));
    REQUIRE_FALSE(target.intersects(l.memoryTime));
    REQUIRE_FALSE(target.intersects(l.capture));

    REQUIRE(memorySwitch(at(400)).isEmpty());
}

// ---------------------------------------------------------------------------
// The AI console's button, stacked punch and the floating Back to Arrangement (#3836).
// ---------------------------------------------------------------------------

TEST_CASE("The AI console button leads the right segment at every width",
          "[ui][transport-layout][ai-console]") {
    for (int width = 600; width <= kWide; width += 7) {
        const auto l = at(width);
        INFO("width " << width);
        REQUIRE_FALSE(l.aiConsole.isEmpty());
        REQUIRE(l.aiConsole.getRight() <= width);
        const auto& next = l.gridVisible           ? l.gridFrame
                           : l.rightClusterVisible ? l.memoryFrame
                                                   : l.overflow;
        REQUIRE(l.aiConsole.getRight() < next.getX());
        REQUIRE(l.aiConsole.getX() >= l.cursorFrame.getRight());
    }
}

TEST_CASE("With the AI console off its button takes no space",
          "[ui][transport-layout][ai-console]") {
    const auto without =
        compute(kWide, defaultTransportHeight(), nominalText(), 1.0f, {}, /*aiConsole=*/false);
    REQUIRE(without.aiConsole.isEmpty());
    REQUIRE(without.gridFrame == at(kWide).gridFrame);

    bool gaveRoomBack = false;
    for (int width = 300; width <= kWide; ++width) {
        const auto off = compute(width, defaultTransportHeight(), nominalText(), 1.0f, {}, false);
        gaveRoomBack |= off.rightClusterVisible && !at(width).rightClusterVisible;
    }
    REQUIRE(gaveRoomBack);
}

TEST_CASE("Punch in is stacked above punch out", "[ui][transport-layout]") {
    const auto l = at(kWide);
    REQUIRE(l.punchIn.getX() == l.punchOut.getX());
    REQUIRE(l.punchIn.getBottom() <= l.punchOut.getY());
    REQUIRE(l.punchFrame.contains(l.punchIn));
    REQUIRE(l.punchFrame.contains(l.punchOut));
    REQUIRE(l.punchIn.getHeight() == l.punchOut.getHeight());
}

TEST_CASE("Punch is a button tile between record and automation write", "[ui][transport-layout]") {
    for (int width = 400; width <= kWide; ++width) {
        const auto l = at(width);
        INFO("width " << width);
        const int gap = l.record.getX() - l.stop.getRight();
        if (l.punchVisible) {
            REQUIRE(l.punchFrame == l.record.withX(l.record.getRight() + gap));
            REQUIRE(l.automationWrite.getX() == l.punchFrame.getRight() + gap);
        } else {
            REQUIRE(l.automationWrite.getX() == l.record.getRight() + gap);
        }
    }
}

TEST_CASE("Back to Arrangement floats after the buttons, and over punch when there is no gap",
          "[ui][transport-layout]") {
    bool floated = false;
    bool covered = false;
    for (int width = 400; width <= kWide; ++width) {
        const auto l = at(width);
        INFO("width " << width);
        if (l.backToArrangement.isEmpty()) {
            REQUIRE_FALSE(l.punchVisible);
            continue;
        }
        REQUIRE_FALSE(l.backToArrangement.intersects(l.tempoFrame));
        if (l.punchVisible && l.backToArrangement.intersects(l.punchFrame)) {
            covered = true;
            REQUIRE(l.backToArrangement.contains(l.punchIn));
            REQUIRE(l.backToArrangement.contains(l.punchOut));
        } else if (l.punchVisible) {
            floated = true;
            REQUIRE(l.backToArrangement.getX() > l.loop.getRight());
        }
        REQUIRE_FALSE(l.backToArrangement.intersects(l.automationWriteLabel));
    }
    REQUIRE(floated);
    REQUIRE(covered);
}

// ---------------------------------------------------------------------------
// Buttons extensions add (#3673).
// ---------------------------------------------------------------------------

namespace {

Layout withExtensions(int width, int buttons) {
    return compute(
        width, defaultTransportHeight(), nominalText(), 1.0f,
        std::vector<TransportSlot>(static_cast<std::size_t>(buttons), TransportSlot::BeforeMemory));
}

Layout withSlots(int width, std::vector<TransportSlot> slots) {
    return compute(width, defaultTransportHeight(), nominalText(), 1.0f, slots);
}

}  // namespace

TEST_CASE("Extension buttons sit in the right-hand cluster, in their order",
          "[ui][transport-layout][extensions]") {
    const auto l = withExtensions(kWide, 3);
    REQUIRE(l.extensions.size() == 3);
    for (size_t i = 0; i < l.extensions.size(); ++i) {
        const auto& r = l.extensions[i];
        REQUIRE(r.getWidth() == l.qwerty.getWidth());
        REQUIRE(r.getY() == l.qwerty.getY());
        REQUIRE(r.getX() >= l.gridFrame.getRight());
        REQUIRE(r.getRight() <= l.memoryFrame.getX());
        if (i > 0)
            REQUIRE(l.extensions[i - 1].getRight() < r.getX());
    }
}

TEST_CASE("Each extension button sits in the slot it names, in its order",
          "[ui][transport-layout][extensions]") {
    using enum TransportSlot;
    const auto l = withSlots(kWide, {BeforeCpu, AfterCpu, BeforeMemory, BeforeQwerty, BeforeCpu});
    REQUIRE(l.extensions.size() == 5);
    for (const auto& r : l.extensions) {
        REQUIRE(r.getWidth() == l.qwerty.getWidth());
        REQUIRE(r.getY() == l.qwerty.getY());
    }
    const auto& e = l.extensions;
    REQUIRE(e[2].getX() >= l.gridFrame.getRight());
    REQUIRE(e[2].getRight() <= l.memoryFrame.getX());
    REQUIRE(e[3].getX() >= l.memoryFrame.getRight());
    REQUIRE(e[3].getRight() <= l.qwerty.getX());
    REQUIRE(e[0].getX() >= l.qwerty.getRight());
    REQUIRE(e[0].getRight() < e[4].getX());
    REQUIRE(e[4].getRight() <= l.cpu.getX());
    REQUIRE(e[1].getX() >= l.cpu.getRight());
    REQUIRE(e[1].getRight() <= kWide);
}

TEST_CASE("With no extension buttons the bar is unchanged", "[ui][transport-layout][extensions]") {
    for (int width = 400; width <= kWide; width += 11) {
        const auto before = at(width);
        const auto after = withExtensions(width, 0);
        INFO("width " << width);
        REQUIRE(after.extensions.empty());
        REQUIRE(after.rightClusterVisible == before.rightClusterVisible);
        REQUIRE(after.qwerty == before.qwerty);
        REQUIRE(after.cpu == before.cpu);
        REQUIRE(after.gridFrame == before.gridFrame);
    }
}

TEST_CASE("Extension buttons go into the overflow menu with the right-hand cluster",
          "[ui][transport-layout][extensions]") {
    bool sawOverflowOnlyWithButtons = false;
    for (int width = 300; width <= kWide; width += 3) {
        const auto l = withExtensions(width, 4);
        INFO("width " << width);
        REQUIRE(l.overflowVisible == !l.rightClusterVisible);
        REQUIRE(l.extensions.size() == (l.rightClusterVisible ? 4u : 0u));
        if (l.overflowVisible && !at(width).overflowVisible)
            sawOverflowOnlyWithButtons = true;

        auto groups = groupsOf(l);
        groups.insert(groups.end(), l.extensions.begin(), l.extensions.end());
        std::sort(groups.begin(), groups.end(),
                  [](const auto& a, const auto& b) { return a.getX() < b.getX(); });
        if (width >= 600) {
            REQUIRE(groups.back().getRight() <= width);
            for (size_t i = 1; i < groups.size(); ++i)
                REQUIRE(groups[i - 1].getRight() <= groups[i].getX());
        }
    }
    // The buttons take room, so the cluster folds at a width that held it without them.
    REQUIRE(sawOverflowOnlyWithButtons);
}
