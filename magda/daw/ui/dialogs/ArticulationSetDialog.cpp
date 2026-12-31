// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArticulationSetDialog.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include "../themes/ActiveTheme.hpp"
#include "../themes/DialogLookAndFeel.hpp"
#include "../themes/FontManager.hpp"
#include "core/AppPaths.hpp"
#include "core/ClipArticulations.hpp"
#include "core/StringTable.hpp"
#include "core/TrackManager.hpp"

namespace magda {

namespace {

constexpr int kRowHeight = 26;
constexpr int kRowGap = 4;
constexpr int kGap = 6;
constexpr int kRemoveWidth = 26;

/// A row's columns: name, selected by, key or number, velocity or value, remove.
std::array<juce::Rectangle<int>, 5> columns(juce::Rectangle<int> row) {
    std::array<juce::Rectangle<int>, 5> cells;
    cells[4] = row.removeFromRight(kRemoveWidth);
    row.removeFromRight(kGap);
    cells[3] = row.removeFromRight(70);
    row.removeFromRight(kGap);
    cells[2] = row.removeFromRight(70);
    row.removeFromRight(kGap);
    cells[1] = row.removeFromRight(130);
    row.removeFromRight(kGap);
    cells[0] = row;
    return cells;
}

std::optional<int> parseMidiNumber(const juce::String& text) {
    const auto trimmed = text.trim();
    if (trimmed.isEmpty() || !trimmed.containsOnly("0123456789") || trimmed.length() > 3)
        return std::nullopt;
    const int number = trimmed.getIntValue();
    return number <= 127 ? std::optional<int>(number) : std::nullopt;
}

}  // namespace

/** @brief One articulation's fields. */
class ArticulationSetDialog::Row : public juce::Component {
  public:
    Row(const Articulation& articulation, juce::String original) : original(std::move(original)) {
        name.setText(articulation.name, false);
        name.setTextToShowWhenEmpty(tr("articulations.placeholder.name"),
                                    ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        kind.addItem(tr("articulations.option.key_switch"), 1);
        kind.addItem(tr("articulations.option.controller"), 2);
        kind.addItem(tr("articulations.option.program"), 3);
        kind.setSelectedId(static_cast<int>(articulation.kind) + 1, juce::dontSendNotification);
        number.setText(articulation.kind == ArticulationSwitch::KeySwitch
                           ? articulationSwitchLabel(articulation)
                           : juce::String(articulation.number),
                       false);
        value.setText(juce::String(articulation.value), false);
        remove.setButtonText(juce::String(juce::CharPointer_UTF8("\xc3\x97")));
        remove.setTooltip(tr("articulations.button.remove.tooltip"));
        number.setTooltip(tr("articulations.field.number.tooltip"));
        value.setTooltip(tr("articulations.field.value.tooltip"));

        for (auto* editor : {&name, &number, &value}) {
            editor->setJustification(juce::Justification::centredLeft);
            editor->setIndents(6, 0);
            addAndMakeVisible(editor);
        }
        addAndMakeVisible(kind);
        addAndMakeVisible(remove);

        shownKind_ = selectedKind();
        kind.onChange = [this] { kindChanged(); };
        value.setVisible(shownKind_ != ArticulationSwitch::Program);
    }

    void resized() override {
        const auto cells = columns(getLocalBounds());
        name.setBounds(cells[0]);
        kind.setBounds(cells[1]);
        number.setBounds(cells[2]);
        value.setBounds(cells[3]);
        remove.setBounds(cells[4]);
    }

    bool isBlank() const {
        return name.getText().trim().isEmpty() && original.isEmpty();
    }

    /** @brief The articulation the fields give, or nothing when a number is not one. */
    std::optional<Articulation> read() const {
        Articulation articulation;
        articulation.name = name.getText().trim();
        articulation.kind = selectedKind();
        const auto parsedNumber = articulation.kind == ArticulationSwitch::KeySwitch
                                      ? parseKeyName(number.getText())
                                      : parseMidiNumber(number.getText());
        if (!parsedNumber)
            return std::nullopt;
        articulation.number = *parsedNumber;
        if (articulation.kind != ArticulationSwitch::Program) {
            const auto parsedValue = parseMidiNumber(value.getText());
            if (!parsedValue ||
                (articulation.kind == ArticulationSwitch::KeySwitch && *parsedValue == 0))
                return std::nullopt;
            articulation.value = *parsedValue;
        }
        return articulation;
    }

    /// The track's name for it when the dialog opened; empty for a new one.
    juce::String original;
    juce::TextEditor name;
    juce::ComboBox kind;
    juce::TextEditor number;
    juce::TextEditor value;
    juce::TextButton remove;

  private:
    ArticulationSwitch selectedKind() const {
        return static_cast<ArticulationSwitch>(kind.getSelectedId() - 1);
    }

    /// Keeps the number across the change, as a key name or as digits.
    void kindChanged() {
        const auto next = selectedKind();
        const auto current = shownKind_ == ArticulationSwitch::KeySwitch
                                 ? parseKeyName(number.getText())
                                 : parseMidiNumber(number.getText());
        shownKind_ = next;
        if (current)
            number.setText(next == ArticulationSwitch::KeySwitch
                               ? articulationSwitchLabel({.kind = next, .number = *current})
                               : juce::String(*current),
                           false);
        value.setVisible(next != ArticulationSwitch::Program);
    }

    ArticulationSwitch shownKind_ = ArticulationSwitch::KeySwitch;
};

ArticulationSetDialog::ArticulationSetDialog(TrackId trackId)
    : trackId_(trackId), list_(std::make_unique<juce::Component>()) {
    setLookAndFeel(&daw::ui::DialogLookAndFeel::getInstance());

    const auto label = [this](juce::Label& target, const char* key) {
        target.setText(tr(key), juce::dontSendNotification);
        target.setFont(FontManager::getInstance().getUIFont(12.0f));
        target.setColour(juce::Label::textColourId, ActiveTheme::getSecondaryTextColour());
        target.setBorderSize({});
        addAndMakeVisible(target);
    };
    label(nameLabel_, "articulations.label.name");
    label(articulationHeading_, "articulations.heading.articulation");
    label(selectedByHeading_, "articulations.heading.selected_by");
    label(numberHeading_, "articulations.heading.number");
    label(valueHeading_, "articulations.heading.value");

    name_.setJustification(juce::Justification::centredLeft);
    name_.setIndents(6, 0);
    addAndMakeVisible(name_);

    const auto button = [this](juce::TextButton& target, const char* key, auto action) {
        target.setButtonText(tr(key));
        target.onClick = std::move(action);
        addAndMakeVisible(target);
    };
    button(loadButton_, "articulations.button.load", [this] { load(); });
    button(saveButton_, "articulations.button.save", [this] { save(); });
    button(addButton_, "articulations.button.add", [this] {
        // The next key up from the last one, as key switches usually run.
        Articulation next;
        if (!rows_.empty())
            if (const auto last = rows_.back()->read()) {
                next = *last;
                next.name.clear();
                if (next.kind != ArticulationSwitch::Controller)
                    next.number = std::min(127, next.number + 1);
            }
        auto& row = addRow(next, {});
        layoutRows();
        viewport_.setViewPosition(0, list_->getHeight());
        row.name.grabKeyboardFocus();
    });
    button(okButton_, "dialogs.ok", [this] { commit(); });
    button(cancelButton_, "dialogs.cancel", [this] {
        if (auto* window = findParentComponentOfClass<juce::DialogWindow>())
            window->exitModalState(0);
    });

    problem_.setFont(FontManager::getInstance().getUIFont(12.0f));
    problem_.setColour(juce::Label::textColourId,
                       ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
    addAndMakeVisible(problem_);

    viewport_.setViewedComponent(list_.get(), false);
    viewport_.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport_);

    if (const auto* track = TrackManager::getInstance().getTrack(trackId_))
        showSet(track->articulationSet, true);
    setSize(560, 420);
}

ArticulationSetDialog::~ArticulationSetDialog() {
    setLookAndFeel(nullptr);
}

void ArticulationSetDialog::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND));
}

