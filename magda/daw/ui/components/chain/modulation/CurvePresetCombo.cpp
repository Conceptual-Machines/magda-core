// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "modulation/CurvePresetCombo.hpp"

#include <utility>

#include "core/PresetManager.hpp"
#include "ui/components/common/DeviceControls.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"

namespace magda::daw::ui {

namespace {

juce::String presetPath(const juce::String& category, const juce::String& name) {
    juce::StringArray parts;
    parts.addTokens(category, "/", "");
    parts.add(name);
    parts.trim();
    parts.removeEmptyStrings();
    return parts.joinIntoString("/");
}

}  // namespace

CurvePresetCombo::CurvePresetCombo(magda::LFOCurveEditor& editor) : editor_(editor) {
    setTextWhenNothingSelected("Preset");
    setLookAndFeel(&DeviceControlLookAndFeel::getInstance());
    setTooltip("Replace the curve with a preset.");
    onChange = [this]() { loadSelected(); };
    rebuildItems();
}

void CurvePresetCombo::showPopup() {
    rebuildItems();
    juce::ComboBox::showPopup();
}

void CurvePresetCombo::rebuildItems() {
    clear(juce::dontSendNotification);

    const auto addFactory = [this](const char* name, magda::CurvePreset preset) {
        addItem(name, static_cast<int>(preset) + 1);
    };
    addSectionHeading("Factory");
    addFactory("Triangle", magda::CurvePreset::Triangle);
    addFactory("Sine", magda::CurvePreset::Sine);
    addFactory("Ramp Up", magda::CurvePreset::RampUp);
    addFactory("Ramp Down", magda::CurvePreset::RampDown);
    addFactory("S-Curve", magda::CurvePreset::SCurve);
    addFactory("Exp", magda::CurvePreset::Exponential);
    addFactory("Log", magda::CurvePreset::Logarithmic);

    userPresets_ = magda::PresetManager::getInstance().getCurvePresets();
    if (!userPresets_.isEmpty()) {
        addSectionHeading("User");
        for (int i = 0; i < userPresets_.size(); ++i)
            addItem(userPresets_[i], kUserPresetIdBase + i);
    }

    syncSelection();
}

void CurvePresetCombo::syncSelection() {
    dropStaleUserPreset();

    int id = 0;
    const auto* mod = editor_.getModInfo();
    if (userPreset_ && editor_.showsCurve(userPreset_->points)) {
        const int index = userPresets_.indexOf(userPreset_->name);
        id = index >= 0 ? kUserPresetIdBase + index : 0;
    } else if (mod != nullptr && mod->curvePreset != magda::CurvePreset::Custom &&
               editor_.showsPreset(mod->curvePreset)) {
        id = static_cast<int>(mod->curvePreset) + 1;
    }
    setSelectedId(id, juce::dontSendNotification);
}

void CurvePresetCombo::dropStaleUserPreset() {
    if (!userPreset_)
        return;
    const auto* mod = editor_.getModInfo();
    if (mod == nullptr || mod->curvePreset != userPreset_->base ||
        !(editor_.getUndoOwnerPath() == userPreset_->owner) ||
        editor_.getUndoModIndex() != userPreset_->modIndex)
        userPreset_.reset();
}

void CurvePresetCombo::loadSelected() {
    const int id = getSelectedId();
    if (id >= kUserPresetIdBase)
        loadUserPreset(userPresets_[id - kUserPresetIdBase]);
    else if (id > 0)
        loadFactoryPreset(static_cast<magda::CurvePreset>(id - 1));
}

void CurvePresetCombo::loadFactoryPreset(magda::CurvePreset preset) {
    userPreset_.reset();
    editor_.loadPreset(preset);
    syncSelection();
    if (onPresetChanged)
        onPresetChanged();
}

void CurvePresetCombo::loadUserPreset(const juce::String& name) {
    std::vector<magda::CurvePointData> points;
    auto& presets = magda::PresetManager::getInstance();
    if (!presets.loadCurvePreset(name, points)) {
        syncSelection();
        showError("Load Curve Preset Failed", presets.getLastError());
        return;
    }

    editor_.loadCurvePoints(points);
    userPreset_ = currentCurveAs(name);
    syncSelection();
    if (onPresetChanged)
        onPresetChanged();
}

CurvePresetCombo::UserPreset CurvePresetCombo::currentCurveAs(const juce::String& name) const {
    const auto* mod = editor_.getModInfo();
    return {name, editor_.getCurvePoints(),
            mod != nullptr ? mod->curvePreset : magda::CurvePreset::Custom,
            editor_.getUndoOwnerPath(), editor_.getUndoModIndex()};
}

void CurvePresetCombo::followUserPreset(const CurvePresetCombo& other) {
    userPreset_ = other.userPreset_;
    rebuildItems();
}

void CurvePresetCombo::showSaveDialog() {
    dropStaleUserPreset();
    const auto previous = userPreset_ ? userPreset_->name : juce::String("Custom Curve");

    auto* alert = new magda::MagdaAlertWindow(
        "Save Curve Preset",
        "Enter a name for this curve preset:", juce::MessageBoxIconType::NoIcon);
    alert->addTextEditor("name", previous.fromLastOccurrenceOf("/", false, false), "Name:");
    alert->addTextEditor("category",
                         previous.containsChar('/')
                             ? previous.upToLastOccurrenceOf("/", false, false)
                             : juce::String(),
                         "Category (optional):");
    alert->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    alert->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    // The curve as it is now is the one saved, even if the modulator changes behind the dialog.
    auto onClosed = [safeThis = juce::Component::SafePointer(this), alert,
                     preset = currentCurveAs({})](int result) mutable {
        const std::unique_ptr<magda::MagdaAlertWindow> owned(alert);
        const auto name = alert->getTextEditorContents("name").trim();
        if (result != 1 || safeThis == nullptr || name.isEmpty())
            return;

        preset.name = presetPath(alert->getTextEditorContents("category"), name);
        if (!magda::PresetManager::getInstance().getCurvePresets().contains(preset.name)) {
            safeThis->saveUserPreset(std::move(preset));
            return;
        }

        juce::AlertWindow::showAsync(
            juce::MessageBoxOptions()
                .withIconType(juce::MessageBoxIconType::QuestionIcon)
                .withTitle("Overwrite Preset?")
                .withMessage("\"" + preset.name + "\" already exists. Overwrite?")
                .withButton("Overwrite", 1)
                .withButton("Cancel", 0),
            [safeThis, preset](int choice) {
                if (choice == 1 && safeThis != nullptr)
                    safeThis->saveUserPreset(preset);
            });
    };
    alert->enterModalState(true, juce::ModalCallbackFunction::create(std::move(onClosed)));
}

void CurvePresetCombo::saveUserPreset(UserPreset preset) {
    if (preset.points.size() < 2) {
        showError("Save Curve Preset Failed", "Curve needs at least two points.");
        return;
    }

    auto& presets = magda::PresetManager::getInstance();
    if (!presets.saveCurvePreset(preset.points, preset.name)) {
        showError("Save Curve Preset Failed", presets.getLastError());
        return;
    }

    userPreset_ = std::move(preset);
    rebuildItems();
    if (onPresetChanged)
        onPresetChanged();
}

void CurvePresetCombo::showError(const juce::String& title, const juce::String& message) {
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
                                     .withIconType(juce::MessageBoxIconType::WarningIcon)
                                     .withTitle(title)
                                     .withMessage(message)
                                     .withButton("OK", 0),
                                 nullptr);
}

}  // namespace magda::daw::ui
