// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

namespace magda {

/**
 * Combined scroll/zoom bar for timeline and track navigation.
 * - Drag the thumb to scroll
 * - Drag the start/end edges to zoom (shrink = zoom in, expand = zoom out)
 * - Supports both horizontal (timeline) and vertical (tracks) orientations
 */
class ZoomScrollBar : public juce::Component, public juce::TooltipClient, private juce::Timer {
  public:
    enum class Orientation { Horizontal, Vertical };
    enum class InteractionMode { ScrollAndZoom, ScrollOnly };

    static constexpr int DEFAULT_THICKNESS = 20;

    explicit ZoomScrollBar(Orientation orientation = Orientation::Horizontal,
                           InteractionMode interactionMode = InteractionMode::ScrollAndZoom);
    ~ZoomScrollBar() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Mouse handling
    void mouseDown(const juce::MouseEvent& event) override;
    juce::String getTooltip() override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseEnter(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;

    // Set the visible range (0.0 to 1.0 representing portion of content)
    void setVisibleRange(double start, double end);
    void setAutoHideEnabled(bool enabled);
    void reveal();

    /** @brief Sets the empty space kept on each side of the track, across the bar. */
    void setTrackInset(int inset);

    bool isDragging() const {
        return dragMode != DragMode::None;
    }

    // Get the current visible range
    double getVisibleStart() const {
        return visibleStart;
    }
    double getVisibleEnd() const {
        return visibleEnd;
    }

    // Get orientation
    Orientation getOrientation() const {
        return orientation;
    }

    // Optional label displayed on the scroll bar (e.g., grid division "1/4")
    void setLabel(const juce::String& text);
    juce::String getLabel() const {
        return label;
    }

    // Callbacks
    std::function<void(double start, double end)> onRangeChanged;
    std::function<void(const juce::MouseEvent&, const juce::MouseWheelDetails&)> onWheelMoved;

  private:
    Orientation orientation;
    InteractionMode interactionMode;

    // Optional label text
    juce::String label;

    // Visible range as fraction of total content (0.0 to 1.0)
    double visibleStart = 0.0;
    double visibleEnd = 1.0;
    int trackInset = 4;

    // Drag state
    enum class DragMode { None, Scroll, ResizeStart, ResizeEnd };
    DragMode dragMode = DragMode::None;
    int dragStartPos = 0;  // X for horizontal, Y for vertical
    double dragStartVisibleStart = 0.0;
    double dragStartVisibleEnd = 0.0;

    // Layout
    static constexpr int EDGE_HANDLE_SIZE = 8;
    static constexpr int MIN_THUMB_SIZE = 20;

    bool autoHideEnabled = false;
    int revealHoldFrames = 0;
    static constexpr int REVEAL_HOLD_FRAMES = 18;
    static constexpr float FADE_IN_STEP = 0.08f;
    static constexpr float FADE_OUT_STEP = 0.028f;

    // Helper methods
    juce::Rectangle<int> getThumbBounds() const;
    juce::Rectangle<int> getTrackBounds() const;
    DragMode getDragModeForPosition(int pos) const;
    void updateCursor(int pos);
    void timerCallback() override;

    // Orientation-aware coordinate helpers
    int getPrimaryCoord(const juce::MouseEvent& event) const;
    int getPrimarySize(const juce::Rectangle<int>& rect) const;
    int getPrimaryPos(const juce::Rectangle<int>& rect) const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ZoomScrollBar)
};

}  // namespace magda
