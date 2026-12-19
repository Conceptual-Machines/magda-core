// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <string_view>
#include <vector>

#include "devices/DeviceReadings.hpp"
#include "devices/faust/effects/Clipper.hpp"
#include "devices/faust/effects/Compressor.hpp"
#include "devices/faust/effects/Limiter.hpp"

using magda::devices::ReadingsTelemetry;

namespace {

std::vector<std::string_view> readingNames(const magda::sdk::Device& device) {
    const auto* surface =
        dynamic_cast<const ReadingsTelemetry*>(device.telemetry(ReadingsTelemetry::kKey));
    REQUIRE(surface != nullptr);
    std::vector<std::string_view> names;
    for (const auto& reading : surface->readings()) {
        REQUIRE(reading.unit == "dB");
        names.push_back(reading.name);
    }
    return names;
}

}  // namespace

TEST_CASE("Dynamics devices publish their meter readings (#3491)", "[devices][telemetry]") {
    using Names = std::vector<std::string_view>;
    const magda::devices::faust::Compressor compressor;
    REQUIRE(readingNames(compressor) ==
            Names{"inputPeak", "keyPeak", "outputPeak", "gainReduction"});
    const magda::devices::faust::Limiter limiter;
    REQUIRE(readingNames(limiter) == Names{"inputPeak", "outputPeak", "gainReduction"});
    const magda::devices::faust::Clipper clipper;
    REQUIRE(readingNames(clipper) == Names{"inputPeak"});
    REQUIRE(compressor.telemetry("levels") == nullptr);
}
