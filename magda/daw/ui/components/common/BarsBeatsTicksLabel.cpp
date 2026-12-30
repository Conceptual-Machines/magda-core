// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "BarsBeatsTicksLabel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "ValueEditGesture.hpp"

namespace magda {

// =============================================================================
// BarsBeatsTicksLabel
// =============================================================================

BarsBeatsTicksLabel::BarsBeatsTicksLabel() {
    barsSegment_ = std::make_unique<SegmentLabel>(*this, SegmentType::Bars);
    beatsSegment_ = std::make_unique<SegmentLabel>(*this, SegmentType::Beats);
    ticksSegment_ = std::make_unique<SegmentLabel>(*this, SegmentType::Ticks);

    addAndMakeVisible(*barsSegment_);
    addAndMakeVisible(*beatsSegment_);
    addAndMakeVisible(*ticksSegment_);

    updateSegmentTexts();
}

BarsBeatsTicksLabel::~BarsBeatsTicksLabel() = default;

void BarsBeatsTicksLabel::setTextColour(juce::Colour colour) {
    customTextColour_ = colour;
    hasCustomTextColour_ = true;
    repaint();
}

juce::Colour BarsBeatsTicksLabel::getTextColour() const {
    if (hasCustomTextColour_)
        return customTextColour_;
    return ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);
}

void BarsBeatsTicksLabel::setOverlayLabel(const juce::String& label) {
    if (overlayLabel_ == label)
        return;
    overlayLabel_ = label;
    resized();
    repaint();
}

void BarsBeatsTicksLabel::setOverlayColour(juce::Colour colour) {
    overlayColour_ = colour;
    hasOverlayColour_ = true;
    repaint();
}

void BarsBeatsTicksLabel::setPacked(bool packed) {
    if (packed_ == packed)
        return;
    packed_ = packed;
    resized();
    repaint();
}

int BarsBeatsTicksLabel::packedLead() const {
    if (overlayLabel_.isEmpty())
        return kEdgeInset;
    const auto font = FontManager::getInstance().getUIFont(kPackedOverlayFontSize);
    return kEdgeInset + juce::GlyphArrangement::getStringWidthInt(font, overlayLabel_) +
           kPackedOverlayGap;
}

void BarsBeatsTicksLabel::setDrawBackground(bool draw) {
    drawBackground_ = draw;
    repaint();
}

void BarsBeatsTicksLabel::setFontSize(float size) {
    if (juce::approximatelyEqual(fontSize_, size))
        return;
    fontSize_ = size;
    resized();
    repaint();
}

void BarsBeatsTicksLabel::setTrailingInset(int px) {
    px = juce::jmax(0, px);
    if (trailingInset_ == px)
        return;
    trailingInset_ = px;
    resized();
    repaint();
}

void BarsBeatsTicksLabel::setRange(double min, double max, double defaultValue) {
    minValue_ = min;
    maxValue_ = max;
    defaultValue_ = juce::jlimit(min, max, defaultValue);
    value_ = juce::jlimit(minValue_, maxValue_, value_);
    updateSegmentTexts();
    repaint();
}

void BarsBeatsTicksLabel::setValue(double newValue, juce::NotificationType notification) {
    newValue = juce::jlimit(minValue_, maxValue_, newValue);
    if (std::abs(newValue - value_) > 0.0001) {
        value_ = newValue;
        updateSegmentTexts();
        repaint();
        if (notification != juce::dontSendNotification && onValueChange) {
            onValueChange();
        }
    }
}

void BarsBeatsTicksLabel::setTimeSignature(int numerator, int denominator) {
    setTimeSignatures(TimeSignatureMap(numerator, denominator));
}

void BarsBeatsTicksLabel::setTimeSignatures(const TimeSignatureMap& signatures) {
    signatures_ = signatures;
    // updateSegmentTexts relayouts if the bar or beat number changes width.
    updateSegmentTexts();
    repaint();
}

void BarsBeatsTicksLabel::setBarsBeatsIsPosition(bool isPosition) {
    barsBeatsIsPosition_ = isPosition;
    updateSegmentTexts();
    repaint();
}