void ArticulationSetDialog::lookAndFeelChanged() {
    refreshHostWindowBackground(*this);
}

void ArticulationSetDialog::resized() {
    auto bounds = getLocalBounds().reduced(20);

    auto top = bounds.removeFromTop(28);
    saveButton_.setBounds(top.removeFromRight(90));
    top.removeFromRight(kGap);
    loadButton_.setBounds(top.removeFromRight(80));
    top.removeFromRight(kGap);
    nameLabel_.setBounds(top.removeFromLeft(50));
    name_.setBounds(top);
    bounds.removeFromTop(14);

    auto bottom = bounds.removeFromBottom(32);
    cancelButton_.setBounds(bottom.removeFromRight(100));
    bottom.removeFromRight(10);
    okButton_.setBounds(bottom.removeFromRight(100));
    bottom.removeFromRight(10);
    addButton_.setBounds(bottom.removeFromLeft(150));
    problem_.setBounds(bounds.removeFromBottom(26));

    const auto headings = columns(
        bounds.removeFromTop(18).withTrimmedRight(viewport_.getScrollBarThickness() + kGap));
    articulationHeading_.setBounds(headings[0]);
    selectedByHeading_.setBounds(headings[1]);
    numberHeading_.setBounds(headings[2]);
    valueHeading_.setBounds(headings[3].withRight(headings[4].getRight()));
    bounds.removeFromTop(4);
    viewport_.setBounds(bounds);
    layoutRows();
}

void ArticulationSetDialog::layoutRows() {
    const int width = viewport_.getWidth() - viewport_.getScrollBarThickness() - kGap;
    list_->setSize(std::max(0, width), static_cast<int>(rows_.size()) * (kRowHeight + kRowGap));
    for (size_t i = 0; i < rows_.size(); ++i)
        rows_[i]->setBounds(0, static_cast<int>(i) * (kRowHeight + kRowGap), list_->getWidth(),
                            kRowHeight);
}

