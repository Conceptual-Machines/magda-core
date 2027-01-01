// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

namespace magda {

class PianoRollChannels;
class SvgButton;

/**
 * @brief The channels of the track's multichannel rack, beside the piano roll's keyboard (#3938).
 *
 * A click edits one channel, Cmd/Ctrl-click adds or removes one and Shift-click takes the range
 * from the active one. The header's button shows the other channels faded or hides them.
 */
class PianoRollChannelList : public juce::Component {
  public:
    static constexpr int kWidth = 116;

    explicit PianoRollChannelList(PianoRollChannels& channels);
    ~PianoRollChannelList() override;

    /// Reads the channels again. @p hasOrphans adds the row of the notes without a channel.
    void refresh(bool hasOrphans);

    void paint(juce::Graphics& g) override;
    void resized() override;

  private:
    class Rows;

    PianoRollChannels& channels_;
    std::unique_ptr<SvgButton> othersToggle_;
    std::unique_ptr<Rows> rows_;
    juce::Viewport viewport_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PianoRollChannelList)
};

}  // namespace magda