void BarsBeatsTicksLabel::decompose(int& bars, int& beats, int& ticks) const {
    if (signedPosition() && value_ < 0.0) {
        // A position before bar 1 counts back as bars 0, -1, ..., as the rulers do.
        const auto& first = signatures_.sections().front();
        const double barIndex = std::floor(value_ / first.barLength());
        const auto inBar = toBarsBeatsTicks(value_ - barIndex * first.barLength(), first.numerator,
                                            first.denominator);
        bars = static_cast<int>(barIndex) + inBar.bars;
        beats = inBar.beats;
        ticks = inBar.ticks;
        return;
    }
    const auto position = signatures_.toBarsBeatsTicks(std::abs(value_));
    bars = position.bars;
    beats = position.beats;
    ticks = position.ticks;
}

double BarsBeatsTicksLabel::recompose(int bars, int beats, int ticks) const {
    return signatures_.fromBarsBeatsTicks({bars, beats, ticks});
}

void BarsBeatsTicksLabel::onSegmentChanged() {
    int offset = barsBeatsIsPosition_ ? 1 : 0;
    int bars = barsSegment_->getDisplayValue() - offset;
    int beats = beatsSegment_->getDisplayValue() - offset;
    int ticks = ticksSegment_->getDisplayValue();

    if (!signedPosition())
        bars = std::max(bars, 0);
    beats = std::max(beats, 0);
    ticks = std::max(ticks, 0);

    const double magnitude = recompose(bars, beats, ticks);
    setValue(negative_ ? -magnitude : magnitude);
}

void BarsBeatsTicksLabel::updateSegmentTexts() {
    int bars = 0, beats = 0, ticks = 0;
    decompose(bars, beats, ticks);
    negative_ = !signedPosition() && value_ < 0.0 && (bars != 0 || beats != 0 || ticks != 0);

    int offset = barsBeatsIsPosition_ ? 1 : 0;
    barsSegment_->setDisplayValue(bars + offset);
    beatsSegment_->setDisplayValue(beats + offset);
    ticksSegment_->setDisplayValue(ticks);

    // The strip is shared out by the digits shown, so a bar or beat number
    // that gains or loses a digit moves the segment boundaries.
    const std::array<int, 2> digits{barsSegment_->formatDisplay().length(),
                                    juce::String(beats + offset).length()};
    if (digits != laidOutDigits_) {
        laidOutDigits_ = digits;
        resized();
    }
}

void BarsBeatsTicksLabel::paint(juce::Graphics& g) {
    if (getWidth() < 1 || getHeight() < 1)
        return;

    auto bounds = getLocalBounds().toFloat();

    if (drawBackground_) {
        // Background
        g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE));
        g.fillRoundedRectangle(bounds, 2.0f);

        // Border
        g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
        g.drawRoundedRectangle(bounds.reduced(0.5f), 2.0f, 1.0f);
    }

    g.setColour(getTextColour());
    g.setFont(FontManager::getInstance().getUIFont(fontSize_));

    if (textOverride_.isNotEmpty()) {
        // Draw override text centred in bounds
        g.drawText(textOverride_, bounds.toNearestInt(), juce::Justification::centred, false);
    } else {
        // Draw dot separators between segments
        auto dot1X = barsSegment_->getRight();
        auto dot2X = beatsSegment_->getRight();
        float dotY = bounds.getCentreY();
        const float dotRadius = juce::jlimit(1.5f, 2.0f, 1.5f * fontSize_ / kTextFontSize);

        float dot1CenterX =
            static_cast<float>(dot1X) +
            (static_cast<float>(beatsSegment_->getX()) - static_cast<float>(dot1X)) * 0.5f;
        g.fillEllipse(dot1CenterX - dotRadius, dotY - dotRadius, dotRadius * 2.0f,
                      dotRadius * 2.0f);

        float dot2CenterX =
            static_cast<float>(dot2X) +
            (static_cast<float>(ticksSegment_->getX()) - static_cast<float>(dot2X)) * 0.5f;
        g.fillEllipse(dot2CenterX - dotRadius, dotY - dotRadius, dotRadius * 2.0f,
                      dotRadius * 2.0f);
    }

    if (overlayLabel_.isNotEmpty()) {
        g.setColour(hasOverlayColour_ ? overlayColour_ : getTextColour().withAlpha(0.5f));
        if (packed_) {
            g.setFont(FontManager::getInstance().getUIFont(kPackedOverlayFontSize));
            g.drawText(overlayLabel_, getLocalBounds().withTrimmedLeft(kEdgeInset),
                       juce::Justification::centredLeft, false);
        } else {
            g.setFont(FontManager::getInstance().getUIFont(7.0f));
            g.drawText(overlayLabel_, 2, 1, static_cast<int>(bounds.getWidth()) - 4, 8,
                       juce::Justification::topLeft, false);
        }
    }
}

