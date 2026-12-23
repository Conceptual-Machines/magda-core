// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_core/juce_core.h>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/engine/AppServices.hpp"
#include "magda/daw/project/ProjectManager.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"

namespace {

using magda::ProjectManager;

/** @brief The arrangement opens at the zoom its project was saved with (#3782). */
class ViewZoomPersistenceTest final : public juce::UnitTest {
  public:
    ViewZoomPersistenceTest() : juce::UnitTest("View Zoom Persistence", "magda") {}

    void runTest() override {
        magda::test::ScopedJuceTestState guard;
        magda::app_services::bringUp();

        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getNonexistentChildFile("magda_view_zoom", "");
        folder.createDirectory();
        auto& projects = ProjectManager::getInstance();

        beginTest("A project opens with the vertical and horizontal zoom it was saved with");
        juce::File file;
        {
            magda::TimelineController controller;
            const auto& zoom = controller.getState().zoom;
            expect(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
            controller.dispatch(magda::SetZoomEvent{40.0});
            controller.dispatch(magda::SetVerticalZoomEvent{2.0});
            const auto horizontal = zoom.horizontalZoom;
            expect(projects.saveProjectAs(folder.getChildFile("zoomed.mgd")),
                   projects.getLastError());
            // Save As gives the project a folder of its own.
            file = projects.getCurrentProjectFile();

            controller.dispatch(magda::SetZoomEvent{80.0});
            controller.dispatch(magda::SetVerticalZoomEvent{0.75});
            expect(projects.loadProject(file), projects.getLastError());
            expectEquals(zoom.verticalZoom, 2.0);
            expectWithinAbsoluteError(zoom.horizontalZoom, horizontal, 1.0e-9);
            magda::test::drainJuceAsyncWork();
        }

        beginTest("A view made just after the load still gets the zoom");
        {
            expect(projects.loadProject(file), projects.getLastError());
            magda::TimelineController controller;
            magda::test::drainJuceAsyncWork();
            expectEquals(controller.getState().zoom.verticalZoom, 2.0);
        }

        beginTest("A new project made just after a load keeps its own zoom");
        {
            magda::TimelineController controller;
            expect(projects.loadProject(file), projects.getLastError());
            expect(projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard));
            controller.dispatch(magda::SetVerticalZoomEvent{1.0});
            magda::test::drainJuceAsyncWork();
            expectEquals(controller.getState().zoom.verticalZoom, 1.0);
        }

        projects.newProject(ProjectManager::UnsavedChangesPolicy::Discard);
        folder.deleteRecursively();
    }
};

ViewZoomPersistenceTest viewZoomPersistenceTest;

}  // namespace
