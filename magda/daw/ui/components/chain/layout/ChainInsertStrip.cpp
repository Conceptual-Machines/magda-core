// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ChainInsertStrip.hpp"

#include <utility>

#include "ui/components/chain/DeviceSlotComponent.hpp"
#include "ui/themes/ActiveTheme.hpp"

namespace magda::daw::ui {

/** @brief Hears the pointer over the hover area and everything in it, the strip included. */
class ChainInsertStrip::Tracker : public juce::MouseListener {
  public:
    explicit Tracker(ChainInsertStrip& strip) : strip_(strip) {}

    void mouseMove(const juce::MouseEvent& e) override {
        moved(e);
    }
    void mouseEnter(const juce::MouseEvent& e) override {
        moved(e);
    }
    void mouseDown(const juce::MouseEvent& e) override {
        moved(e);
    }
    void mouseExit(const juce::MouseEvent&) override {
        if (!strip_.hoverArea_.isMouseOver(true))
            strip_.pointerLeft();
    }

  private:
    void moved(const juce::MouseEvent& e) {
        if (ChainInsertStrip::isOverButton(*e.eventComponent)) {
            strip_.pointerOnButton();
            return;
        }
        strip_.pointerMoved(e.getEventRelativeTo(&strip_.container_).getPosition(),
                            e.mods.isAnyMouseButtonDown(), e.eventComponent == &strip_);
    }

    ChainInsertStrip& strip_;
};

ChainInsertStrip::ChainInsertStrip(juce::Component& hoverArea, juce::Component& container,
                                   NodeBounds nodeBounds)
    : hoverArea_(hoverArea),
      container_(container),
      nodeBounds_(std::move(nodeBounds)),
      tracker_(std::make_unique<Tracker>(*this)) {
    setVisible(false);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    hoverArea_.addMouseListener(tracker_.get(), true);
}

ChainInsertStrip::~ChainInsertStrip() {
    hoverArea_.removeMouseListener(tracker_.get());
}

void ChainInsertStrip::release() {
    held_ = false;
    hide();
}

void ChainInsertStrip::devicesMoved() {
    if (!shown_)
        return;
    const auto nodes = nodeBounds_();
    const auto slot =
        openChainInsertSlot(nodes, shown_->index, DeviceSlotComponent::HEADER_BAR_HEIGHT);
    if (!slot) {
        held_ = false;
        hide();
        return;
    }
    shown_ = slot;
    setBounds(slot->strip);
}

void ChainInsertStrip::place(juce::Component& component, juce::Rectangle<int> bounds, bool slide) {
    auto& animator = juce::Desktop::getInstance().getAnimator();
    if (slide) {
        animator.animateComponent(&component, bounds, 1.0f, kSlideMs, false, 1.8, 0.2);
        return;
    }
    if (animator.isAnimating(&component))
        animator.cancelAnimation(&component, false);
    component.setBounds(bounds);
}

juce::Rectangle<int> ChainInsertStrip::restingBounds(juce::Component& component) {
    return juce::Desktop::getInstance().getAnimator().getComponentDestination(&component);
}

void ChainInsertStrip::pointerMoved(juce::Point<int> containerPoint, bool buttonDown,
                                    bool overStrip) {
    if (held_ || overStrip)
        return;
    if (buttonDown || (isSuppressed && isSuppressed())) {
        hide();
        return;
    }
    if (shown_ && inReach(containerPoint) && shown_->openZone.contains(containerPoint))
        return;
    const auto slot = slotAt(containerPoint);
    if (slot && slot->index == pendingIndex_)
        return;
    hide();
    pendingIndex_ = slot ? std::optional<int>(slot->index) : std::nullopt;
    if (slot)
        startTimer(kDwellMs);
}

bool ChainInsertStrip::isOverButton(juce::Component& component) {
    return dynamic_cast<juce::Button*>(&component) != nullptr ||
           component.findParentComponentOfClass<juce::Button>() != nullptr;
}

void ChainInsertStrip::pointerOnButton() {
    stopTimer();
    pendingIndex_.reset();
}

void ChainInsertStrip::pointerLeft() {
    if (!held_)
        hide();
}

bool ChainInsertStrip::inReach(juce::Point<int> containerPoint) const {
    const auto* view = container_.getParentComponent();
    return view != nullptr &&
           isChainPointInView(view->getLocalBounds(), container_.getPosition(), containerPoint);
}

std::optional<ChainInsertSlot> ChainInsertStrip::slotAt(juce::Point<int> containerPoint) const {
    if (!inReach(containerPoint))
        return std::nullopt;
    const auto nodes = nodeBounds_();
    return findChainInsertSlot(nodes, containerPoint, DeviceSlotComponent::HEADER_BAR_HEIGHT);
}

void ChainInsertStrip::show(const ChainInsertSlot& slot) {
    shown_ = slot;
    setBounds(slot.strip);
    toFront(false);
    if (onGapChanged)
        onGapChanged(slot.index);
    juce::Desktop::getInstance().getAnimator().fadeIn(this, kSlideMs);
}

void ChainInsertStrip::hide() {
    stopTimer();
    pendingIndex_.reset();
    if (!shown_)
        return;
    shown_.reset();
    if (onGapChanged)
        onGapChanged(std::nullopt);
    auto& animator = juce::Desktop::getInstance().getAnimator();
    animator.cancelAnimation(this, false);
    animator.fadeOut(this, kSlideMs);
}

void ChainInsertStrip::timerCallback() {
    stopTimer();
    const auto pending = std::exchange(pendingIndex_, std::nullopt);
    const bool buttonDown = juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown();
    const bool suppressed = isSuppressed && isSuppressed();
    const auto slot = hoverArea_.isMouseOver(true) ? slotAt(container_.getMouseXYRelative())
                                                   : std::optional<ChainInsertSlot>{};
    if (slot && slot->index == pending && !buttonDown && !suppressed)
        show(*slot);
}

void ChainInsertStrip::mouseUp(const juce::MouseEvent& e) {
    if (!shown_ || !getLocalBounds().contains(e.getPosition()) || !onInsert)
        return;
    held_ = true;
    onInsert(shown_->index);
}

void ChainInsertStrip::paint(juce::Graphics& g) {
    const auto blue = ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE);
    const auto bounds = getLocalBounds()
                            .withSizeKeepingCentre(chain_insert::kStripWidth, getHeight())
                            .toFloat()
                            .reduced(0.5f);
    g.setColour(blue.withAlpha(0.16f));
    g.fillRoundedRectangle(bounds, 3.0f);

    juce::Path outline;
    outline.addRoundedRectangle(bounds, 3.0f);
    const float dashes[] = {4.0f, 3.0f};
    juce::Path dashed;
    juce::PathStrokeType(1.0f).createDashedStroke(dashed, outline, dashes, 2);
    g.setColour(blue);
    g.fillPath(dashed);

    constexpr auto knob = static_cast<float>(chain_insert::kOpenWidth);
    const auto centre = bounds.getCentre();
    g.fillEllipse(juce::Rectangle<float>(knob, knob).withCentre(centre));
    g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND));
    g.fillRect(juce::Rectangle<float>(8.0f, 1.5f).withCentre(centre));
    g.fillRect(juce::Rectangle<float>(1.5f, 8.0f).withCentre(centre));
}

}  // namespace magda::daw::ui