void BarsBeatsTicksLabel::setTextOverride(const juce::String& text) {
    textOverride_ = text;
    repaint();
}

void BarsBeatsTicksLabel::clearTextOverride() {
    textOverride_.clear();
    repaint();
}

int BarsBeatsTicksLabel::barsGlyphX() const {
    const auto font = FontManager::getInstance().getUIFont(fontSize_);
    const int textWidth =
        juce::GlyphArrangement::getStringWidthInt(font, barsSegment_->formatDisplay());
    return barsSegment_->getX() + ((barsSegment_->getWidth() - textWidth) / 2);
}

juce::String BarsBeatsTicksLabel::getDisplayText() const {
    return barsSegment_->formatDisplay() + "." + beatsSegment_->formatDisplay() + "." +
           ticksSegment_->formatDisplay();
}

bool BarsBeatsTicksLabel::isDragging() const {
    return (barsSegment_ && barsSegment_->isDragging()) ||
           (beatsSegment_ && beatsSegment_->isDragging()) ||
           (ticksSegment_ && ticksSegment_->isDragging());
}

std::array<int, 3> BarsBeatsTicksLabel::segmentWidthsFor(double maxValue, int minBeatsPerBar,
                                                         int maxBeatsPerBar, bool isPosition,
                                                         float fontSize) {
    const int offset = isPosition ? 1 : 0;
    const int lowBeatsPerBar = juce::jmax(1, minBeatsPerBar);
    const int highBeatsPerBar = juce::jmax(lowBeatsPerBar, maxBeatsPerBar);

    // Fewest beats per bar gives the most bars; most beats per bar gives the
    // highest beat number. Ticks are zero-padded to three digits either way.
    const int maxBars =
        static_cast<int>(maxValue / beatsPerBar(lowBeatsPerBar, MAX_TIME_SIGNATURE_VALUE)) + offset;
    const int maxBeats = highBeatsPerBar - 1 + offset;

    return {widthOfDigits(juce::String(maxBars).length(), fontSize),
            widthOfDigits(juce::String(maxBeats).length(), fontSize), widthOfDigits(3, fontSize)};
}

int BarsBeatsTicksLabel::widthOfDigits(int digits, float fontSize) {
    // Measure a string of the widest digit rather than the number itself, so a
    // value made of narrow digits does not under-size the segment.
    const auto font = FontManager::getInstance().getUIFont(fontSize);
    return juce::GlyphArrangement::getStringWidthInt(font,
                                                     juce::String::repeatedString("8", digits)) +
           kSegmentPad;
}

int BarsBeatsTicksLabel::preferredWidthForRange(double maxValue, int minBeatsPerBar,
                                                int maxBeatsPerBar, bool isPosition,
                                                float fontSize) {
    const auto needed =
        segmentWidthsFor(maxValue, minBeatsPerBar, maxBeatsPerBar, isPosition, fontSize);
    return needed[0] + needed[1] + needed[2] + (2 * kDotWidth) + (2 * kEdgeInset);
}

std::array<int, 3> BarsBeatsTicksLabel::shownSegmentWidths() const {
    return {widthOfDigits(barsSegment_->formatDisplay().length(), fontSize_),
            widthOfDigits(juce::String(beatsSegment_->getDisplayValue()).length(), fontSize_),
            widthOfDigits(3, fontSize_)};
}

