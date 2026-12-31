// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// The inspector sections the user hides, kept in the preferences (#3890).

#include <catch2/catch_test_macros.hpp>
#include <set>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/InspectorSections.hpp"

using magda::Config;
using namespace magda::inspector_sections;

namespace {

struct RestoreHidden {
    std::vector<std::string> before = Config::getInstance().getHiddenInspectorSections();
    RestoreHidden() {
        Config::getInstance().setHiddenInspectorSections({});
    }
    ~RestoreHidden() {
        Config::getInstance().setHiddenInspectorSections(before);
        Config::getInstance().save();
    }
};

constexpr Inspector kInspectors[] = {Inspector::Track, Inspector::Master, Inspector::Clip,
                                     Inspector::Device};

}  // namespace

TEST_CASE("Every inspector section has its own id and a title", "[inspector][config]") {
    std::set<juce::String> ids;
    for (const auto inspector : kInspectors) {
        std::set<juce::String> titles;
        for (const auto section : sectionsOf(inspector)) {
            CHECK(ids.insert(storedId(section)).second);
            CHECK(titles.insert(title(section)).second);
            CHECK_FALSE(title(section).startsWith("inspector."));
        }
        CHECK_FALSE(titles.empty());
    }
}

TEST_CASE("Hiding a section leaves the other inspectors' alone", "[inspector][config]") {
    const RestoreHidden restore;
    for (const auto inspector : kInspectors)
        CHECK(hiddenIn(inspector).empty());

    setShown(Section::TrackFx, false);
    setShown(Section::TrackFx, false);
    CHECK_FALSE(isShown(Section::TrackFx));
    CHECK(isShown(Section::MasterFx));
    CHECK(hiddenIn(Inspector::Track) == std::vector{Section::TrackFx});
    CHECK(hiddenIn(Inspector::Master).empty());

    setShown(Section::TrackFx, true);
    CHECK(isShown(Section::TrackFx));
}

TEST_CASE("Show All brings back one inspector's sections", "[inspector][config]") {
    const RestoreHidden restore;
    setShown(Section::TrackArticulations, false);
    setShown(Section::TrackSends, false);
    setShown(Section::ClipFades, false);
    CHECK(hiddenIn(Inspector::Track) ==
          std::vector{Section::TrackSends, Section::TrackArticulations});

    showAll(Inspector::Track);
    CHECK(hiddenIn(Inspector::Track).empty());
    CHECK_FALSE(isShown(Section::ClipFades));
}

TEST_CASE("Hidden sections survive a restart", "[inspector][config]") {
    const RestoreHidden restore;
    // An id this version does not know, as a newer one would leave.
    Config::getInstance().setHiddenInspectorSections({"track.fromTheFuture"});
    setShown(Section::TrackArticulations, false);

    Config::getInstance().setHiddenInspectorSections({});
    REQUIRE(isShown(Section::TrackArticulations));
    Config::getInstance().load();

    CHECK_FALSE(isShown(Section::TrackArticulations));
    CHECK(Config::getInstance().getHiddenInspectorSections() ==
          std::vector<std::string>{"track.fromTheFuture", "track.articulations"});
}