ArticulationSetDialog::Row& ArticulationSetDialog::addRow(const Articulation& articulation,
                                                          const juce::String& original) {
    auto row = std::make_unique<Row>(articulation, original);
    row->remove.onClick = [this, removed = row.get()] {
        // Later: the button is still handling this click.
        juce::MessageManager::callAsync(
            [safeThis = juce::Component::SafePointer<ArticulationSetDialog>(this), removed] {
                if (safeThis != nullptr)
                    safeThis->removeRow(removed);
            });
    };
    list_->addAndMakeVisible(*row);
    rows_.push_back(std::move(row));
    return *rows_.back();
}

void ArticulationSetDialog::removeRow(const Row* row) {
    std::erase_if(rows_, [row](const auto& candidate) { return candidate.get() == row; });
    layoutRows();
}

void ArticulationSetDialog::showSet(const ArticulationSet& set, bool fromTrack) {
    rows_.clear();
    name_.setText(set.name, false);
    for (const auto& articulation : set.articulations)
        addRow(articulation, fromTrack ? articulation.name : juce::String());
    if (rows_.empty())
        addRow({}, {});
    layoutRows();
}

void ArticulationSetDialog::showProblem(const juce::String& text) {
    problem_.setText(text, juce::dontSendNotification);
}

std::optional<ArticulationSetDialog::Edited> ArticulationSetDialog::read() {
    showProblem({});
    Edited edited;
    edited.set.name = name_.getText().trim();
    for (const auto& row : rows_) {
        if (row->isBlank())
            continue;
        const auto articulation = row->read();
        const auto name = row->name.getText().trim();
        const auto problem = name.isEmpty() ? tr("articulations.error.no_name")
                             : edited.set.find(name) != nullptr
                                 ? tr("articulations.error.same_name")
                             : !articulation.has_value() ? tr("articulations.error.number")
                                                         : juce::String();
        if (problem.isNotEmpty()) {
            showProblem(problem);
            viewport_.setViewPosition(0, row->getY());
            row->name.grabKeyboardFocus();
            return std::nullopt;
        }
        if (row->original.isNotEmpty() && row->original != name)
            edited.renames[row->original] = name;
        edited.set.articulations.push_back(*articulation);
    }
    return edited;
}

void ArticulationSetDialog::commit() {
    const auto edited = read();
    if (!edited)
        return;
    articulations::setTrackSet(trackId_, edited->set, edited->renames);
    if (auto* window = findParentComponentOfClass<juce::DialogWindow>())
        window->exitModalState(1);
}

void ArticulationSetDialog::load() {
    chooser_ = std::make_unique<juce::FileChooser>(
        tr("articulations.dialog.load"), paths::articulationsDir(),
        juce::String("*") + ArticulationSet::kFileExtension);
    chooser_->launchAsync(juce::FileBrowserComponent::openMode |
                              juce::FileBrowserComponent::canSelectFiles,
                          [this](const juce::FileChooser& chooser) {
                              const auto file = chooser.getResult();
                              if (file == juce::File())
                                  return;
                              const auto set = ArticulationSet::load(file);
                              showProblem(set ? juce::String() : tr("articulations.error.load"));
                              if (set)
                                  showSet(*set, false);
                          });
}

void ArticulationSetDialog::save() {
    auto edited = read();
    if (!edited)
        return;
    const auto fileName = juce::File::createLegalFileName(
        edited->set.name.isNotEmpty() ? edited->set.name : tr("articulations.default_name"));
    chooser_ = std::make_unique<juce::FileChooser>(
        tr("articulations.dialog.save"),
        paths::articulationsDir().getChildFile(fileName + ArticulationSet::kFileExtension),
        juce::String("*") + ArticulationSet::kFileExtension);
    chooser_->launchAsync(
        juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
            juce::FileBrowserComponent::warnAboutOverwriting,
        [this, set = std::move(edited->set)](const juce::FileChooser& chooser) mutable {
            const auto chosen = chooser.getResult();
            if (chosen == juce::File())
                return;
            const auto file = chosen.withFileExtension(ArticulationSet::kFileExtension);
            if (set.name.isEmpty()) {
                set.name = file.getFileNameWithoutExtension();
                name_.setText(set.name, false);
            }
            showProblem(set.save(file) ? juce::String() : tr("articulations.error.save"));
        });
}

void ArticulationSetDialog::showDialog(juce::Component* parent, TrackId trackId) {
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = tr("articulations.dialog.title");
    options.dialogBackgroundColour = ActiveTheme::getColour(ActiveTheme::PANEL_BACKGROUND);
    options.content.setOwned(new ArticulationSetDialog(trackId));
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    if (parent != nullptr)
        options.componentToCentreAround = parent->getTopLevelComponent();
    options.launchAsync();
}

}  // namespace magda