void BarsBeatsTicksLabel::resized() {
    if (packed_) {
        const auto widths = shownSegmentWidths();
        int x = packedLead();
        const int h = getHeight();
        barsSegment_->setBounds(x, 0, widths[0], h);
        x += widths[0] + kDotWidth;
        beatsSegment_->setBounds(x, 0, widths[1], h);
        x += widths[1] + kDotWidth;
        ticksSegment_->setBounds(x, 0, widths[2], h);
        return;
    }

    auto bounds = getLocalBounds().reduced(kEdgeInset, 0);
    // The glyphs already stop kEdgeInset + half a segment pad short of the
    // edge; the inset only has to take the rest off the strip.
    bounds.removeFromRight(juce::jmax(0, trailingInset_ - kEdgeInset - (kSegmentPad / 2)));

    // Share the strip out in proportion to the digits on screen. Shared by
    // the largest value the range allows, a bar segment showing "1" was
    // mostly air and pushed the ticks against the far edge; shared by what it
    // shows, "1.1.000" sits balanced, and a bar number that gains a digit
    // takes the room when it needs it (updateSegmentTexts relayouts then). A
    // box sized by preferredWidthForRange() still holds the widest value.
    const auto needed = shownSegmentWidths();
    const int total = juce::jmax(1, needed[0] + needed[1] + needed[2]);
    const int available = juce::jmax(3, bounds.getWidth() - (2 * kDotWidth));

    const int barsWidth = available * needed[0] / total;
    const int beatsWidth = available * needed[1] / total;
    const int ticksWidth = available - barsWidth - beatsWidth;

    int x = bounds.getX();
    barsSegment_->setBounds(x, bounds.getY(), barsWidth, bounds.getHeight());
    x += barsWidth + kDotWidth;
    beatsSegment_->setBounds(x, bounds.getY(), beatsWidth, bounds.getHeight());
    x += beatsWidth + kDotWidth;
    ticksSegment_->setBounds(x, bounds.getY(), ticksWidth, bounds.getHeight());
}

// =============================================================================
// SegmentLabel
// =============================================================================

BarsBeatsTicksLabel::SegmentLabel::SegmentLabel(BarsBeatsTicksLabel& owner, SegmentType type)
    : owner_(owner), type_(type) {
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
}

BarsBeatsTicksLabel::SegmentLabel::~SegmentLabel() = default;

void BarsBeatsTicksLabel::SegmentLabel::setDisplayValue(int val) {
    displayValue_ = val;
    repaint();
}

juce::String BarsBeatsTicksLabel::SegmentLabel::formatDisplay() const {
    if (type_ == SegmentType::Ticks) {
        // Zero-padded to 3 digits
        char buffer[8];
        std::snprintf(buffer, sizeof(buffer), "%03d", displayValue_);
        return {buffer};
    }
    if (type_ == SegmentType::Bars && owner_.negative_)
        return "-" + juce::String(displayValue_);
    return juce::String(displayValue_);
}

void BarsBeatsTicksLabel::SegmentLabel::paint(juce::Graphics& g) {
    if (!isEditing_ && owner_.textOverride_.isEmpty()) {
        g.setColour(owner_.getTextColour());
        g.setFont(FontManager::getInstance().getUIFont(owner_.fontSize_));
        g.drawText(formatDisplay(), getLocalBounds(), juce::Justification::centred, false);
    }
}

void BarsBeatsTicksLabel::SegmentLabel::mouseDown(const juce::MouseEvent& e) {
    if (isEditing_ || !owner_.isEnabled())
        return;

    if (daw::ui::isDirectValueEditGesture(e)) {
        startEditing();
        return;
    }

    isDragging_ = true;
    dragStartY_ = e.y;
    dragAccumulator_ = 0.0;
    repaint();
}

void BarsBeatsTicksLabel::SegmentLabel::mouseDrag(const juce::MouseEvent& e) {
    if (!isDragging_)
        return;

    int deltaY = dragStartY_ - e.y;  // up = positive
    double pixelsPerStep = getDragPixelsPerStep();
    bool shift = e.mods.isShiftDown();

    // Accumulate fractional steps
    dragAccumulator_ += deltaY / pixelsPerStep;
    dragStartY_ = e.y;

    int steps = static_cast<int>(dragAccumulator_);
    if (steps == 0)
        return;
    dragAccumulator_ -= steps;

    double delta = steps * getDefaultIncrement(shift);
    if (type_ == SegmentType::Bars && !shift) {
        // Whole bars, whose length may change on the way.
        const auto& signatures = owner_.signatures_;
        const int bar = signatures.barAt(owner_.value_);
        delta = signatures.barStart(bar + steps) - signatures.barStart(bar);
    }

    double newValue = juce::jlimit(owner_.minValue_, owner_.maxValue_, owner_.value_ + delta);
    owner_.setValue(newValue);
}

