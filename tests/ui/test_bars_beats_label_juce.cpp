// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// A position field that may sit before bar 1 counts back as bars 0, -1, ..., as the clip
// editors' rulers do once a clip's beat 1 moves (#3651).

#include <juce_gui_basics/juce_gui_basics.h>

#include "magda/daw/ui/components/common/BarsBeatsTicksLabel.hpp"

class BarsBeatsLabelSignedPositionTest final : public juce::UnitTest {
  public:
    BarsBeatsLabelSignedPositionTest()
        : juce::UnitTest("BarsBeatsTicksLabel signed position", "magda") {}

    void runTest() override {
        beginTest("A position before bar 1 reads as bar 0 and earlier");
        magda::BarsBeatsTicksLabel label;
        label.setTimeSignature(4, 4);
        label.setRange(-8.0, 100.0);
        label.setValue(-1.0, juce::dontSendNotification);
        expectEquals(label.getDisplayText(), juce::String("0.4.000"));
        label.setValue(-4.0, juce::dontSendNotification);
        expectEquals(label.getDisplayText(), juce::String("0.1.000"));
        label.setValue(-5.0, juce::dontSendNotification);
        expectEquals(label.getDisplayText(), juce::String("-1.4.000"));
        label.setValue(4.0, juce::dontSendNotification);
        expectEquals(label.getDisplayText(), juce::String("2.1.000"));

        beginTest("A length keeps its sign on the magnitude");
        magda::BarsBeatsTicksLabel length;
        length.setBarsBeatsIsPosition(false);
        length.setTimeSignature(4, 4);
        length.setRange(-8.0, 100.0);
        length.setValue(-1.0, juce::dontSendNotification);
        expectEquals(length.getDisplayText(), juce::String("-0.1.000"));
    }
};

static BarsBeatsLabelSignedPositionTest barsBeatsLabelSignedPositionTest;
