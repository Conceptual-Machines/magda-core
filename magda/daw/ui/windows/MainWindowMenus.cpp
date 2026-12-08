// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <set>
#include <vector>

#include "../../core/ClipCommands.hpp"
#include "../../core/ClipManager.hpp"
#include "../../core/UpdateChecker.hpp"
#include "../components/common/MagdaAlertWindow.hpp"
#include "../dialogs/AboutDialog.hpp"
#include "../dialogs/ExportAudioDialog.hpp"
#include "../dialogs/ExportMidiDialog.hpp"
#include "../dialogs/FourOscConversionPrompt.hpp"
#include "../dialogs/ProjectSettingsDialog.hpp"
#include "../dialogs/TrackManagerDialog.hpp"
#include "../dialogs/settings/SettingsWindow.hpp"
#include "../state/TimelineController.hpp"
#include "../state/TimelineEvents.hpp"
#include "../views/MainView.hpp"
#include "../views/MixerView.hpp"
#include "MainWindow.hpp"
#include "MenuManager.hpp"
#include "audio/FourOscMigration.hpp"
#include "core/Config.hpp"
#include "core/StringTable.hpp"
#include "core/TechnicalText.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/TrackPropertyCommands.hpp"
#include "core/UndoManager.hpp"
#include "core/ViewModeController.hpp"
#include "extensions/Extension.hpp"
#include "project/MediaCollector.hpp"
#include "project/ProjectManager.hpp"
#include "project/VersionHistory.hpp"

namespace magda {

namespace {

// Copies the collected files off the message thread (cancellable), then applies
// the repointing + summary on completion (message thread). The scan has already
// run on the message thread; this owns the resulting plan.
class CollectFilesProgressWindow : public juce::ThreadWithProgressWindow {
  public:
    explicit CollectFilesProgressWindow(MediaCollector::Plan plan)
        : ThreadWithProgressWindow(trEllipsis("collect.progress.title"), true, true),
          plan_(std::move(plan)),
          strCopying_(trEllipsis("collect.progress.copying")) {
        setStatusMessage(strCopying_);
    }

    void run() override {
        // copy() checks cancel_ before each file and calls back after each; mirror
        // the progress window's Cancel button into cancel_ so the next file is
        // skipped and the copy returns early.
        MediaCollector::copy(
            plan_,
            [this](float p) {
                setProgress(static_cast<double>(p));
                if (threadShouldExit())
                    cancel_.store(true);
            },
            cancel_);
        if (threadShouldExit())
            cancelled_ = true;
    }

    void threadComplete(bool userPressedCancel) override {
        auto plan = std::move(plan_);
        const bool cancelled = userPressedCancel || cancelled_;

        // JUCE guarantees no further callbacks after threadComplete(); delete
        // self first, then apply + report on a fresh message-loop iteration
        // (creating an AlertWindow inside this timer-driven callback can crash).
        delete this;

        juce::MessageManager::callAsync([plan = std::move(plan), cancelled]() mutable {
            if (cancelled) {
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon,
                                                       tr("collect.title"),
                                                       tr("collect.alert.cancelled"));
                return;
            }
            const auto summary = MediaCollector::apply(plan);
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, tr("collect.title"),
                                                   summary.toMessage());
        });
    }

  private:
    MediaCollector::Plan plan_;
    juce::String strCopying_;
    std::atomic<bool> cancel_{false};
    bool cancelled_ = false;
};

// Directory traversal can be slow on a large sample drive. Keep it off the
// message thread, and return only the pure path matches; applying them remains
// a message-thread ProjectManager operation.
class MissingMediaSearchWindow : public juce::ThreadWithProgressWindow {
  public:
    using Completion =
        std::function<void(std::vector<ProjectManager::MissingMediaFile>,
                           std::vector<ProjectManager::MissingMediaReplacement>, bool)>;

    MissingMediaSearchWindow(std::vector<ProjectManager::MissingMediaFile> missing,
                             juce::File directory, Completion completion)
        : ThreadWithProgressWindow(trEllipsis("missing_media.searching"), true, true),
          missing_(std::move(missing)),
          directory_(std::move(directory)),
          completion_(std::move(completion)) {
        setProgress(-1.0);
        setStatusMessage(directory_.getFullPathName());
    }

    void run() override {
        matches_ = ProjectManager::searchForMissingMedia(missing_, directory_,
                                                         [this] { return threadShouldExit(); });
        cancelled_ = threadShouldExit();
    }

    void threadComplete(bool userPressedCancel) override {
        auto missing = std::move(missing_);
        auto matches = std::move(matches_);
        auto completion = std::move(completion_);
        const bool cancelled = userPressedCancel || cancelled_;
        delete this;

        juce::MessageManager::callAsync([missing = std::move(missing), matches = std::move(matches),
                                         completion = std::move(completion), cancelled]() mutable {
            completion(std::move(missing), std::move(matches), cancelled);
        });
    }

  private:
    std::vector<ProjectManager::MissingMediaFile> missing_;
    juce::File directory_;
    Completion completion_;
    std::vector<ProjectManager::MissingMediaReplacement> matches_;
    bool cancelled_ = false;
};

std::vector<ProjectManager::MissingMediaFile> stillReferenced(
    std::vector<ProjectManager::MissingMediaFile> files) {
    std::set<juce::String> referencedPaths;
    for (const auto& reference : ProjectManager::getInstance().getReferencedMediaFiles())
        referencedPaths.insert(reference.path);
    std::erase_if(files, [&referencedPaths](const auto& file) {
        return !referencedPaths.contains(file.path);
    });
    return files;
}

}  // namespace

bool MainWindow::isCurrentProjectGeneration(std::uint64_t generation) const {
    return projectOpenGeneration_ == generation && ProjectManager::getInstance().hasOpenProject();
}

