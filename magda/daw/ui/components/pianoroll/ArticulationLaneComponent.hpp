// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <vector>

#include "core/ClipInfo.hpp"
#include "core/TrackManager.hpp"
#include "ui/state/DrawerLaneExtensions.hpp"

namespace magda {

/**
 * @brief The MIDI editor lane where a clip's articulations are chosen by name (#3885).
 *
 * Each articulation is a block that lasts until the next one or its own end. Dragging over beats
 * picks one for them, a click on a block changes it, dragging an edge moves it, and Delete removes
 * the selected one. Notes with an articulation of their own are marked at the bottom.
 */
class ArticulationLaneComponent : public DrawerLaneComponent,
                                  public juce::TooltipClient,
                                  private TrackManagerListener,
                                  private juce::ChangeListener {
  public:
    ArticulationLaneComponent();
    ~ArticulationLaneComponent() override;

    void setView(const DrawerLaneView& view) override;
    juce::String headerText() const override;
    juce::String headerTooltip() const override;
    void headerClicked(juce::Rectangle<int> area) override;

    /// The track's set or source changed, so headerText() may have.
    std::function<void()> onHeaderChanged;

    void paint(juce::Graphics& g) override;
    juce::String getTooltip() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;

  private:
    /// Content beats [start, end) held at one articulation, or at none when it has no name.
    struct Block {
        double start = 0.0;
        double end = 0.0;
        juce::String name;
    };
    struct Range {
        double start = 0.0;
        double end = 0.0;
    };
    /// A block's edge that a drag can move.
    struct Edge {
        Block block;
        bool isEnd = false;
        /// Where the edge may go.
        Range limits;
    };

    void tracksChanged() override {}
    void trackPropertyChanged(int trackId) override;
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    const ClipInfo* clip() const;
    const TrackInfo* track() const;
    bool canEdit() const;
    /// The beats of the clip's content the editor frames.
    Range content() const;
    std::vector<Block> blocks() const;
    std::optional<Block> blockAt(double beat) const;
    /** @brief The edge under @p x: a block's start, or its end where no other block starts. */
    std::optional<Edge> edgeAt(int x) const;
    double snapped(double beat, bool down) const;
    int xFor(double beat) const;

    void paintBlock(juce::Graphics& g, const Block& block, juce::Colour colour, bool known) const;
    void paintNoteMarks(juce::Graphics& g) const;

    /// Offers the names for @p range; @p block is the one it covers, when it covers one.
    void showMenu(Range range, std::optional<Block> block);
    void addSetupItems(juce::PopupMenu& menu);
    void openEditor();

    DrawerLaneView view_;
    /// The selected block's start.
    std::optional<double> selected_;
    /// The beats a drag, or the menu it opened, is choosing for.
    std::optional<Range> choosing_;
    double pressBeat_ = 0.0;
    /// An edge being dragged, and where it is drawn.
    struct Move {
        Edge edge;
        double to = 0.0;
    };
    std::optional<Move> move_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ArticulationLaneComponent)
};

}  // namespace magda
