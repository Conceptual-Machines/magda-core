// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/ui/components/chain/slot/DeviceFaceplateRegistry.hpp"

namespace {

using magda::daw::ui::DeviceFaceplate;

class CountingFaceplate final : public DeviceFaceplate {
  public:
    void updateFromParameters(const std::vector<magda::ParameterInfo>& parameters) override {
        count = static_cast<int>(parameters.size());
    }
    int preferredWidth() const override {
        return 123;
    }
    int count = -1;
};

std::unique_ptr<DeviceFaceplate> makeCounting(const magda::DeviceInfo&) {
    return std::make_unique<CountingFaceplate>();
}

}  // namespace

TEST_CASE("A registered faceplate is built for its device", "[ui][faceplates]") {
    namespace ui = magda::daw::ui;
    REQUIRE(ui::registerDeviceFaceplate("test_faceplate_device", makeCounting));
    CHECK(ui::hasDeviceFaceplate("TEST_Faceplate_Device"));

    magda::DeviceInfo device;
    device.pluginId = "Test_Faceplate_Device";
    auto faceplate = ui::createDeviceFaceplate(device);
    REQUIRE(faceplate != nullptr);
    CHECK(faceplate->preferredWidth() == 123);
    CHECK(faceplate->preferredHeight() == 0);

    device.pluginId = "no_such_device";
    CHECK(ui::createDeviceFaceplate(device) == nullptr);
}

TEST_CASE("A faceplate is registered once per plugin id", "[ui][faceplates]") {
    namespace ui = magda::daw::ui;
    REQUIRE(ui::registerDeviceFaceplate("test_faceplate_once", makeCounting));
    CHECK_FALSE(ui::registerDeviceFaceplate("TEST_FACEPLATE_ONCE", makeCounting));
    CHECK_FALSE(ui::registerDeviceFaceplate("test_faceplate_empty", nullptr));
    CHECK_FALSE(ui::registerDeviceFaceplate("", makeCounting));
}
