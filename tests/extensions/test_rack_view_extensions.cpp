// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "magda/daw/core/RackInfo.hpp"
#include "magda/daw/core/RackSnapshot.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/ui/state/RackViewExtensions.hpp"

// Views extensions add to racks (#3579).

using namespace magda;

namespace {

class ListingView final : public RackViewComponent {
  public:
    explicit ListingView(const RackSnapshot& rack) : seen(rack) {}
    void rackChanged(const RackSnapshot& rack) override {
        seen = rack;
        ++changes;
    }
    void rackRemoved() override {
        if (removed != nullptr)
            ++*removed;
    }
    RackSnapshot seen;
    int changes = 0;
    int* removed = nullptr;
};

DeviceInfo effect(const juce::String& name) {
    DeviceInfo device;
    device.name = name;
    device.pluginId = "magda_filter";
    device.format = PluginFormat::Internal;
    device.parameters.push_back(ParameterInfo(0, "Cutoff", "Hz", 20.0f, 20000.0f, 1000.0f));
    return device;
}

struct Fixture {
    TrackManager& tm = TrackManager::getInstance();
    TrackId trackId;
    RackId rackId;
    ChainNodePath rackPath;
    ChainId firstChain;
    ChainId secondChain;
    DeviceId filterId;
    DeviceId delayId;

    Fixture() {
        tm.clearAllTracks();
        trackId = tm.createTrack("FX", TrackType::Media);
        rackId = tm.addRackToTrack(trackId, "Bus");
        rackPath = ChainNodePath::rack(trackId, rackId);
        REQUIRE(tm.getRackByPath(rackPath) != nullptr);
        firstChain = tm.getRackByPath(rackPath)->chains.front().id;
        secondChain = tm.addChainToRack(rackPath, "Second");
        filterId = tm.addDeviceToChainByPath(rackPath.withChain(firstChain), effect("Filter"));
        delayId = tm.addDeviceToChainByPath(rackPath.withChain(firstChain), effect("Delay"));
    }

    ~Fixture() {
        RackViewExtensions::getInstance().remove("test.listing");
        RackViewExtensions::getInstance().remove("test.declines");
        tm.clearAllTracks();
    }

    /// Registers a view on every rack, keeping what it made.
    void registerListing(std::vector<ListingView*>& made, int* removed = nullptr) {
        RackViewExtensions::getInstance().add(
            "test.listing",
            {"Listing", {}, 160, [&made, removed](const ChainNodePath&, const RackSnapshot& rack) {
                 auto view = std::make_unique<ListingView>(rack);
                 view->removed = removed;
                 made.push_back(view.get());
                 return std::unique_ptr<RackViewComponent>(std::move(view));
             }});
    }
};

}  // namespace

TEST_CASE("A rack view lists its rack's chains and devices", "[extensions][rackview][3579]") {
    Fixture f;
    std::vector<ListingView*> made;
    f.registerListing(made);
    RackViewHost host(f.rackPath, {});

    REQUIRE(host.views().size() == 1);
    REQUIRE(made.size() == 1);
    const auto& rack = made.front()->seen;
    CHECK(rack.id == f.rackId);
    REQUIRE(rack.chains.size() == 2);
    CHECK(rack.chains[1].name == "Second");
    REQUIRE(rack.chains[0].elements.size() == 2);
    const auto& filter = rack.chains[0].elements[0].device;
    CHECK(filter.id == f.filterId);
    CHECK(filter.pluginId == "magda_filter");
    CHECK_FALSE(filter.parameters.empty());
    CHECK(host.shownWidth() == 160);
}

