// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/extensions/Extension.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/project/VersionHistory.hpp"

using namespace magda;

namespace {

struct ScratchProject {
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getNonexistentChildFile("magda-version-history", "");
    juce::File file = folder.getChildFile("Song.mgd");

    ScratchProject() {
        folder.createDirectory();
    }
    ~ScratchProject() {
        VersionHistory::getInstance().clearSource();
        ProjectManager::getInstance().newProject(ProjectManager::UnsavedChangesPolicy::Discard);
        folder.deleteRecursively();
    }
    ScratchProject(const ScratchProject&) = delete;
    ScratchProject& operator=(const ScratchProject&) = delete;
};

VersionHistoryEntry entry(int number, const juce::String& message, const juce::String& author,
                          bool named) {
    VersionHistoryEntry e;
    e.version.number = number;
    e.version.message = message;
    e.author = author;
    e.authorColour = author == "Ada" ? juce::Colours::orange : juce::Colours::teal;
    e.named = named;
    return e;
}

class TestSource : public VersionHistorySource {
  public:
    std::vector<VersionHistoryEntry> list{
        entry(1, "Drums in", "Ada", true),
        entry(2, {}, "Ada", false),
        entry(3, "Bass take", "Lin", true),
        entry(4, {}, "Lin", false),
    };
    std::vector<int> restored;
    juce::StringArray committed;

    std::vector<VersionHistoryEntry> entries() const override {
        return list;
    }
    juce::Result commit(const juce::String& message) override {
        committed.add(message);
        list.push_back(entry(static_cast<int>(list.size()) + 1, message, "Ada", true));
        notifyHistoryChanged();
        return juce::Result::ok();
    }
    juce::Result restore(const VersionHistoryEntry& e, const BeforeCommit&) override {
        restored.push_back(e.version.number);
        return juce::Result::ok();
    }
};

struct ChangeCounter : VersionHistorySource::Listener {
    int changes = 0;
    ChangeCounter() {
        VersionHistory::getInstance().addListener(this);
    }
    ~ChangeCounter() override {
        VersionHistory::getInstance().removeListener(this);
    }
    void versionHistoryChanged() override {
        ++changes;
    }
};

std::vector<int> numbers(const std::vector<VersionHistoryEntry>& entries) {
    std::vector<int> out;
    for (const auto& e : entries)
        out.push_back(e.version.number);
    return out;
}

}  // namespace

TEST_CASE("With no source set, the history is the local store's, without authors",
          "[project][versions][3573]") {
    auto& projects = ProjectManager::getInstance();
    auto& history = VersionHistory::getInstance();
    ScratchProject project;
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE(projects.saveProjectAs(project.file));
    CHECK_FALSE(history.hasCustomSource());

    ChangeCounter counter;
    REQUIRE(history.active()->commit("first").wasOk());
    CHECK(counter.changes == 1);
    TrackManager::getInstance().createTrack("Bass", TrackType::Media);
    REQUIRE(history.active()->commit({}).wasOk());

    const auto entries = history.active()->entries();
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].version.message == "first");
    for (const auto& e : entries) {
        CHECK(e.author.isEmpty());
        CHECK(e.named);
    }
    CHECK(authorsOf(entries).empty());
    CHECK(history.active()->workingState().matches == 2);

    REQUIRE(history.active()->restore(entries[0], nullptr).wasOk());
    CHECK(projects.getWorkingVersionState().matches == 1);
}

TEST_CASE("An extension's source supplies authored entries that filter and restore through it",
          "[project][versions][3573]") {
    auto& projects = ProjectManager::getInstance();
    auto& history = VersionHistory::getInstance();
    ScratchProject project;
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE(projects.saveProjectAs(project.file));

    ChangeCounter counter;
    auto source = std::make_shared<TestSource>();
    REQUIRE(extensions::setVersionHistorySource(source));
    CHECK(counter.changes == 1);
    REQUIRE(history.active() == source);

    const auto entries = history.active()->entries();
    CHECK(authorsOf(entries) == std::vector<juce::String>{"Ada", "Lin"});
    CHECK(numbers(filterEntries(entries, {})) == std::vector{1, 2, 3, 4});
    CHECK(numbers(filterEntries(entries, {.author = "Lin"})) == std::vector{3, 4});
    CHECK(numbers(filterEntries(entries, {.namedOnly = true})) == std::vector{1, 3});
    CHECK(numbers(filterEntries(entries, {.author = "Ada", .namedOnly = true})) == std::vector{1});

    const auto lin = filterEntries(entries, {.author = "Lin"});
    REQUIRE(history.active()->restore(lin.front(), nullptr).wasOk());
    CHECK(source->restored == std::vector{3});

    REQUIRE(history.active()->commit("Vocals").wasOk());
    CHECK(source->committed == juce::StringArray{"Vocals"});
    CHECK(counter.changes == 2);
    CHECK_FALSE(ProjectStore(projects.getCurrentProjectFile()).exists());

    extensions::clearVersionHistorySource();
    CHECK(counter.changes == 3);
    CHECK_FALSE(history.hasCustomSource());
}

TEST_CASE("A set source lasts as long as its project", "[project][versions][3573]") {
    auto& projects = ProjectManager::getInstance();
    auto& history = VersionHistory::getInstance();
    ScratchProject project;

    REQUIRE(projects.closeProject(ProjectManager::UnsavedChangesPolicy::Discard));
    CHECK_FALSE(history.setSource(std::make_shared<TestSource>()));

    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE(history.setSource(std::make_shared<TestSource>()));
    REQUIRE(projects.saveProjectAs(project.file));
    CHECK(history.hasCustomSource());
    REQUIRE(projects.saveProject());
    CHECK(history.hasCustomSource());

    const auto file = projects.getCurrentProjectFile();
    REQUIRE(projects.loadProject(file));
    CHECK(history.hasCustomSource());

    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    CHECK_FALSE(history.hasCustomSource());

    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    REQUIRE(history.setSource(std::make_shared<TestSource>()));
    REQUIRE(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
    CHECK_FALSE(history.hasCustomSource());

    REQUIRE(projects.loadProject(file));
    REQUIRE(history.setSource(std::make_shared<TestSource>()));
    REQUIRE(projects.closeProject(ProjectManager::UnsavedChangesPolicy::Discard));
    CHECK_FALSE(history.hasCustomSource());
}
