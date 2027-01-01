// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "EditTool.hpp"

namespace magda {

class SvgButton;

namespace edit_toolbar {
constexpr int kHeight = 40;
constexpr int kButton = 28;
constexpr int kWellPad = 3;
constexpr int kGap = 2;

/** @brief v1 toolbar button: 28px, radius 6, a filled chip with a hairline when engaged. */
void styleButton(SvgButton& button);
/** @brief The recessed well behind a button group. */
void paintWell(juce::Graphics& g, juce::Rectangle<int> well);
/** @brief A vertical divider between toolbar groups. */
void paintDivider(juce::Graphics& g, int x, int toolbarHeight);

/** @brief The wells and dividers a toolbar layout produced, for its paint(). */
struct Decor {
    std::vector<juce::Rectangle<int>> wells;
    std::vector<int> dividers;

    void clear();
    void paint(juce::Graphics& g, int toolbarHeight) const;
};

/**
 * @brief Places toolbar items in a row from one edge, vertically centred, recording wells and
 * dividers into a Decor.
 */
class Row {
  public:
    enum class From { Left, Right };

    Row(Decor& decor, juce::Rectangle<int> bounds, int startX, From from);

    /** Centres @p build's items in @p bounds; @p build runs twice, to measure then place. */
    static void centred(Decor& decor, juce::Rectangle<int> bounds,
                        const std::function<void(Row&)>& build);

    Row& button(juce::Component& component);
    Row& item(juce::Component& component, int width, int height);
    Row& space(int px);
    Row& divider();
    Row& openWell();
    Row& closeWell();

    int position() const {
        return x_;
    }

  private:
    juce::Rectangle<int> take(int width, int height);

    Decor* decor_;
    juce::Rectangle<int> bounds_;
    int x_;
    From from_;
    int wellStart_ = -1;
    bool wellHasItem_ = false;
};
}  // namespace edit_toolbar

/** @brief The icon a tool's button draws, as BinaryData and its size. */
std::pair<const char*, int> editToolIcon(EditTool tool);

/** @brief Tools in toolbar order, each with its tooltip. */
using EditToolList = std::vector<std::pair<EditTool, const char*>>;

/** @brief A surface's tool buttons in their well, bound to its EditToolState. */
class EditToolButtons : public juce::Component, private juce::ChangeListener {
  public:
    static constexpr int kWidth =
        edit_toolbar::kButton * 5 + edit_toolbar::kGap * 4 + edit_toolbar::kWellPad * 2;
    static constexpr int kHeight = edit_toolbar::kButton + edit_toolbar::kWellPad * 2;

    /** @p tooltips are in tool order, Pointer to Erase; each tool's key is added to its own. */
    EditToolButtons(EditToolState& state, const std::array<const char*, 5>& tooltips);
    /** Only @p tools, in that order, each with its tooltip. */
    EditToolButtons(EditToolState& state, const EditToolList& tools);
    ~EditToolButtons() override;

    /** Greys out @p tool's button; it stays where it is. */
    void setToolEnabled(EditTool tool, bool enabled);

    /** @brief EditToolState::handleKeyPressed(), but a greyed-out tool's key does nothing. */
    bool handleKeyPressed(const juce::KeyPress& key);
    /** Call from keyStateChanged so a held tool key reverts on release. */
    void handleKeyStateChanged();

    int getNumTools() const {
        return static_cast<int>(buttons_.size());
    }

    static constexpr int widthFor(int count) {
        return edit_toolbar::kButton * count + edit_toolbar::kGap * (count - 1) +
               edit_toolbar::kWellPad * 2;
    }

    void paint(juce::Graphics& g) override;
    void resized() override;

  private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void syncButtons();
    void syncTooltips();

    struct ToolButton {
        EditTool tool;
        const char* tooltip;
        std::unique_ptr<SvgButton> button;
    };

    EditToolState& state_;
    std::vector<ToolButton> buttons_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EditToolButtons)
};

}  // namespace magda