TEST_CASE("A rack view hears parameter edits, device moves and chain removal, once per burst",
          "[extensions][rackview][3579]") {
    Fixture f;
    std::vector<ListingView*> made;
    f.registerListing(made);
    RackViewHost host(f.rackPath, {});
    REQUIRE(made.size() == 1);
    auto& view = *made.front();
    const auto filterPath = f.rackPath.withChain(f.firstChain).withDevice(f.filterId);

    for (const float value : {0.2f, 0.4f, 0.6f})
        f.tm.setDeviceParameterValue(filterPath, 0, value);
    f.tm.setChainVolume(f.rackPath.withChain(f.secondChain), -6.0f);
    host.flush();
    CHECK(view.changes == 1);
    CHECK(view.seen.chains[1].volume == -6.0f);

    f.tm.moveElementInChainByPath(f.rackPath.withChain(f.firstChain), 0, 1);
    host.flush();
    CHECK(view.changes == 2);
    CHECK(view.seen.chains[0].elements[0].device.id == f.delayId);

    f.tm.removeChainByPath(f.rackPath.withChain(f.secondChain));
    host.flush();
    CHECK(view.changes == 3);
    CHECK(view.seen.chains.size() == 1);

    // Nothing changed in the rack: no call.
    f.tm.setTrackVolume(f.trackId, 0.5f);
    host.flush();
    CHECK(view.changes == 3);
}

TEST_CASE("A rack view reads nested racks and sees them change", "[extensions][rackview][3579]") {
    Fixture f;
    RackInfo inner;
    inner.id = 900;
    inner.name = "Inner";
    ChainInfo chain;
    chain.id = 0;
    chain.name = "Inner chain";
    inner.chains.push_back(std::move(chain));
    std::vector<ChainElement> elements;
    elements.push_back(makeRackElement(std::move(inner)));
    REQUIRE(f.tm.insertChainElementsByPath(f.rackPath.withChain(f.secondChain), std::move(elements),
                                           0));

    std::vector<ListingView*> made;
    f.registerListing(made);
    RackViewHost host(f.rackPath, {});
    REQUIRE(made.size() == 1);
    auto& view = *made.front();
    REQUIRE(view.seen.chains[1].elements.size() == 1);
    REQUIRE(view.seen.chains[1].elements[0].isRack());
    const auto& nested = view.seen.chains[1].elements[0].rack.front();
    CHECK(nested.name == "Inner");
    REQUIRE(nested.chains.size() == 1);

    const auto nestedPath = f.rackPath.withChain(f.secondChain).withRack(nested.id);
    f.tm.addDeviceToChainByPath(nestedPath.withChain(nested.chains[0].id), effect("Deep"));
    host.flush();
    CHECK(view.changes == 1);
    REQUIRE(view.seen.chains[1].elements[0].rack.front().chains[0].elements.size() == 1);
    CHECK(view.seen.chains[1].elements[0].rack.front().chains[0].elements[0].device.name == "Deep");
}

TEST_CASE("A rack a view's factory declines shows nothing of it", "[extensions][rackview][3579]") {
    Fixture f;
    RackViewExtensions::getInstance().add(
        "test.declines",
        {"Declines", {}, 120, [](const ChainNodePath&, const RackSnapshot&) { return nullptr; }});
    int changed = 0;
    RackViewHost host(f.rackPath, [&changed] { ++changed; });
    CHECK(host.views().empty());
    CHECK(host.shownWidth() == 0);
    CHECK(changed == 0);
}

TEST_CASE("With nothing registered a rack has no views", "[extensions][rackview][3579]") {
    Fixture f;
    RackViewHost host(f.rackPath, {});
    CHECK(host.views().empty());
    CHECK(host.shownWidth() == 0);
}

TEST_CASE("A rack view is hidden and shown, removed with its registration and told of its "
          "rack's deletion",
          "[extensions][rackview][3579]") {
    Fixture f;
    std::vector<ListingView*> made;
    int removed = 0;
    f.registerListing(made, &removed);
    int changed = 0;
    RackViewHost host(f.rackPath, [&changed] { ++changed; });
    REQUIRE(host.views().size() == 1);
    CHECK(changed == 1);
    changed = 0;

    host.setShown("test.listing", false);
    CHECK_FALSE(host.views().front().shown);
    CHECK(host.shownWidth() == 0);
    host.setShown("test.listing", true);
    CHECK(host.shownWidth() == 160);
    CHECK(changed == 2);

    RackViewExtensions::getInstance().remove("test.listing");
    host.sync();
    CHECK(host.views().empty());
    CHECK(removed == 0);

    f.registerListing(made, &removed);
    host.sync();
    REQUIRE(host.views().size() == 1);
    f.tm.removeRackFromTrack(f.trackId, f.rackId);
    host.flush();
    CHECK(host.views().empty());
    CHECK(removed == 1);
}
