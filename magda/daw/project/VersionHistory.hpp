// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_graphics/juce_graphics.h>

#include <functional>
#include <memory>
#include <vector>

#include "ProjectManager.hpp"
#include "serialization/ProjectStore.hpp"

namespace magda {

/** @brief One row of the Versions tab: a version and what a source knows of who made it (#3573). */
struct VersionHistoryEntry {
    ProjectVersion version;
    /// Empty when the source does not track authors.
    juce::String author;
    juce::Colour authorColour;
    /// False for an automatic step, which the tab lists as a compact row.
    bool named = true;
};

/**
 * @brief Where the Versions tab reads and writes a project's history (#3573).
 *
 * The local ProjectStore is the default source; an extension may set another for the open
 * project. Message thread only.
 */
class VersionHistorySource {
  public:
    class Listener {
      public:
        virtual ~Listener() = default;
        virtual void versionHistoryChanged() = 0;
    };

    using BeforeCommit = std::function<void(const ProjectInfo&)>;

    virtual ~VersionHistorySource() = default;

    /// Oldest first.
    virtual std::vector<VersionHistoryEntry> entries() const = 0;
    virtual ProjectManager::WorkingVersionState workingState() const {
        return {};
    }
    virtual juce::Result commit(const juce::String& message) = 0;
    /** @brief Reopens the project as @p entry, committing the open state first unless an entry
     *  holds it. A source that reloads the project passes @p onBeforeCommit to the load. */
    virtual juce::Result restore(const VersionHistoryEntry& entry,
                                 const BeforeCommit& onBeforeCommit) = 0;

    void addListener(Listener* listener) {
        listeners_.add(listener);
    }
    void removeListener(Listener* listener) {
        listeners_.remove(listener);
    }

  protected:
    /// Call when entries() would return a different list.
    void notifyHistoryChanged() {
        listeners_.call([](Listener& l) { l.versionHistoryChanged(); });
    }

  private:
    juce::ListenerList<Listener> listeners_;
};

/** @brief The open project's ProjectStore, through ProjectManager. */
class LocalVersionHistory : public VersionHistorySource, private ProjectManagerListener {
  public:
    LocalVersionHistory();
    ~LocalVersionHistory() override;

    std::vector<VersionHistoryEntry> entries() const override;
    ProjectManager::WorkingVersionState workingState() const override;
    juce::Result commit(const juce::String& message) override;
    juce::Result restore(const VersionHistoryEntry& entry,
                         const BeforeCommit& onBeforeCommit) override;

  private:
    void projectVersionsChanged() override;
};

/**
 * @brief The source the Versions tab uses: an extension's, else the local store (#3573).
 *
 * A set source belongs to the open project. Closing it, or opening any other, returns to the
 * local store; saving it, or reopening the same saved file (a restore), keeps it.
 */
class VersionHistory : private VersionHistorySource::Listener, private ProjectManagerListener {
  public:
    static VersionHistory& getInstance();

    /// Shared so a caller keeps it through a restore that replaces it.
    std::shared_ptr<VersionHistorySource> active() const;
    bool hasCustomSource() const {
        return custom_ != nullptr;
    }
    /// False, with nothing set, when no project is open.
    bool setSource(std::shared_ptr<VersionHistorySource> source);
    void clearSource();

    /// Told when the active source changes or its list does.
    void addListener(VersionHistorySource::Listener* listener) {
        listeners_.add(listener);
    }
    void removeListener(VersionHistorySource::Listener* listener) {
        listeners_.remove(listener);
    }

  private:
    VersionHistory();
    ~VersionHistory() override;

    std::shared_ptr<LocalVersionHistory> local_ = std::make_shared<LocalVersionHistory>();
    std::shared_ptr<VersionHistorySource> custom_;
    juce::File customFile_;
    std::uint64_t customGeneration_ = 0;
    juce::ListenerList<VersionHistorySource::Listener> listeners_;

    void swap(std::shared_ptr<VersionHistorySource> source);
    void versionHistoryChanged() override;
    void projectOpened(const ProjectInfo&) override;
    void projectSaved(const ProjectInfo&) override;
    void projectClosed() override;
};

/** @brief What the Versions tab's filter keeps: one author or everyone, named or all entries. */
struct VersionFilter {
    /// Empty for everyone.
    juce::String author;
    bool namedOnly = false;
};

/// The distinct authors in @p entries, in the order they first appear.
std::vector<juce::String> authorsOf(const std::vector<VersionHistoryEntry>& entries);

std::vector<VersionHistoryEntry> filterEntries(const std::vector<VersionHistoryEntry>& entries,
                                               const VersionFilter& filter);

}  // namespace magda
