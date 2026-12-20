// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/state/TransportExtensions.hpp"

// Buttons extensions add to the transport bar (#3673).

using namespace magda;

namespace {

TransportButton button(const juce::String& tooltip) {
    TransportButton b;
    b.tooltip = tooltip;
    b.iconSvg = R"(<svg viewBox="0 0 8 8"><rect width="8" height="8"/></svg>)";
    return b;
}

juce::StringArray ids() {
    juce::StringArray result;
    for (const auto& source : TransportExtensions::getInstance().buttons())
        result.add(source.id);
    return result;
}

struct Fixture {
    TransportExtensions& registry = TransportExtensions::getInstance();
    ~Fixture() {
        for (const auto& id : ids())
            registry.removeButton(id);
    }
};

}  // namespace

TEST_CASE("Transport buttons keep the order they were added in", "[extensions][transport]") {
    Fixture f;
    f.registry.addButton("sync", button("Sync"));
    f.registry.addButton("share", button("Share"));
    REQUIRE(ids() == juce::StringArray{"sync", "share"});
}

TEST_CASE("Adding a transport button again updates it in place", "[extensions][transport]") {
    Fixture f;
    f.registry.addButton("sync", button("Sync"));
    f.registry.addButton("share", button("Share"));

    auto updated = button("Sync: connected");
    updated.iconSvg = R"(<svg viewBox="0 0 8 8"><circle r="4"/></svg>)";
    f.registry.addButton("sync", updated);

    REQUIRE(ids() == juce::StringArray{"sync", "share"});
    const auto* sync = f.registry.find("sync");
    REQUIRE(sync != nullptr);
    REQUIRE(sync->tooltip == "Sync: connected");
    REQUIRE(sync->iconSvg == updated.iconSvg);
}

TEST_CASE("A transport button's status changes on its own", "[extensions][transport]") {
    Fixture f;
    f.registry.addButton("sync", button("Sync"));
    REQUIRE_FALSE(f.registry.find("sync")->status.has_value());

    f.registry.setStatus("sync", ColourRole::STATUS_SUCCESS);
    REQUIRE(f.registry.find("sync")->status == ColourRole::STATUS_SUCCESS);
    REQUIRE(f.registry.find("sync")->tooltip == "Sync");

    f.registry.setStatus("sync", std::nullopt);
    REQUIRE_FALSE(f.registry.find("sync")->status.has_value());

    f.registry.setStatus("unknown", ColourRole::STATUS_ERROR);
    REQUIRE(f.registry.find("unknown") == nullptr);
}

TEST_CASE("A removed transport button leaves no gap", "[extensions][transport]") {
    Fixture f;
    f.registry.addButton("a", button("A"));
    f.registry.addButton("b", button("B"));
    f.registry.addButton("c", button("C"));

    f.registry.removeButton("b");
    REQUIRE(ids() == juce::StringArray{"a", "c"});
    REQUIRE(f.registry.find("b") == nullptr);

    f.registry.removeButton("b");
    REQUIRE(ids() == juce::StringArray{"a", "c"});
}

TEST_CASE("A transport button's click gets the bounds it was clicked at",
          "[extensions][transport]") {
    Fixture f;
    juce::Rectangle<int> clickedAt;
    auto b = button("Sync");
    b.onClick = [&](juce::Rectangle<int> bounds) { clickedAt = bounds; };
    f.registry.addButton("sync", b);

    f.registry.find("sync")->onClick({10, 20, 28, 28});
    REQUIRE(clickedAt == juce::Rectangle<int>(10, 20, 28, 28));
}
