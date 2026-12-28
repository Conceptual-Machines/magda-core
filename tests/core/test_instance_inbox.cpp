// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "magda/daw/core/InstanceInbox.hpp"

#if !JUCE_WINDOWS

    #include <catch2/catch_test_macros.hpp>
    #include <future>

using magda::InstanceInbox;

namespace {

/** @brief A socket path short enough for a Unix address. */
juce::File testSocket() {
    return juce::File("/tmp").getChildFile("magda-" + juce::Uuid().toString() + ".sock");
}

}  // namespace

TEST_CASE("A second launch's command line reaches the running instance", "[launch]") {
    const auto socket = testSocket();
    // An instance that crashed leaves a file behind.
    REQUIRE(socket.create());

    std::promise<juce::String> received;
    auto result = received.get_future();
    {
        InstanceInbox inbox(socket, [&](const juce::String& line) { received.set_value(line); });
        REQUIRE(inbox.isListening());
        REQUIRE(InstanceInbox::send(socket, "magda://share/1"));
        REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(result.get() == "magda://share/1");
    }
    CHECK_FALSE(socket.exists());
}

TEST_CASE("A bare relaunch reaches the running instance too", "[launch]") {
    const auto socket = testSocket();
    std::promise<juce::String> received;
    auto result = received.get_future();
    InstanceInbox inbox(socket, [&](const juce::String& line) { received.set_value(line); });
    REQUIRE(InstanceInbox::send(socket, {}));
    REQUIRE(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    CHECK(result.get().isEmpty());
}

TEST_CASE("The inbox creates the directory its socket goes in", "[launch]") {
    const auto dir = testSocket().withFileExtension("");
    {
        InstanceInbox inbox(dir.getChildFile("instance.sock"), [](const juce::String&) {});
        CHECK(inbox.isListening());
    }
    CHECK(dir.deleteRecursively());
}

TEST_CASE("Sending fails when no instance listens", "[launch]") {
    const auto socket = testSocket();
    CHECK_FALSE(InstanceInbox::send(socket, "magda://share/1"));
}

#endif