void MainWindow::offerMissingMediaRecovery(std::vector<ProjectManager::MissingMediaFile> missing,
                                           std::uint64_t generation) {
    if (!isCurrentProjectGeneration(generation))
        return;
    if (missing.empty()) {
        daw::ui::offerFourOscConversion();
        return;
    }

    int referenceCount = 0;
    juce::StringArray paths;
    constexpr size_t kMaxShownPaths = 6;
    for (size_t i = 0; i < missing.size(); ++i) {
        referenceCount += missing[i].referenceCount;
        if (i < kMaxShownPaths)
            paths.add(missing[i].path);
    }
    if (missing.size() > kMaxShownPaths)
        paths.add(
            tr("missing_media.more")
                .replace("{0}", juce::String(static_cast<int>(missing.size() - kMaxShownPaths))));

    const auto message = tr("missing_media.intro")
                             .replace("{0}", juce::String(static_cast<int>(missing.size())))
                             .replace("{1}", juce::String(referenceCount)) +
                         "\n\n" + paths.joinIntoString("\n");

    const auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions{}
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle(tr("missing_media.title"))
            .withMessage(message)
            .withButton(tr("missing_media.search_folder"), 1)
            .withButton(tr("missing_media.locate_files"), 2)
            .withButton(tr("missing_media.keep_offline"), 0)
            .withAssociatedComponent(this),
        [safeThis, missing = std::move(missing), generation](int result) mutable {
            if (safeThis == nullptr || !safeThis->isCurrentProjectGeneration(generation))
                return;
            if (result == 1) {
                safeThis->chooseMissingMediaSearchFolder(std::move(missing), generation);
            } else if (result == 2) {
                safeThis->locateMissingMediaFiles(std::move(missing), 0, generation, 0);
            } else {
                daw::ui::offerFourOscConversion();
            }
        });
}

void MainWindow::chooseMissingMediaSearchFolder(
    std::vector<ProjectManager::MissingMediaFile> missing, std::uint64_t generation) {
    if (!isCurrentProjectGeneration(generation))
        return;
    if (fileChooser_ != nullptr) {
        daw::ui::offerFourOscConversion();
        return;
    }

    auto initialDirectory =
        ProjectManager::getInstance().getCurrentProjectFile().getParentDirectory();
    fileChooser_ =
        std::make_unique<juce::FileChooser>(tr("missing_media.choose_folder"), initialDirectory);
    const auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [safeThis, missing = std::move(missing),
         generation](const juce::FileChooser& chooser) mutable {
            if (safeThis == nullptr)
                return;
            const auto directory = chooser.getResult();
            safeThis->fileChooser_.reset();
            if (!safeThis->isCurrentProjectGeneration(generation))
                return;
            if (!directory.isDirectory()) {
                daw::ui::offerFourOscConversion();
                return;
            }

            const auto completionSafe = safeThis;
            (new MissingMediaSearchWindow(
                 std::move(missing), directory,
                 [completionSafe,
                  generation](std::vector<ProjectManager::MissingMediaFile> searched,
                              std::vector<ProjectManager::MissingMediaReplacement> matches,
                              bool cancelled) mutable {
                     if (completionSafe != nullptr)
                         completionSafe->completeMissingMediaSearch(generation, std::move(searched),
                                                                    std::move(matches), cancelled);
                 }))
                ->launchThread();
        });
}

void MainWindow::completeMissingMediaSearch(
    std::uint64_t generation, std::vector<ProjectManager::MissingMediaFile> missing,
    std::vector<ProjectManager::MissingMediaReplacement> matches, bool cancelled) {
    if (!isCurrentProjectGeneration(generation))
        return;

    auto& projects = ProjectManager::getInstance();
    const int repaired = cancelled ? 0 : projects.relinkMissingMediaFiles(matches);
    auto remaining = stillReferenced(std::move(missing));
    if (remaining.empty()) {
        finishMissingMediaRecovery(
            tr("missing_media.all_relinked").replace("{0}", juce::String(repaired)), generation);
        return;
    }

    auto message = cancelled
                       ? tr("missing_media.search_cancelled")
                       : tr("missing_media.search_result")
                             .replace("{0}", juce::String(repaired))
                             .replace("{1}", juce::String(static_cast<int>(remaining.size())));
    const auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions{}
            .withIconType(juce::MessageBoxIconType::InfoIcon)
            .withTitle(tr("missing_media.title"))
            .withMessage(message)
            .withButton(tr("missing_media.locate_remaining"), 1)
            .withButton(tr("missing_media.keep_offline"), 0)
            .withAssociatedComponent(this),
        [safeThis, remaining = std::move(remaining), generation, repaired](int result) mutable {
            if (safeThis == nullptr || !safeThis->isCurrentProjectGeneration(generation))
                return;
            if (result == 1)
                safeThis->locateMissingMediaFiles(std::move(remaining), 0, generation, repaired);
            else
                daw::ui::offerFourOscConversion();
        });
}

void MainWindow::locateMissingMediaFiles(std::vector<ProjectManager::MissingMediaFile> missing,
                                         size_t index, std::uint64_t generation,
                                         int repairedCount) {
    if (!isCurrentProjectGeneration(generation))
        return;
    if (index >= missing.size()) {
        const auto remaining = stillReferenced(missing);
        finishMissingMediaRecovery(
            remaining.empty()
                ? tr("missing_media.all_relinked").replace("{0}", juce::String(repairedCount))
                : tr("missing_media.search_result")
                      .replace("{0}", juce::String(repairedCount))
                      .replace("{1}", juce::String(static_cast<int>(remaining.size()))),
            generation);
        return;
    }
    if (fileChooser_ != nullptr) {
        daw::ui::offerFourOscConversion();
        return;
    }

    const auto& item = missing[index];
    auto initialDirectory =
        ProjectManager::localFileForStoredMediaPath(item.path).getParentDirectory();
    if (!initialDirectory.isDirectory())
        initialDirectory =
            ProjectManager::getInstance().getCurrentProjectFile().getParentDirectory();
    auto title = tr("missing_media.locate_title")
                     .replace("{0}", ProjectManager::missingMediaFileName(item.path))
                     .replace("{1}", juce::String(static_cast<int>(index + 1)))
                     .replace("{2}", juce::String(static_cast<int>(missing.size())));
    fileChooser_ = std::make_unique<juce::FileChooser>(title, initialDirectory, "*");

    const auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, missing = std::move(missing), index, generation,
         repairedCount](const juce::FileChooser& chooser) mutable {
            if (safeThis == nullptr)
                return;
            const auto replacement = chooser.getResult();
            safeThis->fileChooser_.reset();
            if (!safeThis->isCurrentProjectGeneration(generation))
                return;
            if (!replacement.existsAsFile()) {
                const auto remaining = stillReferenced(missing);
                safeThis->finishMissingMediaRecovery(
                    tr("missing_media.search_result")
                        .replace("{0}", juce::String(repairedCount))
                        .replace("{1}", juce::String(static_cast<int>(remaining.size()))),
                    generation);
                return;
            }

            const bool repaired = ProjectManager::getInstance().relinkMissingMediaFile(
                missing[index].path, replacement);
            if (!repaired) {
                const auto referenced = ProjectManager::getInstance().getReferencedMediaFiles();
                const bool stillPresent =
                    std::ranges::any_of(referenced, [&missing, index](const auto& file) {
                        return file.path == missing[index].path;
                    });
                if (!stillPresent) {
                    safeThis->locateMissingMediaFiles(std::move(missing), index + 1, generation,
                                                      repairedCount);
                    return;
                }

                const auto retrySafe = safeThis;
                juce::AlertWindow::showAsync(
                    juce::MessageBoxOptions{}
                        .withIconType(juce::MessageBoxIconType::WarningIcon)
                        .withTitle(tr("missing_media.title"))
                        .withMessage(tr("missing_media.relink_failed"))
                        .withButton(tr("missing_media.retry"), 1)
                        .withButton(tr("missing_media.skip"), 0)
                        .withAssociatedComponent(safeThis.getComponent()),
                    [retrySafe, missing = std::move(missing), index, generation,
                     repairedCount](int result) mutable {
                        if (retrySafe == nullptr ||
                            !retrySafe->isCurrentProjectGeneration(generation))
                            return;
                        retrySafe->locateMissingMediaFiles(std::move(missing),
                                                           result == 1 ? index : index + 1,
                                                           generation, repairedCount);
                    });
                return;
            }
            safeThis->locateMissingMediaFiles(std::move(missing), index + 1, generation,
                                              repairedCount + 1);
        });
}

