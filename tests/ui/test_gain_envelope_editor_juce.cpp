// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_gui_basics/juce_gui_basics.h>

#include "AudioClipTestHelpers.hpp"
#include "JuceTestStateGuard.hpp"
#include "magda/daw/core/ClipDisplayInfo.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/ui/components/waveform/GainEnvelopeEditor.hpp"
#include "magda/daw/ui/components/waveform/WaveformGridComponent.hpp"

using namespace magda;

namespace {

/// The audio editor's grid with the gain envelope shown, rendered offscreen.
juce::Image renderEditor(ClipId clipId) {
    daw::ui::WaveformGridComponent grid;
    grid.setParentWidth(800);
    grid.setMinimumHeight(300);
    grid.setHorizontalZoom(150.0);
    grid.setRelativeMode(true);
    grid.setClip(clipId);
    grid.setDisplayInfo(
        ClipDisplayInfo::from(*ClipManager::getInstance().getClip(clipId), 120.0, 4.0));
    grid.setGainEnvelopeShown(true);

    juce::Image image(juce::Image::ARGB, grid.getWidth(), grid.getHeight(), true);
    juce::Graphics g(image);
    grid.paintEntireComponent(g, false);
    return image;
}

/// One second of source per 100 pixels, from 0 to 4 s.
class PlainHost final : public daw::ui::GainEnvelopeHost {
  public:
    double pixelsPerX() const override {
        return 100.0;
    }
    double xToPixel(double x) const override {
        return x * 100.0;
    }
    double pixelToX(double px) const override {
        return px / 100.0;
    }
    double sourceAt(double x) const override {
        return x;
    }
    std::vector<double> xsOf(double sourceSeconds) const override {
        return {sourceSeconds};
    }
    std::pair<double, double> xRange() const override {
        return {0.0, 4.0};
    }
    bool snapsToGrid() const override {
        return false;
    }
    double snapToGrid(double x) const override {
        return x;
    }
    double gridSpacing(double /*atX*/) const override {
        return 1.0;
    }
};

/// Points its owner keeps, as a file played outside the arrangement would (#3594).
class OwnedEnvelope final : public daw::ui::GainEnvelopeModel {
  public:
    bool editable() const override {
        return true;
    }
    std::vector<sdk::AutomationPoint> points() const override {
        return envelope.points;
    }
    void commit(ClipGainEnvelope edited) override {
        envelope = std::move(edited);
        ++commits;
    }

    ClipGainEnvelope envelope;
    int commits = 0;
};

/// Adds a point as a click would; a click itself grabs focus, which needs a window on screen.
class Editor final : public daw::ui::GainEnvelopeEditor {
  public:
    using daw::ui::GainEnvelopeEditor::GainEnvelopeEditor;
    void addPoint(double x, double y) {
        onPointAdded(x, y, CurveType::Linear);
    }
};

}  // namespace

class GainEnvelopeEditorTests : public juce::UnitTest {
  public:
    GainEnvelopeEditorTests() : juce::UnitTest("Gain envelope editor", "magda") {}

    void runTest() override {
        beginTest("Warp markers paint in the sample view");
        {
            magda::test::resetJuceProjectState();
            const auto clipId = ClipManager::getInstance().createAudioClipBeats(
                1, 0.0, 8.0, "/tmp/magda_warp_marker_paint.wav", ClipView::Arrangement);
            test::setSourceDuration(*ClipManager::getInstance().getClip(clipId), 4.0);

            daw::ui::WaveformGridComponent grid;
            grid.setParentWidth(800);
            grid.setMinimumHeight(300);
            grid.setHorizontalZoom(150.0);
            grid.setRelativeMode(true);
            grid.setClip(clipId);
            grid.setDisplayInfo(
                ClipDisplayInfo::from(*ClipManager::getInstance().getClip(clipId), 120.0, 4.0));
            grid.setWarpMode(true);
            grid.setWarpMarkers({{0.0, 0.0}, {1.0, 1.2}, {2.5, 2.5}, {4.0, 4.0}});

            juce::Image image(juce::Image::ARGB, grid.getWidth(), grid.getHeight(), true);
            {
                juce::Graphics g(image);
                grid.paintEntireComponent(g, false);
            }
            const auto out = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("warp-marker-paint.png");
            out.deleteFile();
            juce::FileOutputStream stream(out);
            juce::PNGImageFormat().writeImageToStream(image, stream);
            expect(image.isValid());
            magda::test::resetJuceProjectState();
        }

        beginTest("The audio editor draws the gain envelope over the waveform");
        {
            magda::test::resetJuceProjectState();
            const auto clipId = ClipManager::getInstance().createAudioClipBeats(
                1, 0.0, 8.0, "/tmp/magda_gain_envelope_paint.wav", ClipView::Arrangement);
            test::setSourceDuration(*ClipManager::getInstance().getClip(clipId), 4.0);

            const auto image = renderEditor(clipId);
            const auto out = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("gain-envelope-paint.png");
            out.deleteFile();
            juce::FileOutputStream stream(out);
            juce::PNGImageFormat().writeImageToStream(image, stream);
            expect(image.isValid());
            magda::test::resetJuceProjectState();
        }

        beginTest("The editor edits an envelope its owner keeps, outside any clip (#3594)");
        {
            magda::test::resetJuceProjectState();
            PlainHost host;
            OwnedEnvelope owned;
            Editor editor(host);
            editor.setSize(408, 200);
            editor.setModel(&owned);

            const auto undoBefore = UndoManager::getInstance().canUndo();
            editor.addPoint(2.0, 0.5);
            expectEquals(owned.commits, 1);
            expectEquals(static_cast<int>(owned.envelope.points.size()), 1);
            expect(owned.envelope.points[0].id != sdk::kInvalidAutomationPointId);
            expectWithinAbsoluteError(owned.envelope.points[0].beatPosition, 2.0, 1e-9);
            expect(UndoManager::getInstance().canUndo() == undoBefore,
                   "an owner's commit went through the clip undo");

            editor.refresh();
            expectEquals(static_cast<int>(editor.getPoints().size()), 1);

            editor.setModel(nullptr);
            editor.addPoint(3.0, 0.5);
            expectEquals(owned.commits, 1, "an editor with no model committed");
            magda::test::resetJuceProjectState();
        }
    }
};

static GainEnvelopeEditorTests gainEnvelopeEditorTests;
