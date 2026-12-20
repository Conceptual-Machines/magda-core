// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/api/remote_clip_audio.hpp"

/// @file A clip analysis report trimmed to one result (#3761).

using magda::remote::handlers::fitReport;
using magda::remote::handlers::jsonBytes;

namespace {

juce::var report(int notes) {
    juce::Array<juce::var> list;
    for (int i = 0; i < notes; ++i) {
        auto* note = new juce::DynamicObject();
        note->setProperty("beat", 1000.0 + i * 0.25);
        note->setProperty("note", "C#4");
        note->setProperty("cents", -12.3);
        list.add(juce::var(note));
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("noteCount", notes);
    object->setProperty("notes", list);
    object->setProperty("truncated", false);
    return juce::var(object);
}

}  // namespace

TEST_CASE("A report over the cap loses notes from the end until it fits", "[remote][jobs]") {
    auto big = report(500);
    const auto first = big["notes"][0]["beat"];
    fitReport(big, "notes", 8000);
    CHECK(jsonBytes(big) <= 8000);
    CHECK(static_cast<bool>(big["truncated"]));
    CHECK(big["notes"].size() > 100);
    CHECK(big["notes"].size() < 500);
    CHECK(big["notes"][0]["beat"] == first);
    CHECK(static_cast<int>(big["noteCount"]) == 500);

    auto small = report(10);
    fitReport(small, "notes", 8000);
    CHECK(small["notes"].size() == 10);
    CHECK_FALSE(static_cast<bool>(small["truncated"]));
}
