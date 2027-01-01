// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <cstdint>

#include "DisplayListGraphics.hpp"
#include "LevelMeterClock.hpp"
#include "LevelMeterScale.hpp"
#include "audio/TrackMeters.hpp"
#include "magda/sdk/meter/MeterPainter.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/SdkColourRoles.hpp"

namespace magda {

/**
 * @brief Stereo level meter component (L/R bars)
 *
 * Shared between MixerView channel strips and SessionView mini channel strips. The state is the
 * SDK meter model and the drawing its display list (magda-sdk docs/meter.md), so a browser shell
 * renders the same meter. A click clears the held peak and the clip mark.
 */
class LevelMeter : public juce::Component, private level_meter_clock::FrameFollower {
  public:
    enum class Orientation { Vertical, Horizontal };

    LevelMeter() {
        // The meter fills its bounds, so a level change need not repaint what is under it.
        setOpaque(true);
    }

    ~LevelMeter() override {
        clock_->remove(*this);
    }

    void setOrientation(Orientation orientation) {
        if (orientation_ == orientation)
            return;

        orientation_ = orientation;
        repaint();
    }

    // Anchor the vertical meter's 0 dB point to a component-local Y position.
    // The scale is remapped above and below that point so the fill, gradient,
    // peak marker, and reference tick continue to agree.
    void setVerticalZeroDbY(float y) {
        if (std::abs(verticalZeroDbY_ - y) < 0.01f)
            return;

        verticalZeroDbY_ = y;
        repaint();
    }

    void setLevels(const MeterData& levels) {
        if (take_ != currentTake_) {
            take_ = currentTake_;
            resetPeak();
        }

        model_.setTargets(levelsOf(levels));

        // Silence on a meter at rest, and a meter nobody sees, need no frames.
        if (!isMoving() && isShowing() && !model_.isIdle()) {
            lastUpdateMs_ = level_meter_clock::restart();
            clock_->add(*this);
        }
    }

    /// Playback started: every meter drops its held peak and clip mark at its next reading.
    static void startNewTake() {
        ++currentTake_;
    }
    /// Counts up at each start, for a readout that holds a peak of its own.
    static std::uint32_t currentTake() {
        return currentTake_;
    }

    float getLevel() const {
        return model_.loudestDisplayGain();
    }

    /** Highest peak-hold value across L/R channels, in dB.
     *  Returns MIN_DB (~-60) when there has been no signal. */
    float getPeakDb() const {
        return model_.loudestPeakDb();
    }

    void resetPeak() {
        model_.resetPeaks();
        repaint();
    }

    /// On the frame clock: shown, and not at rest.
    bool isMoving() const {
        return clock_->contains(*this);
    }

    bool isClipped() const {
        return model_.anyClipped();
    }

    /// A clip mark can be clicked even where clicks otherwise go through to the strip.
    bool hitTest(int x, int y) override {
        return isClipped() || juce::Component::hitTest(x, y);
    }

    void mouseUp(const juce::MouseEvent& e) override {
        if (e.mods.isLeftButtonDown() && !e.mouseWasDraggedSinceMouseDown())
            resetPeak();
    }

    void paint(juce::Graphics& g) override {
        const sdk::MeterLayout layout{
            static_cast<float>(getWidth()), static_cast<float>(getHeight()),
            orientation_ == Orientation::Horizontal ? sdk::MeterLayout::Orientation::Horizontal
                                                    : sdk::MeterLayout::Orientation::Vertical,
            verticalZeroDbY_};
        sdk::paintMeter(model_, layout, displayList_);
        sdk::juce_host::drawDisplayList(g, displayList_, resolveColour);
    }

    static constexpr float MIN_DB = level_meter_scale::minDb;
    static constexpr float MAX_DB = level_meter_scale::maxDb;
    static constexpr float METER_CURVE_EXPONENT = level_meter_scale::meterCurveExponent;

    static float gainToDb(float gain) {
        return level_meter_scale::gainToDb(gain);
    }

    static float dbToMeterPos(float db) {
        return level_meter_scale::dbToMeterPos(db);
    }

    static float meterPosToDb(float pos) {
        return level_meter_scale::meterPosToDb(pos);
    }

  private:
    Orientation orientation_ = Orientation::Vertical;
    float verticalZeroDbY_ = -1.0f;
    sdk::MeterModel model_;
    sdk::display::DisplayList displayList_;
    double lastUpdateMs_ = 0.0;
    juce::SharedResourcePointer<level_meter_clock::FrameClock> clock_;

    inline static std::uint32_t currentTake_ = 0;
    std::uint32_t take_ = currentTake_;

    // The opaque backing matches the track header, so a container fill does not show through.
    static juce::Colour resolveColour(sdk::display::ColourRole role) {
        if (role == sdk::display::ColourRole::Background)
            return ActiveTheme::getColour(ActiveTheme::TRACK_BACKGROUND);
        return sdkRoleColour(role);
    }

    bool advanceFrame() override {
        if (!isShowing())
            return false;
        if (model_.advance(level_meter_clock::elapsedMs(lastUpdateMs_)))
            repaint();
        return !model_.isIdle();
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LevelMeter)
};

}  // namespace magda