void MainWindow::finishMissingMediaRecovery(const juce::String& message, std::uint64_t generation) {
    if (!isCurrentProjectGeneration(generation))
        return;
    const auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions{}
                                     .withIconType(juce::MessageBoxIconType::InfoIcon)
                                     .withTitle(tr("missing_media.title"))
                                     .withMessage(message)
                                     .withButton(tr("dialogs.ok"), 0)
                                     .withAssociatedComponent(this),
                                 [safeThis, generation](int) {
                                     if (safeThis != nullptr &&
                                         safeThis->isCurrentProjectGeneration(generation))
                                         daw::ui::offerFourOscConversion();
                                 });
}

void MainWindow::openProjectFile(const juce::File& file) {
    if (!file.existsAsFile())
        return;

    if (mainComponent)
        mainComponent->showLoadingMessage(trEllipsis("dialogs.loading_project"));

    auto& projectManager = ProjectManager::getInstance();
    auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    projectManager.loadProjectAsync(
        file,
        [safeThis](const ProjectInfo& info) {
            if (!safeThis || !safeThis->mainComponent || !safeThis->mainComponent->mainView)
                return;
            auto& tc = safeThis->mainComponent->mainView->getTimelineController();
            tc.restoreProjectState(info.tempo, info.timeSignatureNumerator,
                                   info.timeSignatureDenominator, info.loopEnabled,
                                   info.loopStartBeats, info.loopEndBeats, info.markers,
                                   info.timelineLengthBars);
            safeThis->mainComponent->mainView->applyInitialZoomForProject(info);
        },
        [safeThis, file](bool success, const juce::String& error) {
            if (!safeThis)
                return;
            if (safeThis->mainComponent)
                safeThis->mainComponent->hideLoadingMessage();

            if (!success) {
                // Empty error = user cancelled the unsaved-changes prompt;
                // nothing went wrong, so stay silent.
                if (error.isNotEmpty()) {
                    juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                           tr("dialogs.open_project"), error);
                }
            } else {
                SelectionManager::getInstance().clearSelection();
                if (safeThis->mainComponent && safeThis->mainComponent->mainView) {
                    safeThis->mainComponent->mainView->getTimelineController().dispatch(
                        ClearTimeSelectionEvent{});
                }

                auto& config = Config::getInstance();
                config.addRecentProject(file.getFullPathName().toStdString());
                config.save();
                MenuManager::getInstance().menuItemsChanged();
            }
        });
}

bool MainWindow::recoverProject(const RecoveryEntry& entry) {
    auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    const bool recovered =
        ProjectManager::getInstance().recoverProject(entry, [safeThis](const ProjectInfo& info) {
            if (!safeThis || !safeThis->mainComponent || !safeThis->mainComponent->mainView)
                return;
            auto& tc = safeThis->mainComponent->mainView->getTimelineController();
            tc.restoreProjectState(info.tempo, info.timeSignatureNumerator,
                                   info.timeSignatureDenominator, info.loopEnabled,
                                   info.loopStartBeats, info.loopEndBeats, info.markers,
                                   info.timelineLengthBars);
            safeThis->mainComponent->mainView->applyInitialZoomForProject(info);
        });

    if (!recovered)
        return false;

    SelectionManager::getInstance().clearSelection();
    if (mainComponent && mainComponent->mainView) {
        mainComponent->mainView->getTimelineController().dispatch(ClearTimeSelectionEvent{});
    }
    return true;
}

void MainWindow::offerRecovery(const RecoveryEntry& entry) {
    auto& manager = ProjectManager::getInstance();
    manager.markRecoveryOffered(entry);
    switch (ProjectManager::promptRecovery(entry)) {
        case ProjectManager::RecoveryChoice::Recover:
            if (!recoverProject(entry) && manager.getLastError().isNotEmpty())
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                       "Recovery Failed", manager.getLastError());
            break;
        case ProjectManager::RecoveryChoice::Discard:
            if (!manager.discardRecovery(entry))
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                       "Could Not Discard",
                                                       "The recovery file could not be removed.");
            break;
        case ProjectManager::RecoveryChoice::Cancel:
            break;
    }
}

