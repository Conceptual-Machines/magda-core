// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VelocityLaneComponent.hpp"

#include <algorithm>

#include "../../state/TimelineController.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "MidiEditorKey.hpp"
#include "VelocityLaneUtils.hpp"
#include "core/ClipInfo.hpp"
#include "core/ClipManager.hpp"
#include "core/ClipOperations.hpp"

namespace magda {

namespace {
double timelineStartBeats(const ClipInfo& clip, double bpm) {
    return clip.getStartBeats(bpm);
}

/// The content beat drawn at the clip's start, as the note grid places it.
double visibleStartBeat(const ClipInfo& clip) {
    return ClipOperations::getMidiVisibleRange(clip).startBeat;
}
}  // namespace

VelocityLaneComponent::VelocityLaneComponent() {
    setName("VelocityLane");
    setOpaque(true);  // Ensure proper repainting during drag
}

void VelocityLaneComponent::setClip(ClipId clipId) {
    if (clipId_ != clipId) {
        clipId_ = clipId;
        repaint();
    }
}

void VelocityLaneComponent::setClipIds(const std::vector<ClipId>& clipIds) {
    clipIds_ = clipIds;
    repaint();
}

void VelocityLaneComponent::setPixelsPerBeat(double ppb) {
    if (pixelsPerBeat_ != ppb) {
        pixelsPerBeat_ = ppb;
        repaint();
    }
}

void VelocityLaneComponent::setScrollOffset(int offsetX) {
    if (scrollOffsetX_ != offsetX) {
        scrollOffsetX_ = offsetX;
        repaint();
    }
}

void VelocityLaneComponent::setLeftPadding(int padding) {
    if (leftPadding_ != padding) {
        leftPadding_ = padding;
        repaint();
    }
}

void VelocityLaneComponent::setRelativeMode(bool relative) {
    if (relativeMode_ != relative) {
        relativeMode_ = relative;
        repaint();
    }
}

void VelocityLaneComponent::setClipStartBeats(double startBeats) {
    if (clipStartBeats_ != startBeats) {
        clipStartBeats_ = startBeats;
        repaint();
    }
}

void VelocityLaneComponent::setClipLengthBeats(double lengthBeats) {
    if (clipLengthBeats_ != lengthBeats) {
        clipLengthBeats_ = lengthBeats;
        repaint();
    }
}

void VelocityLaneComponent::setLoopRegion(double offsetBeats, double lengthBeats, bool enabled) {
    loopOffsetBeats_ = offsetBeats;
    loopLengthBeats_ = lengthBeats;
    loopEnabled_ = enabled;
    repaint();
}

void VelocityLaneComponent::refreshNotes() {
    repaint();
}

void VelocityLaneComponent::setNotePreviewPosition(size_t noteIndex, double previewBeat,
                                                   bool isDragging) {
    if (isDragging) {
        notePreviewPositions_[noteIndex] = previewBeat;
    } else {
        notePreviewPositions_.erase(noteIndex);
    }
    repaint();
}

void VelocityLaneComponent::setSelectedNoteIndices(const std::vector<size_t>& indices) {
    selectedNoteIndices_ = indices;
    // Reset curve state when selection changes
    isCurveHandleVisible_ = false;
    isCurveHandleDragging_ = false;
    curveAmount_ = 0.0f;
    previewVelocities_.clear();
    repaint();
}

int VelocityLaneComponent::beatToPixel(double beat) const {
    return velocity_lane::beatToPixel(beat, pixelsPerBeat_, leftPadding_, scrollOffsetX_);
}

double VelocityLaneComponent::pixelToBeat(int x) const {
    return velocity_lane::pixelToBeat(x, pixelsPerBeat_, leftPadding_, scrollOffsetX_);
}

int VelocityLaneComponent::velocityToY(int velocity) const {
    return velocity_lane::velocityToY(velocity, getHeight());
}

int VelocityLaneComponent::yToVelocity(int y) const {
    return velocity_lane::yToVelocity(y, getHeight());
}

size_t VelocityLaneComponent::findNoteAtX(int x) const {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || !clip->isMidi()) {
        return SIZE_MAX;
    }

