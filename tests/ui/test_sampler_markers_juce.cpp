// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>

#include "JuceTestStateGuard.hpp"
#include "magda/daw/ui/components/chain/custom_ui/SamplerUI.hpp"
#include "magda/sdk/waveview/WaveformView.hpp"

/** Dragging the Sampler's waveform markers one sample at a time (#3893). */

using namespace magda;

namespace {

constexpr double kRate = 48000.0;
constexpr int kFrames = 48000;
constexpr int kPaneWidth = 800;
constexpr int kMiddle = kPaneWidth / 2;
constexpr int kPixelsPerSample = static_cast<int>(sdk::WaveformView::kMaxPixelsPerSample);

juce::MouseEvent eventAt(juce::Component& c, int x, int y) {
    const auto at = juce::Point<int>(x, y).toFloat();
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at,
                            juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            &c, &c, now, at, now, 1, false);
}

class SamplerMarkersTest final : public juce::UnitTest {
  public:
    SamplerMarkersTest() : juce::UnitTest("Sampler Marker Tests", "magda") {}

    void runTest() override {
        const char* const names[] = {"start", "end", "loop in", "loop out"};
        for (int marker = 0; marker < 4; ++marker)
            test::runWithCleanJuceState([&] {
                beginTest(juce::String("The ") + names[marker] + " marker drags to each sample");
                dragOneSampleAtATime(marker);
            });
    }

  private:
    void dragOneSampleAtATime(int marker) {
        juce::AudioBuffer<float> audio(1, kFrames);
        audio.clear();
        daw::ui::SamplerUI ui;
        ui.setSize(900, 300);
        ui.setWaveformData(&audio, kRate, kFrames / kRate);

        // The marker under test in the middle of the sample, the others at its ends.
        float at[] = {0.0f, 1.0f, 0.0f, 1.0f};
        at[marker] = 0.5f;
        ui.updateParameters(0.001f, 0.1f, 1.0f, 0.1f, 0.0f, 0.0f, 0.0f, at[0], at[1], marker >= 2,
                            at[2], at[3], 1.0f, "sample", 60, 0.0f, 0.0f);

        int changed = -1;
        float value = 0.0f;
        ui.onParameterChanged = [&](int index, float seconds) {
            changed = index;
            value = seconds;
        };

        auto& pane = ui.expandablePart();
        pane.setSize(kPaneWidth, 200);
        // Up the ruler, as far in as it goes.
        pane.mouseDown(eventAt(pane, kMiddle, 5));
        pane.mouseDrag(eventAt(pane, kMiddle, -1000));
        pane.mouseUp(eventAt(pane, kMiddle, -1000));

        // Ten samples are a fifth of a millisecond.
        pane.mouseDown(eventAt(pane, kMiddle, 100));
        for (int samples = 1; samples <= 10; ++samples) {
            pane.mouseDrag(eventAt(pane, kMiddle + samples * kPixelsPerSample, 100));
            const int expected = kFrames / 2 + samples;
            expectEquals(changed, 7 + marker);
            expectEquals(static_cast<int>(std::lround(value * kRate)), expected);
            expect(shownInABox(ui, expected), "the frame box shows " + juce::String(expected));
        }
        pane.mouseUp(eventAt(pane, kMiddle, 100));
    }

    static bool shownInABox(juce::Component& root, int frames) {
        if (const auto* box = dynamic_cast<juce::TextEditor*>(&root))
            return box->getText() == juce::String(frames);
        for (auto* child : root.getChildren())
            if (shownInABox(*child, frames))
                return true;
        return false;
    }
};

SamplerMarkersTest samplerMarkersTest;

}  // namespace