void MainWindow::showRecoveryBrowser() {
    const auto entries = ProjectManager::getInstance().getRecoveryEntries();
    juce::PopupMenu menu;
    menu.addSectionHeader(entries.empty() ? "No unsaved projects found"
                                          : "Unsaved projects (kept for 30 days)");
    for (size_t i = 0; i < entries.size(); ++i)
        menu.addItem(static_cast<int>(i + 1), entries[i].name + juce::String::fromUTF8(" — ") +
                                                  entries[i].saved.toString(true, true) +
                                                  juce::String::fromUTF8(" — MAGDA ") +
                                                  entries[i].version);
    const int browseId = static_cast<int>(entries.size() + 1);
    menu.addSeparator();
    menu.addItem(browseId, "Open Older Autosave...");
    auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [safeThis, entries,
                                                                              browseId](
                                                                                 int result) {
        if (!safeThis || result <= 0)
            return;
        if (result == browseId) {
            if (safeThis->fileChooser_)
                return;
            safeThis->fileChooser_ = std::make_unique<juce::FileChooser>(
                "Open Older Autosave",
                juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.autosave");
            safeThis->fileChooser_->launchAsync(
                juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safeThis](const juce::FileChooser& chooser) {
                    if (!safeThis)
                        return;
                    const auto file = chooser.getResult();
                    safeThis->fileChooser_.reset();
                    const auto entry = ProjectManager::inspectLegacyRecovery(file);
                    if (entry.snapshot.existsAsFile())
                        safeThis->offerRecovery(entry);
                });
        } else if (result <= static_cast<int>(entries.size())) {
            safeThis->offerRecovery(entries[static_cast<size_t>(result - 1)]);
        }
    });
}

void MainWindow::importDawProjectFile(const juce::File& file) {
    if (!file.existsAsFile())
        return;

    auto& projectManager = ProjectManager::getInstance();
    auto safeThis = juce::Component::SafePointer<MainWindow>(this);
    projectManager.importDawProjectAsync(
        file,
        [safeThis](const ProjectInfo& info) {
            if (!safeThis || !safeThis->mainComponent || !safeThis->mainComponent->mainView)
                return;
            auto& tc = safeThis->mainComponent->mainView->getTimelineController();
            tc.restoreProjectState(info.tempo, info.timeSignatureNumerator,
                                   info.timeSignatureDenominator, info.loopEnabled,
                                   info.loopStartBeats, info.loopEndBeats, info.markers,
                                   info.timelineLengthBars);
            safeThis->mainComponent->mainView->applyInitialZoomForProject(info);
        },
        [safeThis](bool ok, const juce::String& error) {
            // Empty error = user cancelled the unsaved-changes prompt; stay silent.
            if (!ok && error.isNotEmpty()) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon,
                    tr("action.import")
                        .replace("{0}",
                                 magda::technicalText(magda::TechnicalTextToken::DawProject)),
                    error);
            } else if (ok && safeThis) {
                SelectionManager::getInstance().clearSelection();
                if (safeThis->mainComponent && safeThis->mainComponent->mainView) {
                    safeThis->mainComponent->mainView->getTimelineController().dispatch(
                        ClearTimeSelectionEvent{});
                }
            }
        });
}

// ============================================================================
// Menu Callbacks Implementation
// ============================================================================