    // Find the note whose velocity bar start is closest to the click.
    // The velocity dot is drawn at the note start position, so snap to
    // the nearest start rather than checking which duration range contains
    // the click (which causes off-by-one when clicking right above a dot).
    constexpr double maxSnapPixels = 10.0;
    double maxSnapBeats = maxSnapPixels / pixelsPerBeat_;

    size_t bestIndex = SIZE_MAX;
    double bestDist = maxSnapBeats;

    const double clickBeat = pixelToBeat(x);
    const double visibleStart = visibleStartBeat(*clip);

    for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
        const auto& note = clip->midiNotes[i];
        if (!passesFilter(note))
            continue;
        double noteStart =
            (relativeMode_ ? note.startBeat : (clipStartBeats_ + note.startBeat)) - visibleStart;
        double dist = std::abs(clickBeat - noteStart);

        if (dist < bestDist) {
            bestDist = dist;
            bestIndex = i;
        } else if (dist == bestDist && bestIndex != SIZE_MAX) {
            // Prefer selected notes when equidistant
            if (std::ranges::contains(selectedNoteIndices_, i)) {
                bestIndex = i;
            }
        }
    }

    return bestIndex;
}

juce::Colour VelocityLaneComponent::getClipColour() const {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    return clip ? clip->colour : ActiveTheme::getAccentColour();
}

int VelocityLaneComponent::interpolateVelocity(float t) const {
    return velocity_lane::interpolateVelocity(t, rampStartVelocity_, rampEndVelocity_,
                                              curveAmount_);
}

std::vector<std::pair<size_t, int>> VelocityLaneComponent::computeRampVelocities() const {
    std::vector<std::pair<size_t, int>> result;
    if (sortedSelectedIndices_.size() < 2) {
        return result;
    }

    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || !clip->isMidi()) {
        return result;
    }

    // Validate front/back indices are in range
    if (sortedSelectedIndices_.front() >= clip->midiNotes.size() ||
        sortedSelectedIndices_.back() >= clip->midiNotes.size()) {
        return result;
    }

    // Get beat positions for normalization
    double firstBeat = clip->midiNotes[sortedSelectedIndices_.front()].startBeat;
    double lastBeat = clip->midiNotes[sortedSelectedIndices_.back()].startBeat;
    double range = lastBeat - firstBeat;

    for (size_t idx : sortedSelectedIndices_) {
        if (idx >= clip->midiNotes.size())
            continue;

        float t = (range > 0.0)
                      ? static_cast<float>((clip->midiNotes[idx].startBeat - firstBeat) / range)
                      : 0.0f;
        int vel = interpolateVelocity(t);
        result.emplace_back(idx, vel);
    }

    return result;
}

bool VelocityLaneComponent::hitTestCurveHandle(int x, int y) const {
    if (!isCurveHandleVisible_)
        return false;
    int half = CURVE_HANDLE_SIZE;
    return std::abs(x - curveHandleX_) <= half && std::abs(y - curveHandleY_) <= half;
}

void VelocityLaneComponent::updateCurveHandle() {
    if (sortedSelectedIndices_.size() < 2) {
        isCurveHandleVisible_ = false;
        return;
    }

    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || !clip->isMidi()) {
        isCurveHandleVisible_ = false;
        return;
    }

    // Position at horizontal midpoint of selected notes
    double firstBeat = clip->midiNotes[sortedSelectedIndices_.front()].startBeat;
    double lastBeat = clip->midiNotes[sortedSelectedIndices_.back()].startBeat;
    double midBeat = (firstBeat + lastBeat) * 0.5 - visibleStartBeat(*clip);

    if (relativeMode_) {
        curveHandleX_ = beatToPixel(midBeat);
    } else {
        double tempo = 120.0;
        if (auto* controller = TimelineController::getCurrent()) {
            tempo = controller->getState().tempo.bpm;
        }
        double clipAbsStartBeats = 0.0;
        const auto* clipData = ClipManager::getInstance().getClip(clipId_);
        if (clipData) {
            clipAbsStartBeats = timelineStartBeats(*clipData, tempo);
        }
        curveHandleX_ = beatToPixel(midBeat + clipAbsStartBeats);
    }

    // Y at the interpolated velocity at t=0.5
    int midVel = interpolateVelocity(0.5f);
    curveHandleY_ = velocityToY(midVel);
}

