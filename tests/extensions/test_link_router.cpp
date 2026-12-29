// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "magda/daw/extensions/Extension.hpp"
#include "magda/daw/extensions/LinkRouter.hpp"

using magda::extensions::LinkRouter;

namespace {

/** @brief A handler that keeps the links it gets in @p received. */
magda::extensions::LinkHandler recordInto(std::vector<juce::URL>& received) {
    return [&received](const juce::URL& link) { received.push_back(link); };
}

}  // namespace

TEST_CASE("A link goes to the handler for its path, whole", "[extensions][links]") {
    LinkRouter router;
    std::vector<juce::URL> account, share;
    REQUIRE(router.addHandler("account", recordInto(account)));
    REQUIRE(router.addHandler("share", recordInto(share)));
    router.start();

    router.open("magda://account/callback?code=a%20b");

    REQUIRE(account.size() == 1);
    CHECK(share.empty());
    CHECK(account[0].getSubPath() == "callback");
    CHECK(account[0].getParameterNames() == juce::StringArray{"code"});
    CHECK(account[0].getParameterValues() == juce::StringArray{"a b"});
}

TEST_CASE("The path matches whatever its case and whatever follows it", "[extensions][links]") {
    LinkRouter router;
    std::vector<juce::URL> received;
    REQUIRE(router.addHandler("Share", recordInto(received)));
    router.start();

    for (const auto* link :
         {"magda://share", "MAGDA://SHARE/", "magda://share?id=1", "magda://share#x"})
        router.open(link);
    CHECK(received.size() == 4);

    router.open("magda://shared/1");
    CHECK(received.size() == 4);
}

TEST_CASE("A link no handler takes is ignored", "[extensions][links]") {
    LinkRouter router;
    std::vector<juce::URL> received;
    REQUIRE(router.addHandler("share", recordInto(received)));
    router.start();

    router.open("magda://unknown/1");
    router.open("magda://");
    CHECK(received.empty());

    router.removeHandler("share");
    router.open("magda://share/1");
    CHECK(received.empty());
}

TEST_CASE("Links opened before the window exists wait, in order", "[extensions][links]") {
    LinkRouter router;
    std::vector<juce::URL> received;
    router.open("magda://share/1");
    router.open("magda://share/2");
    REQUIRE(router.addHandler("share", recordInto(received)));
    CHECK(received.empty());

    router.start();
    REQUIRE(received.size() == 2);
    CHECK(received[0].getSubPath() == "1");
    CHECK(received[1].getSubPath() == "2");

    router.start();
    CHECK(received.size() == 2);
}

TEST_CASE("A path has one handler", "[extensions][links]") {
    LinkRouter router;
    std::vector<juce::URL> first, second;
    CHECK(router.addHandler("share", recordInto(first)));
    CHECK_FALSE(router.addHandler("SHARE", recordInto(second)));
    CHECK_FALSE(router.addHandler("", recordInto(second)));
    CHECK_FALSE(router.addHandler("share/item", recordInto(second)));
    CHECK_FALSE(router.addHandler("other", nullptr));
}

TEST_CASE("A handler can remove itself", "[extensions][links]") {
    LinkRouter router;
    int calls = 0;
    REQUIRE(router.addHandler("once", [&](const juce::URL&) {
        router.removeHandler("once");
        ++calls;
    }));
    router.start();
    router.open("magda://once");
    router.open("magda://once");
    CHECK(calls == 1);
}

TEST_CASE("Destroying the extensions drops their link handlers", "[extensions][links]") {
    auto& router = LinkRouter::getInstance();
    std::vector<juce::URL> received;
    REQUIRE(router.addHandler("teardown-test", recordInto(received)));
    router.start();

    magda::extensions::destroyExtensions();

    router.open("magda://teardown-test");
    router.start();
    CHECK(received.empty());
    router.reset();
}
