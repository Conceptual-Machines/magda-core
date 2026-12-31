// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArticulationLaneComponent.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "core/ClipArticulations.hpp"
#include "core/ClipManager.hpp"
#include "core/ClipOperations.hpp"
#include "core/NamedDeviceStates.hpp"
#include "ui/dialogs/ArticulationSetDialog.hpp"

namespace magda {

namespace {

constexpr int kInset = 3;
/// How close to the line between two blocks, in pixels, a press grabs it.
constexpr int kEdgeGrabPixels = 4;
constexpr int kNoteMarkHeight = 4;
constexpr double kSameBeat = 1.0e-6;

}  // namespace

ArticulationLaneComponent::ArticulationLaneComponent() {
    setName("ArticulationLane");
    setWantsKeyboardFocus(true);
    TrackManager::getInstance().addListener(this);
    NamedDeviceStates::getInstance().addChangeListener(this);
}

ArticulationLaneComponent::~ArticulationLaneComponent() {
    NamedDeviceStates::getInstance().removeChangeListener(this);
    TrackManager::getInstance().removeListener(this);
}

void ArticulationLaneComponent::setView(const DrawerLaneView& view) {
    if (view.clipId != view_.clipId) {
        selected_.reset();
        choosing_.reset();
        move_.reset();
    }
    const bool otherClip = view.clipId != view_.clipId;
    view_ = view;
    if (otherClip && onHeaderChanged)
        onHeaderChanged();
    repaint();
}

void ArticulationLaneComponent::trackPropertyChanged(int trackId) {
    const auto* shown = clip();
    if (shown != nullptr && shown->trackId == trackId)
        changeListenerCallback(nullptr);
}

void ArticulationLaneComponent::changeListenerCallback(juce::ChangeBroadcaster*) {
    repaint();
    if (onHeaderChanged)
        onHeaderChanged();
}

// ============================================================================
// What the lane shows
// ============================================================================

const ClipInfo* ArticulationLaneComponent::clip() const {
    const auto* shown = ClipManager::getInstance().getClip(view_.clipId);
    return shown != nullptr && shown->isMidi() ? shown : nullptr;
}

const TrackInfo* ArticulationLaneComponent::track() const {
    const auto* shown = clip();
    return shown != nullptr ? TrackManager::getInstance().getTrack(shown->trackId) : nullptr;
}

bool ArticulationLaneComponent::canEdit() const {
    const auto* owner = track();
    return owner != nullptr && !owner->frozen;
}

ArticulationLaneComponent::Range ArticulationLaneComponent::content() const {
    const auto* shown = clip();
    if (shown == nullptr)
        return {};
    const auto range = ClipOperations::getMidiVisibleRange(*shown);
    return {range.startBeat, range.endBeat()};
}

std::vector<ArticulationLaneComponent::Block> ArticulationLaneComponent::blocks() const {
    std::vector<Block> all;
    const auto* shown = clip();
    if (shown == nullptr)
        return all;
    const auto lane = shown->extensionLanes.find(articulations::kLaneId);
    if (lane == shown->extensionLanes.end())
        return all;
    for (const auto& event : lane->second) {
        const bool moving = move_ && std::abs(event.beatPosition - move_->from) <= kSameBeat;
        all.push_back(
            {.start = moving ? move_->to : event.beatPosition, .name = event.value.toString()});
    }
    std::ranges::stable_sort(all, {}, &Block::start);
    const auto range = content();
    for (size_t i = 0; i < all.size(); ++i)
        all[i].end = i + 1 < all.size() ? all[i + 1].start : std::max(all[i].start, range.end);
    return all;
}

std::optional<ArticulationLaneComponent::Block> ArticulationLaneComponent::blockAt(
    double beat) const {
    for (const auto& block : blocks())
        if (beat >= block.start && beat < block.end)
            return block;
    return std::nullopt;
}

std::optional<ArticulationLaneComponent::Block> ArticulationLaneComponent::boundaryAt(int x) const {
    for (const auto& block : blocks())
        if (std::abs(xFor(block.start) - x) <= kEdgeGrabPixels)
            return block;
    return std::nullopt;
}

double ArticulationLaneComponent::snapped(double beat, bool down) const {
    if (view_.gridBeats <= 0.0)
        return beat;
    // To the lines as drawn, which run from the editor's own beat 1.
    const double steps = (beat + view_.displayOffsetBeats) / view_.gridBeats;
    return (down ? std::floor(steps + 1.0e-9) : std::round(steps)) * view_.gridBeats -
           view_.displayOffsetBeats;
}

int ArticulationLaneComponent::xFor(double beat) const {
    return juce::roundToInt(view_.xForBeat(beat));
}

juce::String ArticulationLaneComponent::headerText() const {
    const auto* owner = track();
    if (owner == nullptr)
        return "No track";
    const auto source = articulations::sourceDevice(*owner);
    for (const auto& device : articulations::stateDevices(*owner))
        if (device.id == source)
            return device.name;
    if (owner->articulationSet.articulations.empty())
        return "Set up...";
    return owner->articulationSet.name.isNotEmpty() ? owner->articulationSet.name
                                                    : juce::String("Track's set");
}

juce::String ArticulationLaneComponent::headerTooltip() const {
    return "Where this track's articulations come from. Click to change them.";
}

// ============================================================================
// Painting
// ============================================================================

void ArticulationLaneComponent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::BACKGROUND_ALT));
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawHorizontalLine(0, 0.0f, static_cast<float>(getWidth()));

    const auto* shown = clip();
    const auto* owner = track();
    if (shown == nullptr || owner == nullptr)
        return;

    g.setFont(FontManager::getInstance().getUIFont(10.0f));
    const auto choices = articulations::choicesFor(*owner);
    const auto all = blocks();
    if (all.empty() && !choosing_) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
        g.drawText(choices.empty() ? "Click to set up this track's articulations"
                                   : "Click or drag to choose an articulation",
                   getLocalBounds().reduced(8, 0), juce::Justification::centredLeft, true);
    }
    for (const auto& block : all)
        paintBlock(g, block, shown->colour,
                   std::ranges::contains(choices, block.name, &articulations::Choice::name));

    if (choosing_) {
        const auto area = juce::Rectangle<int>::leftTopRightBottom(
            xFor(choosing_->start), kInset, xFor(choosing_->end), getHeight() - kInset);
        const auto highlight = ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);
        g.setColour(highlight.withAlpha(0.15f));
        g.fillRect(area);
        g.setColour(highlight);
        g.drawRect(area, 1);
    }
    paintNoteMarks(g);
}