void VelocityLaneComponent::updatePreviewVelocities() {
    previewVelocities_.clear();
    auto velocities = computeRampVelocities();
    for (const auto& [idx, vel] : velocities) {
        previewVelocities_[idx] = vel;
    }
}

void VelocityLaneComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds();

    // Background
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_LANE));
    g.fillRect(bounds);

    // Draw horizontal grid lines at 25%, 50%, 75%, 100%
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER).withAlpha(0.5f));
    int margin = 2;
    int usableHeight = getHeight() - (margin * 2);

    for (int pct : {25, 50, 75, 100}) {
        int y = margin + usableHeight - (pct * usableHeight / 100);
        g.drawHorizontalLine(y, 0.0f, static_cast<float>(bounds.getWidth()));
    }

    // Value labels on the left
    {
        g.setFont(FontManager::getInstance().getUIFont(9.0f));
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY).withAlpha(0.6f));
        constexpr int labelMargin = 2;
        constexpr int labelWidth = 24;

        constexpr int labelH = 12;
        auto clampLabelY = [&](int y) {
            int maxY = juce::jmax(1, getHeight() - labelH - 1);
            return juce::jlimit(1, maxY, y - labelH / 2);
        };

        auto drawLabel = [&](int pct) {
            int value = 127 * pct / 100;
            int y = margin + usableHeight - (pct * usableHeight / 100);
            g.drawText(juce::String(value), labelMargin, clampLabelY(y), labelWidth, labelH,
                       juce::Justification::centredLeft, false);
        };

        drawLabel(0);
        drawLabel(100);
        if (usableHeight > 60)
            drawLabel(50);
        if (usableHeight > 120) {
            drawLabel(25);
            drawLabel(75);
        }
    }

    // Build list of clips to draw
    std::vector<ClipId> clipsToRender;
    if (clipIds_.size() > 1) {
        clipsToRender = clipIds_;
    } else if (clipId_ != INVALID_CLIP_ID) {
        clipsToRender.push_back(clipId_);
    }

    if (clipsToRender.empty()) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();

    // Get tempo for multi-clip relative offset
    double tempo = 120.0;
    if (auto* controller = TimelineController::getCurrent()) {
        tempo = controller->getState().tempo.bpm;
    }
    int minBarWidth = 4;

    for (ClipId renderClipId : clipsToRender) {
        const auto* clip = clipManager.getClip(renderClipId);
        if (!clip || !clip->isMidi()) {
            continue;
        }

        // Compute per-clip offset for multi-clip relative mode
        double clipOffsetBeats = 0.0;
        if (relativeMode_ && clipIds_.size() > 1) {
            clipOffsetBeats = timelineStartBeats(*clip, tempo) - clipStartBeats_;
        }

        const juce::Colour clipColour = deriveClipInk(clip->colour);
        const auto key = MidiEditorKeyState::getInstance().activeScale();
        bool isPrimaryClip = (renderClipId == clipId_);

        for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
            const auto& note = clip->midiNotes[i];
            if (!passesFilter(note))
                continue;
            const juce::Colour noteColour = scaleAware_ && !key.contains(note.noteNumber)
                                                ? ActiveTheme::getColour(ActiveTheme::MIDI_MUTE)
                                                : clipColour;

            // Calculate x position - use preview position if available (primary clip only)
            double noteStart = note.startBeat;
            if (isPrimaryClip) {
                auto previewIt = notePreviewPositions_.find(i);
                if (previewIt != notePreviewPositions_.end()) {
                    noteStart = previewIt->second;
                }
            }

            if (relativeMode_) {
                noteStart += clipOffsetBeats;
            } else {
                double clipAbsStartBeats = timelineStartBeats(*clip, tempo);
                noteStart += clipAbsStartBeats;
            }
            noteStart -= visibleStartBeat(*clip);

            int x = beatToPixel(noteStart);
            int barWidth =
                juce::jmax(minBarWidth, static_cast<int>(note.lengthBeats * pixelsPerBeat_));

            // Skip if out of view
            if (x + barWidth < 0 || x > bounds.getWidth()) {
                continue;
            }

            // Use drag velocity if this note is being dragged (primary clip only)
            int velocity = note.velocity;
            if (isDragging_ && isPrimaryClip && i == draggingNoteIndex_) {
                velocity = currentDragVelocity_;
            } else if (isDragging_ && isPrimaryClip && !selectionDragStartVelocities_.empty()) {
                // Multi-selection drag: preview delta on all selected notes
                auto it = selectionDragStartVelocities_.find(i);
                if (it != selectionDragStartVelocities_.end()) {
                    int delta = currentDragVelocity_ - dragStartVelocity_;
                    velocity = juce::jlimit(1, 127, it->second + delta);
                }
            }
            // Use preview velocity during ramp/curve editing
            if (isPrimaryClip && !previewVelocities_.empty()) {
                auto pvIt = previewVelocities_.find(i);
                if (pvIt != previewVelocities_.end()) {
                    velocity = pvIt->second;
                }
            }

            // Calculate stem position from velocity
            int barHeight = velocity * usableHeight / 127;
            int barY = margin + usableHeight - barHeight;
            int bottomY = margin + usableHeight;
            int centerX = x;
            float circleRadius = 3.0f;

            // Draw stem line
            g.setColour(noteColour.withAlpha(0.7f));
            g.drawVerticalLine(centerX, static_cast<float>(barY) + circleRadius,
                               static_cast<float>(bottomY));

            // Draw circle on top — selected notes are larger and brighter
            bool isBeingDragged = isDragging_ && isPrimaryClip && i == draggingNoteIndex_;
            bool isSelected = isPrimaryClip && std::ranges::contains(selectedNoteIndices_, i);
            float radius = isSelected ? 4.5f : circleRadius;
            auto circleColour = isBeingDragged ? noteColour.brighter(0.5f)
                                : isSelected   ? noteColour.brighter(0.3f)
                                               : noteColour;
            g.setColour(circleColour);
            g.fillEllipse(static_cast<float>(centerX) - radius, static_cast<float>(barY) - radius,
                          radius * 2.0f, radius * 2.0f);
        }
    }

    // Draw ramp/curve line and handle when active
    if ((isRampDragging_ || isCurveHandleVisible_) && sortedSelectedIndices_.size() >= 2 &&
        clipId_ != INVALID_CLIP_ID) {
        const auto* curveClip = clipManager.getClip(clipId_);
        if (curveClip && curveClip->isMidi()) {
            // Compute absolute offset for beat->pixel
            double clipAbsOffset = 0.0;
            if (!relativeMode_) {
                double tempo = 120.0;
                if (auto* controller = TimelineController::getCurrent()) {
                    tempo = controller->getState().tempo.bpm;
                }
                clipAbsOffset = timelineStartBeats(*curveClip, tempo);
            }
            clipAbsOffset -= visibleStartBeat(*curveClip);

            // Draw curve line through selected notes
            juce::Path curvePath;
            bool started = false;

            double firstBeat = curveClip->midiNotes[sortedSelectedIndices_.front()].startBeat;
            double lastBeat = curveClip->midiNotes[sortedSelectedIndices_.back()].startBeat;
            double beatRange = lastBeat - firstBeat;

            if (beatRange > 0.0) {
                // Draw smooth curve with multiple segments
                constexpr int numSegments = 40;
                for (int seg = 0; seg <= numSegments; ++seg) {
                    float t = static_cast<float>(seg) / static_cast<float>(numSegments);
                    double beat = firstBeat + t * beatRange;
                    int vel = interpolateVelocity(t);
                    auto px = static_cast<float>(beatToPixel(beat + clipAbsOffset));
                    auto py = static_cast<float>(velocityToY(vel));

                    if (!started) {
                        curvePath.startNewSubPath(px, py);
                        started = true;
                    } else {
                        curvePath.lineTo(px, py);
                    }
                }

                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.6f));
                g.strokePath(curvePath, juce::PathStrokeType(1.5f));
            }

            // Draw curve handle
            if (isCurveHandleVisible_ && !isRampDragging_) {
                auto hx = static_cast<float>(curveHandleX_);
                auto hy = static_cast<float>(curveHandleY_);
                auto hs = static_cast<float>(CURVE_HANDLE_SIZE);

                // Diamond shape
                juce::Path diamond;
                diamond.startNewSubPath(hx, hy - hs);
                diamond.lineTo(hx + hs, hy);
                diamond.lineTo(hx, hy + hs);
                diamond.lineTo(hx - hs, hy);
                diamond.closeSubPath();

                g.setColour(isCurveHandleDragging_
                                ? ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT)
                                : ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT).withAlpha(0.8f));
                g.fillPath(diamond);
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DARK).withAlpha(0.5f));
                g.strokePath(diamond, juce::PathStrokeType(1.0f));
            }
        }
    }

    // Draw top border
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawHorizontalLine(0, 0.0f, static_cast<float>(bounds.getWidth()));
}

