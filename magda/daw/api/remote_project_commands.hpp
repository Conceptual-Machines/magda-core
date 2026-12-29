// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/UndoManager.hpp"
#include "../project/TimeSignatureEditForm.hpp"
#include "project_api.hpp"

namespace magda::remote {

/** @brief The project tempo or time signature, set as one undo step (#3526). Tempo steps merge. */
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
        const bool tempo = changesTempo();
        const bool timeSignature = changesTimeSignature();
        write(after_);
        const auto applied = read(project_);
        if (tempo)
            after_.tempo = applied.tempo;
        if (timeSignature) {
            after_.numerator = applied.numerator;
            after_.denominator = applied.denominator;
        }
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
        if (changesTempo())
            form.append(setterForm("project.setTempo", editParams({{"tempo", after_.tempo}}),
                                   editParams({{"tempo", before_.tempo}})));
        if (changesTimeSignature())
            form.append(setterForm(
                "project.setTimeSignature",
                editParams({{"numerator", after_.numerator}, {"denominator", after_.denominator}}),
                editParams(
                    {{"numerator", before_.numerator}, {"denominator", before_.denominator}})));
        return form;
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* next = dynamic_cast<const SetProjectMeterCommand*>(other);
        return next != nullptr && !changesTimeSignature() && !next->changesTimeSignature();
    }
    void mergeWith(const UndoableCommand* other) override {
        after_.tempo = static_cast<const SetProjectMeterCommand*>(other)->after_.tempo;
    }

    static Meter read(const ProjectApi& project) {
        const auto& info = project.getCurrentProjectInfo();
        return {info.tempo, info.timeSignatureNumerator, info.timeSignatureDenominator};
    }

  private:
    bool changesTempo() const {
        return after_.tempo != before_.tempo;
    }
    bool changesTimeSignature() const {
        return after_.numerator != before_.numerator || after_.denominator != before_.denominator;
    }
    /// Only what this step changes: a sync source may have moved the tempo since (#3845).
    void write(const Meter& meter) {
        if (changesTempo())
            project_.setTempo(meter.tempo);
        if (changesTimeSignature())
            project_.setTimeSignature(meter.numerator, meter.denominator);
    }

    ProjectApi& project_;
    Meter before_;
    Meter after_;
};

/** @brief The time signature changes along the arrangement, set as one undo step (#3858). */
class SetTimeSignatureChangesCommand final : public UndoableCommand {
  public:
    using Changes = std::vector<ProjectTimeSignatureChange>;

    SetTimeSignatureChangesCommand(ProjectApi& project, Changes after)
        : project_(project),
          before_(project.getCurrentProjectInfo().timeSignatureChanges),
          after_(normalizedTimeSignatureChanges(std::move(after))) {}

    void execute() override {
        project_.setTimeSignatureChanges(after_);
    }
    void undo() override {
        project_.setTimeSignatureChanges(before_);
    }
    bool didMutate() const override {
        return after_ != before_;
    }
    juce::String getDescription() const override {
        return "Set Time Signature Changes";
    }
    std::optional<EditForm> editForm() const override {
        return timeSignatureChangesForm(before_, after_);
    }

  private:
    ProjectApi& project_;
    Changes before_, after_;
};

}  // namespace magda::remote