void MainWindow::setupMenuCallbacks() {
    MenuManager::MenuCallbacks callbacks;

    // File menu callbacks
    callbacks.onNewProject = [this]() {
        auto& projectManager = ProjectManager::getInstance();
        if (!projectManager.newProject()) {
            const auto lastError = projectManager.getLastError();
            // Empty lastError = user cancelled the unsaved-changes prompt;
            // no error to report, just abort silently.
            if (lastError.isNotEmpty()) {
                auto message = tr("dialogs.error.new_project") + juce::String("\n\n") + lastError;
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                       tr("dialogs.new_project"), message);
            }
        } else {
            SelectionManager::getInstance().clearSelection();
            if (mainComponent && mainComponent->mainView)
                mainComponent->mainView->getTimelineController().dispatch(
                    ClearTimeSelectionEvent{});

            // Reset timeline/transport to defaults
            if (mainComponent && mainComponent->mainView) {
                const auto& info = ProjectManager::getInstance().getCurrentProjectInfo();
                auto& tc = mainComponent->mainView->getTimelineController();
                tc.restoreProjectState(info.tempo, info.timeSignatureNumerator,
                                       info.timeSignatureDenominator, info.loopEnabled,
                                       info.loopStartBeats, info.loopEndBeats, info.markers,
                                       info.timelineLengthBars);
                mainComponent->mainView->applyInitialZoomForProject(info);
            }
            // Select master channel by default
            SelectionManager::getInstance().selectTrack(MASTER_TRACK_ID);
        }
    };

    callbacks.onRecoverProject = [this]() { showRecoveryBrowser(); };
    callbacks.onOpenProject = [this]() {
        // Prevent re-entry while a file chooser is already open
        if (fileChooser_ != nullptr)
            return;

        fileChooser_ = std::make_unique<juce::FileChooser>(
            tr("dialogs.open_project"),
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.mgd", true);

        auto flags =
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;

        fileChooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
            auto file = chooser.getResult();
            fileChooser_.reset();

            if (!file.existsAsFile())
                return;  // User cancelled

            openProjectFile(file);
        });
    };

    callbacks.onOpenRecentProject = [this](const juce::String& path) {
        juce::File file(path);
        if (!file.existsAsFile()) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon, tr("dialogs.open_project"),
                tr("dialogs.error.file_not_found") + "\n" + path);
            return;
        }

        openProjectFile(file);
    };

    callbacks.onCloseProject = [this]() {
        auto& projectManager = ProjectManager::getInstance();
        if (!projectManager.closeProject()) {
            const auto lastError = projectManager.getLastError();
            // Empty lastError = user cancelled the unsaved-changes prompt.
            if (lastError.isNotEmpty()) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon, tr("dialogs.close_project"),
                    tr("dialogs.error.close_failed") + " " + lastError);
            }
        } else {
            SelectionManager::getInstance().clearSelection();
            if (mainComponent && mainComponent->mainView)
                mainComponent->mainView->getTimelineController().dispatch(
                    ClearTimeSelectionEvent{});

            // Reset timeline/transport to defaults
            if (mainComponent && mainComponent->mainView) {
                const auto defaults = projectManager.getCurrentProjectInfo();
                auto& tc = mainComponent->mainView->getTimelineController();
                tc.restoreProjectState(defaults.tempo, defaults.timeSignatureNumerator,
                                       defaults.timeSignatureDenominator, defaults.loopEnabled,
                                       defaults.loopStartBeats, defaults.loopEndBeats,
                                       defaults.markers, defaults.timelineLengthBars);
                mainComponent->mainView->applyInitialZoomForProject(defaults);
            }
        }
    };

    callbacks.onSaveProject = [this]() {
        auto& projectManager = ProjectManager::getInstance();

        const auto currentProjectFile = projectManager.getCurrentProjectFile();

        // If no file path set (empty path), use Save As flow
        if (currentProjectFile.getFullPathName().isEmpty() ||
            projectManager.requiresV1ProjectCopy()) {
            // Prevent re-entry while a file chooser is already open
            if (fileChooser_ != nullptr)
                return;

            auto initialDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
            if (projectManager.requiresV1ProjectCopy())
                initialDir = daw::audio::convertedProjectFileFor(currentProjectFile, true);

            fileChooser_ = std::make_unique<juce::FileChooser>(tr("dialogs.save_project_as"),
                                                               initialDir, "*.mgd", true);

            auto flags = juce::FileBrowserComponent::saveMode |
                         juce::FileBrowserComponent::canSelectFiles |
                         juce::FileBrowserComponent::warnAboutOverwriting;

            fileChooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
                auto file = chooser.getResult();
                fileChooser_.reset();

                if (!file.getFullPathName().isNotEmpty())
                    return;  // User cancelled

                // Ensure .mgd extension
                if (!file.hasFileExtension(".mgd")) {
                    file = file.withFileExtension(".mgd");
                }

                auto& projectManager = ProjectManager::getInstance();
                if (!projectManager.saveProjectAs(file)) {
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::AlertWindow::WarningIcon, tr("dialogs.save_project_as"),
                        tr("dialogs.error.save_failed") + " " + projectManager.getLastError());
                } else {
                    // Use actual saved path (saveProjectAs may wrap in subdirectory)
                    auto& config = Config::getInstance();
                    config.addRecentProject(
                        projectManager.getCurrentProjectFile().getFullPathName().toStdString());
                    config.save();
                    MenuManager::getInstance().menuItemsChanged();
                }
            });
            return;
        }

        // File path exists, just save
        if (!projectManager.saveProject()) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon, tr("dialogs.save_project"),
                tr("dialogs.error.save_failed") + " " + projectManager.getLastError());
        }
    };

    callbacks.onSaveProjectAs = [this]() {
        // Prevent re-entry while a file chooser is already open
        if (fileChooser_ != nullptr)
            return;

        auto& projectManager = ProjectManager::getInstance();
        auto currentFile = projectManager.getCurrentProjectFile();
        auto initialDir = currentFile.existsAsFile()
                              ? currentFile.getParentDirectory()
                              : juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
        // A v0 project is saved as a new v1 one outside its own folder, which is the only place
        // saveProjectAs accepts: start there, as Save does.
        if (projectManager.requiresV1ProjectCopy())
            initialDir = daw::audio::convertedProjectFileFor(currentFile, true);

        fileChooser_ = std::make_unique<juce::FileChooser>(tr("dialogs.save_project_as"),
                                                           initialDir, "*.mgd", true);

        auto flags = juce::FileBrowserComponent::saveMode |
                     juce::FileBrowserComponent::canSelectFiles |
                     juce::FileBrowserComponent::warnAboutOverwriting;

        fileChooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
            auto file = chooser.getResult();
            fileChooser_.reset();

            if (!file.getFullPathName().isNotEmpty())
                return;  // User cancelled

            // Ensure .mgd extension
            if (!file.hasFileExtension(".mgd")) {
                file = file.withFileExtension(".mgd");
            }

            auto& projectManager = ProjectManager::getInstance();
            if (!projectManager.saveProjectAs(file)) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon, "Save Project As",
                    "Failed to save project: " + projectManager.getLastError());
            } else {
                // Use actual saved path (saveProjectAs may wrap in subdirectory)
                auto& config = Config::getInstance();
                config.addRecentProject(
                    projectManager.getCurrentProjectFile().getFullPathName().toStdString());
                config.save();
                MenuManager::getInstance().menuItemsChanged();
            }
        });
    };

    callbacks.onCommitVersion = [this]() {
        auto& projects = ProjectManager::getInstance();
        if (!projects.hasOpenProject() || !projects.getCurrentProjectFile().existsAsFile()) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon,
                                                   tr("versions.commit.title"),
                                                   tr("versions.alert.save_first"));
            return;
        }
        auto* prompt =
            new MagdaAlertWindow(tr("versions.commit.title"), tr("versions.commit.prompt"),
                                 juce::MessageBoxIconType::NoIcon, this);
        prompt->addTextEditor("message", {});
        prompt->addButton(tr("versions.commit.button"), 1);
        prompt->addButton(tr("dialogs.cancel"), 0);
        prompt->enterModalState(
            true, juce::ModalCallbackFunction::create([prompt](int result) {
                const auto message = prompt->getTextEditorContents("message").trim();
                delete prompt;
                if (result != 1)
                    return;
                const auto committed = VersionHistory::getInstance().active()->commit(message);
                if (committed.failed())
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::AlertWindow::WarningIcon, tr("versions.commit.title"),
                        tr("versions.alert.commit_failed") + " " + committed.getErrorMessage());
            }),
            false);
    };

    callbacks.onRestoreVersion = [this](const VersionHistoryEntry& entry) {
        auto safeThis = juce::Component::SafePointer<MainWindow>(this);
        const auto source = VersionHistory::getInstance().active();
        const auto restored = source->restore(entry, [safeThis](const ProjectInfo& info) {
            if (!safeThis || !safeThis->mainComponent || !safeThis->mainComponent->mainView)
                return;
            auto& tc = safeThis->mainComponent->mainView->getTimelineController();
            tc.restoreProjectState(info.tempo, info.timeSignatureNumerator,
                                   info.timeSignatureDenominator, info.loopEnabled,
                                   info.loopStartBeats, info.loopEndBeats, info.markers,
                                   info.timelineLengthBars);
            safeThis->mainComponent->mainView->applyInitialZoomForProject(info);
        });
        if (restored.failed()) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon, tr("versions.restore.button"),
                tr("versions.alert.restore_failed") + " " + restored.getErrorMessage());
            return;
        }
        SelectionManager::getInstance().clearSelection();
        if (mainComponent && mainComponent->mainView)
            mainComponent->mainView->getTimelineController().dispatch(ClearTimeSelectionEvent{});
    };

    callbacks.onCollectFiles = [this]() {
        auto* engine = mainComponent->getAudioEngine();
        if (!engine || !engine->hasActiveEdit()) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon, tr("collect.title"), tr("collect.alert.no_edit"));
            return;
        }

        // Scan on the message thread (touches clips + plugins); if nothing is
        // external there's no work, so report and stop without a progress window.
        auto plan = MediaCollector::scan();
        if (!plan.hasWork()) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, tr("collect.title"),
                                                   MediaCollector::apply(plan).toMessage());
            return;
        }

        // Owns itself; deletes in threadComplete().
        (new CollectFilesProgressWindow(std::move(plan)))->launchThread();
    };

    // Read when an export dialog opens (#3211). As for bounce, an automation-only
    // selection is not an arrangement range.
    auto exportTimeSelection = [this]() -> BeatRange {
        if (!mainComponent || !mainComponent->mainView)
            return {};
        const auto& selection =
            mainComponent->mainView->getTimelineController().getState().selection;
        if (!selection.isVisuallyActive() || selection.automationOnly)
            return {};
        return {{selection.startBeats}, {selection.endBeats}};
    };

    callbacks.onExportAudio = [this, exportTimeSelection]() {
        // Prevent multiple simultaneous exports
        if (fileChooser_ != nullptr) {
            return;  // Export already in progress
        }

        auto* engine = mainComponent->getAudioEngine();
        if (!engine || !engine->hasActiveEdit()) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                   tr("dialogs.export_audio"),
                                                   tr("dialogs.error.export_no_edit"));
            return;
        }

        // Check if loop region is enabled
        bool hasLoopRegion = engine->isLooping();
        const auto timeSelection = exportTimeSelection();

        const auto& selectedTracks = SelectionManager::getInstance().getSelectedTracks();

        // Show export dialog
        ExportAudioDialog::showDialog(
            this,
            [this, engine, timeSelection](const ExportAudioDialog::Settings& settings) {
                performExport(settings, engine, timeSelection);
            },
            timeSelection.isValid(), hasLoopRegion,
            std::vector<TrackId>(selectedTracks.begin(), selectedTracks.end()));
    };

    callbacks.onExportMidi = [this, exportTimeSelection]() {
        if (fileChooser_ != nullptr)
            return;

        auto* engine = mainComponent->getAudioEngine();
        bool hasLoopRegion = engine && engine->isLooping();
        const auto timeSelection = exportTimeSelection();

        ExportMidiDialog::showDialog(
            this,
            [this, timeSelection](const ExportMidiDialog::Settings& settings) {
                performMidiExport(settings, timeSelection);
            },
            timeSelection.isValid(), hasLoopRegion);
    };

    callbacks.onImportDawProject = [this]() {
        if (fileChooser_ != nullptr)
            return;

        fileChooser_ = std::make_unique<juce::FileChooser>(
            tr("action.import")
                .replace("{0}", magda::technicalText(magda::TechnicalTextToken::DawProject)),
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.dawproject",
            true);

        auto flags =
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;

        fileChooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
            auto file = chooser.getResult();
            fileChooser_.reset();

            if (!file.existsAsFile())
                return;  // User cancelled

            importDawProjectFile(file);
        });
    };

    callbacks.onExportDawProject = [this]() {
        if (fileChooser_ != nullptr)
            return;

        auto& projectManager = ProjectManager::getInstance();
        auto currentFile = projectManager.getCurrentProjectFile();
        auto initialDir = currentFile.existsAsFile()
                              ? currentFile.getParentDirectory()
                              : juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);

        fileChooser_ = std::make_unique<juce::FileChooser>(
            tr("action.export")
                .replace("{0}", magda::technicalText(magda::TechnicalTextToken::DawProject)),
            initialDir, "*.dawproject", true);

        auto flags = juce::FileBrowserComponent::saveMode |
                     juce::FileBrowserComponent::canSelectFiles |
                     juce::FileBrowserComponent::warnAboutOverwriting;

        fileChooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
            auto file = chooser.getResult();
            fileChooser_.reset();

            if (!file.getFullPathName().isNotEmpty())
                return;  // User cancelled

            if (!file.hasFileExtension(".dawproject"))
                file = file.withFileExtension(".dawproject");

            auto& projectManager = ProjectManager::getInstance();
            if (!projectManager.exportDawProject(file)) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon,
                    tr("action.export")
                        .replace("{0}",
                                 magda::technicalText(magda::TechnicalTextToken::DawProject)),
                    tr("dialogs.error.export_failed") + " " + projectManager.getLastError());
            }
        });
    };

    callbacks.onQuit = [this]() { closeButtonPressed(); };

    // Edit menu callbacks
    callbacks.onUndo = []() { UndoManager::getInstance().undo(); };

    callbacks.onRedo = []() { UndoManager::getInstance().redo(); };

    callbacks.onCut = []() {
        auto& clipManager = ClipManager::getInstance();
        auto& selectionManager = SelectionManager::getInstance();
        auto selectedClips = selectionManager.getSelectedClips();
        if (!selectedClips.empty()) {
            clipManager.copyToClipboard(selectedClips);
            if (selectedClips.size() > 1)
                UndoManager::getInstance().beginCompoundOperation("Cut Clips");
            for (auto clipId : selectedClips) {
                auto cmd = std::make_unique<DeleteClipCommand>(clipId);
                UndoManager::getInstance().executeCommand(std::move(cmd));
            }
            if (selectedClips.size() > 1)
                UndoManager::getInstance().endCompoundOperation();
            selectionManager.clearSelection();
        }
    };

    callbacks.onCopy = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::copy, false);
    };

    callbacks.onPaste = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::paste, false);
    };

    callbacks.onDuplicate = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::duplicate, false);
    };

    callbacks.onDuplicateClipWithAutomation = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::duplicateClipWithAutomation,
                                                          false);
    };

    callbacks.onDuplicateClipWithoutAutomation = [this]() {
        mainComponent->getCommandManager().invokeDirectly(
            CommandIDs::duplicateClipWithoutAutomation, false);
    };

    callbacks.onDuplicateClipAsGhost = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::duplicateClipAsGhost, false);
    };

    callbacks.onMakeClipUnique = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::makeClipUnique, false);
    };

    callbacks.onDelete = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::deleteCmd, false);
    };

    callbacks.onSplitOrTrim = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::splitOrTrim, false);
    };

    callbacks.onJoinClips = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::joinClips, false);
    };

    callbacks.onRenderClip = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::renderClip, false);
    };

    callbacks.onRenderTimeSelection = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::renderTimeSelection, false);
    };

    callbacks.onInsertTime = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::insertTime, false);
    };

    callbacks.onDuplicateTimeRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::duplicateTimeRange, false);
    };

    callbacks.onDuplicateLoopRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::duplicateLoopRange, false);
    };

    callbacks.onSplitAllTracksAtCursor = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::splitAllTracksAtCursor,
                                                          false);
    };

    callbacks.onCopyTimeRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::copyTimeRange, false);
    };
    callbacks.onCutTimeRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::cutTimeRange, false);
    };
    callbacks.onDeleteTimeRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::deleteTimeRange, false);
    };
    callbacks.onCopyLoopRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::copyLoopRange, false);
    };
    callbacks.onCutLoopRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::cutLoopRange, false);
    };
    callbacks.onDeleteLoopRange = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::deleteLoopRange, false);
    };
    callbacks.onPasteRipple = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::pasteRipple, false);
    };

    callbacks.onSelectAll = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::selectAll, false);
    };

    callbacks.onPreferences = [] { SettingsWindow::show(SettingsSectionId::General); };

    callbacks.onProjectSettings = [this]() { ProjectSettingsDialog::showDialog(this); };

    callbacks.onAudioSettings = [] { SettingsWindow::show(SettingsSectionId::AudioMidi); };

    // View menu callbacks
    callbacks.onToggleLeftPanel = [this](bool show) {
        if (mainComponent) {
            mainComponent->leftPanelVisible = show;
            mainComponent->resized();
            // Update menu state
            MenuManager::getInstance().updateMenuStates(
                false, false, false, false, mainComponent->leftPanelVisible,
                mainComponent->rightPanelVisible, mainComponent->bottomPanelVisible, false, false,
                false);
        }
    };

    callbacks.onToggleRightPanel = [this](bool show) {
        if (mainComponent) {
            mainComponent->rightPanelVisible = show;
            mainComponent->resized();
            // Update menu state
            MenuManager::getInstance().updateMenuStates(
                false, false, false, false, mainComponent->leftPanelVisible,
                mainComponent->rightPanelVisible, mainComponent->bottomPanelVisible, false, false,
                false);
        }
    };

    callbacks.onToggleBottomPanel = [this](bool show) {
        if (mainComponent) {
            mainComponent->bottomPanelVisible = show;
            mainComponent->resized();
            // Update menu state
            MenuManager::getInstance().updateMenuStates(
                false, false, false, false, mainComponent->leftPanelVisible,
                mainComponent->rightPanelVisible, mainComponent->bottomPanelVisible, false, false,
                false);
        }
    };

    callbacks.onZoomIn = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::zoomIn, false);
    };

    callbacks.onZoomOut = [this]() {
        mainComponent->getCommandManager().invokeDirectly(CommandIDs::zoomOut, false);
    };

    callbacks.onZoomToFit = [this]() {
        if (mainComponent && mainComponent->mainView) {
            auto& tc = mainComponent->mainView->getTimelineController();
            double lengthBeats = tc.getState().timelineLengthBeats;
            tc.dispatch(ZoomToFitBeatsEvent{0.0, lengthBeats});
        }
    };

    callbacks.onZoomLoopToFit = [this]() {
        if (mainComponent && mainComponent->mainView) {
            auto& tc = mainComponent->mainView->getTimelineController();
            const auto& loop = tc.getState().loop;
            if (loop.isValid() && loop.enabled) {
                tc.dispatch(ZoomToFitBeatsEvent{loop.startBeats, loop.endBeats});
            }
        }
    };

    callbacks.onZoomSelectionToFit = [this]() {
        if (mainComponent && mainComponent->mainView) {
            auto& tc = mainComponent->mainView->getTimelineController();
            const auto& sel = tc.getState().selection;
            if (sel.isActive()) {
                tc.dispatch(ZoomToFitBeatsEvent{sel.startBeats, sel.endBeats});
            }
        }
    };

    callbacks.onToggleArrangeSession = []() {
        auto& viewModeController = ViewModeController::getInstance();
        viewModeController.setViewMode(viewModeController.getViewMode() == ViewMode::Live
                                           ? ViewMode::Arrange
                                           : ViewMode::Live);
    };

    callbacks.onToggleFullscreen = [this]() { setFullScreen(!isFullScreen()); };

    callbacks.onToggleScrollbarPosition = [this]() {
        auto& config = Config::getInstance();
        config.setScrollbarOnLeft(!config.getScrollbarOnLeft());
        config.save();
        MenuManager::getInstance().menuItemsChanged();
        if (mainComponent && mainComponent->mainView) {
            mainComponent->mainView->resized();
            // The header column swaps sides, but MainView::paint() draws
            // side-dependent backgrounds; without a repaint the old side keeps
            // its painted pixels (the stale grid / song-map fragment).
            mainComponent->mainView->repaint();
        }
    };

    // Transport menu callbacks
    callbacks.onPlay = [this]() {
        if (mainComponent && mainComponent->mainView) {
            mainComponent->mainView->getTimelineController().dispatch(StartPlaybackEvent{});
        }
    };

    callbacks.onStop = [this]() {
        if (mainComponent && mainComponent->mainView) {
            mainComponent->mainView->getTimelineController().dispatch(StopPlaybackEvent{});
        }
    };

    callbacks.onRecord = [this]() {
        if (mainComponent && mainComponent->mainView) {
            mainComponent->mainView->getTimelineController().dispatch(StartRecordEvent{});
        }
    };

    callbacks.onToggleLoop = [this]() {
        if (mainComponent && mainComponent->mainView) {
            auto& tc = mainComponent->mainView->getTimelineController();
            bool currentlyLooping = tc.getState().loop.enabled;
            tc.dispatch(SetLoopEnabledEvent{!currentlyLooping});
            mainComponent->mainView->setLoopEnabled(!currentlyLooping);
        }
    };

    callbacks.onGoToStart = [this]() {
        if (mainComponent && mainComponent->mainView) {
            mainComponent->mainView->getTimelineController().dispatch(
                SetEditPositionBeatsEvent{0.0});
        }
    };

    callbacks.onGoToEnd = [this]() {
        if (mainComponent && mainComponent->mainView) {
            auto& tc = mainComponent->mainView->getTimelineController();
            double lengthBeats = tc.getState().timelineLengthBeats;
            tc.dispatch(SetEditPositionBeatsEvent{lengthBeats});
        }
    };

    callbacks.onAddMarker = [this]() {
        if (mainComponent)
            mainComponent->getCommandManager().invokeDirectly(CommandIDs::addMarker, false);
    };

    callbacks.onCaptureRecentAudio = [this]() {
        if (mainComponent)
            mainComponent->getCommandManager().invokeDirectly(CommandIDs::captureRecentAudio,
                                                              false);
    };

    callbacks.onGoToPreviousMarker = [this]() {
        if (mainComponent)
            mainComponent->getCommandManager().invokeDirectly(CommandIDs::goToPreviousMarker,
                                                              false);
    };

    callbacks.onGoToNextMarker = [this]() {
        if (mainComponent)
            mainComponent->getCommandManager().invokeDirectly(CommandIDs::goToNextMarker, false);
    };

    // Track menu callbacks - all track operations go through the undo system
    callbacks.onAddTrack = []() {
        auto cmd = std::make_unique<CreateTrackCommand>(TrackType::Media);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    };

    callbacks.onAddGroupTrack = []() {
        auto cmd = std::make_unique<CreateTrackCommand>(TrackType::Group);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    };

    callbacks.onAddAuxTrack = []() {
        auto cmd = std::make_unique<CreateTrackCommand>(TrackType::Aux);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    };

    callbacks.onAddSeparatorTrack = []() {
        UndoManager::getInstance().executeCommand(std::make_unique<CreateTrackCommand>(
            TrackType::Separator, juce::String(),
            SelectionManager::getInstance().getSelectedTrack()));
    };

    callbacks.onAddChordTrack = []() { addChordTrackFromMenu(); };

    callbacks.onShowTrackManager = []() { TrackManagerDialog::show(); };

    callbacks.onDeleteTrack = [this]() {
        // Delete the selected track from MixerView
        if (mainComponent && mainComponent->mixerView) {
            const auto selected = mainComponent->mixerView->getSelectedChannelTrackId();
            if (selected != INVALID_TRACK_ID)
                deleteTracksFromMenu(selected);
        }
    };

    callbacks.onDuplicateTrack = []() {
        TrackId selectedTrack = SelectionManager::getInstance().getSelectedTrack();
        if (selectedTrack != INVALID_TRACK_ID) {
            auto cmd = std::make_unique<DuplicateTrackCommand>(selectedTrack, true);
            UndoManager::getInstance().executeCommand(std::move(cmd));
        }
    };

    callbacks.onDuplicateTrackNoContent = []() {
        TrackId selectedTrack = SelectionManager::getInstance().getSelectedTrack();
        if (selectedTrack != INVALID_TRACK_ID) {
            auto cmd = std::make_unique<DuplicateTrackCommand>(selectedTrack,
                                                               /*duplicateContent=*/false,
                                                               /*duplicateDevices=*/true);
            UndoManager::getInstance().executeCommand(std::move(cmd));
        }
    };

    callbacks.onDuplicateTrackContentOnly = []() {
        TrackId selectedTrack = SelectionManager::getInstance().getSelectedTrack();
        if (selectedTrack != INVALID_TRACK_ID) {
            auto cmd = std::make_unique<DuplicateTrackCommand>(selectedTrack,
                                                               /*duplicateContent=*/true,
                                                               /*duplicateDevices=*/false);
            UndoManager::getInstance().executeCommand(std::move(cmd));
        }
    };

    callbacks.onMuteTrack = [this]() {
        // Toggle mute on the selected track
        if (mainComponent && mainComponent->mixerView) {
            const auto selected = mainComponent->mixerView->getSelectedChannelTrackId();
            if (const auto* track = TrackManager::getInstance().getTrack(selected)) {
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackMuteCommand>(track->id, !track->muted));
            }
        }
    };

    callbacks.onSoloTrack = [this]() {
        // Toggle solo on the selected track
        if (mainComponent && mainComponent->mixerView) {
            const auto selected = mainComponent->mixerView->getSelectedChannelTrackId();
            if (const auto* track = TrackManager::getInstance().getTrack(selected)) {
                UndoManager::getInstance().executeCommand(
                    std::make_unique<SetTrackSoloCommand>(track->id, !track->soloed));
            }
        }
    };

    // Window menu callbacks
    callbacks.onMinimize = [this]() { setMinimised(true); };

    callbacks.onZoom = []() {
        // TODO: Implement window zoom functionality
        // Note: JUCE DocumentWindow doesn't have simple maximize methods on all platforms
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, "Zoom",
                                               "Window zoom functionality not yet implemented.");
    };

    callbacks.onBringAllToFront = [this]() { toFront(true); };

    // Help menu callbacks
    callbacks.onShowHelp = []() {
        // TODO: Implement help
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, "Help",
                                               "Help functionality not yet implemented.");
    };

    callbacks.onOpenManual = []() {
        juce::URL("https://docs.magda.land/").launchInDefaultBrowser();
    };

    callbacks.onCheckForUpdates = []() {
        UpdateChecker::checkAsync([](const UpdateChecker::Result& r) {
            if (!r.success) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon, tr("dialogs.updates.title"),
                    tr("dialogs.updates.error").replace("{0}", r.errorMessage));
                return;
            }
            UpdateChecker::markChecked();
            if (r.updateAvailable) {
                juce::AlertWindow::showOkCancelBox(
                    juce::AlertWindow::InfoIcon, tr("dialogs.updates.title"),
                    tr("dialogs.updates.available_body")
                        .replace("{0}", r.latestVersion)
                        .replace("{1}", r.currentVersion)
                        .replace("{2}", extensions::currentEdition().productName),
                    tr("dialogs.updates.view_release"), tr("dialogs.cancel"), nullptr,
                    juce::ModalCallbackFunction::create([url = r.releaseUrl](int result) {
                        if (result == 1 && url.isNotEmpty())
                            juce::URL(url).launchInDefaultBrowser();
                    }));
            } else {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::InfoIcon, tr("dialogs.updates.title"),
                    tr("dialogs.updates.up_to_date")
                        .replace("{0}", r.currentVersion)
                        .replace("{1}", extensions::currentEdition().productName));
            }
        });
    };

    callbacks.onAbout = [this]() {
        auto* engine = mainComponent ? mainComponent->getAudioEngine() : nullptr;
        AboutDialog::show(engine != nullptr ? engine->engineName() : juce::String());
    };

    // Initialize the menu manager with callbacks
    MenuManager::getInstance().initialize(callbacks);
}

}  // namespace magda
