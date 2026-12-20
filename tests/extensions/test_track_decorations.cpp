// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/state/TrackDecorations.hpp"

// Marks extensions put on tracks (#3674).

using namespace magda;

namespace {

struct Fixture {
    TrackManager& tm = TrackManager::getInstance();
    TrackDecorations& decorations = TrackDecorations::getInstance();
    TrackId track;

    Fixture() {
        tm.clearAllTracks();
        track = tm.createTrack("Vox", TrackType::Media);
    }
    ~Fixture() {
        for (const auto* source : {"a", "b", "collab"})
            decorations.clearSource(source);
        tm.clearAllTracks();
    }
};

TrackDecoration edged(juce::Colour colour) {
    TrackDecoration d;
    d.edge = colour;
    return d;
}

}  // namespace

TEST_CASE("A decoration is set, updated and cleared", "[extensions][track-decorations]") {
    Fixture f;
    REQUIRE(f.decorations.on(f.track).empty());

    f.decorations.set("a", f.track, edged(juce::Colours::red));
    REQUIRE(f.decorations.on(f.track).size() == 1);
    REQUIRE(f.decorations.on(f.track).front().edge == juce::Colours::red);

    TrackDecoration badged;
    badged.badge = TrackBadge{"LR", {}, juce::Colours::orange};
    badged.tooltipLines.add("Edited by LR");
    f.decorations.set("a", f.track, badged);
    const auto on = f.decorations.on(f.track);
    REQUIRE(on.size() == 1);
    REQUIRE_FALSE(on.front().edge.has_value());
    REQUIRE(on.front().badge->text == "LR");
    REQUIRE(f.decorations.tooltipLines(f.track) == juce::StringArray{"Edited by LR"});

    f.decorations.clear("a", f.track);
    REQUIRE(f.decorations.on(f.track).empty());
    REQUIRE(f.decorations.tooltipLines(f.track).isEmpty());
}

TEST_CASE("Decorations from different sources stack in source order",
          "[extensions][track-decorations]") {
    Fixture f;
    f.decorations.set("b", f.track, edged(juce::Colours::blue));
    f.decorations.set("a", f.track, edged(juce::Colours::red));

    auto on = f.decorations.on(f.track);
    REQUIRE(on.size() == 2);
    REQUIRE(on[0].edge == juce::Colours::red);
    REQUIRE(on[1].edge == juce::Colours::blue);

    // One source's update leaves the other's alone.
    f.decorations.set("b", f.track, edged(juce::Colours::green));
    on = f.decorations.on(f.track);
    REQUIRE(on[0].edge == juce::Colours::red);
    REQUIRE(on[1].edge == juce::Colours::green);

    f.decorations.clearSource("a");
    on = f.decorations.on(f.track);
    REQUIRE(on.size() == 1);
    REQUIRE(on[0].edge == juce::Colours::green);
}

TEST_CASE("A track is locked while any source locks it", "[extensions][track-decorations]") {
    Fixture f;
    REQUIRE_FALSE(f.decorations.isLocked(f.track));

    TrackDecoration lock;
    lock.locked = true;
    f.decorations.set("collab", f.track, lock);
    f.decorations.set("a", f.track, edged(juce::Colours::red));
    REQUIRE(f.decorations.isLocked(f.track));

    f.decorations.clear("a", f.track);
    REQUIRE(f.decorations.isLocked(f.track));
    f.decorations.clear("collab", f.track);
    REQUIRE_FALSE(f.decorations.isLocked(f.track));
}

TEST_CASE("Decorations survive a rename and a move, and go with the track",
          "[extensions][track-decorations]") {
    Fixture f;
    const auto other = f.tm.createTrack("Bass", TrackType::Media);
    f.decorations.set("a", f.track, edged(juce::Colours::red));
    f.decorations.highlight(f.track, juce::Colours::yellow, 0.0);

    f.tm.setTrackName(f.track, "Lead Vox");
    f.tm.moveTrack(f.track, 1);
    REQUIRE(f.decorations.on(f.track).size() == 1);

    f.tm.deleteTrack(f.track);
    REQUIRE(f.decorations.on(f.track).empty());
    REQUIRE_FALSE(f.decorations.highlightAt(f.track, 10.0).has_value());
    REQUIRE(f.tm.getTrack(other) != nullptr);
}

TEST_CASE("A highlight fades out over a second", "[extensions][track-decorations]") {
    Fixture f;
    f.decorations.highlight(f.track, juce::Colours::yellow, 1000.0);

    const auto start = f.decorations.highlightAt(f.track, 1000.0);
    REQUIRE(start.has_value());
    REQUIRE(start->getAlpha() == 255);

    const auto half = f.decorations.highlightAt(f.track, 1500.0);
    REQUIRE(half.has_value());
    REQUIRE(half->getAlpha() > 100);
    REQUIRE(half->getAlpha() < 155);
    REQUIRE(f.decorations.anyHighlightAt(1500.0));

    REQUIRE_FALSE(f.decorations.highlightAt(f.track, 2000.0).has_value());
    REQUIRE_FALSE(f.decorations.anyHighlightAt(2000.0));
}
