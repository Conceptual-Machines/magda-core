// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <set>

#include "magda/daw/ui/state/TrackRowExtensions.hpp"

using magda::TrackId;
using magda::TrackLaneOverlay;
using magda::TrackRowExtensions;
using magda::TrackRowParts;
using magda::TrackRowSource;

namespace {

class CountingOverlay final : public TrackLaneOverlay {
  public:
    void trackChanged() override {
        ++changes;
    }
    void trackRemoved() override {
        if (removed != nullptr)
            removed->insert(track);
    }
    TrackId track = magda::INVALID_TRACK_ID;
    int changes = 0;
    std::set<TrackId>* removed = nullptr;
};

TrackRowSource<TrackLaneOverlay> overlaySource(const juce::String& id, std::uint64_t serial,
                                               std::set<TrackId>* removed = nullptr) {
    return {id, serial, {}, [removed](TrackId track) {
                auto overlay = std::make_unique<CountingOverlay>();
                overlay->track = track;
                overlay->removed = removed;
                return std::unique_ptr<TrackLaneOverlay>(std::move(overlay));
            }};
}

TrackLaneOverlay* partOn(const TrackRowParts<TrackLaneOverlay>& parts, const juce::String& id,
                         TrackId track) {
    const auto it = parts.all().find({id, track});
    return it == parts.all().end() ? nullptr : it->second.component.get();
}

const auto allExist = [](TrackId) { return true; };

}  // namespace

TEST_CASE("Accessory heights add up over the shown registrations", "[extensions][3577]") {
    auto& extensions = TrackRowExtensions::getInstance();
    const auto create = [](TrackId) { return std::make_unique<magda::TrackHeaderAccessory>(); };
    extensions.addAccessory("test.a", {[](TrackId) { return 20; }, create});
    extensions.addAccessory("test.b", {[](TrackId track) { return track == 2 ? 14 : 0; }, create});

    CHECK(extensions.accessoryHeight(1) == 20);
    CHECK(extensions.accessoryHeight(2) == 34);

    extensions.setShown("test.a", false);
    CHECK_FALSE(extensions.isShown("test.a"));
    CHECK(extensions.accessoryHeight(2) == 14);
    CHECK(extensions.accessorySources().size() == 1);

    extensions.setShown("test.a", true);
    extensions.remove("test.b");
    CHECK(extensions.accessoryHeight(2) == 20);

    extensions.remove("test.a");
    CHECK(extensions.accessoryHeight(1) == 0);
    CHECK(extensions.accessorySources().empty());
}

TEST_CASE("A row's components follow it through a reorder", "[extensions][3577]") {
    TrackRowParts<TrackLaneOverlay> parts;
    const std::vector sources{overlaySource("test.overlay", 1)};

    CHECK(parts.sync(sources, {1, 2, 3}, allExist).size() == 3);
    auto* onTwo = partOn(parts, "test.overlay", 2);
    REQUIRE(onTwo != nullptr);

    CHECK(parts.sync(sources, {3, 2, 1}, allExist).empty());
    CHECK(partOn(parts, "test.overlay", 2) == onTwo);
}

TEST_CASE("A folded row drops its component; a deleted track hears it first",
          "[extensions][3577]") {
    std::set<TrackId> removed;
    TrackRowParts<TrackLaneOverlay> parts;
    const std::vector sources{overlaySource("test.overlay", 1, &removed)};
    parts.sync(sources, {1, 2, 3}, allExist);

    // Track 2 is folded away, track 3 is deleted.
    parts.sync(sources, {1}, [](TrackId track) { return track != 3; });
    CHECK(parts.all().size() == 1);
    CHECK(removed == std::set<TrackId>{3});

    CHECK(parts.sync(sources, {1, 2}, allExist).size() == 1);
}

TEST_CASE("Registering an id again remakes its components", "[extensions][3577]") {
    TrackRowParts<TrackLaneOverlay> parts;
    parts.sync({overlaySource("test.overlay", 1)}, {1}, allExist);
    CHECK(parts.sync({overlaySource("test.overlay", 2)}, {1}, allExist).size() == 1);
    CHECK(parts.sync({}, {1}, allExist).empty());
    CHECK(parts.all().empty());
}

TEST_CASE("An accessory leaves the rows it asks no height on", "[extensions][3577]") {
    int heightOnTwo = 12;
    TrackRowSource<magda::TrackHeaderAccessory> source{
        "test.accessory", 1, [&heightOnTwo](TrackId track) { return track == 2 ? heightOnTwo : 8; },
        [](TrackId) { return std::make_unique<magda::TrackHeaderAccessory>(); }};
    TrackRowParts<magda::TrackHeaderAccessory> parts;

    parts.sync({source}, {1, 2}, allExist);
    CHECK(parts.all().at({"test.accessory", 2}).height == 12);

    heightOnTwo = 0;
    parts.sync({source}, {1, 2}, allExist);
    CHECK(parts.all().size() == 1);
    CHECK(parts.all().at({"test.accessory", 1}).height == 8);
}

TEST_CASE("A track change reaches only that track's components", "[extensions][3577]") {
    TrackRowParts<TrackLaneOverlay> parts;
    parts.sync({overlaySource("test.overlay", 1)}, {1, 2}, allExist);
    parts.trackChanged(2);
    CHECK(static_cast<CountingOverlay*>(partOn(parts, "test.overlay", 1))->changes == 0);
    CHECK(static_cast<CountingOverlay*>(partOn(parts, "test.overlay", 2))->changes == 1);
}

TEST_CASE("An overlay takes no mouse clicks unless it asks for them", "[extensions][3577]") {
    auto& extensions = TrackRowExtensions::getInstance();
    const auto create = [](TrackId) { return std::make_unique<TrackLaneOverlay>(); };
    extensions.addOverlay("test.passive", {false, create});
    extensions.addOverlay("test.active", {true, create});

    for (const auto& source : extensions.overlaySources()) {
        const auto overlay = source.make(1);
        bool self = false;
        bool children = false;
        overlay->getInterceptsMouseClicks(self, children);
        CHECK(self == (source.id == "test.active"));
        CHECK(children == (source.id == "test.active"));
    }

    extensions.remove("test.passive");
    extensions.remove("test.active");
    CHECK(extensions.overlaySources().empty());
}
