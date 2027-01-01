// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArticulationsPanel.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "core/ClipArticulations.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "ui/components/common/DeviceControls.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace am = magda::articulation_modulator;

namespace {

constexpr int kRowHeight = 18, kKeyWidth = 28, kRemoveWidth = 16, kTopHeight = 20;

juce::String keyName(int key) {
    return juce::MidiMessage::getMidiNoteName(key, true, true, 3);
}

}  // namespace

/** @brief One row per state, then the row that adds one. */
class ArticulationsPanel::StateList : public juce::Component, public juce::TooltipClient {
  public:
    explicit StateList(ArticulationsPanel& owner) : owner_(owner) {
        editor_.setFont(FontManager::getInstance().getUIFont(10.5f));
        editor_.onReturnKey = [this] { finishRename(true); };
        editor_.onEscapeKey = [this] { finishRename(false); };
        editor_.onFocusLost = [this] { finishRename(true); };
        addChildComponent(editor_);
    }

    int preferredHeight() const {
        return (owner_.states_.size() + (canAdd() ? 1 : 0)) * kRowHeight;
    }

    void paint(juce::Graphics& g) override {
        auto& fonts = FontManager::getInstance();
        const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
        const auto& states = owner_.states_;
        for (int state = 0; state < states.size(); ++state) {
            auto row = rowOf(state);
            const bool picked = state == owner_.picked_;
            if (picked || state == hovered_) {
                g.setColour(picked ? accent.withAlpha(0.18f)
                                   : ActiveTheme::getColour(ActiveTheme::DEVICE_WELL));
                g.fillRoundedRectangle(row.reduced(0, 1).toFloat(), 3.0f);
            }

            const auto key = row.removeFromLeft(kKeyWidth);
            g.setFont(fonts.getMonoFont(9.5f));
            g.setColour(picked ? accent : ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
            g.drawText(keyName(states.firstKey + state), key, juce::Justification::centred, false);

            const auto remove = row.removeFromRight(kRemoveWidth);
            if (state == hovered_ && states.size() > 1) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
                g.drawText("x", remove, juce::Justification::centred, false);
            }

            g.setFont(fonts.getUIFont(10.5f));
            g.setColour(ActiveTheme::getColour(picked ? ActiveTheme::DEVICE_TEXT
                                                      : ActiveTheme::DEVICE_VALUE_TEXT));
            g.drawText(states.names[static_cast<std::size_t>(state)], row.withTrimmedLeft(2),
                       juce::Justification::centredLeft, true);
        }

        if (canAdd()) {
            g.setFont(fonts.getUIFont(10.5f));
            g.setColour(ActiveTheme::getColour(
                hovered_ == states.size() ? ActiveTheme::DEVICE_TEXT : ActiveTheme::DEVICE_DIM));
            g.drawText("+ Add state", rowOf(states.size()), juce::Justification::centred, false);
        }
    }

    void mouseMove(const juce::MouseEvent& e) override {
        hover(e.y / kRowHeight);
    }
    void mouseExit(const juce::MouseEvent&) override {
        hover(-1);
    }

