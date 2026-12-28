// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// The Settings window's pending-change count and Restore defaults (#3162),
// both built on a section writing its edits to a scratch Config.

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/Config.hpp"
#include "magda/daw/ui/dialogs/settings/SettingsSection.hpp"

using magda::Config;
using magda::SettingsSection;
using magda::SettingsSectionId;

namespace {

/// One edited value, standing in for a page's controls.
class ViewSection : public SettingsSection {
  public:
    ViewSection() : SettingsSection(SettingsSectionId::General) {}

    juce::String getTitle() const override {
        return "View";
    }
    std::vector<Tab> getTabs() override {
        return {};
    }
    void load(Config& config) override {
        viewBars = config.getDefaultZoomViewBars();
    }
    void writeTo(Config& config) override {
        config.setDefaultZoomViewBars(viewBars);
    }

    int viewBars = 0;
};

class LiveSection : public ViewSection {
  public:
    bool appliesImmediately() const override {
        return true;
    }
};

}  // namespace

TEST_CASE("Config clone is independent and round-trips", "[settings]") {
    auto original = Config::createDetached();
    original->setDefaultZoomViewBars(42);

    auto copy = original->clone();
    CHECK(copy->getDefaultZoomViewBars() == 42);
    CHECK(SettingsSection::countDifferences(original->toVar(), copy->toVar()) == 0);

    copy->setDefaultZoomViewBars(7);
    CHECK(original->getDefaultZoomViewBars() == 42);
    CHECK(SettingsSection::countDifferences(original->toVar(), copy->toVar()) == 1);
}

TEST_CASE("countDifferences compares nested values, not object identity", "[settings]") {
    auto a = Config::createDetached();
    auto b = Config::createDetached();
    std::vector<Config::TrackColourEntry> palette{{0xFF112233, "Red"}, {0xFF445566, "Blue"}};
    a->setTrackColourPalette(palette);
    b->setTrackColourPalette(palette);
    CHECK(SettingsSection::countDifferences(a->toVar(), b->toVar()) == 0);

    palette[1].name = "Teal";
    b->setTrackColourPalette(palette);
    CHECK(SettingsSection::countDifferences(a->toVar(), b->toVar()) == 1);
}

TEST_CASE("A buffered section counts edits against what it loaded", "[settings]") {
    auto& config = Config::getInstance();
    const int saved = config.getDefaultZoomViewBars();
    config.setDefaultZoomViewBars(31);

    ViewSection section;
    section.load(config);
    section.captureBaseline();
    CHECK(section.countChanges() == 0);

    section.viewBars = 12;
    CHECK(section.countChanges() == 1);

    section.viewBars = 31;
    CHECK(section.countChanges() == 0);

    config.setDefaultZoomViewBars(saved);
}

TEST_CASE("Restore defaults shows the defaults as pending edits", "[settings]") {
    auto& config = Config::getInstance();
    const int saved = config.getDefaultZoomViewBars();
    const int fallback = Config::createDetached()->getDefaultZoomViewBars();
    config.setDefaultZoomViewBars(fallback + 5);

    ViewSection section;
    section.load(config);
    section.captureBaseline();
    section.restoreDefaults();
    CHECK(section.viewBars == fallback);
    CHECK(section.countChanges() == 1);
    CHECK(config.getDefaultZoomViewBars() == fallback + 5);

    config.setDefaultZoomViewBars(saved);
}

TEST_CASE("A live section never has pending edits", "[settings]") {
    LiveSection section;
    section.load(Config::getInstance());
    section.captureBaseline();
    section.viewBars = -1;
    CHECK(section.countChanges() == 0);
}
