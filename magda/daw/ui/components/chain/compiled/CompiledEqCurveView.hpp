// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_dsp/juce_dsp.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "audio/plugins/compiled/MagdaEqCompiledPlugin.hpp"
#include "compiled/CompiledPluginPresentation.hpp"
#include "compiled/SpectrumOverlay.hpp"
#include "core/DeviceInfo.hpp"
#include "layout/EqBandEditorGeometry.hpp"
#include "ui/components/common/SegmentedChoice.hpp"

namespace magda::daw::ui {

/**
 * @brief Magnitude-response visualisation for the 8-band compiled EQ.
 *
 * Polls the live plugin for each band's {Enabled, Type,
 * Freq, Gain, Q}, sums enabled biquad magnitude responses across log-spaced
 * frequency bins, and renders the resulting curve plus per-band dots. Bands
 * set to HP / LP / Notch ignore Gain and draw a dot anchored to 0 dB;
 * LowShelf / HighShelf ignore Q.
 */
class CompiledEqCurveView final : public juce::Component,
                                  public CompiledDevicePanel,
                                  private juce::Timer {
  public:
    explicit CompiledEqCurveView(juce::String pluginId);

    static int getPreferredHeight() {
        return 90;
    }

    void setCompiledPlugin(
        std::shared_ptr<magda::daw::audio::compiled::MagdaEqCompiledPlugin> plugin);
    void updateFromDevice(const magda::DeviceInfo& device) override;

    juce::Component& component() override {
        return *this;
    }
    void bindDevice(std::shared_ptr<magda::daw::audio::MagdaDevice> device) override;
    void setOnParameterChanged(std::function<void(int, float)> cb) override {
        onParameterChanged = std::move(cb);
    }
    void setOnLayoutChanged(std::function<void()> cb) override {
        onLayoutChanged_ = std::move(cb);
    }
    void setOnPageRequested(std::function<void(int)> cb) override {
        onPageRequested_ = std::move(cb);
    }
    bool overlayOpen() const override {
        return editorOpen_ || curveLent();
    }
    juce::Component* expandablePart() override {
        return &curve_;
    }
    juce::Component* lentPart() const override;
    void expandablePartReturned() override;
    int preferredHeight() const override {
        return getPreferredHeight();
    }

    /// Set by the host slot at construction. Called with the band's host
    /// slot index and the real-world (display) value when the user drags /
    /// scrolls / picks a type on the curve.
    std::function<void(int slotIndex, float displayValue)> onParameterChanged;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

  private:
    /// The plot and the band chips: a child of their own, so the arrangement can take them while
    /// the band editor stays in the device (#3205). Paint and mouse are the view's.
    class Curve : public juce::Component, public juce::TooltipClient {
      public:
        explicit Curve(CompiledEqCurveView& owner) : owner_(owner) {}
        void paint(juce::Graphics& g) override {
            owner_.paintCurve(g);
        }
        void resized() override {
            owner_.layoutCurve();
        }
        void mouseDown(const juce::MouseEvent& e) override {
            owner_.mouseDown(e);
        }
        void mouseDoubleClick(const juce::MouseEvent& e) override {
            owner_.mouseDoubleClick(e);
        }
        void mouseDrag(const juce::MouseEvent& e) override {
            owner_.mouseDrag(e);
        }
        void mouseUp(const juce::MouseEvent& e) override {
            owner_.mouseUp(e);
        }
        void mouseMove(const juce::MouseEvent& e) override {
            owner_.mouseMove(e);
        }
        void mouseExit(const juce::MouseEvent& e) override {
            owner_.mouseExit(e);
        }
        void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override {
            owner_.mouseWheelMove(e, w);
        }
        juce::String getTooltip() override {
            return owner_.curveTooltip(getMouseXYRelative().toFloat());
        }

      private:
        CompiledEqCurveView& owner_;
    };

    /// The band editor's backdrop, above the curve when it lies over the plot.
    class EditorBackdrop : public juce::Component {
      public:
        explicit EditorBackdrop(CompiledEqCurveView& owner) : owner_(owner) {}
        void paint(juce::Graphics& g) override {
            g.setOrigin(-getPosition());
            owner_.paintEditor(g);
        }
        void mouseDown(const juce::MouseEvent& e) override {
            owner_.editorClicked(e.getEventRelativeTo(&owner_).getPosition());
        }

      private:
        CompiledEqCurveView& owner_;
    };

    using Plugin = magda::daw::audio::compiled::MagdaEqCompiledPlugin;
    using BandType = Plugin::BandType;
    using BandSnapshot = Plugin::BandSnapshot;

    void timerCallback() override;
    void resampleFromDevice();

    // -1 if the cursor isn't near any band. Used by hit-testing and the
    // hover highlight in paint().
    int findBandAt(juce::Point<float> p) const;
    float xToFreq(float x) const;
    float yToDb(float y) const;
    void writeBandParam(int band, int slotOffset, float displayValue);
    void setBandType(int band, BandType type);
    void setBandEnabled(int band, bool enabled);
    /// Hear only what @p band works on; again, and the whole EQ is back.
    void toggleSolo(int band);
    int soloBand() const;
    juce::String curveTooltip(juce::Point<float> p) const;
    void showBandMenu(int band);
    /// Show @p band in the editor and turn the knobs to it.
    void selectBand(int band);
    void syncTypeChoice();
    void paintCurve(juce::Graphics& g);
    /// The plot and chips inside the curve, from the editor's geometry or, lent, its own bounds.
    void layoutCurve();
    void editorClicked(juce::Point<int> position);
    bool curveLent() const;
    /// Repaints the view and the curve, which is not its child while lent.
    void redraw();
    void paintChips(juce::Graphics& g);
    void paintEditor(juce::Graphics& g);
    /** @brief The selected band's frequency as a note and cents. */
    void paintNoteTile(juce::Graphics& g, float freqHz);
    int chipAt(juce::Point<float> p) const;
    juce::Rectangle<float> chipBounds(int band) const;
    /// The band's on/off dot inside its chip.
    juce::Rectangle<float> chipDotBounds(int band) const;
    juce::Rectangle<float> chipSoloBounds(int band) const;

    // Cached per-band state used by paint(). Updated on the message thread
    // by the poll timer / device-snapshot path.
    std::array<BandSnapshot, Plugin::kBandCount> bands_{};
    float outputDb_ = 0.0f;

    int hoveredBand_ = -1;
    int draggedBand_ = -1;
    int selectedBand_ = 0;

    EqBandEditorGeometry geometry_;
    magda::SegmentedChoice typeChoice_;
    magda::SegmentedChoice slopeChoice_;  ///< 12 or 24 dB/oct, shown for the cuts.
    juce::Label noteInput_;
    std::function<void(int)> onPageRequested_;

    std::function<void()> onLayoutChanged_;
    /// Short of room for the editor below the chips, it lies over the plot while this is set.
    bool editorOpen_ = false;
    void setEditorOpen(bool open);

    std::shared_ptr<magda::daw::audio::compiled::MagdaEqCompiledPlugin> compiledPlugin_;
    magda::DeviceInfo deviceSnapshot_;

    /// In the curve's own coordinates.
    juce::Rectangle<float> plotArea_;
    juce::Rectangle<int> chipsArea_;

    Curve curve_{*this};
    EditorBackdrop editorBackdrop_{*this};

    SpectrumOverlay spectrum_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompiledEqCurveView)
};

}  // namespace magda::daw::ui