    void mouseUp(const juce::MouseEvent& e) override {
        if (e.mouseWasDraggedSinceMouseDown() || e.getNumberOfClicks() > 1)
            return;
        const int state = e.y / kRowHeight;
        const int count = owner_.states_.size();
        if (state == count && canAdd()) {
            owner_.addState();
        } else if (state >= 0 && state < count) {
            if (count > 1 && onRemove(e.x))
                owner_.removeState(state);
            else
                magda::TrackManager::getInstance().pickModArticulation(owner_.ownerPath,
                                                                       owner_.modIndex_, state);
        }
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override {
        const int state = e.y / kRowHeight;
        if (state < 0 || state >= owner_.states_.size() || onRemove(e.x))
            return;
        renaming_ = state;
        editor_.setBounds(rowOf(state).withTrimmedLeft(kKeyWidth).reduced(0, 1));
        editor_.setText(owner_.states_.names[static_cast<std::size_t>(state)], false);
        editor_.setVisible(true);
        editor_.grabKeyboardFocus();
        editor_.selectAll();
    }

    juce::String getTooltip() override {
        const auto at = getMouseXYRelative();
        const int state = at.y / kRowHeight;
        if (state < 0 || state > owner_.states_.size())
            return {};
        if (state == owner_.states_.size())
            return canAdd() ? "Add a state, on the next key up." : juce::String();
        if (owner_.states_.size() > 1 && onRemove(at.x))
            return "Remove this state.";
        return "Click or play " + keyName(owner_.states_.firstKey + state) +
               " to pick this state. Double-click to rename it.";
    }

  private:
    bool canAdd() const {
        return am::canAdd(owner_.states_);
    }
    bool onRemove(int x) const {
        return x >= getWidth() - kRemoveWidth;
    }
    juce::Rectangle<int> rowOf(int row) const {
        return {0, row * kRowHeight, getWidth(), kRowHeight};
    }
    void hover(int row) {
        if (std::exchange(hovered_, row) != row)
            repaint();
    }

    void finishRename(bool keep) {
        // Hiding the editor takes its focus, which comes back here.
        const int state = std::exchange(renaming_, -1);
        if (state < 0)
            return;
        const auto name = editor_.getText().trim();
        editor_.setVisible(false);
        if (keep && name.isNotEmpty())
            owner_.rename(state, name);
    }

    ArticulationsPanel& owner_;
    juce::TextEditor editor_;
    int hovered_ = -1;
    int renaming_ = -1;
};

ArticulationsPanel::ArticulationsPanel()
    : firstKey_(magda::DraggableValueLabel::Format::MidiNote),
      list_(std::make_unique<StateList>(*this)) {
    firstKey_.setRange(0.0, 127.0, 0.0);
    firstKey_.setSnapToInteger(true);
    firstKey_.setTooltip("First key: picks the first state, and the keys above it the next ones. "
                         "No device on the track plays these keys.");
    firstKey_.onValueChange = [this]() {
        if (!firstKey_.isDragging())
            commitFirstKey();
    };
    firstKey_.onDragEnd = [this](double) { commitFirstKey(); };
    addAndMakeVisible(firstKey_);

    viewport_.setViewedComponent(list_.get(), false);
    viewport_.setScrollBarsShown(true, false);
    viewport_.setScrollBarThickness(6);
    addAndMakeVisible(viewport_);
}

ArticulationsPanel::~ArticulationsPanel() = default;

void ArticulationsPanel::updateFromMod(const magda::ModInfo& mod) {
    modIndex_ = mod.id;
    show(mod);
}

void ArticulationsPanel::followLive(const magda::ModInfo& mod) {
    if (mod.id == modIndex_ && am::isArticulations(mod) &&
        (am::pickedState(mod) != picked_ || am::statesOf(mod) != states_))
        show(mod);
}

void ArticulationsPanel::show(const magda::ModInfo& mod) {
    states_ = am::statesOf(mod);
    picked_ = am::pickedState(mod);
    if (!firstKey_.isDragging()) {
        firstKey_.setRange(0.0, 128.0 - states_.size(), 0.0);
        firstKey_.setValue(states_.firstKey, juce::dontSendNotification);
    }
    resized();
    list_->repaint();
}

void ArticulationsPanel::commitFirstKey() {
    const int key = juce::roundToInt(firstKey_.getValue());
    if (key == states_.firstKey)
        return;
    const auto to = [](int first) {
        return [first](magda::ModInfo& mod) {
            auto states = am::statesOf(mod);
            states.firstKey = first;
            am::setStates(mod, states);
        };
    };
    edit("Change First Key", to(key), to(states_.firstKey));
}

void ArticulationsPanel::rename(int state, const juce::String& name) {
    if (state >= states_.size() || states_.names[static_cast<std::size_t>(state)] == name)
        return;
    const auto to = [state](const juce::String& next) {
        return [state, next](magda::ModInfo& mod) {
            auto states = am::statesOf(mod);
            if (state < states.size())
                states.names[static_cast<std::size_t>(state)] = next;
            am::setStates(mod, states);
        };
    };
    // The clips that call the state by its old name follow.
    const auto choices = [this] {
        const auto* track = magda::TrackManager::getInstance().getTrack(ownerPath.trackId);
        return track != nullptr ? magda::articulations::choicesFor(*track)
                                : std::vector<magda::articulations::Choice>{};
    };
    const auto trackId = ownerPath.trackId;
    const auto before = choices();
    const magda::CompoundOperationScope scope("Rename State");
    edit("Rename State", to(name), to(states_.names[static_cast<std::size_t>(state)]));
    const auto after = choices();
    std::map<juce::String, juce::String> renames;
    for (std::size_t i = 0; i < std::min(before.size(), after.size()); ++i)
        if (before[i].name != after[i].name)
            renames[before[i].name] = after[i].name;
    for (auto& rename : magda::articulations::clipRenames(trackId, renames))
        magda::UndoManager::getInstance().executeCommand(std::move(rename));
}

void ArticulationsPanel::addState() {
    const int state = states_.size();
    // Kept between the two, so redo brings back what undo took out.
    const auto taken = std::make_shared<std::optional<am::Taken>>();
    edit(
        "Add State",
        [state, taken](magda::ModInfo& mod) {
            am::insertState(mod, state,
                            taken->value_or(am::copyOfPicked(mod, am::defaultName(state))));
        },
        [state, taken](magda::ModInfo& mod) { *taken = am::removeState(mod, state); });
}

void ArticulationsPanel::removeState(int state) {
    const auto taken = std::make_shared<am::Taken>();
    edit(
        "Remove State",
        [state, taken](magda::ModInfo& mod) { *taken = am::removeState(mod, state); },
        [state, taken](magda::ModInfo& mod) { am::insertState(mod, state, *taken); });
}

void ArticulationsPanel::edit(const juce::String& description, Change change, Change undo) {
    magda::UndoManager::getInstance().executeCommand(
        std::make_unique<magda::EditModArticulationsCommand>(
            ownerPath, modIndex_, std::move(change), std::move(undo), description));
}

void ArticulationsPanel::paint(juce::Graphics& g) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
    g.setFont(device_controls::labelFont(9.0f));
    g.drawText("FIRST KEY", getLocalBounds().removeFromTop(kTopHeight),
               juce::Justification::centredLeft, false);
}

void ArticulationsPanel::resized() {
    auto area = getLocalBounds();
    firstKey_.setBounds(area.removeFromTop(kTopHeight).removeFromRight(44).reduced(0, 1));
    area.removeFromTop(4);
    viewport_.setBounds(area);
    const int height = list_->preferredHeight();
    const bool scrolls = height > area.getHeight();
    list_->setSize(area.getWidth() - (scrolls ? viewport_.getScrollBarThickness() + 2 : 0), height);
}

}  // namespace magda::daw::ui