void ArticulationLaneComponent::paintBlock(juce::Graphics& g, const Block& block,
                                           juce::Colour colour, bool known) const {
    const int x0 = std::max(xFor(block.start), xFor(content().start));
    const int x1 = xFor(block.end);
    if (x1 <= x0 || x1 < 0 || x0 > getWidth())
        return;
    const bool isSelected = selected_ && std::abs(*selected_ - block.start) <= kSameBeat;
    const auto body =
        juce::Rectangle<int>(x0, kInset, std::max(1, x1 - x0 - 1), getHeight() - 2 * kInset)
            .toFloat();
    const auto text = ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY);

    g.setColour(colour.withAlpha(!known ? 0.12f : isSelected ? 0.55f : 0.4f));
    g.fillRoundedRectangle(body, 3.0f);
    g.setColour(isSelected ? text : colour.withMultipliedAlpha(known ? 1.0f : 0.6f));
    juce::Path outline;
    outline.addRoundedRectangle(body.reduced(0.5f), 3.0f);
    if (!known) {
        constexpr float kDashes[] = {4.0f, 3.0f};
        juce::PathStrokeType(1.0f).createDashedStroke(outline, outline, kDashes, 2);
        g.fillPath(outline);
    } else {
        g.strokePath(outline, juce::PathStrokeType(1.0f));
    }

    // The name stays in view while its block is scrolled off to the left.
    g.setColour(known ? text : ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
    g.drawText(block.name,
               body.withLeft(std::max(0.0f, body.getX()))
                   .reduced(5.0f, 0.0f)
                   .withTrimmedBottom(kNoteMarkHeight),
               juce::Justification::centredLeft, true);
}

