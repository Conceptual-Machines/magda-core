// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "project_api_live.hpp"

#include <algorithm>
#include <set>

#include "../audio/plugins/InternalPluginRegistry.hpp"
#include "../project/ProjectManager.hpp"
#include "../project/serialization/ProjectSerializer.hpp"

namespace magda {

const ProjectInfo& ProjectApiLive::getCurrentProjectInfo() const {
    return ProjectManager::getInstance().getCurrentProjectInfo();
}

bool ProjectApiLive::hasOpenProject() const {
    return ProjectManager::getInstance().hasOpenProject();
}

bool ProjectApiLive::isDirty() const {
    return ProjectManager::getInstance().isDirty();
}

bool ProjectApiLive::hasSaveTarget() const {
    const auto& projects = ProjectManager::getInstance();
    return projects.hasOpenProject() &&
           projects.getCurrentProjectFile().getFullPathName().isNotEmpty();
}

juce::String ProjectApiLive::getCurrentProjectPath() const {
    const auto& projects = ProjectManager::getInstance();
    return projects.hasOpenProject() ? projects.getCurrentProjectFile().getFullPathName()
                                     : juce::String{};
}

juce::File ProjectApiLive::saveTargetFor(const juce::File& requested) const {
    return ProjectManager::saveTargetFor(requested);
}

bool ProjectApiLive::saveProject() {
    return ProjectManager::getInstance().saveProject();
}

bool ProjectApiLive::newProject(bool discardUnsavedChanges) {
    const auto created = ProjectManager::getInstance().newProject(
        discardUnsavedChanges ? ProjectManager::UnsavedChangesPolicy::Discard
                              : ProjectManager::UnsavedChangesPolicy::Refuse);
    if (created)
        restoreCurrentProject();
    return created;
}

bool ProjectApiLive::closeProject(bool discardUnsavedChanges) {
    const auto closed = ProjectManager::getInstance().closeProject(
        discardUnsavedChanges ? ProjectManager::UnsavedChangesPolicy::Discard
                              : ProjectManager::UnsavedChangesPolicy::Refuse);
    if (closed)
        restoreCurrentProject();
    return closed;
}

void ProjectApiLive::restoreCurrentProject() const {
    if (projectRestorer_)
        projectRestorer_(ProjectManager::getInstance().getCurrentProjectInfo());
}

namespace {

ProjectFileOperationStatus mapStatus(ProjectManager::ControlledLoadStatus status) {
    switch (status) {
        case ProjectManager::ControlledLoadStatus::Succeeded:
            return ProjectFileOperationStatus::Succeeded;
        case ProjectManager::ControlledLoadStatus::Cancelled:
            return ProjectFileOperationStatus::Cancelled;
        case ProjectManager::ControlledLoadStatus::Conflict:
            return ProjectFileOperationStatus::Conflict;
        case ProjectManager::ControlledLoadStatus::NotFound:
            return ProjectFileOperationStatus::NotFound;
        case ProjectManager::ControlledLoadStatus::InvalidFormat:
            return ProjectFileOperationStatus::InvalidFormat;
        case ProjectManager::ControlledLoadStatus::Failed:
            return ProjectFileOperationStatus::Failed;
    }
    return ProjectFileOperationStatus::Failed;
}

void inspectElements(const std::vector<ChainElement>& elements,
                     const std::vector<juce::String>& available, int& unavailable) {
    for (const auto& element : elements) {
        if (isRack(element)) {
            for (const auto& chain : getRack(element).chains)
                inspectElements(chain.elements, available, unavailable);
            continue;
        }

        const auto& device = getDevice(element);
        // An External Insert is the host's own wiring, listed under its two variants' ids.
        const bool insert = daw::audio::internalPluginHasTag(device.pluginId, "external-insert");
        if (device.pluginId.isNotEmpty() && !insert &&
            !std::ranges::contains(available, device.pluginId))
            ++unavailable;
        if (device.pads)
            for (const auto& pad : device.pads->chains)
                inspectElements(pad.elements, available, unavailable);
    }
}

ProjectManager::LoadInspection inspectLoad(
    const StagedProjectData& staged, const std::vector<juce::String>& availableDeviceCatalogIds) {
    std::set<juce::String> missing;
    const auto inspectPath = [&missing](const juce::String& path) {
        if (path.isEmpty())
            return;
        const auto file = ProjectManager::localFileForStoredMediaPath(path);
        if (file == juce::File{} || !file.existsAsFile())
            missing.insert(path);
    };
    for (const auto& source : staged.sources)
        inspectPath(source.filePath);
    for (const auto& source : staged.legacySources)
        inspectPath(source.filePath);
    for (const auto& clip : staged.clips)
        if (clip.isAudio())
            for (const auto& take : clip.audio().takes)
                inspectPath(take.filePath);

    int unavailable = 0;
    const auto inspectTrack = [&](const TrackInfo& track) {
        inspectElements(track.chain.fxChainElements, availableDeviceCatalogIds, unavailable);
        for (const auto& device : track.chain.postFxChainElements)
            if (device.device.pluginId.isNotEmpty() &&
                !std::ranges::contains(availableDeviceCatalogIds, device.device.pluginId))
                ++unavailable;
    };
    for (const auto& track : staged.tracks)
        inspectTrack(track);
    if (staged.masterTrack)
        inspectTrack(*staged.masterTrack);

    return {static_cast<int>(missing.size()), unavailable};
}

}  // namespace

void ProjectApiLive::openProjectAsync(const juce::File& source, ProjectOpenOptions options,
                                      ProjectFileOperationCallback onComplete) {
    ProjectManager::ControlledLoadOptions loadOptions;
    loadOptions.unsavedChanges = options.discardUnsavedChanges
                                     ? ProjectManager::UnsavedChangesPolicy::Discard
                                     : ProjectManager::UnsavedChangesPolicy::Refuse;
    switch (options.autosavePolicy) {
        case ProjectOpenAutosavePolicy::Fail:
            loadOptions.autosaveRecovery = ProjectManager::AutosaveRecoveryPolicy::Fail;
            break;
        case ProjectOpenAutosavePolicy::Recover:
            loadOptions.autosaveRecovery = ProjectManager::AutosaveRecoveryPolicy::Recover;
            break;
        case ProjectOpenAutosavePolicy::Ignore:
            loadOptions.autosaveRecovery = ProjectManager::AutosaveRecoveryPolicy::Ignore;
            break;
    }
    loadOptions.allowMissingMedia = options.allowMissingMedia;
    loadOptions.allowUnavailableDevices = options.allowUnavailableDevices;
    loadOptions.shouldCancel = [cancelled = options.cancelled] {
        return cancelled && cancelled->load(std::memory_order_acquire);
    };
    loadOptions.inspect = [available = std::move(options.availableDeviceCatalogIds)](
                              const StagedProjectData& staged) {
        return inspectLoad(staged, available);
    };

    ProjectManager::getInstance().loadProjectAsyncControlled(
        source, std::move(loadOptions),
        [this](const ProjectInfo& info) {
            if (projectRestorer_) {
                projectRestorer_(info);
                return;
            }
            if (engineTempoWriter_)
                engineTempoWriter_(info.tempo);
            if (engineTimeSignatureWriter_)
                engineTimeSignatureWriter_(info.timeSignatureNumerator,
                                           info.timeSignatureDenominator);
            if (engineLoopRangeWriter_)
                engineLoopRangeWriter_(info.loopStartBeats, info.loopEndBeats);
            if (engineLoopEnabledWriter_)
                engineLoopEnabledWriter_(info.loopEnabled);
        },
        [onComplete = std::move(onComplete)](ProjectManager::ControlledLoadResult result) {
            if (!onComplete)
                return;
            ProjectFileOperationResult operation;
            operation.status = mapStatus(result.status);
            operation.recoveredAutosave = result.recoveredAutosave;
            operation.missingMediaCount = result.inspection.missingMediaCount;
            operation.unavailableDeviceCount = result.inspection.unavailableDeviceCount;
            if (result.status == ProjectManager::ControlledLoadStatus::Succeeded) {
                const auto& projects = ProjectManager::getInstance();
                operation.project = projects.getCurrentProjectInfo();
                operation.projectOpen = projects.hasOpenProject();
                operation.projectDirty = projects.isDirty();
                operation.hasSaveTarget =
                    projects.getCurrentProjectFile().getFullPathName().isNotEmpty();
                operation.path = projects.getCurrentProjectFile().getFullPathName();
            }
            onComplete(std::move(operation));
        });
}

void ProjectApiLive::saveProjectAsAsync(const juce::File& destination, ProjectSaveAsOptions options,
                                        ProjectFileOperationCallback onComplete) {
    auto save = [destination, options = std::move(options),
                 onComplete = std::move(onComplete)]() mutable {
        ProjectFileOperationResult result;
        const auto target = ProjectManager::saveTargetFor(destination);
        if (options.cancelled && options.cancelled->load(std::memory_order_acquire)) {
            result.status = ProjectFileOperationStatus::Cancelled;
        } else if (!destination.hasFileExtension(".mgd")) {
            result.status = ProjectFileOperationStatus::InvalidFormat;
        } else if (!options.overwrite && target.existsAsFile()) {
            result.status = ProjectFileOperationStatus::Conflict;
        } else {
            const auto transfer = options.copyMedia ? ProjectManager::MediaTransfer::Copy
                                                    : ProjectManager::MediaTransfer::Move;
            result.status = ProjectManager::getInstance().saveProjectAs(destination, transfer)
                                ? ProjectFileOperationStatus::Succeeded
                                : ProjectFileOperationStatus::Failed;
        }
        if (result.status == ProjectFileOperationStatus::Succeeded) {
            const auto& projects = ProjectManager::getInstance();
            result.project = projects.getCurrentProjectInfo();
            result.projectOpen = projects.hasOpenProject();
            result.projectDirty = projects.isDirty();
            result.hasSaveTarget = projects.getCurrentProjectFile().getFullPathName().isNotEmpty();
            result.path = projects.getCurrentProjectFile().getFullPathName();
        }
        if (onComplete)
            onComplete(result);
    };

    if (juce::MessageManager::getInstanceWithoutCreating() == nullptr) {
        save();
        return;
    }
    auto sharedSave = std::make_shared<std::function<void()>>(std::move(save));
    if (!juce::MessageManager::callAsync([sharedSave] { (*sharedSave)(); }))
        (*sharedSave)();
}

void ProjectApiLive::setTempo(double bpm) {
    if (tempoDispatch_) {
        tempoDispatch_(bpm);
        return;
    }
    if (engineTempoWriter_)
        engineTempoWriter_(bpm);
    ProjectManager::getInstance().setTempo(bpm);
}

void ProjectApiLive::setTimeSignature(int numerator, int denominator) {
    if (timeSignatureDispatch_) {
        timeSignatureDispatch_(numerator, denominator);
        return;
    }
    if (engineTimeSignatureWriter_)
        engineTimeSignatureWriter_(numerator, denominator);
    ProjectManager::getInstance().setTimeSignature(numerator, denominator);
}

void ProjectApiLive::setTimeSignatureChanges(std::vector<ProjectTimeSignatureChange> changes) {
    if (timeSignatureChangesDispatch_) {
        timeSignatureChangesDispatch_(std::move(changes));
        return;
    }
    // The engine follows the project itself.
    ProjectManager::getInstance().setTimeSignatureChanges(std::move(changes));
}

void ProjectApiLive::setLoopRange(double startBeats, double endBeats) {
    if (loopRangeDispatch_) {
        loopRangeDispatch_(startBeats, endBeats);
        return;
    }
    if (engineLoopRangeWriter_)
        engineLoopRangeWriter_(startBeats, endBeats);
    auto& projects = ProjectManager::getInstance();
    projects.setLoopSettings(projects.getCurrentProjectInfo().loopEnabled, startBeats, endBeats);
}

std::vector<ProjectTimelineMarker> ProjectApiLive::getMarkers() const {
    if (markersReader_)
        return markersReader_();
    auto markers = ProjectManager::getInstance().getCurrentProjectInfo().markers;
    std::ranges::sort(markers, {}, &ProjectTimelineMarker::positionBeats);
    return markers;
}

void ProjectApiLive::setMarkers(std::vector<ProjectTimelineMarker> markers) {
    if (markersWriter_) {
        markersWriter_(std::move(markers));
        return;
    }
    auto& projects = ProjectManager::getInstance();
    projects.getMutableProjectInfo().markers = std::move(markers);
    projects.markDirty();
}

const TempoMap* ProjectApiLive::tempoMap() const {
    return engineTempoMap_ ? engineTempoMap_() : nullptr;
}

void ProjectApiLive::setEngineTempoWriter(std::function<void(double)> writer) {
    engineTempoWriter_ = std::move(writer);
}

void ProjectApiLive::setEngineTimeSignatureWriter(std::function<void(int, int)> writer) {
    engineTimeSignatureWriter_ = std::move(writer);
}

void ProjectApiLive::setEngineLoopRangeWriter(std::function<void(double, double)> writer) {
    engineLoopRangeWriter_ = std::move(writer);
}

void ProjectApiLive::setEngineLoopEnabledWriter(std::function<void(bool)> writer) {
    engineLoopEnabledWriter_ = std::move(writer);
}

void ProjectApiLive::setProjectRestorer(std::function<void(const ProjectInfo&)> restore) {
    projectRestorer_ = std::move(restore);
}

void ProjectApiLive::setLoopRangeDispatcher(std::function<void(double, double)> dispatch) {
    loopRangeDispatch_ = std::move(dispatch);
}

void ProjectApiLive::setMeterDispatchers(std::function<void(double)> tempo,
                                         std::function<void(int, int)> timeSignature,
                                         TimeSignatureChangesFn timeSignatureChanges) {
    tempoDispatch_ = std::move(tempo);
    timeSignatureDispatch_ = std::move(timeSignature);
    timeSignatureChangesDispatch_ = std::move(timeSignatureChanges);
}

void ProjectApiLive::setEngineTempoMap(std::function<const TempoMap*()> getter) {
    engineTempoMap_ = std::move(getter);
}

void ProjectApiLive::setMarkersAccess(
    std::function<std::vector<ProjectTimelineMarker>()> read,
    std::function<void(std::vector<ProjectTimelineMarker>)> write) {
    markersReader_ = std::move(read);
    markersWriter_ = std::move(write);
}

}  // namespace magda
