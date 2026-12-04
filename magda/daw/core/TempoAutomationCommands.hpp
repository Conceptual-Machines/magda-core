// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "AutomationInfo.hpp"
#include "AutomationStateCapture.hpp"

namespace magda {

// Global timeline edits move tempo even when its lane is hidden (#2928).
class RippleTempoAutomationCommand : public AutomationEditCommand {
  public:
    enum class Mode { Insert, Delete, Duplicate };
    RippleTempoAutomationCommand(Mode mode, double startBeat, double endBeat)
        : mode_(mode), startBeat_(startBeat), endBeat_(endBeat) {}
    juce::String getDescription() const override {
        return "Ripple Tempo Automation";
    }

  private:
    void watch(AutomationStateCapture& states) override;
    void apply() override;

    Mode mode_;
    double startBeat_;
    double endBeat_;
};

}  // namespace magda
