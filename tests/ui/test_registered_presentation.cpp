// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "../../magda/daw/ui/components/chain/compiled/DevicePresentationRegistry.hpp"
#include "../../magda/daw/ui/components/chain/layout/DeviceParamLayout.hpp"
#include "../../magda/daw/ui/components/chain/slot/DeviceSlotParamLayoutFactory.hpp"
#include "../../magda/daw/ui/components/chain/slot/DeviceSlotTraits.hpp"

// An extension device's presentation spec, registered as a built-in device has one (#3620).

namespace ui = magda::daw::ui;

namespace {

class TestPanel final : public ui::CompiledDevicePanel {
  public:
    juce::Component& component() override {
        return component_;
    }
    void updateFromDevice(const magda::DeviceInfo&) override {}
    void bindDevice(std::shared_ptr<magda::daw::audio::MagdaDevice>) override {}
    void setOnParameterChanged(std::function<void(int, float)>) override {}
    int preferredHeight() const override {
        return 80;
    }

  private:
    juce::Component component_;
};

class TestLayout final : public ui::DeviceParamLayout {
  public:
    int cellCount() const override {
        return 6;
    }
    int cellsPerRow() const override {
        return 3;
    }
    bool wantsPagination() const override {
        return true;
    }
    int totalPages(const magda::DeviceInfo&) const override {
        return 2;
    }
    ui::ParamCell cellFor(const magda::DeviceInfo&, int, int) const override {
        return {};
    }
};

constexpr std::array<int, 2> kKnobs{0, 1};

const ui::CompiledPresentationSpec kBuiltIn{.pluginId = "test.built-in-device",
                                            .layoutCellCount = 8,
                                            .layoutCellsPerRow = 4,
                                            .createPanel = nullptr};
const ui::CompiledPresentationSpec* const kBuiltIns[] = {&kBuiltIn};

const ui::CompiledPresentationSpec* find(const juce::String& pluginId) {
    return ui::findPresentationIn(kBuiltIns, pluginId);
}

ui::CompiledPresentationSpec testSpec(const char* pluginId) {
    return {
        .pluginId = pluginId,
        .layoutCellCount = 6,
        .layoutCellsPerRow = 3,
        .createPanel = [](juce::String) -> std::unique_ptr<ui::CompiledDevicePanel> {
            return std::make_unique<TestPanel>();
        },
        .preferredSlotWidth = 420,
        .knobSlots = kKnobs,
        .expandsFromHeader = true,
        .createLayout = []() -> std::unique_ptr<ui::DeviceParamLayout> {
            return std::make_unique<TestLayout>();
        },
    };
}

}  // namespace

TEST_CASE("A registered presentation is found by its plugin id", "[ui][presentations][3620]") {
    std::string id = "test.presented-device";
    REQUIRE(ui::registerDevicePresentation(testSpec(id.c_str())));
    id = "overwritten";  // the registry keeps its own copy of the id

    const auto* spec = find("Test.Presented-Device");
    REQUIRE(spec != nullptr);
    CHECK(juce::String(spec->pluginId) == "test.presented-device");
    CHECK(spec->layoutCellCount == 6);
    CHECK(spec->preferredSlotWidth == 420);
    CHECK(spec->knobSlots.size() == 2);
    REQUIRE(spec->createPanel != nullptr);
    CHECK(spec->createPanel(spec->pluginId)->preferredHeight() == 80);
    REQUIRE(spec->createLayout != nullptr);
    CHECK(spec->createLayout()->cellCount() == 6);

    const auto all = ui::allPresentationsWith(kBuiltIns);
    REQUIRE_FALSE(all.empty());
    CHECK(all.front() == &kBuiltIn);
    CHECK(std::find(all.begin(), all.end(), spec) != all.end());

    CHECK_FALSE(ui::registerDevicePresentation(testSpec("test.presented-device")));
    CHECK_FALSE(ui::registerDevicePresentation(testSpec("")));
}

TEST_CASE("A slot hosting a registered device builds its layout from the presentation",
          "[ui][presentations][3620]") {
    ui::registerDevicePresentation(testSpec("test.slot-presented-device"));

    ui::DeviceSlotTraits traits;
    traits.compiledPresentation = find("test.slot-presented-device");
    REQUIRE(traits.compiledPresentation != nullptr);

    const auto layout = ui::createDeviceSlotParamLayout(traits, true);
    REQUIRE(layout != nullptr);
    CHECK(layout->cellsPerRow() == 3);
    CHECK(layout->totalPages(magda::DeviceInfo{}) == 2);
}

TEST_CASE("A built-in presentation is not replaced by a registered one",
          "[ui][presentations][3620]") {
    const auto before = ui::allPresentationsWith(kBuiltIns).size();

    CHECK(ui::registerDevicePresentation(testSpec("TEST.built-in-device")));
    CHECK(find("test.built-in-device") == &kBuiltIn);
    CHECK(ui::allPresentationsWith(kBuiltIns).size() == before);
}

TEST_CASE("Registered specs and their ids stay put as more are registered",
          "[ui][presentations][3620]") {
    REQUIRE(ui::registerDevicePresentation(testSpec("t.first")));
    const auto* first = find("t.first");
    REQUIRE(first != nullptr);
    const char* firstId = first->pluginId;
    const auto earlier = ui::allPresentationsWith(kBuiltIns);

    for (int i = 0; i < 200; ++i)
        ui::registerDevicePresentation(testSpec(("t.more-" + std::to_string(i)).c_str()));

    CHECK(find("t.first") == first);
    CHECK(first->pluginId == firstId);
    CHECK(juce::String(firstId) == "t.first");
    CHECK(ui::allPresentationsWith(kBuiltIns).size() == earlier.size() + 200);
    CHECK(std::find(earlier.begin(), earlier.end(), first) != earlier.end());
}
