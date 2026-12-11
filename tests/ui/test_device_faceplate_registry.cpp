// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "audio/plugins/MagdaDevice.hpp"
#include "core/ChainNodePath.hpp"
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

/// A device publishing one level under "test.level", so a read says which device answered.
class LevelDevice final : public magda::daw::audio::MagdaDevice,
                          public magda::daw::audio::DeviceTelemetry {
  public:
    static constexpr std::string_view kKey = "test.level";
    explicit LevelDevice(float level) : level(level) {}

    magda::daw::audio::DeviceProperties properties() const override {
        return {.pluginId = "level", .name = "Level", .shortName = "Level"};
    }
    void process(magda::daw::audio::DeviceProcessContext&) override {}
    std::string_view telemetryKey() const override {
        return kKey;
    }
    magda::daw::audio::DeviceTelemetry* telemetry(std::string_view key) override {
        return key == kKey ? this : nullptr;
    }
    const magda::daw::audio::DeviceTelemetry* telemetry(std::string_view key) const override {
        return key == kKey ? this : nullptr;
    }

    float level = 0.0f;
};

float levelOf(const DeviceFaceplate& faceplate) {
    auto surface = faceplate.telemetry(LevelDevice::kKey);
    auto* device = dynamic_cast<LevelDevice*>(surface.get());
    return device != nullptr ? device->level : -1.0f;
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

TEST_CASE("A faceplate reads the telemetry of the device rendering behind it (#3611)",
          "[ui][faceplates]") {
    CountingFaceplate faceplate;
    CHECK(faceplate.telemetry(LevelDevice::kKey) == nullptr);

    std::shared_ptr<magda::daw::audio::MagdaDevice> rendered = std::make_shared<LevelDevice>(0.5f);
    faceplate.renderedDevice = [&rendered]() { return rendered; };
    CHECK(levelOf(faceplate) == 0.5f);
    CHECK(faceplate.telemetry("test.other") == nullptr);

    // Asked on every read: a rebuilt device is read without the faceplate being told.
    rendered = std::make_shared<LevelDevice>(0.25f);
    CHECK(levelOf(faceplate) == 0.25f);

    rendered.reset();
    CHECK(faceplate.telemetry(LevelDevice::kKey) == nullptr);
}

TEST_CASE("A faceplate's telemetry keeps its device alive while held", "[ui][faceplates]") {
    CountingFaceplate faceplate;
    std::shared_ptr<magda::daw::audio::MagdaDevice> rendered = std::make_shared<LevelDevice>(1.0f);
    faceplate.renderedDevice = [&rendered]() { return rendered; };

    auto surface = faceplate.telemetry(LevelDevice::kKey);
    REQUIRE(surface != nullptr);
    const std::weak_ptr<magda::daw::audio::MagdaDevice> device = rendered;
    rendered.reset();  // the engine drops it mid-read
    CHECK_FALSE(device.expired());
    surface.reset();
    CHECK(device.expired());
}

TEST_CASE("A slot's query follows its path and reads nothing once the slot is gone",
          "[ui][faceplates]") {
    namespace ui = magda::daw::ui;
    auto path = std::make_shared<magda::ChainNodePath>();
    path->trackId = 1;
    std::vector<magda::TrackId> asked;
    const ui::RenderedDeviceQuery query = ui::queryFollowing(
        path,
        [&asked](const magda::ChainNodePath& p) -> std::shared_ptr<magda::daw::audio::MagdaDevice> {
            asked.push_back(p.trackId);
            return std::make_shared<LevelDevice>(0.5f);
        });
    const auto copy = query;  // as an extension might keep it

    CHECK(copy() != nullptr);
    path->trackId = 2;  // the slot moved
    CHECK(copy() != nullptr);
    CHECK(asked == std::vector<magda::TrackId>{1, 2});

    path.reset();  // the slot is destroyed
    CHECK(copy() == nullptr);
    CHECK(asked.size() == 2);
}
