// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// A Faust syntax error leaves nothing behind: no open file, no half-read comment.

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <string>

#include "magda/daw/audio/plugins/FaustFactoryCache.hpp"

#if !JUCE_WINDOWS
    #include <sys/stat.h>
    #include <unistd.h>
#endif

using magda::faust::sharedFactory;

namespace {

#if !JUCE_WINDOWS
/// Windows shows an open file by refusing to replace it; elsewhere it has to be looked for.
bool isOpen(const juce::File& file) {
    struct stat wanted {};
    REQUIRE(stat(file.getFullPathName().toRawUTF8(), &wanted) == 0);
    for (int descriptor = 0; descriptor < getdtablesize(); ++descriptor) {
        struct stat open {};
        if (fstat(descriptor, &open) == 0 && open.st_dev == wanted.st_dev &&
            open.st_ino == wanted.st_ino)
            return true;
    }
    return false;
}
#endif

}  // namespace

TEST_CASE("An imported file with a syntax error is closed again", "[faust][syntax_error]") {
    const juce::TemporaryFile library(".lib");
    REQUIRE(library.getFile().replaceWithText("channels = not valid;\n"));
    const auto source = ("import(\"" + library.getFile().getFullPathName().replace("\\", "/") +
                         "\");\nprocess = channels;\n")
                            .toStdString();
    std::string error;
    CHECK(sharedFactory("syntax_error_test", source, {}, error) == nullptr);
    CHECK_FALSE(error.empty());
#if !JUCE_WINDOWS
    CHECK_FALSE(isOpen(library.getFile()));
#endif

    REQUIRE(library.getFile().replaceWithText("channels = _, _;\n"));
    error.clear();
    CHECK(sharedFactory("syntax_error_test", source, {}, error) != nullptr);
    CHECK(error.empty());
}

TEST_CASE("A syntax error inside a comment does not reach the next source",
          "[faust][syntax_error]") {
    std::string error;
    CHECK(sharedFactory("syntax_error_test", "process = /* never closed", {}, error) == nullptr);

    error.clear();
    CHECK(sharedFactory("syntax_error_test", "process = *(0.375);", {}, error) != nullptr);
    CHECK(error.empty());
}
