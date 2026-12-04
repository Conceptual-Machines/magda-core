// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/UndoManager.hpp"
#include "project_api.hpp"

namespace magda::remote {

/** @brief The project tempo or time signature, set as one undo step (#3526). */
class SetProjectMeterCommand final : public UndoableCommand {
  public:
    struct Meter {
        double tempo = 0.0;
        int numerator = 0;
        int denominator = 0;

        bool operator==(const Meter&) const = default;
    };

    SetProjectMeterCommand(ProjectApi& project, Meter after)
        : project_(project), before_(read(project)), after_(after) {}

    void execute() override {
        write(after_);
        after_ = read(project_);
    }
    void undo() override {
        write(before_);
    }
    bool didMutate() const override {
        return !(after_ == before_);
    }
    juce::String getDescription() const override {
        return after_.tempo != before_.tempo ? "Set Tempo" : "Set Time Signature";
    }
    std::optional<EditForm> editForm() const override {
        EditForm form;
        if (after_.tempo != before_.tempo)
            form.append(setterForm("project.setTempo", editParams({{"tempo", after_.tempo}}),
                                   editParams({{"tempo", before_.tempo}})));
        if (after_.numerator != before_.numerator || after_.denominator != before_.denominator)
            form.append(setterForm(
                "project.setTimeSignature",
                editParams({{"numerator", after_.numerator}, {"denominator", after_.denominator}}),
                editParams(
                    {{"numerator", before_.numerator}, {"denominator", before_.denominator}})));
        return form;
    }

    static Meter read(const ProjectApi& project) {
        const auto& info = project.getCurrentProjectInfo();
        return {info.tempo, info.timeSignatureNumerator, info.timeSignatureDenominator};
    }

  private:
    void write(const Meter& meter) {
        project_.setTempo(meter.tempo);
        project_.setTimeSignature(meter.numerator, meter.denominator);
    }

    ProjectApi& project_;
    Meter before_;
    Meter after_;
};

}  // namespace magda::remote