void ArticulationLaneComponent::paintNoteMarks(juce::Graphics& g) const {
    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
    for (const auto& note : clip()->midiNotes) {
        if (articulations::ofNote(note).isEmpty())
            continue;
        const int x0 = xFor(note.startBeat);
        const int width = std::max(2, xFor(note.startBeat + note.lengthBeats) - x0 - 1);
        g.fillRect(x0, getHeight() - kInset - kNoteMarkHeight, width, kNoteMarkHeight);
    }
}

// ============================================================================
// Mouse and keys
// ============================================================================

juce::String ArticulationLaneComponent::getTooltip() {
    const auto* owner = track();
    if (owner == nullptr)
        return {};
    if (owner->frozen)
        return "Unfreeze the track to change its articulations.";

    const auto at = getMouseXYRelative();
    const double beat = view_.beatAtX(at.x);
    if (at.y >= getHeight() - kInset - kNoteMarkHeight)
        for (const auto& note : clip()->midiNotes)
            if (const auto own = articulations::ofNote(note);
                own.isNotEmpty() && beat >= note.startBeat &&
                beat < note.startBeat + note.lengthBeats)
                return "This note plays " + own + ", whatever the lane says.";
    if (boundaryAt(at.x))
        return "Drag to move where this articulation starts.";
    if (const auto block = blockAt(beat)) {
        const auto choices = articulations::choicesFor(*owner);
        if (!std::ranges::contains(choices, block->name, &articulations::Choice::name))
            return block->name + " is not one of this track's articulations, so it does nothing.";
        return "Click to change or remove " + block->name + ". Drag to choose for some beats.";
    }
    return "Click or drag to choose an articulation. It lasts until the next one.";
}

void ArticulationLaneComponent::mouseMove(const juce::MouseEvent& e) {
    setMouseCursor(canEdit() && boundaryAt(e.x) ? juce::MouseCursor::LeftRightResizeCursor
                                                : juce::MouseCursor::NormalCursor);
}

void ArticulationLaneComponent::mouseDown(const juce::MouseEvent& e) {
    grabKeyboardFocus();
    choosing_.reset();
    move_.reset();
    pressBeat_ = view_.beatAtX(e.x);
    if (!canEdit())
        return;

    if (const auto edge = boundaryAt(e.x); edge && !e.mods.isPopupMenu()) {
        // Between its neighbours, so a drag never reorders the articulations.
        double low = content().start;
        for (const auto& block : blocks())
            if (block.start < edge->start - kSameBeat)
                low = std::max(low, block.start);
        selected_ = edge->start;
        move_ = Move{edge->start, {low, std::max(low, edge->end)}, edge->start};
    } else {
        const auto block = blockAt(pressBeat_);
        selected_ = block ? std::optional<double>(block->start) : std::nullopt;
    }
    repaint();
}

void ArticulationLaneComponent::mouseDrag(const juce::MouseEvent& e) {
    if (!canEdit() || e.mouseWasClicked() || e.mods.isPopupMenu())
        return;
    const bool free = e.mods.isAltDown();
    const double beat = view_.beatAtX(e.x);

    if (move_) {
        move_->to =
            std::clamp(free ? beat : snapped(beat, false), move_->limits.start, move_->limits.end);
        selected_ = move_->to;
        repaint();
        return;
    }

    const auto range = content();
    const double step = free ? 0.0 : view_.gridBeats;
    const double first = std::min(pressBeat_, beat);
    const double last = std::max(pressBeat_, beat);
    choosing_ = Range{std::clamp(free ? first : snapped(first, true), range.start, range.end),
                      std::clamp(free ? last : snapped(last, true) + step, range.start, range.end)};
    selected_.reset();
    repaint();
}

