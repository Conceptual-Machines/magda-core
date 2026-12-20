// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VersionHistory.hpp"

#include <algorithm>
#include <iterator>

namespace magda {

LocalVersionHistory::LocalVersionHistory() {
    ProjectManager::getInstance().addListener(this);
}

LocalVersionHistory::~LocalVersionHistory() {
    ProjectManager::getInstance().removeListener(this);
}

std::vector<VersionHistoryEntry> LocalVersionHistory::entries() const {
    std::vector<VersionHistoryEntry> out;
    for (auto& version : ProjectManager::getInstance().getVersions())
        out.push_back({.version = std::move(version)});
    return out;
}

ProjectManager::WorkingVersionState LocalVersionHistory::workingState() const {
    return ProjectManager::getInstance().getWorkingVersionState();
}

juce::Result LocalVersionHistory::commit(const juce::String& message) {
    auto& projects = ProjectManager::getInstance();
    return projects.commitVersion(message) ? juce::Result::ok()
                                           : juce::Result::fail(projects.getLastError());
}

juce::Result LocalVersionHistory::restore(const VersionHistoryEntry& entry,
                                          const BeforeCommit& onBeforeCommit) {
    auto& projects = ProjectManager::getInstance();
    return projects.restoreVersion(entry.version.number, onBeforeCommit)
               ? juce::Result::ok()
               : juce::Result::fail(projects.getLastError());
}

void LocalVersionHistory::projectVersionsChanged() {
    notifyHistoryChanged();
}

VersionHistory& VersionHistory::getInstance() {
    static VersionHistory instance;
    return instance;
}

VersionHistory::VersionHistory() {
    local_->addListener(this);
    ProjectManager::getInstance().addListener(this);
}

VersionHistory::~VersionHistory() {
    ProjectManager::getInstance().removeListener(this);
    if (custom_)
        custom_->removeListener(this);
    local_->removeListener(this);
}

std::shared_ptr<VersionHistorySource> VersionHistory::active() const {
    if (custom_)
        return custom_;
    return local_;
}

bool VersionHistory::setSource(std::shared_ptr<VersionHistorySource> source) {
    auto& projects = ProjectManager::getInstance();
    if (source == nullptr || !projects.hasOpenProject())
        return false;
    customFile_ = projects.getCurrentProjectFile();
    customGeneration_ = projects.getProjectGeneration();
    swap(std::move(source));
    return true;
}

void VersionHistory::clearSource() {
    if (custom_)
        swap(nullptr);
}

void VersionHistory::swap(std::shared_ptr<VersionHistorySource> source) {
    if (custom_)
        custom_->removeListener(this);
    custom_ = std::move(source);
    if (custom_)
        custom_->addListener(this);
    versionHistoryChanged();
}

void VersionHistory::versionHistoryChanged() {
    listeners_.call([](VersionHistorySource::Listener& l) { l.versionHistoryChanged(); });
}

void VersionHistory::projectOpened(const ProjectInfo&) {
    if (!custom_)
        return;
    auto& projects = ProjectManager::getInstance();
    const auto file = projects.getCurrentProjectFile();
    // The same generation is a first save; a new one is a load, which keeps only the same file.
    if (projects.getProjectGeneration() != customGeneration_ &&
        (customFile_ == juce::File() || file != customFile_)) {
        clearSource();
        return;
    }
    customFile_ = file;
    customGeneration_ = projects.getProjectGeneration();
}

void VersionHistory::projectSaved(const ProjectInfo&) {
    if (custom_)
        customFile_ = ProjectManager::getInstance().getCurrentProjectFile();
}

void VersionHistory::projectClosed() {
    clearSource();
}

std::vector<juce::String> authorsOf(const std::vector<VersionHistoryEntry>& entries) {
    std::vector<juce::String> authors;
    for (const auto& entry : entries)
        if (entry.author.isNotEmpty() && std::ranges::find(authors, entry.author) == authors.end())
            authors.push_back(entry.author);
    return authors;
}

std::vector<VersionHistoryEntry> filterEntries(const std::vector<VersionHistoryEntry>& entries,
                                               const VersionFilter& filter) {
    std::vector<VersionHistoryEntry> out;
    std::ranges::copy_if(entries, std::back_inserter(out), [&filter](const auto& entry) {
        return (filter.author.isEmpty() || entry.author == filter.author) &&
               (!filter.namedOnly || entry.named);
    });
    return out;
}

}  // namespace magda