juce::String VelocityLaneComponent::getTooltip() {
    const auto at = getMouseXYRelative();
    if (isCurveHandleVisible_ && hitTestCurveHandle(at.x, at.y))
        return "Drag up or down to bend the velocity ramp.";
    if (selectedNoteIndices_.size() >= 2)
        return "Velocity: drag up or down to change the selected notes together. Alt-drag to draw "
               "a ramp across them.";
    return "Velocity: drag a note's bar up or down.";
}

void VelocityLaneComponent::mouseDown(const juce::MouseEvent& e) {
    // Check for curve handle click first
    if (isCurveHandleVisible_ && hitTestCurveHandle(e.x, e.y)) {
        isCurveHandleDragging_ = true;
        curveHandleDragStartY_ = e.y;
        curveHandleDragStartAmount_ = curveAmount_;
        return;
    }

    // Alt+click with 2+ selected notes: start ramp drag
    if (e.mods.isAltDown() && selectedNoteIndices_.size() >= 2) {
        const auto* clip = ClipManager::getInstance().getClip(clipId_);
        if (clip && clip->isMidi()) {
            // Filter out stale indices and sort by beat position
            sortedSelectedIndices_.clear();
            for (size_t idx : selectedNoteIndices_) {
                if (idx < clip->midiNotes.size())
                    sortedSelectedIndices_.push_back(idx);
            }
            if (sortedSelectedIndices_.size() < 2)
                return;
            const auto startBeatOf = [&clip](size_t index) {
                return clip->midiNotes[index].startBeat;
            };
            std::ranges::sort(sortedSelectedIndices_, {}, startBeatOf);

            isRampDragging_ = true;
            isCurveHandleVisible_ = false;
            curveAmount_ = 0.0f;
            rampStartVelocity_ = yToVelocity(e.y);
            rampEndVelocity_ = rampStartVelocity_;
            updatePreviewVelocities();
            repaint();
            return;
        }
    }

    // Clear ramp/curve visual state
    isCurveHandleVisible_ = false;
    isCurveHandleDragging_ = false;
    curveAmount_ = 0.0f;
    previewVelocities_.clear();

    // Normal single-note drag (selection-aware)
    size_t noteIndex = findNoteAtX(e.x);

    if (noteIndex != SIZE_MAX) {
        const auto* clip = ClipManager::getInstance().getClip(clipId_);
        if (clip && noteIndex < clip->midiNotes.size()) {
            draggingNoteIndex_ = noteIndex;
            dragStartVelocity_ = clip->midiNotes[noteIndex].velocity;
            currentDragVelocity_ = yToVelocity(e.y);
            isDragging_ = true;

            // B5: Store starting velocities of all selected notes
            selectionDragStartVelocities_.clear();
            bool noteIsSelected = std::ranges::contains(selectedNoteIndices_, noteIndex);
            if (noteIsSelected && selectedNoteIndices_.size() > 1) {
                for (size_t idx : selectedNoteIndices_) {
                    if (idx < clip->midiNotes.size()) {
                        selectionDragStartVelocities_[idx] = clip->midiNotes[idx].velocity;
                    }
                }
            }

            repaint();
        }
    }
}

