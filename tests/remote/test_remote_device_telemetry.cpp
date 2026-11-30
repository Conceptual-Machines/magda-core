// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_service.hpp"

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;
using magda::test::MockMagdaApi;

namespace {

Response readTelemetry(RemoteApiService& service, const juce::var& devicePath) {
    auto* input = new juce::DynamicObject();
    input->setProperty("devicePath", devicePath);
    Response captured;
    service.dispatch("devices.readTelemetry", juce::var(input), fullyGrantedContext(),
                     [&](Response response) { captured = std::move(response); });
    return captured;
}

juce::var pathJson(const ChainNodePath& path) {
    return toJson(makeDevicePathDto(path));
}

}  // namespace

TEST_CASE("An agent reads what a device measures (#3491)", "[remote][telemetry]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    const auto path = ChainNodePath::topLevelDevice(7, 5);
    DeviceInfo compressor;
    compressor.id = 5;
    compressor.name = "Compressor";
    api.devices_.devices[path] = compressor;
    RemoteApiService service(api);

    SECTION("a rendering device answers with its readings, in units") {
        api.devices_.telemetry[path] = {{"gainReduction", "dB", 4.5f}, {"outputPeak", "dB", -3.0f}};
        const auto response = readTelemetry(service, pathJson(path));
        REQUIRE(response.ok);
        REQUIRE(static_cast<bool>(response.result["rendering"]));
        const auto& readings = response.result["readings"];
        REQUIRE(readings.size() == 2);
        REQUIRE(readings[0]["name"] == juce::var("gainReduction"));
        REQUIRE(static_cast<double>(readings[0]["value"]) == 4.5);
        REQUIRE(readings[0]["unit"] == juce::var("dB"));
        REQUIRE(service.currentRevision() == INITIAL_REVISION);
    }
    SECTION("a device nothing renders reads as not rendering") {
        const auto response = readTelemetry(service, pathJson(path));
        REQUIRE(response.ok);
        REQUIRE_FALSE(static_cast<bool>(response.result["rendering"]));
        REQUIRE(response.result["readings"].size() == 0);
    }
    SECTION("an unknown device is not found") {
        REQUIRE(readTelemetry(service, pathJson(ChainNodePath::topLevelDevice(7, 9))).error.code ==
                ErrorCode::NotFound);
    }
}
