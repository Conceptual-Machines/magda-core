// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "project_api.hpp"

namespace magda {

/// Forwards every ProjectApi call to ProjectManager::getInstance().
class ProjectApiLive : public ProjectApi {
  public:
    const ProjectInfo& getCurrentProjectInfo() const override;
    bool hasOpenProject() const override;
    bool isDirty() const override;
    bool hasSaveTarget() const override;
    juce::String getCurrentProjectPath() const override;
    juce::File saveTargetFor(const juce::File& requested) const override;
    bool saveProject() override;
    bool newProject(bool discardUnsavedChanges) override;
    bool closeProject(bool discardUnsavedChanges) override;
    void openProjectAsync(const juce::File& source, ProjectOpenOptions options,
                          ProjectFileOperationCallback onComplete) override;
    void saveProjectAsAsync(const juce::File& destination, ProjectSaveAsOptions options,
                            ProjectFileOperationCallback onComplete) override;
    void setTempo(double bpm) override;
    void setTimeSignature(int numerator, int denominator) override;
    void setTimeSignatureChanges(std::vector<ProjectTimeSignatureChange> changes) override;
    void setLoopRange(double startBeats, double endBeats) override;
    std::vector<ProjectTimelineMarker> getMarkers() const override;
    void setMarkers(std::vector<ProjectTimelineMarker> markers) override;
    const TempoMap* tempoMap() const override;

    void setEngineTempoWriter(std::function<void(double)> writer);
    void setEngineTimeSignatureWriter(std::function<void(int, int)> writer);
    void setEngineLoopRangeWriter(std::function<void(double, double)> writer);
    void setEngineLoopEnabledWriter(std::function<void(bool)> writer);
    /** Route loop-range writes through the timeline controller, which updates the engine too. */
    void setLoopRangeDispatcher(std::function<void(double, double)> dispatch);
    using TimeSignatureChangesFn = std::function<void(std::vector<ProjectTimeSignatureChange>)>;
    /** Route tempo and time-signature writes through the timeline controller the same way. */
    void setMeterDispatchers(std::function<void(double)> tempo,
                             std::function<void(int, int)> timeSignature,
                             TimeSignatureChangesFn timeSignatureChanges);
    void setEngineTempoMap(std::function<const TempoMap*()> getter);
    /// Read and write markers in the timeline controller, which holds them while a project is open.
    void setMarkersAccess(std::function<std::vector<ProjectTimelineMarker>()> read,
                          std::function<void(std::vector<ProjectTimelineMarker>)> write);
    /**
     * Route an opened, new or closed project's tempo, meter, loop and markers through the
     * timeline controller, which updates the engine too. Without it, open writes the engine alone.
     */
    void setProjectRestorer(std::function<void(const ProjectInfo&)> restore);

  private:
    void restoreCurrentProject() const;

    std::function<void(double)> engineTempoWriter_;
    std::function<void(int, int)> engineTimeSignatureWriter_;
    std::function<void(double, double)> engineLoopRangeWriter_;
    std::function<void(bool)> engineLoopEnabledWriter_;
    std::function<void(double, double)> loopRangeDispatch_;
    std::function<void(double)> tempoDispatch_;
    std::function<void(int, int)> timeSignatureDispatch_;
    TimeSignatureChangesFn timeSignatureChangesDispatch_;
    std::function<void(const ProjectInfo&)> projectRestorer_;
    std::function<const TempoMap*()> engineTempoMap_;
    std::function<std::vector<ProjectTimelineMarker>()> markersReader_;
    std::function<void(std::vector<ProjectTimelineMarker>)> markersWriter_;
};

}  // namespace magda
