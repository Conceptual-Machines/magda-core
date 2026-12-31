// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "../../../../state/TimelineController.hpp"
#include "../ClipInspector.hpp"

namespace magda::daw::ui {

ClipInspector::ClipInspector() {
    initHeader();
    magda::Config::getInstance().addListener(this);
    initClipSection();
    initMixSection();
    initWarpSection();
    initPitchSection();
    initFadesSection();
    initLabelsSection();
    initTimeBendSection();
    initSessionLaunchSection();
    initViewport();
    // The viewport's empty space is its inner holder, the container's parent.
    sectionMenu_ = std::make_unique<InspectorSectionMenu>(
        *this, InspectorSectionMenu::Inspector::Clip,
        std::vector<const juce::Component*>{
            &clipPropsContainer_, clipPropsContainer_.getParentComponent(), &clipPropsViewport_,
            fadesSection_.get(), labelsSection_.get(), timeBendSection_.get()});
    sectionMenu_->onSectionsChanged = [this] { updateFromSelectedClip(); };
    lookAndFeelChanged();
}

ClipInspector::~ClipInspector() {
    magda::Config::getInstance().removeListener(this);
    magda::ClipManager::getInstance().removeListener(this);
    magda::TrackManager::getInstance().removeListener(this);
}

double ClipInspector::projectBpm() const {
    return timelineController_ ? timelineController_->getState().tempo.bpm : 120.0;
}

}  // namespace magda::daw::ui