void VelocityLaneComponent::mouseDrag(const juce::MouseEvent& e) {
    if (isRampDragging_) {
        int newEnd = yToVelocity(e.y);
        if (newEnd != rampEndVelocity_) {
            rampEndVelocity_ = newEnd;
            updatePreviewVelocities();
            repaint();
        }
        return;
    }

    if (isCurveHandleDragging_) {
        // Map Y delta to curve amount (-1..1)
        int deltaY = curveHandleDragStartY_ - e.y;  // up = positive
        float newAmount = curveHandleDragStartAmount_ + deltaY / 100.0f;
        newAmount = juce::jlimit(-1.0f, 1.0f, newAmount);
        if (newAmount != curveAmount_) {
            curveAmount_ = newAmount;
            updatePreviewVelocities();
            updateCurveHandle();
            repaint();
        }
        return;
    }

    if (isDragging_ && draggingNoteIndex_ != SIZE_MAX) {
        int newVelocity = yToVelocity(e.y);
        if (newVelocity != currentDragVelocity_) {
            currentDragVelocity_ = newVelocity;
            repaint();
        }
    }
}

void VelocityLaneComponent::mouseUp(const juce::MouseEvent& e) {
    if (isRampDragging_) {
        rampEndVelocity_ = yToVelocity(e.y);
        auto velocities = computeRampVelocities();

        if (!velocities.empty() && onMultiVelocityChanged) {
            onMultiVelocityChanged(clipId_, velocities);
        }

        isRampDragging_ = false;
        previewVelocities_.clear();

        // Show curve handle for post-ramp bezier adjustment
        isCurveHandleVisible_ = true;
        curveAmount_ = 0.0f;
        updateCurveHandle();
        repaint();
        return;
    }

    if (isCurveHandleDragging_) {
        isCurveHandleDragging_ = false;

        auto velocities = computeRampVelocities();
        if (!velocities.empty() && onMultiVelocityChanged) {
            onMultiVelocityChanged(clipId_, velocities);
        }

        previewVelocities_.clear();
        updateCurveHandle();
        repaint();
        return;
    }

    if (isDragging_ && draggingNoteIndex_ != SIZE_MAX) {
        int finalVelocity = yToVelocity(e.y);
        int velocityDelta = finalVelocity - dragStartVelocity_;

        if (velocityDelta != 0) {
            // B5: If we're dragging with a multi-selection, apply delta to all selected notes
            if (!selectionDragStartVelocities_.empty() && onMultiVelocityChanged) {
                std::vector<std::pair<size_t, int>> velocities;
                for (const auto& [idx, startVel] : selectionDragStartVelocities_) {
                    int newVel = juce::jlimit(1, 127, startVel + velocityDelta);
                    velocities.emplace_back(idx, newVel);
                }
                onMultiVelocityChanged(clipId_, velocities);
            } else if (onVelocityChanged) {
                onVelocityChanged(clipId_, draggingNoteIndex_, finalVelocity);
            }
        }

        selectionDragStartVelocities_.clear();
        draggingNoteIndex_ = SIZE_MAX;
        isDragging_ = false;
        repaint();
    }
}

}  // namespace magda