void BarsBeatsTicksLabel::SegmentLabel::mouseUp(const juce::MouseEvent&) {
    isDragging_ = false;
}

void BarsBeatsTicksLabel::SegmentLabel::mouseDoubleClick(const juce::MouseEvent&) {
    if (!owner_.isEnabled())
        return;
    if (owner_.doubleClickResets_) {
        owner_.setValue(owner_.defaultValue_);
    } else {
        startEditing();
    }
}

void BarsBeatsTicksLabel::SegmentLabel::mouseWheelMove(const juce::MouseEvent& e,
                                                       const juce::MouseWheelDetails& wheel) {
    // Don't adjust values on scroll — too easy to accidentally change
    // values when scrolling with a trackpad.
    juce::Component::mouseWheelMove(e, wheel);
}

double BarsBeatsTicksLabel::SegmentLabel::getDefaultIncrement(bool shift) const {
    const auto& signature = owner_.signatures_.at(owner_.value_);
    switch (type_) {
        case SegmentType::Bars:
            return shift ? signature.beatLength() : signature.barLength();
        case SegmentType::Beats:
            return shift ? 0.25 : signature.beatLength();
        case SegmentType::Ticks:
            return shift ? signature.beatLength() / TICKS_PER_SIGNATURE_BEAT : 0.25;
        default:
            return 1.0;
    }
}

double BarsBeatsTicksLabel::SegmentLabel::getDragPixelsPerStep() const {
    switch (type_) {
        case SegmentType::Bars:
            return 30.0;
        case SegmentType::Beats:
            return 30.0;
        case SegmentType::Ticks:
            return 20.0;
        default:
            return 30.0;
    }
}

void BarsBeatsTicksLabel::SegmentLabel::startEditing() {
    if (isEditing_)
        return;

    isEditing_ = true;

    editor_ = std::make_unique<juce::TextEditor>();
    editor_->setBounds(getLocalBounds());
    editor_->setFont(FontManager::getInstance().getUIFont(owner_.fontSize_));
    editor_->setText(formatDisplay(), false);
    editor_->selectAll();
    editor_->setJustification(juce::Justification::centred);
    editor_->setColour(juce::TextEditor::backgroundColourId,
                       ActiveTheme::getColour(ActiveTheme::SURFACE));
    editor_->setColour(juce::TextEditor::textColourId,
                       ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    // The field opens with everything selected, so the accent covers the whole
    // value at an opaque strength. Text sitting on it is on-accent content, not
    // text on a surface, and TEXT_PRIMARY is the wrong end of the palette for
    // that on a light theme.
    editor_->setColour(juce::TextEditor::highlightColourId,
                       ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    editor_->setColour(juce::TextEditor::highlightedTextColourId,
                       ActiveTheme::getColour(ActiveTheme::ICON_ON_ACCENT));
    editor_->setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    editor_->setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);

    editor_->onReturnKey = [this]() { finishEditing(); };
    editor_->onEscapeKey = [this]() { cancelEditing(); };
    editor_->onFocusLost = [this]() { finishEditing(); };

    addAndMakeVisible(*editor_);
    editor_->grabKeyboardFocus();
    repaint();
}

void BarsBeatsTicksLabel::SegmentLabel::finishEditing() {
    if (!isEditing_ || !editor_)
        return;

    const auto text = editor_->getText().trim();
    int newVal = text.getIntValue();
    isEditing_ = false;
    editor_ = nullptr;

    // The bars field carries the sign, where the range allows one.
    if (type_ == SegmentType::Bars && !owner_.signedPosition()) {
        owner_.negative_ = text.startsWithChar('-') && owner_.minValue_ < 0.0;
        newVal = std::abs(newVal);
    }
    displayValue_ = newVal;
    owner_.onSegmentChanged();
    repaint();
}

void BarsBeatsTicksLabel::SegmentLabel::cancelEditing() {
    if (!isEditing_)
        return;

    isEditing_ = false;
    editor_ = nullptr;
    repaint();
}

}  // namespace magda
