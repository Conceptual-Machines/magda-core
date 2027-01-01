// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "magda/daw/ui/components/chain/layout/NodeHeaderStyles.hpp"
#include "magda/daw/ui/components/mixer/LevelMeter.hpp"

namespace {

using magda::level_meter_clock::FrameClock;

/// Moves for @p frames frames, then is done.
struct Follower final : magda::level_meter_clock::FrameFollower {
    explicit Follower(int framesToMove) : frames(framesToMove) {}
    bool advanceFrame() override {
        ++advanced;
        return --frames > 0;
    }
    int frames;
    int advanced = 0;
};

juce::MouseEvent clickOn(juce::Component& component, bool dragged) {
    const auto now = juce::Time::getCurrentTime();
    return {juce::Desktop::getInstance().getMainMouseSource(),
            {5.0f, 5.0f},
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
            1.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            &component,
            &component,
            now,
            {5.0f, 5.0f},
            now,
            1,
            dragged};
}

}  // namespace

class LevelMeterTest final : public juce::UnitTest {
  public:
    LevelMeterTest() : juce::UnitTest("Level Meter Tests", "magda") {}

    void runTest() override {
        const magda::MeterData over{.peakL = 1.5f, .peakR = 0.2f, .clipped = true};

        beginTest("Followers share one clock and leave it when they stop moving");
        {
            FrameClock clock;
            Follower brief(1), longer(3);
            clock.add(brief);
            clock.add(longer);
            clock.add(longer);
            clock.tick();
            expect(!clock.contains(brief));
            expect(clock.contains(longer));
            clock.tick();
            expectEquals(brief.advanced, 1);
            expectEquals(longer.advanced, 2, "added twice, advanced once a frame");
            clock.remove(longer);
            clock.tick();
            expectEquals(longer.advanced, 2);
        }

        beginTest("A meter nobody sees takes no frames and still latches a clip");
        {
            magda::LevelMeter meter;
            meter.setLevels(over);
            expect(!meter.isMoving());
            expect(meter.isClipped());
        }

        beginTest("A click clears the clip mark, where clicks otherwise pass through too");
        {
            magda::LevelMeter meter;
            meter.setSize(10, 100);
            meter.setInterceptsMouseClicks(false, false);
            expect(!meter.hitTest(5, 5));
            meter.setLevels(over);
            expect(meter.hitTest(5, 5));

            meter.mouseUp(clickOn(meter, true));
            expect(meter.isClipped(), "a drag is not a click");
            meter.mouseUp(clickOn(meter, false));
            expect(!meter.isClipped());
            expect(!meter.hitTest(5, 5));
        }

        beginTest("A click on the gain slider over a meter clears it, a drag does not");
        {
            magda::LevelMeter meter;
            magda::daw::ui::node_header::GainSliderWithMeterTooltip slider(
                juce::Slider::LinearVertical, juce::Slider::NoTextBox, meter);
            slider.setSliderSnapsToMousePosition(false);
            slider.setBounds(0, 0, 20, 120);
            meter.setLevels(over);

            slider.mouseDown(clickOn(slider, false));
            slider.mouseUp(clickOn(slider, true));
            expect(meter.isClipped());
            slider.mouseDown(clickOn(slider, false));
            slider.mouseUp(clickOn(slider, false));
            expect(!meter.isClipped());
        }

        beginTest("A new take drops the clip mark of the last one");
        {
            magda::LevelMeter meter;
            meter.setLevels(over);
            magda::LevelMeter::startNewTake();
            meter.setLevels({.peakL = 0.1f, .peakR = 0.1f});
            expect(!meter.isClipped());
        }
    }
};

static LevelMeterTest levelMeterTest;
