// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../../themes/SmallButtonLookAndFeel.hpp"
#include "PanelContent.hpp"
#include "project/ProjectManager.hpp"
#include "project/VersionHistory.hpp"

namespace magda::daw::ui {

/** @brief The project's versions: commit the open state, see the history, restore (#3132).
 *  Reads them from the active VersionHistory source (#3573). */
class VersionsContent : public PanelContent,
                        private ProjectManagerListener,
                        private VersionHistorySource::Listener {
  public:
    VersionsContent();
    ~VersionsContent() override;

    PanelContentType getContentType() const override {
        return PanelContentType::Versions;
    }

    PanelContentInfo getContentInfo() const override {
        return {PanelContentType::Versions, "Versions", "Project versions", "Versions"};
    }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;
    void onActivated() override;
    void visibilityChanged() override;

  private:
    class VersionList;

    SmallButtonLookAndFeel buttonLook_{12.0f};
    SmallButtonLookAndFeel filterButtonLook_{11.0f};
    juce::TextEditor messageEditor_;
    juce::TextButton commitButton_;
    juce::ComboBox authorBox_;
    juce::TextButton allButton_;
    juce::TextButton namedButton_;
    std::unique_ptr<VersionList> list_;
    juce::Viewport viewport_;
    std::vector<VersionHistoryEntry> entries_;
    /// entries_ through filter_, oldest first: the rows shown.
    std::vector<VersionHistoryEntry> shown_;
    VersionFilter filter_;
    /// authorsOf(entries_); the filter bar shows only when there are any.
    std::vector<juce::String> authors_;
    ProjectManager::WorkingVersionState working_;
    bool stale_ = true;

    void applyColours();
    void refresh();
    void commit();
    void confirmRestore(const VersionHistoryEntry& entry);
    juce::Rectangle<int> workingRowBounds() const;
    juce::Rectangle<int> filterBarBounds() const;
    void setFilter(VersionFilter filter);
    void updateFilterBar(std::vector<juce::String> authors);

    void projectOpened(const ProjectInfo&) override;
    void projectSaved(const ProjectInfo&) override;
    void projectClosed() override;
    void projectDirtyStateChanged(bool) override;
    void versionHistoryChanged() override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VersionsContent)
};

}  // namespace magda::daw::ui
