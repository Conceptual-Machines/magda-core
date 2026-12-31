// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "core/ArticulationSet.hpp"
#include "core/TypeIds.hpp"

namespace magda {

/**
 * @brief Names a track's articulations and what selects each one (#3885).
 *
 * OK sets them on the track in one undo step, and clips on it follow a renamed articulation.
 */
class ArticulationSetDialog : public juce::Component {
  public:
    explicit ArticulationSetDialog(TrackId trackId);
    ~ArticulationSetDialog() override;

    void resized() override;
    void paint(juce::Graphics& g) override;
    void lookAndFeelChanged() override;

    static void showDialog(juce::Component* parent, TrackId trackId);

  private:
    class Row;

    /** @brief What the rows say, and the renames since the dialog opened. */
    struct Edited {
        ArticulationSet set;
        std::map<juce::String, juce::String> renames;
    };
    /// Nothing, with the reason shown, when a row cannot be used.
    std::optional<Edited> read();
    void showSet(const ArticulationSet& set, bool fromTrack);
    Row& addRow(const Articulation& articulation, const juce::String& original);
    void removeRow(const Row* row);
    void layoutRows();
    void showProblem(const juce::String& text);
    void load();
    void save();
    void commit();

    TrackId trackId_;
    juce::Label nameLabel_;
    juce::TextEditor name_;
    juce::TextButton loadButton_;
    juce::TextButton saveButton_;
    juce::Label articulationHeading_;
    juce::Label selectedByHeading_;
    juce::Label numberHeading_;
    juce::Label valueHeading_;
    juce::Viewport viewport_;
    std::unique_ptr<juce::Component> list_;
    std::vector<std::unique_ptr<Row>> rows_;
    juce::TextButton addButton_;
    juce::Label problem_;
    juce::TextButton okButton_;
    juce::TextButton cancelButton_;
    std::unique_ptr<juce::FileChooser> chooser_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ArticulationSetDialog)
};

}  // namespace magda