void ArticulationLaneComponent::mouseUp(const juce::MouseEvent& e) {
    if (!canEdit())
        return;

    if (const auto moved = std::exchange(move_, std::nullopt)) {
        if (std::abs(moved->to - moved->from) > kSameBeat)
            articulations::moveEvent(view_.clipId, moved->from, moved->to);
        repaint();
        return;
    }

    if (articulations::choicesFor(*track()).empty()) {
        choosing_.reset();
        repaint();
        openEditor();
        return;
    }

    if (choosing_) {
        if (choosing_->end - choosing_->start > kSameBeat)
            showMenu(*choosing_, std::nullopt);
        else
            choosing_.reset();
        repaint();
        return;
    }

    const auto range = content();
    if (pressBeat_ < range.start || pressBeat_ >= range.end)
        return;
    if (const auto block = blockAt(pressBeat_)) {
        showMenu({block->start, block->end}, block);
        return;
    }
    // Before the first block, up to it; with no block, to the clip's end.
    const auto all = blocks();
    const double from =
        std::max(range.start, e.mods.isAltDown() ? pressBeat_ : snapped(pressBeat_, true));
    choosing_ = Range{from, all.empty() ? range.end : all.front().start};
    showMenu(*choosing_, std::nullopt);
    repaint();
}

bool ArticulationLaneComponent::keyPressed(const juce::KeyPress& key) {
    if (key != juce::KeyPress::deleteKey && key != juce::KeyPress::backspaceKey)
        return false;
    if (!selected_ || !canEdit())
        return false;
    return articulations::moveEvent(view_.clipId, *std::exchange(selected_, std::nullopt),
                                    std::nullopt);
}

// ============================================================================
// Menus
// ============================================================================

void ArticulationLaneComponent::showMenu(Range range, std::optional<Block> block) {
    const juce::Component::SafePointer<ArticulationLaneComponent> safeThis(this);
    const auto clipId = view_.clipId;

    juce::PopupMenu menu;
    for (const auto& choice : articulations::choicesFor(*track())) {
        juce::PopupMenu::Item item(choice.name);
        item.shortcutKeyDescription = choice.detail;
        item.isTicked = block && block->name == choice.name;
        item.action = [clipId, range, name = choice.name] {
            articulations::paint(clipId, range.start, range.end, name);
        };
        menu.addItem(std::move(item));
    }
    menu.addSeparator();
    if (block)
        menu.addItem("Remove", [clipId, from = block->start] {
            articulations::moveEvent(clipId, from, std::nullopt);
        });
    addSetupItems(menu);

    menu.showMenuAsync(juce::PopupMenu::Options().withMousePosition(), [safeThis](int) {
        if (safeThis != nullptr) {
            safeThis->choosing_.reset();
            safeThis->repaint();
        }
    });
}

void ArticulationLaneComponent::addSetupItems(juce::PopupMenu& menu) {
    const auto* owner = track();
    if (owner == nullptr)
        return;
    const juce::Component::SafePointer<ArticulationLaneComponent> safeThis(this);
    menu.addItem("Edit Articulations...", !owner->frozen, false, [safeThis] {
        if (safeThis != nullptr)
            safeThis->openEditor();
    });

    const auto devices = articulations::stateDevices(*owner);
    if (devices.empty())
        return;
    const auto source = articulations::sourceDevice(*owner);
    const auto trackId = owner->id;
    juce::PopupMenu sources;
    sources.addItem("The Track's Set", !owner->frozen, source == INVALID_DEVICE_ID,
                    [trackId] { articulations::setTrackSource(trackId, INVALID_DEVICE_ID); });
    for (const auto& device : devices)
        sources.addItem(device.name, !owner->frozen, source == device.id,
                        [trackId, id = device.id] { articulations::setTrackSource(trackId, id); });
    menu.addSubMenu("Choose From", sources);
}

void ArticulationLaneComponent::headerClicked(juce::Rectangle<int> area) {
    const auto* owner = track();
    if (owner == nullptr || owner->frozen)
        return;
    if (articulations::stateDevices(*owner).empty()) {
        openEditor();
        return;
    }
    juce::PopupMenu menu;
    addSetupItems(menu);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(area));
}

void ArticulationLaneComponent::openEditor() {
    if (const auto* owner = track(); owner != nullptr && !owner->frozen)
        ArticulationSetDialog::showDialog(this, owner->id);
}

}  // namespace magda
