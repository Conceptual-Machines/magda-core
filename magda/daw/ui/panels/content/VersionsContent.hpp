// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../../themes/SmallButtonLookAndFeel.hpp"
#include "PanelContent.hpp"
#include "project/ProjectManager.hpp"

namespace magda::daw::ui {

/** @brief The project's versions: commit the open state, see the history, restore (#3132). */
class VersionsContent : public PanelContent, private ProjectManagerListener {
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
    juce::TextEditor messageEditor_;
    juce::TextButton commitButton_;
    std::unique_ptr<VersionList> list_;
    juce::Viewport viewport_;
    std::vector<ProjectVersion> versions_;
    ProjectManager::WorkingVersionState working_;
    bool stale_ = true;

    void applyColours();
    void refresh();
    void commit();
    void confirmRestore(const ProjectVersion& version);
    juce::Rectangle<int> workingRowBounds() const;

    void projectOpened(const ProjectInfo&) override;
    void projectSaved(const ProjectInfo&) override;
    void projectClosed() override;
    void projectDirtyStateChanged(bool) override;
    void projectVersionsChanged() override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VersionsContent)
};

}  // namespace magda::daw::ui
