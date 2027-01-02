// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PianoRollGridComponent.hpp"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

#include "../../interaction/SnapBypass.hpp"
#include "../../state/TimelineController.hpp"
#include "../../state/TimelineEvents.hpp"
#include "../../state/TimelineState.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/CursorManager.hpp"
#include "../../themes/FontManager.hpp"
#include "../../utils/SelectionPolicy.hpp"
#include "../../windows/CommandIDs.hpp"
#include "MidiEditTool.hpp"
#include "MidiEditorKey.hpp"
#include "PhaseMarker.hpp"
#include "PianoRollChannels.hpp"
#include "PitchFoldMap.hpp"
#include "VelocityReadout.hpp"
#include "core/ChordAnnotationCommands.hpp"
#include "core/ClipArticulations.hpp"
#include "core/ClipManager.hpp"
#include "core/ClipTimeBend.hpp"
#include "core/GestureRouter.hpp"
#include "core/MidiChordMarkers.hpp"
#include "core/MidiNoteCommands.hpp"
#include "core/PitchExpressionCurve.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "project/ProjectManager.hpp"
#include "ui/components/common/InternalFileDrag.hpp"
#include "ui/components/timeline/PlayheadStyle.hpp"
#include "ui/utils/AudioFileTypes.hpp"

namespace magda {

namespace {
double timelineStartBeats(const ClipInfo& clip, double bpm) {
    return clip.getStartBeats(bpm);
}

double timelineLengthBeats(const ClipInfo& clip, double bpm) {
    return clip.getLengthInBeats();
}

double timelineEndBeats(const ClipInfo& clip, double bpm) {
    return clip.getEndBeats(bpm);
}

}  // namespace

PianoRollGridComponent::PianoRollGridComponent() {
    setName("PianoRollGrid");
    setWantsKeyboardFocus(true);
    setRepaintsOnMouseActivity(true);
    velocityReadout_ = std::make_unique<VelocityReadout>();
    addChildComponent(*velocityReadout_);
    ClipManager::getInstance().addListener(this);
}

PianoRollGridComponent::~PianoRollGridComponent() {
    ClipManager::getInstance().removeListener(this);
    try {
        clearNoteComponents();
    } catch (const std::exception& e) {
        juce::Logger::writeToLog(juce::String("[PianoRollGridComponent] ") + e.what());
    } catch (...) {
        juce::Logger::writeToLog("[PianoRollGridComponent] unknown exception during teardown");
    }
}

void PianoRollGridComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds();
    paintGrid(g, bounds);

    // Ghost notes from overlay tracks, under everything else (#1281)
    paintOverlayNotes(g);
    paintFadedNotes(g);

    // Draw clip boundaries for multi-clip view
    if (clipIds_.size() > 1) {
        auto& clipManager = ClipManager::getInstance();

        // Collect selected clip regions to exclude from dimming
        struct ClipRegion {
            int startX, endX;
        };
        std::vector<ClipRegion> selectedRegions;

        for (ClipId clipId : clipIds_) {
            const auto* clip = clipManager.getClip(clipId);
            if (!clip) {
                continue;
            }

            const auto [clipStartBeats, clipEndBeats] = clipEdgeDisplayBeats(clipId);
            int startX = beatToPixel(clipStartBeats);
            int endX = beatToPixel(clipEndBeats);

            if (isClipSelected(clipId)) {
                selectedRegions.push_back({startX, endX});
            }

            // The selected clips' edges are drawn as a single clip's are; the others stay faint.
            g.setColour(isClipSelected(clipId) ? ActiveTheme::getColour(ActiveTheme::CLIP_BOUNDARY)
                                               : clip->colour.withAlpha(0.3f));
            g.fillRect(startX - 1, 0, 2, getHeight());
            g.fillRect(endX - 1, 0, 2, getHeight());
        }

        // Dim everything outside selected clip regions, as deep as a single clip's outside
        if (!selectedRegions.empty()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DARK).withAlpha(0x60 / 255.0f));
            int prevEnd = bounds.getX();
            std::ranges::sort(selectedRegions, {}, &ClipRegion::startX);
            for (const auto& region : selectedRegions) {
                if (region.startX > prevEnd) {
                    g.fillRect(prevEnd, 0, region.startX - prevEnd, getHeight());
                }
                prevEnd = juce::jmax(prevEnd, region.endX);
            }
            if (prevEnd < bounds.getRight()) {
                g.fillRect(prevEnd, 0, bounds.getRight() - prevEnd, getHeight());
            }
        }
    } else if (clipLengthBeats_ > 0) {
        // One clip: its edges where the ruler marks them. Outside them is dimmed.
        const auto [startBeat, endBeat] = clipEdgeDisplayBeats(clipId_);
        const int startX = beatToPixel(startBeat);
        const int endX = beatToPixel(endBeat);

        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DARK).withAlpha(0x60 / 255.0f));
        if (startX > bounds.getX())
            g.fillRect(bounds.getX(), bounds.getY(), startX - bounds.getX(), bounds.getHeight());
        if (endX < bounds.getRight())
            g.fillRect(endX, bounds.getY(), bounds.getRight() - endX, bounds.getHeight());

        g.setColour(ActiveTheme::getColour(ActiveTheme::CLIP_BOUNDARY));
        for (const int x : {startX, endX})
            if (x >= 0 && x <= bounds.getRight())
                g.fillRect(x - 1, 0, 2, bounds.getHeight());
    }

    // Loop boundaries are shown by the endpoint caps in the ruler strip above;
    // no full-height loop lines are drawn over the grid content.

    // Draw loop phase marker (yellow vertical line)
    if (clipIds_.size() <= 1 && clipId_ != INVALID_CLIP_ID) {
        const auto* phaseClip = ClipManager::getInstance().getClip(clipId_);
        if (phaseClip && phaseClip->loopEnabled) {
            double offset = phasePreviewActive_ ? phasePreviewBeats_ : phaseMarkerBeat(*phaseClip);
            double phaseBeat = relativeMode_ ? offset : (clipStartBeats_ + offset);
            int phaseX = beatToPixel(phaseBeat);
            if (phaseX >= 0 && phaseX <= bounds.getRight()) {
                paintPhaseMarker(g, phaseClip, phaseX, bounds.getHeight(), nearPhaseMarker_,
                                 phasePreviewActive_);
            }
        }
    }

    // Draw copy drag ghost preview
    for (const auto& ghost : copyDragGhosts_) {
        int gx = beatToPixel(ghost.beat);
        int gy = noteNumberToY(ghost.noteNumber);
        int gw = juce::jmax(8, static_cast<int>(ghost.length * pixelsPerBeat_));
        int gh = noteHeight_ - 2;

        g.setColour(ghost.colour.withAlpha(0.35f));
        g.fillRoundedRectangle(static_cast<float>(gx), static_cast<float>(gy + 1),
                               static_cast<float>(gw), static_cast<float>(gh), 2.0f);
        g.setColour(ghost.colour.withAlpha(0.6f));
        g.drawRoundedRectangle(static_cast<float>(gx), static_cast<float>(gy + 1),
                               static_cast<float>(gw), static_cast<float>(gh), 2.0f, 1.0f);
    }

    // Draw chord drop preview (vertical line during DnD drag)
    if (chordDropActive_) {
        int lineX = beatToPixel(chordDropBeat_);
        g.setColour(ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_CHORD_PREVIEW).withAlpha(0.8f));
        g.drawLine(static_cast<float>(lineX), 0.f, static_cast<float>(lineX),
                   static_cast<float>(bounds.getHeight()), 2.0f);
    }

    // Draw pending chord placement preview (after drop, awaiting length confirmation)
    if (pendingChord_.active) {
        int startX = beatToPixel(pendingChord_.startBeat);
        int endX = beatToPixel(pendingChord_.previewEndBeat);

        // Draw the span region
        if (endX > startX) {
            g.setColour(
                ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_CHORD_PREVIEW).withAlpha(0.12f));
            g.fillRect(startX, 0, endX - startX, bounds.getHeight());
        }

        // Draw blinking start line
        float alpha = pendingChord_.blinkOn ? 0.9f : 0.3f;
        g.setColour(ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_CHORD_PREVIEW).withAlpha(alpha));
        g.drawLine(static_cast<float>(startX), 0.f, static_cast<float>(startX),
                   static_cast<float>(bounds.getHeight()), 2.0f);

        // Draw end line at mouse position
        if (endX > startX + 2) {
            g.setColour(
                ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_CHORD_PREVIEW).withAlpha(0.5f));
            g.drawLine(static_cast<float>(endX), 0.f, static_cast<float>(endX),
                       static_cast<float>(bounds.getHeight()), 1.0f);
        }
    }

    // Draw Shift-drag note creation preview
    if (isDrawingNote_ && drawingNoteClipId_ != INVALID_CLIP_ID) {
        const double startBeat = std::min(drawingNoteStartBeat_, drawingNoteEndBeat_);
        const double endBeat = std::max(drawingNoteStartBeat_, drawingNoteEndBeat_);
        const double length = juce::jmax(getDefaultNoteLengthBeats(), endBeat - startBeat);

        MidiNote previewNote;
        previewNote.startBeat = startBeat;
        previewNote.noteNumber = drawingNoteNumber_;
        previewNote.lengthBeats = length;
        ClipOperations::normaliseMidiNote(previewNote);
        if (ClipManager::getInstance().getClip(drawingNoteClipId_) != nullptr) {
            const int x =
                beatToPixel(displayBeatForClipBeat(drawingNoteClipId_, previewNote.startBeat));
            const int y = noteNumberToY(previewNote.noteNumber);
            const int w = juce::jmax(8, static_cast<int>(previewNote.lengthBeats * pixelsPerBeat_));
            const int h = noteHeight_ - 2;
            previewNote.rackChannel = channels_ != nullptr ? channels_->forNewNotes() : 0;
            const auto colour = colourForNote(drawingNoteClipId_, previewNote);

            g.setColour(colour.withAlpha(0.35f));
            g.fillRoundedRectangle(static_cast<float>(x), static_cast<float>(y + 1),
                                   static_cast<float>(w), static_cast<float>(h), 2.0f);
            g.setColour(colour.withAlpha(0.8f));
            g.drawRoundedRectangle(static_cast<float>(x), static_cast<float>(y + 1),
                                   static_cast<float>(w), static_cast<float>(h), 2.0f, 1.0f);
        }
    }

    bentMarks_.paint(g);

    // Draw edit cursor line (blinking white)
    if (editCursorPosition_ >= 0.0 && editCursorVisible_) {
        double displayBeat =
            relativeMode_ ? (editCursorPosition_ - clipStartBeats_) : editCursorPosition_;
        int cursorX = beatToPixel(displayBeat);
        if (cursorX >= 0 && cursorX <= bounds.getRight()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DARK).withAlpha(0.5f));
            g.drawLine(static_cast<float>(cursorX - 1), 0.f, static_cast<float>(cursorX - 1),
                       static_cast<float>(bounds.getHeight()), 1.f);
            g.drawLine(static_cast<float>(cursorX + 1), 0.f, static_cast<float>(cursorX + 1),
                       static_cast<float>(bounds.getHeight()), 1.f);
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT));
            g.drawLine(static_cast<float>(cursorX), 0.f, static_cast<float>(cursorX),
                       static_cast<float>(bounds.getHeight()), 2.f);
        }
    }

    // Draw playhead line if playing
    {
        int playheadX = 0;
        const bool sounding = getPlayheadDisplayX(playheadX);
        daw::ui::notePlayheadDrawn(g, sounding ? std::optional<int>(playheadX) : std::nullopt,
                                   drawnPlayheadX_);
        if (sounding && playheadX >= 0 && playheadX <= bounds.getRight()) {
            daw::ui::paintPlayheadLine(g, static_cast<float>(playheadX), 0.0f,
                                       static_cast<float>(bounds.getHeight()));
        }
    }

    // Draw rubber band selection rectangle
    if (isDragSelecting_) {
        auto selectionRect = juce::Rectangle<int>(dragSelectStart_, dragSelectEnd_).toFloat();
        g.setColour(ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_PITCH_HIGHLIGHT)
                        .withAlpha(0x30 / 255.0f));
        g.fillRect(selectionRect);
        g.setColour(ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_PITCH_HIGHLIGHT)
                        .withAlpha(0xAA / 255.0f));
        g.drawRect(selectionRect, 1.0f);
    }
}

void PianoRollGridComponent::setOverlayTracks(std::vector<TrackId> trackIds) {
    overlayTrackIds_ = std::move(trackIds);
    repaint();
}

void PianoRollGridComponent::setOverlayNotes(std::vector<MidiNote> notes, juce::Colour colour) {
    overlayNotes_ = std::move(notes);
    overlayNotesColour_ = colour;
    repaint();
}

void PianoRollGridComponent::clearOverlayNotes() {
    if (overlayNotes_.empty())
        return;
    overlayNotes_.clear();
    repaint();
}

void PianoRollGridComponent::paintOverlayNoteSet(juce::Graphics& g) {
    if (overlayNotes_.empty())
        return;
    const auto visibleArea = g.getClipBounds();
    for (const auto& note : overlayNotes_) {
        // Comp-take notes are relative to the clip; place them like the active
        // notes (content-relative beats, shifted by clipStartBeats_ in absolute
        // mode).
        const double displayBeat =
            relativeMode_ ? note.startBeat : (clipStartBeats_ + note.startBeat);
        const int x = beatToPixel(displayBeat);
        const int w = juce::jmax(4, static_cast<int>(note.lengthBeats * pixelsPerBeat_));
        if (x + w < visibleArea.getX() || x > visibleArea.getRight())
            continue;
        if (foldMap_ && foldMap_->isActive() &&
            foldMap_->noteForRow(foldMap_->rowForNote(note.noteNumber)) != note.noteNumber)
            continue;
        const int y = noteNumberToY(note.noteNumber);
        if (y + noteHeight_ < visibleArea.getY() || y > visibleArea.getBottom())
            continue;
        const auto rect =
            juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y + 1),
                                   static_cast<float>(w), static_cast<float>(noteHeight_ - 2));
        g.setColour(overlayNotesColour_.withAlpha(0.22f));
        g.fillRoundedRectangle(rect, 2.0f);
        g.setColour(overlayNotesColour_.withAlpha(0.5f));
        g.drawRoundedRectangle(rect, 2.0f, 1.0f);
    }
}

void PianoRollGridComponent::paintOverlayNotes(juce::Graphics& g) {
    paintOverlayNoteSet(g);

    if (overlayTrackIds_.empty())
        return;

    auto& clipManager = ClipManager::getInstance();

    double tempo = 120.0;
    if (auto* controller = TimelineController::getCurrent())
        tempo = controller->getState().tempo.bpm;

    const auto visibleArea = g.getClipBounds();

    for (TrackId overlayTrackId : overlayTrackIds_) {
        // The edited track's own clips are already rendered as note components
        if (overlayTrackId == trackId_)
            continue;

        for (ClipId overlayClipId : clipManager.getClipsOnTrack(overlayTrackId)) {
            const auto* clip = clipManager.getClip(overlayClipId);
            if (!clip || !clip->isMidi())
                continue;

            // Ghost notes take the source clip's colour
            const auto colour = clip->colour;

            // Same display math as updateNoteComponentBounds()' multi-clip
            // path: position notes on the shared timeline, shifted by the
            // edited clip's start in relative mode.
            const double visibleStart = ClipOperations::getMidiVisibleRange(*clip).startBeat;
            double clipOffsetBeats = timelineStartBeats(*clip, tempo);
            if (relativeMode_)
                clipOffsetBeats -= clipStartBeats_;

            for (const auto& note : clip->midiNotes) {
                // When folded the axis only has rows for the edited clip's own
                // pitches; ghost notes on other pitches have no row, so hide
                // them rather than snapping them onto an unrelated row.
                if (foldMap_ && foldMap_->isActive() &&
                    foldMap_->noteForRow(foldMap_->rowForNote(note.noteNumber)) != note.noteNumber)
                    continue;

                const double displayBeat = clipOffsetBeats + note.startBeat - visibleStart;
                const int x = beatToPixel(displayBeat);
                const int w = juce::jmax(4, static_cast<int>(note.lengthBeats * pixelsPerBeat_));
                if (x + w < visibleArea.getX() || x > visibleArea.getRight())
                    continue;

                const int y = noteNumberToY(note.noteNumber);
                if (y + noteHeight_ < visibleArea.getY() || y > visibleArea.getBottom())
                    continue;

                const auto rect = juce::Rectangle<float>(
                    static_cast<float>(x), static_cast<float>(y + 1), static_cast<float>(w),
                    static_cast<float>(noteHeight_ - 2));
                g.setColour(colour.withAlpha(0.22f));
                g.fillRoundedRectangle(rect, 2.0f);
                g.setColour(colour.withAlpha(0.45f));
                g.drawRoundedRectangle(rect, 2.0f, 1.0f);
            }
        }
    }
}

void PianoRollGridComponent::paintGrid(juce::Graphics& g, juce::Rectangle<int> area) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_ROW_OUT));
    g.fillRect(area);

    // Use the full timeline length for drawing grid lines
    double lengthBeats = timelineLengthBeats_;

    // The grid area starts after left padding
    auto gridArea = area.withTrimmedLeft(leftPadding_);

    // Row shading: white-key rows lift, as on a piano. With a lit key, in-scale rows take the
    // scale tint and root rows a warm one. Rows, not pitches, so a fold draws only what shows.
    const auto key = MidiEditorKeyState::getInstance().activeScale();
    const auto liftColour = ActiveTheme::getColour(ActiveTheme::MIDI_ROW_IN);
    const auto scaleTint = ActiveTheme::getColour(ActiveTheme::MIDI_SCALE).withAlpha(0.16f);
    const auto rootTint = ActiveTheme::getColour(ActiveTheme::MIDI_PLAYHEAD).withAlpha(0.22f);
    const int rows = foldRowCount();
    for (int row = 0; row < rows; row++) {
        int y = row * noteHeight_;

        if (y + noteHeight_ < area.getY() || y > area.getBottom()) {
            continue;
        }

        const int note = noteForRow(row);
        const juce::Rectangle<int> rowArea(gridArea.getX(), y, gridArea.getWidth(), noteHeight_);
        if (!isBlackKey(note)) {
            g.setColour(liftColour);
            g.fillRect(rowArea);
        }
        if (key.isRoot(note)) {
            g.setColour(rootTint);
            g.fillRect(rowArea);
        } else if (key.valid() && key.contains(note)) {
            g.setColour(scaleTint);
            g.fillRect(rowArea);
        }
    }

    if (!selectedPitchRows_.empty()) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_PITCH_HIGHLIGHT)
                        .withAlpha(0x55 / 255.0f));
        for (int note : selectedPitchRows_) {
            int y = noteNumberToY(note);
            if (y + noteHeight_ < area.getY() || y > area.getBottom())
                continue;
            g.fillRect(gridArea.getX(), y, gridArea.getWidth(), noteHeight_);
        }
    }

    // Fill left padding area with solid panel background (covers the alternating rows)
    if (leftPadding_ > 0) {
        g.setColour(ActiveTheme::getPanelBackgroundColour());
        g.fillRect(area.getX(), area.getY(), leftPadding_, area.getHeight());
    }

    // Row boundaries, one pixel above the next row to match the keyboard
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_ROW_LINE));
    for (int row = 0; row < rows; row++) {
        int y = row * noteHeight_ + noteHeight_ - 1;
        if (y >= area.getY() && y <= area.getBottom()) {
            g.drawHorizontalLine(y, static_cast<float>(gridArea.getX()),
                                 static_cast<float>(area.getRight()));
        }
    }

    // Vertical beat lines
    paintBeatLines(g, gridArea, lengthBeats);
}

void PianoRollGridComponent::paintBeatLines(juce::Graphics& g, juce::Rectangle<int> area,
                                            double lengthBeats) {
    double gridRes = gridResolutionBeats_;
    if (gridRes <= 0.0)
        return;

    const auto top = static_cast<float>(area.getY());
    const auto bottom = static_cast<float>(area.getBottom());
    const int left = area.getX();
    const int right = area.getRight();
    const double barBeats = beatsPerBar(timeSignatureNumerator_, timeSignatureDenominator_);
    const double sigBeat = signatureBeatLength(timeSignatureDenominator_);

    // Lines count from the clip's beat 1, over display beats 0 to lengthBeats. Integer steps
    // avoid floating-point drift (triplets).
    const double origin = barOriginDisplayBeats();
    const auto forEachLine = [&](double step, auto&& draw) {
        const auto first = static_cast<long long>(std::ceil((-origin - 0.001) / step));
        for (long long i = first; origin + static_cast<double>(i) * step <= lengthBeats + 0.001;
             ++i) {
            const double fromOrigin = static_cast<double>(i) * step;
            const int x = beatToPixel(origin + fromOrigin);
            if (x >= left && x <= right)
                draw(fromOrigin, x);
        }
    };
    const auto onMultiple = [](double value, double of) {
        const double remainder = value - std::floor(value / of) * of;
        return remainder < 0.001 || remainder > of - 0.001;
    };

    // Pass 1: Subdivision lines at grid resolution (finest, drawn first)
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_ROW_LINE));
    forEachLine(gridRes, [&](double fromOrigin, int x) {
        if (!onMultiple(fromOrigin, sigBeat))
            g.drawVerticalLine(x, top, bottom);
    });

    // Pass 2: Beat lines (always visible)
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_ROW_LINE).brighter(0.25f));
    forEachLine(sigBeat, [&](double fromOrigin, int x) {
        if (!onMultiple(fromOrigin, barBeats))
            g.drawVerticalLine(x, top, bottom);
    });

    // Pass 3: Bar lines (brightest, always visible, drawn last)
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_TOOL_ACTIVE_BORDER));
    forEachLine(barBeats, [&](double, int x) { g.drawVerticalLine(x, top, bottom); });
}

void PianoRollGridComponent::paintOverChildren(juce::Graphics& g) {
    paintPitchExpression(g);
}

void PianoRollGridComponent::resized() {
    updateNoteComponentBounds();
}

void PianoRollGridComponent::mouseDown(const juce::MouseEvent& e) {
    // Pitch glide overlay editing takes priority when active
    if (pitchExpressionMode_ && handleExpressionMouseDown(e))
        return;

    // If pending chord is active, click confirms the length
    if (pendingChord_.active) {
        if (e.mods.isPopupMenu()) {
            cancelPendingChord();
            return;
        }
        double beat = pixelToBeat(e.x);
        if (snapEnabled_)
            beat = snapBeatToGrid(beat);
        // Only accept clicks to the right of the start position
        if (beat > pendingChord_.startBeat)
            confirmPendingChord(beat);
        else
            cancelPendingChord();
        return;
    }

    isEditCursorClick_ = false;
    pressedMark_ = nullptr;
    isPendingPlayheadClick_ = false;

    if (e.mods.isPopupMenu() || EditToolState::midiEditor().getTool() != EditTool::Erase) {
        pressedMark_ = bentMarks_.press(e);
        if (pressedMark_ != nullptr)
            return;
    }

    // Right-click context menu
    if (e.mods.isPopupMenu()) {
        // Collect selected note indices
        std::vector<size_t> selectedIndices;
        for (const auto& nc : noteComponents_) {
            if (nc->isSelected()) {
                selectedIndices.push_back(nc->getNoteIndex());
            }
        }

        if (clipId_ != INVALID_CLIP_ID) {
            juce::PopupMenu menu;
            bool hasSelection = !selectedIndices.empty();

            // Edit operations
            menu.addItem(10, "Copy", hasSelection);
            menu.addItem(11, "Paste", ClipManager::getInstance().hasNotesInClipboard());
            menu.addItem(12, "Duplicate", hasSelection);
            menu.addItem(13, "Delete", hasSelection);
            menu.addItem(17, selectedNotesAllMuted() ? "Unmute Notes" : "Mute Notes", hasSelection);
            menu.addSeparator();
            addDefaultNoteMenuItems(menu);
            menu.addSeparator();

            // Quantize submenu
            {
                juce::PopupMenu quantizeMenu;

                // Current Grid (IDs 1-3)
                {
                    juce::PopupMenu modeMenu;
                    modeMenu.addItem(1, "Start");
                    modeMenu.addItem(2, "Length");
                    modeMenu.addItem(3, "Start & Length");
                    quantizeMenu.addSubMenu("Current Grid", modeMenu,
                                            hasSelection && gridResolutionBeats_ > 0.0);
                }
                quantizeMenu.addSeparator();

                // Fixed grid values
                struct GridOption {
                    const char* name;
                    double beats;
                };
                // clang-format off
                const GridOption grids[] = {
                    {"1/1",   4.0},    {"1/2",   2.0},    {"1/4",   1.0},
                    {"1/8",   0.5},    {"1/16",  0.25},   {"1/32",  0.125},
                    {"1/2.",  3.0},    {"1/4.",  1.5},
                    {"1/8.",  0.75},   {"1/16.", 0.375},
                    {"1/2T",  4.0/3},  {"1/4T",  2.0/3},
                    {"1/8T",  1.0/3},  {"1/16T", 1.0/6},
                };
                // clang-format on

                int itemId = 20;  // IDs 20-61 (14 grids x 3 modes)
                for (const auto& grid : grids) {
                    juce::PopupMenu modeMenu;
                    modeMenu.addItem(itemId++, "Start");
                    modeMenu.addItem(itemId++, "Length");
                    modeMenu.addItem(itemId++, "Start & Length");
                    quantizeMenu.addSubMenu(grid.name, modeMenu, hasSelection);
                }
                menu.addSubMenu("Quantize", quantizeMenu, hasSelection);
            }
            menu.addItem(14, "Legato", selectedIndices.size() >= 2);
            menu.addItem(15, "Slice...", !selectedIndices.empty());
            addArticulationMenu(menu, clipId_);
            addChannelMenus(menu);

            // The clip's own bars show only in relative mode, so beat 1 is set there.
            const double clickBeat = pixelToBeat(e.x);
            const auto [edgeStart, edgeEnd] = clipEdgeDisplayBeats(clipId_);
            const double beatOne = clipBeatForDisplayBeat(
                clipId_, GridConstants::beatOneAt(clickBeat, snapBeatToGrid(clickBeat),
                                                  {edgeStart, edgeEnd}, pixelsPerBeat_));
            if (relativeMode_) {
                menu.addSeparator();
                menu.addItem(16, "Set 1 Here", onSetBeatOne != nullptr);
            }

            menu.showMenuAsync(juce::PopupMenu::Options(), [this,
                                                            indices = std::move(selectedIndices),
                                                            gridRes = gridResolutionBeats_,
                                                            beatOne](int result) {
                if (result == 0)
                    return;
                if (result == 16 && onSetBeatOne) {
                    onSetBeatOne(clipId_, beatOne);
                    return;
                }
                if (result == 10 && onCopyNotes)
                    onCopyNotes(clipId_, indices);
                else if (result == 11 && onPasteNotes)
                    onPasteNotes(clipId_);
                else if (result == 12 && onDuplicateNotes)
                    onDuplicateNotes(clipId_, indices);
                else if (result == 13 && onDeleteNotes)
                    onDeleteNotes(clipId_, indices);
                else if (result == 17)
                    toggleSelectedNotesMuted();
                else if (result == 14 && onLegatoNotes)
                    onLegatoNotes(clipId_, indices);
                else if (result == 15)
                    showSliceNotesPopup(clipId_, indices);
                else if (handleDefaultNoteMenuResult(result))
                    return;
                else if (result >= 1 && result <= 3 && onQuantizeNotes) {
                    // Current Grid
                    const QuantizeMode modes[] = {QuantizeMode::StartOnly, QuantizeMode::LengthOnly,
                                                  QuantizeMode::StartAndLength};
                    onQuantizeNotes(clipId_, indices, modes[result - 1], gridRes);
                } else if (result >= 20 && result <= 61 && onQuantizeNotes) {
                    // clang-format off
                        const double gridBeats[] = {
                            4.0, 2.0, 1.0, 0.5, 0.25, 0.125,
                            3.0, 1.5, 0.75, 0.375,
                            4.0/3, 2.0/3, 1.0/3, 1.0/6,
                        };
                    // clang-format on
                    const QuantizeMode modes[] = {QuantizeMode::StartOnly, QuantizeMode::LengthOnly,
                                                  QuantizeMode::StartAndLength};
                    int offset = result - 20;
                    onQuantizeNotes(clipId_, indices, modes[offset % 3], gridBeats[offset / 3]);
                }
            });
        }
        return;
    }

    const auto tool = EditToolState::midiEditor().getTool();
    if (tool == EditTool::Erase) {
        isErasing_ = true;
        eraseNotesAt(e.getPosition());
        return;
    }

    // Alt is the note pencil (Shift is the scroll modifier now).
    if ((e.mods.isAltDown() || tool == EditTool::Pencil) && onNoteAdded) {
        auto insertPos = getNoteInsertPosition(e.getPosition());
        if (insertPos.has_value()) {
            const auto* clip = ClipManager::getInstance().getClip(insertPos->clipId);
            if (clip) {
                auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
                if (trackInfo && trackInfo->frozen)
                    return;
            }

            isDrawingNote_ = true;
            drawingNoteClipId_ = insertPos->clipId;
            drawingNoteStartBeat_ = insertPos->beat;
            drawingNoteEndBeat_ = insertPos->beat + getDefaultNoteLengthBeats();
            drawingNoteNumber_ = insertPos->noteNumber;
            setMouseCursor(CursorManager::getInstance().getNoteDrawCursor());
            // Audition the note being drawn (held until mouseUp). The pitch is
            // fixed for the gesture, so the note-off matches (#1705).
            if (onNotePreview)
                onNotePreview(drawingNoteClipId_, drawingNoteNumber_, defaultNoteVelocity_, true,
                              channels_ != nullptr ? channels_->forNewNotes() : 0);
            repaint();
            return;
        }
    }

    // Store drag start point for potential rubber band selection
    dragSelectStart_ = e.getPosition();
    dragSelectEnd_ = e.getPosition();
    isDragSelecting_ = false;
    // Plain click sets the playhead snapped; Alt disables snap (free
    // position). An Alt+click that doesn't land on a drawable note cell
    // (the pencil branch above returns) still reaches the playhead path.
    isPendingPlayheadClick_ = !e.mods.isShiftDown() && !e.mods.isCommandDown();
    playheadClickNoSnap_ = e.mods.isAltDown();
    playheadClickStart_ = e.getPosition();
}

void PianoRollGridComponent::mouseDrag(const juce::MouseEvent& e) {
    if (isExpressionDragging_) {
        handleExpressionMouseDrag(e);
        return;
    }

    if (pressedMark_ != nullptr) {
        pressedMark_->mouseDrag(e);
        return;
    }

    if (isEditCursorClick_)
        return;

    if (isErasing_) {
        eraseNotesAt(e.getPosition());
        return;
    }

    if (isDrawingNote_) {
        drawingNoteEndBeat_ = clipBeatForDisplayX(drawingNoteClipId_, e.x);
        repaint();
        return;
    }

    const int deltaX = std::abs(e.x - playheadClickStart_.x);
    const int deltaY = std::abs(e.y - playheadClickStart_.y);
    if (juce::jmax(deltaX, deltaY) <= PLAYHEAD_CLICK_DRAG_THRESHOLD)
        return;

    isPendingPlayheadClick_ = false;
    isDragSelecting_ = true;
    dragSelectEnd_ = e.getPosition();
    setMouseCursor(juce::MouseCursor::CrosshairCursor);
    repaint();
}

void PianoRollGridComponent::mouseUp(const juce::MouseEvent& e) {
    if (isExpressionDragging_) {
        handleExpressionMouseUp(e);
        return;
    }

    if (auto pressed = std::exchange(pressedMark_, nullptr); pressed != nullptr) {
        pressed->mouseUp(e);
        return;
    }

    if (isErasing_) {
        commitErase();
        return;
    }

    if (isDrawingNote_) {
        // Release the auditioned draw note (fixed pitch for the gesture, #1705).
        if (onNotePreview)
            onNotePreview(drawingNoteClipId_, drawingNoteNumber_, 0, false,
                          channels_ != nullptr ? channels_->forNewNotes() : 0);

        const ClipId clipId = drawingNoteClipId_;
        MidiNote note;
        note.startBeat = std::min(drawingNoteStartBeat_, drawingNoteEndBeat_);
        note.noteNumber = drawingNoteNumber_;
        note.lengthBeats = juce::jmax(getDefaultNoteLengthBeats(),
                                      std::abs(drawingNoteEndBeat_ - drawingNoteStartBeat_));

        isDrawingNote_ = false;
        drawingNoteClipId_ = INVALID_CLIP_ID;

        if (onNoteAdded && clipId != INVALID_CLIP_ID) {
            ClipOperations::normaliseMidiNote(note);
            if (ClipManager::getInstance().getClip(clipId) != nullptr) {
                rememberAddedNoteLength(note.lengthBeats);
                onNoteAdded(clipId, note.startBeat, note.noteNumber, note.lengthBeats,
                            defaultNoteVelocity_);
            }
        }

        updateEmptyGridCursor(e.mods, e.x);
        repaint();
        return;
    }

    // Don't deselect on right-click release (context menu was shown)
    if (e.mods.isPopupMenu()) {
        return;
    }

    // Grid line click -> set edit cursor position
    if (isEditCursorClick_) {
        isEditCursorClick_ = false;
        double gridBeat = getNearestGridLineBeat(e.x);

        // In relative mode, convert from relative beat to absolute beat
        double absoluteBeat = relativeMode_ ? (gridBeat + clipStartBeats_) : gridBeat;

        if (onEditCursorSet) {
            onEditCursorSet(absoluteBeat);
        }
        return;
    }

    if (isPendingPlayheadClick_ && e.getNumberOfClicks() == 1) {
        const int deltaX = std::abs(e.x - playheadClickStart_.x);
        const int deltaY = std::abs(e.y - playheadClickStart_.y);
        if (juce::jmax(deltaX, deltaY) <= PLAYHEAD_CLICK_DRAG_THRESHOLD) {
            const double beat = absolutePlayheadBeatForDisplayX(playheadClickStart_.x);
            if (onPlayheadPositionBeatsChanged)
                onPlayheadPositionBeatsChanged(beat, !playheadClickNoSnap_);
        }
    }
    isPendingPlayheadClick_ = false;

    if (isDragSelecting_) {
        // Build normalized selection rectangle
        auto selectionRect = juce::Rectangle<int>(dragSelectStart_, dragSelectEnd_);

        bool isAdditive = magda::isAdditiveMarqueeDrag(e.mods);

        // If not additive, deselect all first
        if (!isAdditive) {
            for (auto& nc : noteComponents_) {
                nc->setSelected(false);
            }
            selectedNoteIndex_ = -1;
        }

        // Select notes whose bounds intersect the selection rectangle
        for (auto& nc : noteComponents_) {
            if (nc->getBounds().intersects(selectionRect)) {
                nc->setSelected(true);
            }
        }
        bentMarks_.selectIn(selectionRect);
        rebuildSelectedPitchRows();

        isDragSelecting_ = false;

        // Notify with all selected note indices
        if (onNoteSelectionChanged) {
            std::vector<size_t> selectedIndices;
            for (auto& nc : noteComponents_) {
                if (nc->isSelected()) {
                    selectedIndices.push_back(nc->getNoteIndex());
                }
            }
            onNoteSelectionChanged(clipId_, selectedIndices);
        }

        repaint();
        updateEmptyGridCursor(e.mods, e.x);
    } else {
        // Plain click on empty space — deselect all notes
        if (!e.mods.isCommandDown() && !e.mods.isShiftDown()) {
            for (auto& noteComp : noteComponents_) {
                noteComp->setSelected(false);
            }
            selectedNoteIndex_ = -1;
            rebuildSelectedPitchRows();

            if (onNoteSelectionChanged) {
                onNoteSelectionChanged(clipId_, {});
            }
        }
    }
}

juce::String PianoRollGridComponent::getTooltip() {
    const auto at = getMouseXYRelative();
    if (pendingChord_.active)
        return "Click to set where the chord ends. Right-click to cancel.";
    if (pitchExpressionMode_) {
        if (hitTestExpressionPoint(at))
            return "Drag to move the glide point. Shift-drag to stop between semitones. "
                   "Double-click to delete it. Right-click to clear the glide.";
        if (hitTestExpressionNote(at) || hitTestExpressionSegment(at))
            return "Click to add a glide point. Alt-drag a line to bend it. Right-click to clear "
                   "the glide.";
    }
    switch (EditToolState::midiEditor().getTool()) {
        case EditTool::Pencil:
            return "Pencil: drag to draw a note.";
        case EditTool::Erase:
            return "Erase: drag across notes to delete them.";
        default:
            break;
    }
    if (pitchExpressionMode_)
        return "Pitch glide: click a note to add a glide point. Drag to select notes.";
    return "Double-click to add a note. Alt-drag to draw a note. Drag to select notes. Right-click "
           "for the menu.";
}

void PianoRollGridComponent::mouseMove(const juce::MouseEvent& e) {
    // Track the glide point under the mouse for the pitch value label
    if (pitchExpressionMode_) {
        auto hit = hitTestExpressionPoint(e.getPosition());
        if (hit != hoveredExpressionPoint_) {
            hoveredExpressionPoint_ = hit;
            repaint();
        }
        updateExpressionCursor(e.mods, e.getEventRelativeTo(this).getPosition());
    } else if (hoveredExpressionPoint_) {
        hoveredExpressionPoint_.reset();
        repaint();
    }

    // Update pending chord preview end position
    if (pendingChord_.active) {
        auto localPos = e.getEventRelativeTo(this).getPosition();
        double beat = pixelToBeat(localPos.x);
        if (snapEnabled_)
            beat = snapBeatToGrid(beat);
        if (beat > pendingChord_.startBeat)
            pendingChord_.previewEndBeat = beat;
        else
            pendingChord_.previewEndBeat = pendingChord_.startBeat + gridResolutionBeats_;
        repaint();
        return;
    }

    // Get mouse position relative to this component (important for child-forwarded events)
    auto localPos = e.getEventRelativeTo(this).getPosition();

    updateEmptyGridCursor(e.mods, localPos.x);

    // Check proximity to phase marker for hover display
    bool wasNear = nearPhaseMarker_;
    nearPhaseMarker_ = false;

    if (clipIds_.size() <= 1 && clipId_ != INVALID_CLIP_ID) {
        const auto* clip = ClipManager::getInstance().getClip(clipId_);
        const double markerBeat = clip != nullptr ? phaseMarkerBeat(*clip) : 0.0;
        int phaseX = beatToPixel(relativeMode_ ? markerBeat : clipStartBeats_ + markerBeat);
        nearPhaseMarker_ = isNearPhaseMarker(localPos.x, phaseX, clip);
    }

    if (nearPhaseMarker_ != wasNear) {
        repaint();
    }
}

void PianoRollGridComponent::mouseExit(const juce::MouseEvent& e) {
    if (!e.mods.isAltDown())
        EditToolState::midiEditor().setAltHeld(false);
    setMouseCursor(juce::MouseCursor::NormalCursor);
    isPendingPlayheadClick_ = false;
    if (nearPhaseMarker_) {
        nearPhaseMarker_ = false;
        repaint();
    }
    if (hoveredExpressionPoint_) {
        hoveredExpressionPoint_.reset();
        repaint();
    }
}

void PianoRollGridComponent::mouseDoubleClick(const juce::MouseEvent& e) {
    if (pitchExpressionMode_) {
        handleExpressionDoubleClick(e);
        return;  // never create notes while editing glides
    }

    // Block note creation on frozen tracks
    if (clipId_ != INVALID_CLIP_ID) {
        auto* clip = ClipManager::getInstance().getClip(clipId_);
        if (clip) {
            auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
            if (trackInfo && trackInfo->frozen)
                return;
        }
    }

    if (const auto* mark = bentMarks_.markAt(e.getPosition())) {
        mark->note->mouseDoubleClick(e);
        return;
    }

    auto insertPos = getNoteInsertPosition(e.getPosition());
    if (onNoteAdded && insertPos.has_value()) {
        MidiNote previewNote;
        previewNote.startBeat = insertPos->beat;
        previewNote.noteNumber = insertPos->noteNumber;
        previewNote.lengthBeats = getDefaultNoteLengthBeats();

        ClipOperations::normaliseMidiNote(previewNote);

        rememberAddedNoteLength(previewNote.lengthBeats);
        onNoteAdded(insertPos->clipId, previewNote.startBeat, previewNote.noteNumber,
                    previewNote.lengthBeats, defaultNoteVelocity_);

        // Instant add has no press-to-release gesture, so audition the note as a
        // self-terminating one-shot (#1705).
        if (onNoteAuditionOnce)
            onNoteAuditionOnce(insertPos->clipId, previewNote.noteNumber, defaultNoteVelocity_,
                               previewNote.lengthBeats);
    }
}

std::vector<size_t> PianoRollGridComponent::selectedNoteIndicesForClip(ClipId clipId) const {
    std::vector<size_t> indices;
    for (const auto& nc : noteComponents_)
        if (nc->getSourceClipId() == clipId && nc->isSelected())
            indices.push_back(nc->getNoteIndex());
    return indices;
}

void PianoRollGridComponent::adjustVelocityForNote(ClipId clipId, size_t noteIndex,
                                                   int velocityDelta) {
    // A note that is part of the current selection scales the whole selection;
    // an unselected note is edited on its own without disturbing the selection.
    std::vector<size_t> targets = selectedNoteIndicesForClip(clipId);
    if (!std::ranges::contains(targets, noteIndex))
        targets = {noteIndex};
    adjustMidiNoteVelocities(clipId, targets, velocityDelta);
    flashVelocityReadout(clipId, noteIndex);
}

void PianoRollGridComponent::adjustVelocityForSelection(int velocityDelta) {
    if (clipId_ == INVALID_CLIP_ID)
        return;
    const auto targets = selectedNoteIndicesForClip(clipId_);
    adjustMidiNoteVelocities(clipId_, targets, velocityDelta);
    if (!targets.empty())
        flashVelocityReadout(clipId_, targets.front());
}

void PianoRollGridComponent::flashVelocityReadout(ClipId clipId, size_t noteIndex) {
    if (!velocityReadout_)
        return;
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip || noteIndex >= clip->midiNotes.size())
        return;
    velocityReadout_->flash(clip->midiNotes[noteIndex].velocity, getMouseXYRelative());
}

void PianoRollGridComponent::mouseWheelMove(const juce::MouseEvent& e,
                                            const juce::MouseWheelDetails& wheel) {
    // Shift + wheel over the empty grid edits the selected notes' velocity (#1706)
    // and is consumed so the view does not scroll. With nothing selected it falls
    // through to the normal Shift = horizontal scroll gesture. (Over a note the
    // NoteComponent claims the gesture before it reaches here.)
    if (isVelocityWheelGesture(e.mods) && !selectedNoteIndicesForClip(clipId_).empty()) {
        float dy = wheel.deltaY;
        if (wheel.isReversed)
            dy = -dy;
        if (dy != 0.0f)
            adjustVelocityForSelection((dy > 0.0f ? 1 : -1) * kVelocityWheelStep);
        return;
    }

    // Alt+wheel = vertical (lane height) zoom, resolved via GestureRouter so the
    // binding is configurable (#1350). The view's callback keeps its own zoom
    // magnitude math, so the gesture only selects the action. A plain wheel
    // falls through to the enclosing viewport for content scroll.
    const auto gesture = GestureRouter::getInstance().resolve(GestureContext::PianoRoll, wheel,
                                                              e.mods, e.getPosition());
    if (gesture.type == GestureActionType::ZoomVertical && onVerticalZoomRequested) {
        onVerticalZoomRequested(e.y, gesture.magnitude);
        return;
    }

    juce::Component::mouseWheelMove(e, wheel);
}

juce::ApplicationCommandTarget* PianoRollGridComponent::getNextCommandTarget() {
    // Fall through to the global target (MainComponent) for everything this
    // view does not claim.
    return findParentComponentOfClass<juce::ApplicationCommandTarget>();
}

void PianoRollGridComponent::getAllCommands(juce::Array<juce::CommandID>& commands) {
    // Context commands this view claims when focused. selectAll means "select
    // all notes in the edited clip" here, vs "select all clips" globally (#25).
    commands.add(CommandIDs::selectAll);
    // Mutes selected notes; with none selected it falls through to the clip toggle.
    commands.add(CommandIDs::toggleClipEnabled);
}

void PianoRollGridComponent::getCommandInfo(juce::CommandID commandID,
                                            juce::ApplicationCommandInfo& result) {
    if (commandID == CommandIDs::selectAll) {
        result.setInfo("Select All Notes", "Select every note in the edited clip", "Piano Roll", 0);
        result.setActive(clipId_ != INVALID_CLIP_ID);
    } else if (commandID == CommandIDs::toggleClipEnabled) {
        result.setInfo("Mute Notes", "Mute or unmute the selected notes", "Piano Roll", 0);
        result.setActive(!selectedNotesByClip().empty());
    }
}

bool PianoRollGridComponent::perform(const InvocationInfo& info) {
    if (info.commandID == CommandIDs::toggleClipEnabled) {
        toggleSelectedNotesMuted();
        return true;
    }
    if (info.commandID != CommandIDs::selectAll)
        return false;

    if (clipId_ == INVALID_CLIP_ID)
        return false;

    std::vector<size_t> allIndices;
    for (auto& nc : noteComponents_) {
        if (nc->getSourceClipId() == clipId_) {
            nc->setSelected(true);
            allIndices.push_back(nc->getNoteIndex());
        }
    }
    rebuildSelectedPitchRows();

    if (onNoteSelectionChanged) {
        onNoteSelectionChanged(clipId_, allIndices);
    }
    repaint();
    return true;
}

std::map<ClipId, std::vector<size_t>> PianoRollGridComponent::selectedNotesByClip() const {
    std::map<ClipId, std::vector<size_t>> byClip;
    for (const auto& nc : noteComponents_)
        if (nc->isSelected())
            byClip[nc->getSourceClipId()].push_back(nc->getNoteIndex());
    return byClip;
}

bool PianoRollGridComponent::selectedNotesAllMuted() const {
    const auto byClip = selectedNotesByClip();
    return !byClip.empty() && std::ranges::all_of(byClip, [](const auto& entry) {
        const auto* clip = ClipManager::getInstance().getClip(entry.first);
        return clip != nullptr && allMidiNotesMuted(clip->midiEventState(), entry.second);
    });
}

void PianoRollGridComponent::toggleSelectedNotesMuted() {
    const auto byClip = selectedNotesByClip();
    if (byClip.empty())
        return;
    const bool mute = !selectedNotesAllMuted();
    CompoundOperationScope scope(mute ? "Mute Notes" : "Unmute Notes");
    for (const auto& [clipId, indices] : byClip)
        setMidiNotesMutedWithUndo(clipId, indices, mute);
}

bool PianoRollGridComponent::keyStateChanged(bool /*isKeyDown*/) {
    EditToolState::midiEditor().handleKeyStateChanged();
    return false;
}

bool PianoRollGridComponent::keyPressed(const juce::KeyPress& key) {
    if (EditToolState::midiEditor().handleKeyPressed(key))
        return true;

    // Handle pending chord confirmation/cancellation
    if (pendingChord_.active) {
        if (key.getKeyCode() == juce::KeyPress::returnKey) {
            confirmPendingChord(pendingChord_.previewEndBeat);
            return true;
        }
        if (key.getKeyCode() == juce::KeyPress::escapeKey) {
            cancelPendingChord();
            return true;
        }
    }

    // Cmd+A (select all notes) is now the selectAll command, handled in
    // perform() so it resolves to this view only when focused (#25).

    // Cmd+D: Duplicate selected notes (consume key to prevent clip duplication)
    if (key.getModifiers().isCommandDown() && key.getKeyCode() == 'D') {
        if (clipId_ == INVALID_CLIP_ID)
            return true;

        std::vector<size_t> selectedIndices;
        for (const auto& nc : noteComponents_) {
            if (nc->isSelected() && nc->getSourceClipId() == clipId_) {
                selectedIndices.push_back(nc->getNoteIndex());
            }
        }

        if (!selectedIndices.empty() && onDuplicateNotes) {
            onDuplicateNotes(clipId_, selectedIndices);
        }
        return true;
    }

    // M2: Delete/Backspace — Delete all selected notes
    if (key.getKeyCode() == juce::KeyPress::deleteKey ||
        key.getKeyCode() == juce::KeyPress::backspaceKey) {
        if (clipId_ == INVALID_CLIP_ID)
            return false;

        std::vector<size_t> selectedIndices;
        for (const auto& nc : noteComponents_) {
            if (nc->isSelected() && nc->getSourceClipId() == clipId_) {
                selectedIndices.push_back(nc->getNoteIndex());
            }
        }

        if (!selectedIndices.empty() && onDeleteNotes) {
            onDeleteNotes(clipId_, selectedIndices);
        }
        return !selectedIndices.empty();
    }

    // Arrow up/down: move selected notes by semitone (or octave with Shift)
    // Alt+arrows reserved for viewport scrolling
    if (!key.getModifiers().isAltDown() && (key.getKeyCode() == juce::KeyPress::upKey ||
                                            key.getKeyCode() == juce::KeyPress::downKey)) {
        const auto& noteSel = SelectionManager::getInstance().getNoteSelection();
        if (!noteSel.isValid())
            return false;

        int delta = (key.getKeyCode() == juce::KeyPress::upKey) ? 1 : -1;
        if (key.getModifiers().isShiftDown())
            delta *= 12;

        const auto* clip = ClipManager::getInstance().getClip(noteSel.clipId);
        if (!clip || !clip->isMidi())
            return false;

        // Check all notes stay within valid range
        for (size_t idx : noteSel.noteIndices) {
            if (idx >= clip->midiNotes.size())
                return false;
            int newNote = clip->midiNotes[idx].noteNumber + delta;
            if (newNote < MIN_NOTE || newNote > MAX_NOTE)
                return true;  // Consume but don't move
        }

        // B3 fix: batch all pitch moves into a single command
        std::vector<MoveMultipleMidiNotesCommand::NoteMove> moves;
        for (size_t idx : noteSel.noteIndices) {
            const auto& note = clip->midiNotes[idx];
            moves.push_back({idx, note.startBeat, note.noteNumber + delta});
        }

        if (moves.size() > 1 && onMultipleNotesMoved) {
            onMultipleNotesMoved(noteSel.clipId, std::move(moves));
        } else if (moves.size() == 1 && onNoteMoved) {
            onNoteMoved(noteSel.clipId, moves[0].noteIndex, moves[0].newStartBeat,
                        moves[0].newNoteNumber);
        }
        return true;
    }

    // M6: Left/Right arrow — nudge selected notes by one grid step
    if (!key.getModifiers().isAltDown() && (key.getKeyCode() == juce::KeyPress::leftKey ||
                                            key.getKeyCode() == juce::KeyPress::rightKey)) {
        const auto& noteSel = SelectionManager::getInstance().getNoteSelection();
        if (!noteSel.isValid())
            return false;

        const auto* clip = ClipManager::getInstance().getClip(noteSel.clipId);
        if (!clip || !clip->isMidi())
            return false;

        double nudge = gridResolutionBeats_;
        if (key.getKeyCode() == juce::KeyPress::leftKey)
            nudge = -nudge;

        // Check all notes stay at >= 0
        for (size_t idx : noteSel.noteIndices) {
            if (idx >= clip->midiNotes.size())
                return false;
            if (clip->midiNotes[idx].startBeat + nudge < 0.0)
                return true;  // Consume but don't move
        }

        std::vector<MoveMultipleMidiNotesCommand::NoteMove> moves;
        for (size_t idx : noteSel.noteIndices) {
            const auto& note = clip->midiNotes[idx];
            moves.push_back({idx, note.startBeat + nudge, note.noteNumber});
        }

        if (moves.size() > 1 && onMultipleNotesMoved) {
            onMultipleNotesMoved(noteSel.clipId, std::move(moves));
        } else if (moves.size() == 1 && onNoteMoved) {
            onNoteMoved(noteSel.clipId, moves[0].noteIndex, moves[0].newStartBeat,
                        moves[0].newNoteNumber);
        }
        return true;
    }

    // Let other key presses bubble up to the command manager
    return false;
}

void PianoRollGridComponent::setClip(ClipId clipId) {
    if (clipId_ != clipId) {
        clipId_ = clipId;
        selectedClipIds_ = {clipId};
        clipIds_ = {clipId};

        // Get track ID from clip
        const auto* clip = ClipManager::getInstance().getClip(clipId);
        trackId_ = clip ? clip->trackId : INVALID_TRACK_ID;
        if (channels_ != nullptr)
            channels_->setTrack(trackId_);

        refreshNotes();
    }
}

void PianoRollGridComponent::setClips(TrackId trackId, const std::vector<ClipId>& selectedClipIds,
                                      const std::vector<ClipId>& allClipIds) {
    bool needsRefresh =
        (trackId_ != trackId || selectedClipIds_ != selectedClipIds || clipIds_ != allClipIds);

    trackId_ = trackId;
    selectedClipIds_ = selectedClipIds;  // Clips selected for editing
    clipId_ = selectedClipIds.empty() ? INVALID_CLIP_ID : selectedClipIds[0];  // Primary selection
    clipIds_ = allClipIds;  // All clips to display
    if (channels_ != nullptr)
        channels_->setTrack(trackId_);

    if (needsRefresh) {
        refreshNotes();
    }
}

void PianoRollGridComponent::setPixelsPerBeat(double ppb) {
    if (pixelsPerBeat_ != ppb) {
        pixelsPerBeat_ = ppb;
        updateNoteComponentBounds();
        repaint();
    }
}

void PianoRollGridComponent::setNoteHeight(int height) {
    if (noteHeight_ != height) {
        noteHeight_ = height;
        updateNoteComponentBounds();
        repaint();
    }
}

void PianoRollGridComponent::setGridResolutionBeats(double beats) {
    if (gridResolutionBeats_ != beats) {
        gridResolutionBeats_ = beats;
        repaint();
    }
}

double PianoRollGridComponent::getDefaultNoteLengthBeats() const {
    if (rememberLastNoteLength_ && lastAddedNoteLengthBeats_ > 0.0)
        return lastAddedNoteLengthBeats_;
    if (defaultNoteLengthBeats_ > 0.0)
        return defaultNoteLengthBeats_;
    return juce::jmax(1.0 / 16.0, gridResolutionBeats_);
}

void PianoRollGridComponent::rememberAddedNoteLength(double lengthBeats) {
    if (lengthBeats > 0.0)
        lastAddedNoteLengthBeats_ = lengthBeats;
}

void PianoRollGridComponent::addDefaultNoteMenuItems(juce::PopupMenu& menu) const {
    juce::PopupMenu lengthMenu;
    lengthMenu.addItem(100, "Current Grid", true,
                       !rememberLastNoteLength_ && defaultNoteLengthBeats_ <= 0.0);
    lengthMenu.addItem(108, "Remember Note Lengths", true, rememberLastNoteLength_);
    lengthMenu.addSeparator();

    struct LengthOption {
        int id;
        const char* name;
        double beats;
    };
    const LengthOption lengths[] = {
        {101, "1/1", 4.0},   {102, "1/2", 2.0},    {103, "1/4", 1.0},       {104, "1/8", 0.5},
        {105, "1/16", 0.25}, {106, "1/32", 0.125}, {107, "1/8T", 1.0 / 3.0}};
    for (const auto& option : lengths)
        lengthMenu.addItem(option.id, option.name, true,
                           !rememberLastNoteLength_ &&
                               std::abs(defaultNoteLengthBeats_ - option.beats) < 0.000001);
    menu.addSubMenu("Default Length", lengthMenu);

    juce::PopupMenu velocityMenu;
    const int velocities[] = {127, 120, 100, 96, 80, 64, 48, 32, 16};
    for (int velocity : velocities)
        velocityMenu.addItem(200 + velocity, juce::String(velocity), true,
                             defaultNoteVelocity_ == velocity);
    menu.addSubMenu("Default Velocity", velocityMenu);
}

void PianoRollGridComponent::addArticulationMenu(juce::PopupMenu& menu, ClipId clipId) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    const auto* track =
        clip != nullptr ? TrackManager::getInstance().getTrack(clip->trackId) : nullptr;
    if (track == nullptr)
        return;
    const auto choices = articulations::choicesFor(*track);
    if (choices.empty())
        return;

    std::map<ClipId, std::vector<EventId>> selected;
    juce::StringArray names;
    for (const auto& component : noteComponents_) {
        const auto* source = ClipManager::getInstance().getClip(component->getSourceClipId());
        if (!component->isSelected() || source == nullptr ||
            component->getNoteIndex() >= source->midiNotes.size())
            continue;
        const auto& note = source->midiNotes[component->getNoteIndex()];
        selected[source->id].push_back(note.id);
        names.addIfNotAlreadyThere(articulations::ofNote(note));
    }

    const auto choose = [selected](const juce::String& name) {
        return [selected, name] {
            CompoundOperationScope scope("Set Note Articulation");
            for (const auto& [id, notes] : selected)
                articulations::setNotes(id, notes, name);
        };
    };
    const auto isTicked = [&names](const juce::String& name) {
        return names.size() == 1 && names[0] == name;
    };
    juce::PopupMenu submenu;
    submenu.addItem("Follow the Lane", true, isTicked({}), choose({}));
    submenu.addSeparator();
    for (const auto& choice : choices) {
        juce::PopupMenu::Item item(choice.name);
        item.shortcutKeyDescription = choice.detail;
        item.isTicked = isTicked(choice.name);
        item.action = choose(choice.name);
        submenu.addItem(std::move(item));
    }
    menu.addSubMenu("Articulation", submenu, !selected.empty() && !track->frozen);
}

void PianoRollGridComponent::addChannelMenus(juce::PopupMenu& menu) {
    if (channels_ == nullptr || !channels_->any())
        return;
    const auto selected = selectedNotesByClip();
    const auto* track = TrackManager::getInstance().getTrack(trackId_);
    const bool enabled = !selected.empty() && track != nullptr && !track->frozen;

    std::set<int> used;
    for (const auto& [id, indices] : selected)
        if (const auto* clip = ClipManager::getInstance().getClip(id))
            for (const auto index : indices)
                if (index < clip->midiNotes.size())
                    used.insert(channels_->rowOf(clip->midiNotes[index]));

    juce::PopupMenu moveMenu;
    juce::PopupMenu copyMenu;
    for (const auto& channel : channels_->channels()) {
        const bool holdsAll = used.size() == 1 && used.contains(channel.number);
        moveMenu.addItem(channel.name, !holdsAll, holdsAll, [selected, number = channel.number] {
            CompoundOperationScope scope("Move Notes to Channel");
            for (const auto& [id, indices] : selected)
                setMidiNotesRackChannelWithUndo(id, indices, number);
        });
        copyMenu.addItem(channel.name, !holdsAll, false, [selected, number = channel.number] {
            CompoundOperationScope scope("Copy Notes to Channel");
            for (const auto& [id, indices] : selected)
                copyMidiNotesToRackChannelWithUndo(id, indices, number);
        });
    }
    menu.addSubMenu("Move to Channel", moveMenu, enabled);
    menu.addSubMenu("Copy to Channel", copyMenu, enabled);
}

bool PianoRollGridComponent::handleDefaultNoteMenuResult(int result) {
    if (result == 100) {
        defaultNoteLengthBeats_ = 0.0;
        rememberLastNoteLength_ = false;
        return true;
    }

    if (result == 108) {
        rememberLastNoteLength_ = !rememberLastNoteLength_;
        return true;
    }

    struct LengthOption {
        int id;
        double beats;
    };
    const LengthOption lengths[] = {{101, 4.0},  {102, 2.0},   {103, 1.0},      {104, 0.5},
                                    {105, 0.25}, {106, 0.125}, {107, 1.0 / 3.0}};
    for (const auto& option : lengths) {
        if (result == option.id) {
            defaultNoteLengthBeats_ = option.beats;
            rememberLastNoteLength_ = false;
            return true;
        }
    }

    if (result >= 201 && result <= 327) {
        defaultNoteVelocity_ = juce::jlimit(1, 127, result - 200);
        return true;
    }

    return false;
}

void PianoRollGridComponent::setSnapEnabled(bool enabled) {
    snapEnabled_ = enabled;
}

void PianoRollGridComponent::setTimeSignature(int numerator, int denominator) {
    if (timeSignatureNumerator_ != numerator || timeSignatureDenominator_ != denominator) {
        timeSignatureNumerator_ = numerator;
        timeSignatureDenominator_ = denominator;
        updateNoteComponentBounds();  // a bend's cycle is counted in bars
        repaint();
    }
}

int PianoRollGridComponent::beatToPixel(double beat) const {
    // std::round to match TimeRuler::timeToPixel — truncation here causes
    // sub-pixel drift between the loop vertical line drawn by the grid and
    // the loop flag drawn by the ruler above it.
    return static_cast<int>(std::round(beat * pixelsPerBeat_)) + leftPadding_;
}

double PianoRollGridComponent::pixelToBeat(int x) const {
    return (x - leftPadding_) / pixelsPerBeat_;
}

void PianoRollGridComponent::setLeftPadding(int padding) {
    if (leftPadding_ != padding) {
        leftPadding_ = padding;
        updateNoteComponentBounds();
        repaint();
    }
}

void PianoRollGridComponent::setClipStartBeats(double startBeats) {
    if (clipStartBeats_ != startBeats) {
        clipStartBeats_ = startBeats;
        // In absolute mode, note positions depend on clipStartBeats_
        // so we need to update their bounds (e.g. during clip drag preview)
        if (!relativeMode_) {
            updateNoteComponentBounds();
        }
        repaint();
    }
}

void PianoRollGridComponent::setClipLengthBeats(double lengthBeats) {
    if (clipLengthBeats_ != lengthBeats) {
        clipLengthBeats_ = lengthBeats;
        repaint();
    }
}

void PianoRollGridComponent::setRelativeMode(bool relative) {
    if (relativeMode_ != relative) {
        relativeMode_ = relative;
        updateNoteComponentBounds();
        repaint();
    }
}

void PianoRollGridComponent::setTimelineLengthBeats(double lengthBeats) {
    if (timelineLengthBeats_ != lengthBeats) {
        timelineLengthBeats_ = lengthBeats;
        repaint();
    }
}

void PianoRollGridComponent::setFoldMap(const PitchFoldMap* map) {
    if (foldMap_ == map)
        return;
    foldMap_ = map;
    updateNoteComponentBounds();
    repaint();
}

int PianoRollGridComponent::foldRowCount() const {
    return foldMap_ ? foldMap_->rowCount() : NOTE_COUNT;
}

int PianoRollGridComponent::noteForRow(int row) const {
    return foldMap_ ? foldMap_->noteForRow(row) : (MAX_NOTE - row);
}

int PianoRollGridComponent::noteNumberToY(int noteNumber) const {
    const int row = foldMap_ ? foldMap_->rowForNote(noteNumber) : (MAX_NOTE - noteNumber);
    return row * noteHeight_;
}

int PianoRollGridComponent::yToNoteNumber(int y) const {
    int row = juce::jlimit(0, foldRowCount() - 1, y / noteHeight_);
    return juce::jlimit(MIN_NOTE, MAX_NOTE, noteForRow(row));
}

int PianoRollGridComponent::noteNumberByRowDelta(int startNote, int rowsUp) const {
    // Rows increase downward, pitch increases upward — moving `rowsUp` rows up
    // means decreasing the row index by that many.
    if (!foldMap_)
        return juce::jlimit(MIN_NOTE, MAX_NOTE, startNote + rowsUp);
    const int targetRow = foldMap_->rowForNote(startNote) - rowsUp;
    return juce::jlimit(MIN_NOTE, MAX_NOTE, noteForRow(targetRow));
}

void PianoRollGridComponent::updateNotePosition(NoteComponent* note, double beat, int noteNumber,
                                                double length) {
    if (!note)
        return;

    // Notes sit at their content beat less the visible start, from the clip start in absolute
    // mode.
    ClipId clipId = note->getSourceClipId();
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip) {
        MidiNote previewNote;
        previewNote.startBeat = beat;
        previewNote.noteNumber = noteNumber;
        previewNote.lengthBeats = length;
        ClipOperations::normaliseMidiNote(previewNote);
        beat = previewNote.startBeat;
        noteNumber = previewNote.noteNumber;
        length = previewNote.lengthBeats;
        note->setVisible(true);
    }

    double displayBeat = NAN;
    const double visibleStart = clip ? ClipOperations::getMidiVisibleRange(*clip).startBeat : 0.0;
    if (relativeMode_) {
        if (clipIds_.size() > 1 && clip) {
            double tempo = 120.0;
            if (auto* controller = TimelineController::getCurrent()) {
                tempo = controller->getState().tempo.bpm;
            }
            double clipOffsetBeats = timelineStartBeats(*clip, tempo) - clipStartBeats_;
            displayBeat = clipOffsetBeats + beat - visibleStart;
        } else {
            displayBeat = beat - visibleStart;
        }
    } else {
        if (clip) {
            double tempo = 120.0;
            if (auto* controller = TimelineController::getCurrent()) {
                tempo = controller->getState().tempo.bpm;
            }
            double clipStartBeats = timelineStartBeats(*clip, tempo);
            displayBeat = clipStartBeats + beat - visibleStart;
        } else {
            displayBeat = clipStartBeats_ + beat;
        }
    }

    int y = noteNumberToY(noteNumber);
    int width = juce::jmax(8, static_cast<int>(length * pixelsPerBeat_));
    int height = noteHeight_ - 2;  // Small gap between notes
    const auto boundsAt = [&](double playedBeat) {
        return juce::Rectangle<int>(beatToPixel(displayBeat + playedBeat - beat), y + 1, width,
                                    height);
    };

    const auto strikes = strikesFor(clip, beat);
    const double first = strikes.empty() ? beat : strikes.front();
    note->setPlayedOffset(first - beat);
    note->setBounds(boundsAt(first));
    std::vector<juce::Rectangle<int>> further;
    for (size_t i = 1; i < strikes.size(); ++i)
        further.push_back(boundsAt(strikes[i]));
    bentMarks_.place(*note, boundsAt(beat), further);
    repaint();
    note->updatePreviewPitch(noteNumber);
    rebuildSelectedPitchRows();
}

void PianoRollGridComponent::showNoteAt(ClipId clipId, size_t noteIndex, double beat,
                                        double length) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || noteIndex >= clip->midiNotes.size())
        return;
    const auto it = std::ranges::find_if(noteComponents_, [&](const auto& nc) {
        return nc->getSourceClipId() == clipId && nc->getNoteIndex() == noteIndex;
    });
    if (it != noteComponents_.end())
        updateNotePosition(it->get(), beat, clip->midiNotes[noteIndex].noteNumber, length);
}

void PianoRollGridComponent::setCopyDragPreview(double beat, int noteNumber, double length,
                                                juce::Colour colour, bool active,
                                                size_t sourceNoteIndex) {
    copyDragGhosts_.clear();
    if (!active) {
        repaint();
        return;
    }

    // Find the source note to compute the delta
    const auto* srcClip = ClipManager::getInstance().getClip(clipId_);
    if (!srcClip || sourceNoteIndex >= srcClip->midiNotes.size()) {
        copyDragGhosts_.push_back({beat, noteNumber, length, colour});
        repaint();
        return;
    }

    const auto& sourceNote = srcClip->midiNotes[sourceNoteIndex];
    double beatDelta = beat - sourceNote.startBeat;
    int noteDelta = noteNumber - sourceNote.noteNumber;

    auto toDisplayBeat = [this, srcClip](double clipBeat) {
        const double visibleStart = ClipOperations::getMidiVisibleRange(*srcClip).startBeat;
        if (relativeMode_) {
            if (clipIds_.size() > 1)
                return srcClip->placement.startBeat - clipStartBeats_ + clipBeat - visibleStart;
            return clipBeat - visibleStart;
        }
        return srcClip->placement.startBeat + clipBeat - visibleStart;
    };

    auto addGhost = [&](double clipBeat, int ghostNote, double ghostLength) {
        MidiNote previewNote;
        previewNote.startBeat = clipBeat;
        previewNote.noteNumber = ghostNote;
        previewNote.lengthBeats = ghostLength;
        ClipOperations::normaliseMidiNote(previewNote);
        for (const double strike : strikesFor(srcClip, previewNote.startBeat))
            copyDragGhosts_.push_back(
                {toDisplayBeat(strike), previewNote.noteNumber, previewNote.lengthBeats, colour});
    };

    // Ghost for the dragged note
    addGhost(beat, noteNumber, length);

    // Ghosts for other selected notes
    for (auto& nc : noteComponents_) {
        if (nc->getNoteIndex() == sourceNoteIndex)
            continue;
        if (!nc->isSelected())
            continue;

        size_t idx = nc->getNoteIndex();
        if (idx >= srcClip->midiNotes.size())
            continue;

        const auto& otherNote = srcClip->midiNotes[idx];
        double ghostBeat = juce::jmax(0.0, otherNote.startBeat + beatDelta);
        int ghostNote = juce::jlimit(MIN_NOTE, MAX_NOTE, otherNote.noteNumber + noteDelta);
        addGhost(ghostBeat, ghostNote, otherNote.lengthBeats);
    }

    repaint();
}

void PianoRollGridComponent::updateSelectedNotePositions(NoteComponent* draggedNote,
                                                         double beatDelta, int noteDelta) {
    if (!draggedNote)
        return;

    ClipId dragClipId = draggedNote->getSourceClipId();
    const auto* clip = ClipManager::getInstance().getClip(dragClipId);
    if (!clip)
        return;

    for (auto& nc : noteComponents_) {
        if (nc.get() == draggedNote)
            continue;
        if (nc->getSourceClipId() != dragClipId)
            continue;
        if (!nc->isSelected())
            continue;

        size_t idx = nc->getNoteIndex();
        if (idx >= clip->midiNotes.size())
            continue;

        const auto& note = clip->midiNotes[idx];
        double newBeat = juce::jmax(0.0, note.startBeat + beatDelta);
        int newNote = juce::jlimit(0, 127, note.noteNumber + noteDelta);
        updateNotePosition(nc.get(), newBeat, newNote, note.lengthBeats);
    }
    rebuildSelectedPitchRows();
}

void PianoRollGridComponent::updateSelectedNoteLengths(NoteComponent* draggedNote,
                                                       double lengthDelta) {
    if (!draggedNote)
        return;

    ClipId dragClipId = draggedNote->getSourceClipId();
    const auto* clip = ClipManager::getInstance().getClip(dragClipId);
    if (!clip)
        return;

    for (auto& nc : noteComponents_) {
        if (nc.get() == draggedNote)
            continue;
        if (nc->getSourceClipId() != dragClipId)
            continue;
        if (!nc->isSelected())
            continue;

        size_t idx = nc->getNoteIndex();
        if (idx >= clip->midiNotes.size())
            continue;

        const auto& note = clip->midiNotes[idx];
        const auto resized = resizedMidiNote(note, lengthDelta, false);
        updateNotePosition(nc.get(), resized.startBeat, note.noteNumber, resized.lengthBeats);
    }
    rebuildSelectedPitchRows();
}

void PianoRollGridComponent::updateSelectedNoteLeftResize(NoteComponent* draggedNote,
                                                          double lengthDelta) {
    if (!draggedNote)
        return;

    ClipId dragClipId = draggedNote->getSourceClipId();
    const auto* clip = ClipManager::getInstance().getClip(dragClipId);
    if (!clip)
        return;

    for (auto& nc : noteComponents_) {
        if (nc.get() == draggedNote)
            continue;
        if (nc->getSourceClipId() != dragClipId)
            continue;
        if (!nc->isSelected())
            continue;

        size_t idx = nc->getNoteIndex();
        if (idx >= clip->midiNotes.size())
            continue;

        const auto& note = clip->midiNotes[idx];
        const auto resized = resizedMidiNote(note, lengthDelta, true);
        updateNotePosition(nc.get(), resized.startBeat, note.noteNumber, resized.lengthBeats);
    }
    rebuildSelectedPitchRows();
}

void PianoRollGridComponent::selectNoteAfterRefresh(ClipId clipId, int noteIndex) {
    pendingSelectClipId_ = clipId;
    pendingSelectNoteIndex_ = noteIndex;
}

void PianoRollGridComponent::syncSelectionFromManager() {
    const auto& noteSel = SelectionManager::getInstance().getNoteSelection();
    for (auto& nc : noteComponents_) {
        bool shouldSelect = false;
        if (noteSel.isValid() && nc->getSourceClipId() == noteSel.clipId) {
            size_t idx = nc->getNoteIndex();
            for (size_t selIdx : noteSel.noteIndices) {
                if (idx == selIdx) {
                    shouldSelect = true;
                    break;
                }
            }
        }
        nc->setSelected(shouldSelect);
    }
    rebuildSelectedPitchRows();
    repaint();
}

void PianoRollGridComponent::refreshNotes() {
    // Pending single-note selection (e.g. after add)
    int selectNoteIndex = pendingSelectNoteIndex_ >= 0 ? pendingSelectNoteIndex_ : -1;
    ClipId selectClipId = pendingSelectClipId_ != INVALID_CLIP_ID ? pendingSelectClipId_ : clipId_;

    // Clear pending single-note
    pendingSelectClipId_ = INVALID_CLIP_ID;
    pendingSelectNoteIndex_ = -1;

    // Take pending copy positions
    auto pendingPositions = std::move(pendingSelectPositions_);
    pendingSelectPositions_.clear();

    // Preserve multi-selection by index (when no pending overrides)
    // Prefer SelectionManager as source of truth (handles duplicate, paste, etc.)
    struct SavedSel {
        ClipId clipId;
        size_t index;
    };
    std::vector<SavedSel> savedSelection;
    if (selectNoteIndex < 0 && pendingPositions.empty()) {
        const auto& noteSel = SelectionManager::getInstance().getNoteSelection();
        if (noteSel.isValid() && !noteSel.noteIndices.empty()) {
            for (size_t idx : noteSel.noteIndices)
                savedSelection.push_back({noteSel.clipId, idx});
        } else {
            for (const auto& nc : noteComponents_) {
                if (nc->isSelected())
                    savedSelection.push_back({nc->getSourceClipId(), nc->getNoteIndex()});
            }
        }
    }

    clearNoteComponents();

    if (clipId_ == INVALID_CLIP_ID) {
        repaint();
        return;
    }

    createNoteComponents();
    updateNoteComponentBounds();

    // Apply selection
    if (!pendingPositions.empty()) {
        // Select notes matching copy destinations by position
        auto& clipManager = ClipManager::getInstance();
        for (auto& noteComp : noteComponents_) {
            ClipId ncClipId = noteComp->getSourceClipId();
            size_t idx = noteComp->getNoteIndex();
            const auto* clip = clipManager.getClip(ncClipId);
            if (!clip || idx >= clip->midiNotes.size())
                continue;
            const auto& note = clip->midiNotes[idx];
            for (const auto& pos : pendingPositions) {
                if (pos.clipId == ncClipId && std::abs(note.startBeat - pos.beat) < 0.001 &&
                    note.noteNumber == pos.noteNumber) {
                    noteComp->setSelected(true);
                    selectedNoteIndex_ = static_cast<int>(idx);
                    break;
                }
            }
        }
    } else if (selectNoteIndex >= 0) {
        // Restore single pending selection
        for (auto& noteComp : noteComponents_) {
            if (noteComp->getSourceClipId() == selectClipId &&
                noteComp->getNoteIndex() == static_cast<size_t>(selectNoteIndex)) {
                noteComp->setSelected(true);
                selectedNoteIndex_ = selectNoteIndex;
                break;
            }
        }
    } else if (!savedSelection.empty()) {
        // Restore previous multi-selection
        for (auto& noteComp : noteComponents_) {
            for (const auto& sel : savedSelection) {
                if (noteComp->getSourceClipId() == sel.clipId &&
                    noteComp->getNoteIndex() == sel.index) {
                    noteComp->setSelected(true);
                    break;
                }
            }
        }
    }

    rebuildSelectedPitchRows();
    repaint();
}

void PianoRollGridComponent::clipPropertyChanged(ClipId clipId) {
    // Update if this is one of our clips
    bool isOurClip = false;
    for (ClipId id : clipIds_) {
        if (id == clipId) {
            isOurClip = true;
            break;
        }
    }

    if (isOurClip) {
        // Defer refresh asynchronously to avoid destroying NoteComponents
        // while their mouse handlers are still executing (use-after-free crash)
        juce::Component::SafePointer<PianoRollGridComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis]() {
            if (auto* self = safeThis.getComponent()) {
                self->refreshNotes();
            }
        });
        return;
    }

    // Ghost overlay is paint-only, so a repaint is enough when an overlay
    // track's clip changes
    if (!overlayTrackIds_.empty()) {
        const auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip && std::ranges::contains(overlayTrackIds_, clip->trackId)) {
            repaint();
        }
    }
}

double PianoRollGridComponent::barOriginDisplayBeats() const {
    if (!relativeMode_)
        return 0.0;
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    return clip ? displayBeatForClipBeat(clipId_, ClipOperations::midiBeatOne(*clip)) : 0.0;
}

std::pair<double, double> PianoRollGridComponent::clipEdgeDisplayBeats(ClipId clipId) const {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clipIds_.size() > 1) {
        if (clip == nullptr)
            return {0.0, 0.0};
        double tempo = 120.0;
        if (auto* controller = TimelineController::getCurrent())
            tempo = controller->getState().tempo.bpm;
        // Relative mode counts from the earliest clip's start.
        const double shift = relativeMode_ ? clipStartBeats_ : 0.0;
        return {timelineStartBeats(*clip, tempo) - shift, timelineEndBeats(*clip, tempo) - shift};
    }
    const double origin = relativeMode_ ? 0.0 : clipStartBeats_;
    // A looped clip's edges are its start and loop end, following a loop drag; a loop end at or
    // before the start takes the start.
    if (loopEnabled_ && clip != nullptr) {
        const double loopEnd = loopOffsetBeats_ + loopLengthBeats_;
        const double anchor = clip->midiFold().anchorBeats;
        return {origin + (loopEnd <= anchor ? loopOffsetBeats_ : anchor), origin + loopEnd};
    }
    return {origin, origin + clipLengthBeats_};
}

double PianoRollGridComponent::snapBeatToGrid(double beat) const {
    if (!snapEnabled_ || gridResolutionBeats_ <= 0.0) {
        return beat;
    }
    const double origin = barOriginDisplayBeats();
    return origin + std::round((beat - origin) / gridResolutionBeats_) * gridResolutionBeats_;
}

double PianoRollGridComponent::snapBeatToGridFloor(int mouseX) const {
    const double beat = pixelToBeat(mouseX);
    if (!snapEnabled_ || gridResolutionBeats_ <= 0.0) {
        return beat;
    }
    // Grid lines render at rounded integer pixels (beatToPixel), so decide the
    // containing cell against those same rounded boundaries: the click lands
    // in the cell whose rendered start is at or left of the clicked pixel.
    const double origin = barOriginDisplayBeats();
    const auto lineAt = [&](double cell) { return origin + cell * gridResolutionBeats_; };
    double cell = std::floor((beat - origin) / gridResolutionBeats_ + 1e-6);
    if (beatToPixel(lineAt(cell + 1.0)) <= mouseX)
        cell += 1.0;
    else if (beatToPixel(lineAt(cell)) > mouseX)
        cell -= 1.0;
    return lineAt(cell);
}

bool PianoRollGridComponent::isNearGridLine(int mouseX) const {
    if (gridResolutionBeats_ <= 0.0)
        return false;
    int gridX = beatToPixel(getNearestGridLineBeat(mouseX));
    return std::abs(mouseX - gridX) <= GRID_LINE_HIT_TOLERANCE;
}

double PianoRollGridComponent::getNearestGridLineBeat(int mouseX) const {
    double beat = pixelToBeat(mouseX);
    if (gridResolutionBeats_ <= 0.0)
        return beat;
    const double origin = barOriginDisplayBeats();
    return origin + std::round((beat - origin) / gridResolutionBeats_) * gridResolutionBeats_;
}

std::optional<PianoRollGridComponent::NoteInsertPosition>
PianoRollGridComponent::getNoteInsertPosition(juce::Point<int> localPos) const {
    if (selectedClipIds_.empty()) {
        return std::nullopt;
    }

    const double displayBeat = pixelToBeat(localPos.x);
    ClipId targetClipId = INVALID_CLIP_ID;

    if (relativeMode_ && selectedClipIds_.size() <= 1) {
        targetClipId = clipId_;
    } else if (relativeMode_ && selectedClipIds_.size() > 1) {
        double tempo = 120.0;
        if (auto* controller = TimelineController::getCurrent()) {
            tempo = controller->getState().tempo.bpm;
        }

        auto& clipManager = ClipManager::getInstance();
        for (ClipId selectedClipId : selectedClipIds_) {
            const auto* clip = clipManager.getClip(selectedClipId);
            if (!clip)
                continue;

            const double clipOffsetBeats = timelineStartBeats(*clip, tempo) - clipStartBeats_;
            const double clipEndRelBeats = clipOffsetBeats + timelineLengthBeats(*clip, tempo);
            if (displayBeat >= clipOffsetBeats && displayBeat < clipEndRelBeats) {
                targetClipId = selectedClipId;
                break;
            }
        }

        if (targetClipId == INVALID_CLIP_ID) {
            targetClipId = clipId_;
        }
    } else {
        double tempo = 120.0;
        if (auto* controller = TimelineController::getCurrent()) {
            tempo = controller->getState().tempo.bpm;
        }

        auto& clipManager = ClipManager::getInstance();
        for (ClipId selectedClipId : selectedClipIds_) {
            const auto* clip = clipManager.getClip(selectedClipId);
            if (!clip)
                continue;

            if (displayBeat >= timelineStartBeats(*clip, tempo) &&
                displayBeat < timelineEndBeats(*clip, tempo)) {
                targetClipId = selectedClipId;
                break;
            }
        }

        if (targetClipId == INVALID_CLIP_ID) {
            targetClipId = clipId_;
        }
    }

    const auto* targetClip = ClipManager::getInstance().getClip(targetClipId);
    if (!targetClip) {
        return std::nullopt;
    }

    NoteInsertPosition insertPos;
    insertPos.clipId = targetClipId;
    insertPos.beat = clipBeatForDisplayX(targetClipId, localPos.x, /*floorToCell=*/true);
    insertPos.noteNumber = yToNoteNumber(localPos.y);
    return insertPos;
}

double PianoRollGridComponent::displayBeatForClipBeat(ClipId clipId, double clipBeat) const {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    const double visibleStart = clip ? ClipOperations::getMidiVisibleRange(*clip).startBeat : 0.0;

    if (relativeMode_) {
        if (clipIds_.size() > 1 && clip) {
            double tempo = 120.0;
            if (auto* controller = TimelineController::getCurrent()) {
                tempo = controller->getState().tempo.bpm;
            }
            return timelineStartBeats(*clip, tempo) - clipStartBeats_ + clipBeat - visibleStart;
        }
        return clipBeat - visibleStart;
    }

    if (clip) {
        double clipOffsetBeats = clipStartBeats_;
        if (clipIds_.size() > 1) {
            double tempo = 120.0;
            if (auto* controller = TimelineController::getCurrent()) {
                tempo = controller->getState().tempo.bpm;
            }
            clipOffsetBeats = timelineStartBeats(*clip, tempo);
        }
        return clipOffsetBeats + clipBeat - visibleStart;
    }

    return clipStartBeats_ + clipBeat;
}

double PianoRollGridComponent::clipBeatForDisplayBeat(ClipId clipId, double displayBeat) const {
    // displayBeatForClipBeat is a shift, so its value at zero is the whole inverse.
    return displayBeat - displayBeatForClipBeat(clipId, 0.0);
}

double PianoRollGridComponent::clipBeatForDisplayX(ClipId clipId, int mouseX,
                                                   bool floorToCell) const {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    // Cell flooring works in display space, where the painted grid lines
    // live, so the chosen cell always matches the rendered boundaries.
    double clipBeat = floorToCell ? snapBeatToGridFloor(mouseX) : pixelToBeat(mouseX);

    if (relativeMode_) {
        if (clipIds_.size() > 1 && clip) {
            double tempo = 120.0;
            if (auto* controller = TimelineController::getCurrent()) {
                tempo = controller->getState().tempo.bpm;
            }
            clipBeat -= timelineStartBeats(*clip, tempo) - clipStartBeats_;
        }
    } else {
        if (clip) {
            double clipOffsetBeats = clipStartBeats_;
            if (clipIds_.size() > 1) {
                double tempo = 120.0;
                if (auto* controller = TimelineController::getCurrent()) {
                    tempo = controller->getState().tempo.bpm;
                }
                clipOffsetBeats = timelineStartBeats(*clip, tempo);
            }
            clipBeat -= clipOffsetBeats;
        }
    }

    if (!floorToCell) {
        clipBeat = snapBeatToGrid(clipBeat);
    }
    if (clip) {
        clipBeat += ClipOperations::getMidiVisibleRange(*clip).startBeat;
    }
    return juce::jmax(0.0, clipBeat);
}

double PianoRollGridComponent::absolutePlayheadBeatForDisplayX(int mouseX) const {
    // Raw (unsnapped) absolute beat for the click. Snapping is applied by the
    // transport on the final beat (unless Alt disables it), because snapping the
    // display beat here, before the relative/loop conversion, produced a wrong
    // transport position (#1706 follow-up).
    double beat = pixelToBeat(mouseX);

    // The inverse of getPlayheadDisplayX for the clip being edited, so a click lands where the
    // playhead would be drawn. A looped clip only answers inside the span it is drawn over.
    const auto* clip = selectedClipIds_.size() <= 1 && clipId_ != INVALID_CLIP_ID
                           ? ClipManager::getInstance().getClip(clipId_)
                           : nullptr;
    if (clip) {
        double bpm = 120.0;
        double currentGlobalBeat = 0.0;
        if (auto* controller = TimelineController::getCurrent()) {
            const auto& state = controller->getState();
            bpm = state.tempo.bpm > 0.0 ? state.tempo.bpm : bpm;
            currentGlobalBeat = state.playhead.getCurrentPositionBeats();
        }
        const double drawnStart =
            displayBeatForClipBeat(clipId_, ClipOperations::getMidiVisibleRange(*clip).startBeat);
        const bool insideDrawnLoop =
            beat >= drawnStart && beat <= drawnStart + clip->placement.lengthBeats;
        if (!clip->loopEnabled || insideDrawnLoop) {
            const double target = ClipOperations::timelineBeatForContentBeat(
                *clip, clipBeatForDisplayBeat(clipId_, beat), currentGlobalBeat, bpm);
            return juce::jlimit(0.0, timelineLengthBeats_, target);
        }
    }

    if (relativeMode_)
        return juce::jmax(0.0, beat + clipStartBeats_);

    return juce::jlimit(0.0, timelineLengthBeats_, beat);
}

void PianoRollGridComponent::updateExpressionCursor(const juce::ModifierKeys& mods,
                                                    juce::Point<int> pos) {
    // Only while the modifier is actually held: the cursor is how the gesture
    // announces itself, and showing it unprompted over every glide would make
    // Alt look like it was already down.
    if (isBendExpressionGesture(mods) && hitTestExpressionSegment(pos).has_value())
        setMouseCursor(CursorManager::getInstance().getCurveBendCursor());
    else
        setMouseCursor(juce::MouseCursor::NormalCursor);
}

void PianoRollGridComponent::updateEmptyGridCursor(const juce::ModifierKeys& mods, int /*mouseX*/) {
    // Alt means bend while glides are being edited, not draw, and a pencil
    // pointing at a curve the click will reshape is the wrong promise.
    if (pitchExpressionMode_) {
        updateExpressionCursor(mods, getMouseXYRelative());
        return;
    }

    if (auto toolCursor = cursorForEditTool(EditToolState::midiEditor().getTool())) {
        setMouseCursor(*toolCursor);
    } else if (mods.isAltDown()) {
        setMouseCursor(CursorManager::getInstance().getNoteDrawCursor());
    } else {
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
}

void PianoRollGridComponent::eraseNotesAt(juce::Point<int> position) {
    if (const auto* mark = bentMarks_.markAt(position)) {
        auto* note = mark->note;
        note->setVisible(false);
        erasedNotes_[note->getSourceClipId()].push_back(note->getNoteIndex());
        repaint();
    }
    for (auto& nc : noteComponents_) {
        if (nc->isVisible() && !nc->isGhost() && nc->getBounds().contains(position)) {
            nc->setVisible(false);
            erasedNotes_[nc->getSourceClipId()].push_back(nc->getNoteIndex());
            repaint();  // its bend marks go with it
        }
    }
}

void PianoRollGridComponent::commitErase() {
    isErasing_ = false;
    auto erased = std::exchange(erasedNotes_, {});
    for (auto& [clipId, indices] : erased)
        if (onDeleteNotes)
            onDeleteNotes(clipId, std::move(indices));
}

void PianoRollGridComponent::modifierKeysChanged(const juce::ModifierKeys& modifiers) {
    EditToolState::midiEditor().setAltHeld(modifiers.isAltDown());
    if (pressedMark_ != nullptr)
        interaction::replayDrag();
    // Pressing/releasing Alt while hovering must swap the cursor -- pencil
    // normally, bend while editing glides -- without waiting for a mouse move.
    if (isMouseOver() && !juce::Component::isMouseButtonDownAnywhere())
        updateEmptyGridCursor(modifiers, getMouseXYRelative().x);
}

void PianoRollGridComponent::createNoteComponents() {
    auto& clipManager = ClipManager::getInstance();

    // Iterate through all clips
    for (ClipId clipId : clipIds_) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip || !clip->isMidi()) {
            continue;
        }

        juce::Colour noteColour = getColourForClip(clipId);

        // Create note component for each note in this clip
        for (size_t i = 0; i < clip->midiNotes.size(); i++) {
            const auto& storedNote = clip->midiNotes[i];
            if (!isEditable(storedNote))
                continue;
            auto noteComp = std::make_unique<NoteComponent>(i, this, clipId);

            noteComp->onNoteSelected = [this, clipId](size_t index, bool isAdditive) {
                if (!isAdditive) {
                    // Deselect other notes (exclusive selection)
                    for (auto& nc : noteComponents_) {
                        if (nc->getSourceClipId() != clipId || nc->getNoteIndex() != index) {
                            nc->setSelected(false);
                        }
                    }
                }
                selectedNoteIndex_ = static_cast<int>(index);
                rebuildSelectedPitchRows();

                if (onNoteSelected) {
                    onNoteSelected(clipId, index, isAdditive);
                }
                const auto* source = ClipManager::getInstance().getClip(clipId);
                if (channels_ != nullptr && source != nullptr && index < source->midiNotes.size())
                    channels_->activate(channels_->rowOf(source->midiNotes[index]));
            };

            noteComp->onNoteRangeSelected = [this, clipId](size_t index) {
                if (onNoteRangeSelected) {
                    onNoteRangeSelected(clipId, index);
                }
                syncSelectionFromManager();
            };

            const int playedBy = channels_ != nullptr ? channels_->playedBy(storedNote) : 0;
            noteComp->onNotePreview = [this, clipId, playedBy](int noteNumber, int velocity,
                                                               bool isNoteOn) {
                if (onNotePreview)
                    onNotePreview(clipId, noteNumber, velocity, isNoteOn, playedBy);
            };

            noteComp->onVelocityWheel = [this, clipId](size_t index, int velocityDelta) {
                adjustVelocityForNote(clipId, index, velocityDelta);
            };

            noteComp->onNoteDeselected = [this, clipId](size_t /*index*/) {
                // Cmd+click toggled this note OFF — remove from SelectionManager
                std::vector<size_t> selectedIndices;
                for (auto& nc : noteComponents_) {
                    if (nc->isSelected()) {
                        selectedIndices.push_back(nc->getNoteIndex());
                    }
                }
                selectedNoteIndex_ =
                    selectedIndices.empty() ? -1 : static_cast<int>(selectedIndices.back());
                if (onNoteSelectionChanged) {
                    onNoteSelectionChanged(clipId, selectedIndices);
                }
                rebuildSelectedPitchRows();
            };

            noteComp->onNoteMoved = [this, clipId](size_t index, double newBeat,
                                                   int newNoteNumber) {
                const auto* srcClip = ClipManager::getInstance().getClip(clipId);
                if (!srcClip || index >= srcClip->midiNotes.size()) {
                    if (onNoteMoved)
                        onNoteMoved(clipId, index, newBeat, newNoteNumber);
                    return;
                }

                const auto& sourceNote = srcClip->midiNotes[index];
                double beatDelta = newBeat - sourceNote.startBeat;
                int noteDelta = newNoteNumber - sourceNote.noteNumber;

                // Collect all selected notes into a single batch move
                std::vector<MoveMultipleMidiNotesCommand::NoteMove> moves;
                moves.push_back({index, newBeat, newNoteNumber});

                for (auto& nc : noteComponents_) {
                    if (nc->getSourceClipId() != clipId)
                        continue;
                    if (nc->getNoteIndex() == index)
                        continue;
                    if (!nc->isSelected())
                        continue;

                    size_t otherIndex = nc->getNoteIndex();
                    if (otherIndex >= srcClip->midiNotes.size())
                        continue;

                    const auto& otherNote = srcClip->midiNotes[otherIndex];
                    double otherNewBeat = juce::jmax(0.0, otherNote.startBeat + beatDelta);
                    int otherNewNote =
                        juce::jlimit(MIN_NOTE, MAX_NOTE, otherNote.noteNumber + noteDelta);

                    moves.push_back({otherIndex, otherNewBeat, otherNewNote});
                }

                if (moves.size() > 1 && onMultipleNotesMoved) {
                    onMultipleNotesMoved(clipId, std::move(moves));
                } else if (onNoteMoved) {
                    onNoteMoved(clipId, index, newBeat, newNoteNumber);
                }
            };

            noteComp->onNoteCopied = [this, clipId](size_t index, double destBeat,
                                                    int destNoteNumber) {
                if (!onNoteCopied)
                    return;

                // Get the source note data to compute deltas
                const auto* srcClip = ClipManager::getInstance().getClip(clipId);
                if (!srcClip || index >= srcClip->midiNotes.size()) {
                    onNoteCopied(clipId, index, destBeat, destNoteNumber);
                    pendingSelectPositions_.push_back({clipId, destBeat, destNoteNumber});
                    return;
                }

                const auto& sourceNote = srcClip->midiNotes[index];
                double beatDelta = destBeat - sourceNote.startBeat;
                int noteDelta = destNoteNumber - sourceNote.noteNumber;

                // Copy the dragged note
                onNoteCopied(clipId, index, destBeat, destNoteNumber);
                pendingSelectPositions_.push_back({clipId, destBeat, destNoteNumber});

                // Copy other selected notes with the same delta
                for (auto& nc : noteComponents_) {
                    if (nc->getSourceClipId() != clipId)
                        continue;
                    if (nc->getNoteIndex() == index)
                        continue;
                    if (!nc->isSelected())
                        continue;

                    size_t otherIndex = nc->getNoteIndex();
                    if (otherIndex >= srcClip->midiNotes.size())
                        continue;

                    const auto& otherNote = srcClip->midiNotes[otherIndex];
                    double otherDestBeat = juce::jmax(0.0, otherNote.startBeat + beatDelta);
                    int otherDestNote =
                        juce::jlimit(MIN_NOTE, MAX_NOTE, otherNote.noteNumber + noteDelta);

                    onNoteCopied(clipId, otherIndex, otherDestBeat, otherDestNote);
                    pendingSelectPositions_.push_back({clipId, otherDestBeat, otherDestNote});
                }
            };

            noteComp->onNoteResized = [this, clipId](size_t index, double newLength,
                                                     bool fromStart) {
                const auto* srcClip = ClipManager::getInstance().getClip(clipId);
                if (!srcClip || index >= srcClip->midiNotes.size() || !onNotesResized)
                    return;

                std::vector<size_t> indices{index};
                for (const auto& nc : noteComponents_)
                    if (nc->getSourceClipId() == clipId && nc->isSelected() &&
                        nc->getNoteIndex() != index)
                        indices.push_back(nc->getNoteIndex());

                onNotesResized(clipId, std::move(indices),
                               newLength - srcClip->midiNotes[index].lengthBeats, fromStart);
            };

            noteComp->onNoteDeleted = [this, clipId](size_t index) {
                // If the double-clicked note is part of a multi-selection,
                // delete all selected notes instead of just this one
                std::vector<size_t> selectedIndices;
                bool indexIsSelected = false;
                for (const auto& nc : noteComponents_) {
                    if (nc->isSelected()) {
                        selectedIndices.push_back(nc->getNoteIndex());
                        if (nc->getNoteIndex() == index) {
                            indexIsSelected = true;
                        }
                    }
                }

                if (indexIsSelected && selectedIndices.size() > 1 && onDeleteNotes) {
                    onDeleteNotes(clipId, selectedIndices);
                } else if (onNoteDeleted) {
                    onNoteDeleted(clipId, index);
                }
                selectedNoteIndex_ = -1;
                rebuildSelectedPitchRows();
            };

            noteComp->onNoteDragging = [this, clipId](size_t index, double previewBeat,
                                                      bool isDragging) {
                if (onNoteDragging) {
                    onNoteDragging(clipId, index, previewBeat, isDragging);
                }
            };

            // Notes snap in content beats, to the lines drawn from the clip's beat 1.
            noteComp->snapBeatToGrid = [this, clipId](double beat) {
                if (!relativeMode_)
                    return snapBeatToGrid(beat);
                return clipBeatForDisplayBeat(clipId,
                                              snapBeatToGrid(displayBeatForClipBeat(clipId, beat)));
            };

            noteComp->onRightClick = [this, clipId](size_t /*index*/,
                                                    const juce::MouseEvent& /*event*/) {
                // Collect all selected note indices
                std::vector<size_t> selectedIndices;
                for (const auto& nc : noteComponents_) {
                    if (nc->isSelected()) {
                        selectedIndices.push_back(nc->getNoteIndex());
                    }
                }

                juce::PopupMenu menu;
                bool hasSelection = !selectedIndices.empty();

                menu.addItem(10, "Copy", hasSelection);
                menu.addItem(11, "Paste", ClipManager::getInstance().hasNotesInClipboard());
                menu.addItem(12, "Duplicate", hasSelection);
                menu.addItem(13, "Delete", hasSelection);
                menu.addItem(17, selectedNotesAllMuted() ? "Unmute Notes" : "Mute Notes",
                             hasSelection);
                menu.addSeparator();
                addDefaultNoteMenuItems(menu);
                menu.addSeparator();

                // Quantize submenu
                {
                    juce::PopupMenu quantizeMenu;
                    {
                        juce::PopupMenu modeMenu;
                        modeMenu.addItem(1, "Start");
                        modeMenu.addItem(2, "Length");
                        modeMenu.addItem(3, "Start & Length");
                        quantizeMenu.addSubMenu("Current Grid", modeMenu,
                                                hasSelection && gridResolutionBeats_ > 0.0);
                    }
                    quantizeMenu.addSeparator();

                    struct GridOption {
                        const char* name;
                        double beats;
                    };
                    // clang-format off
                    const GridOption grids[] = {
                        {"1/1",   4.0},    {"1/2",   2.0},    {"1/4",   1.0},
                        {"1/8",   0.5},    {"1/16",  0.25},   {"1/32",  0.125},
                        {"1/2.",  3.0},    {"1/4.",  1.5},
                        {"1/8.",  0.75},   {"1/16.", 0.375},
                        {"1/2T",  4.0/3},  {"1/4T",  2.0/3},
                        {"1/8T",  1.0/3},  {"1/16T", 1.0/6},
                    };
                    // clang-format on
                    int itemId = 20;
                    for (const auto& grid : grids) {
                        juce::PopupMenu modeMenu;
                        modeMenu.addItem(itemId++, "Start");
                        modeMenu.addItem(itemId++, "Length");
                        modeMenu.addItem(itemId++, "Start & Length");
                        quantizeMenu.addSubMenu(grid.name, modeMenu, hasSelection);
                    }
                    menu.addSubMenu("Quantize", quantizeMenu, hasSelection);
                }
                menu.addItem(14, "Legato", selectedIndices.size() >= 2);
                menu.addItem(15, "Slice...", !selectedIndices.empty());
                addArticulationMenu(menu, clipId);
                addChannelMenus(menu);

                menu.showMenuAsync(
                    juce::PopupMenu::Options(), [this, clipId, indices = std::move(selectedIndices),
                                                 gridRes = gridResolutionBeats_](int result) {
                        if (result == 0)
                            return;
                        if (result == 10 && onCopyNotes)
                            onCopyNotes(clipId, indices);
                        else if (result == 11 && onPasteNotes)
                            onPasteNotes(clipId);
                        else if (result == 12 && onDuplicateNotes)
                            onDuplicateNotes(clipId, indices);
                        else if (result == 13 && onDeleteNotes)
                            onDeleteNotes(clipId, indices);
                        else if (result == 17)
                            toggleSelectedNotesMuted();
                        else if (result == 14 && onLegatoNotes)
                            onLegatoNotes(clipId, indices);
                        else if (result == 15)
                            showSliceNotesPopup(clipId, indices);
                        else if (handleDefaultNoteMenuResult(result))
                            return;
                        else if (result >= 1 && result <= 3 && onQuantizeNotes) {
                            const QuantizeMode modes[] = {QuantizeMode::StartOnly,
                                                          QuantizeMode::LengthOnly,
                                                          QuantizeMode::StartAndLength};
                            onQuantizeNotes(clipId, indices, modes[result - 1], gridRes);
                        } else if (result >= 20 && result <= 61 && onQuantizeNotes) {
                            // clang-format off
                            const double gridBeats[] = {
                                4.0, 2.0, 1.0, 0.5, 0.25, 0.125,
                                3.0, 1.5, 0.75, 0.375,
                                4.0/3, 2.0/3, 1.0/3, 1.0/6,
                            };
                            // clang-format on
                            const QuantizeMode modes[] = {QuantizeMode::StartOnly,
                                                          QuantizeMode::LengthOnly,
                                                          QuantizeMode::StartAndLength};
                            int offset = result - 20;
                            onQuantizeNotes(clipId, indices, modes[offset % 3],
                                            gridBeats[offset / 3]);
                        }
                    });
            };

            noteComp->setGhost(!isClipSelected(clipId));
            noteComp->setStyle(NoteComponent::Style::ScaleAware);
            noteComp->updateFromNote(storedNote, noteColour);
            noteComp->setInterceptsMouseClicks(!pitchExpressionMode_, !pitchExpressionMode_);
            addAndMakeVisible(noteComp.get());
            noteComponents_.push_back(std::move(noteComp));
        }
    }
}

void PianoRollGridComponent::clearNoteComponents() {
    bentMarks_.clear();
    for (auto& noteComp : noteComponents_) {
        removeChildComponent(noteComp.get());
    }
    noteComponents_.clear();
    selectedNoteIndex_ = -1;
    if (!selectedPitchRows_.empty()) {
        selectedPitchRows_.clear();
        if (onSelectedPitchRowsChanged)
            onSelectedPitchRowsChanged(selectedPitchRows_);
    }
}

std::vector<double> PianoRollGridComponent::strikesFor(const ClipInfo* clip, double beat) {
    if (clip == nullptr)
        return {beat};
    return strikesAt(*clip, beat,
                     ProjectManager::getInstance().getCurrentProjectInfo().beatsPerBar());
}

double PianoRollGridComponent::noteDisplayBeat(ClipId clipId, const MidiNote& note) const {
    double offset = 0.0;
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip != nullptr && clip->timeBend.isActive()) {
        const auto it = std::ranges::find_if(noteComponents_, [&](const auto& nc) {
            return nc->getSourceClipId() == clipId && nc->getNoteIndex() < clip->midiNotes.size() &&
                   &clip->midiNotes[nc->getNoteIndex()] == &note;
        });
        if (it != noteComponents_.end())
            offset = (*it)->getPlayedOffset();
    }
    return displayBeatForClipBeat(clipId, note.startBeat + offset);
}

juce::Rectangle<int> PianoRollGridComponent::writtenNoteBounds(const ClipInfo& clip,
                                                               const MidiNote& note) const {
    // Notes sit at their content beat less the visible start, from the clip start in absolute
    // mode.
    double displayBeat = NAN;

    const double visibleStart = ClipOperations::getMidiVisibleRange(clip).startBeat;
    if (relativeMode_) {
        if (clipIds_.size() > 1) {
            double tempo = 120.0;
            if (auto* controller = TimelineController::getCurrent()) {
                tempo = controller->getState().tempo.bpm;
            }
            double clipOffsetBeats = timelineStartBeats(clip, tempo) - clipStartBeats_;
            displayBeat = clipOffsetBeats + note.startBeat - visibleStart;
        } else {
            displayBeat = note.startBeat - visibleStart;
        }
    } else {
        // Absolute mode: use clipStartBeats_ which reflects the drag
        // preview position during clip moves, falling back to the clip's
        // actual timeline position otherwise.
        double clipOffsetBeats = NAN;
        if (clipIds_.size() > 1) {
            double tempo = 120.0;
            if (auto* controller = TimelineController::getCurrent()) {
                tempo = controller->getState().tempo.bpm;
            }
            clipOffsetBeats = timelineStartBeats(clip, tempo);
        } else {
            clipOffsetBeats = clipStartBeats_;
        }
        displayBeat = clipOffsetBeats + note.startBeat - visibleStart;
    }

    const int x = beatToPixel(displayBeat);
    const int y = noteNumberToY(note.noteNumber);
    const int width = juce::jmax(8, static_cast<int>(note.lengthBeats * pixelsPerBeat_));
    const int height = noteHeight_ - 2;
    return {x, y + 1, width, height};
}

void PianoRollGridComponent::updateNoteComponentBounds() {
    auto& clipManager = ClipManager::getInstance();
    const auto beatsPerBar = ProjectManager::getInstance().getCurrentProjectInfo().beatsPerBar();
    std::map<ClipId, NoteStrikes> strikesByClip;
    for (const auto clipId : clipIds_)
        if (const auto* clip = clipManager.getClip(clipId))
            strikesByClip.emplace(clipId, noteStrikes(*clip, beatsPerBar));
    bentMarks_.clear();

    for (auto& noteComp : noteComponents_) {
        ClipId clipId = noteComp->getSourceClipId();
        size_t noteIndex = noteComp->getNoteIndex();

        const auto* clip = clipManager.getClip(clipId);
        if (!clip || noteIndex >= clip->midiNotes.size()) {
            continue;
        }

        const auto& note = clip->midiNotes[noteIndex];

        const auto writtenBounds = writtenNoteBounds(*clip, note);

        // Drawn, and so clicked, where the clip's time bend first strikes the note (#3814).
        const auto boundsAt = [&](double clipBeat) {
            return writtenBounds.translated(
                static_cast<int>(std::lround((clipBeat - note.startBeat) * pixelsPerBeat_)), 0);
        };
        const auto& strikes = strikesByClip[clipId];
        const auto played =
            noteIndex < strikes.first.size() ? strikes.first[noteIndex] : std::optional<double>();
        noteComp->setPlayedOffset(played.value_or(note.startBeat) - note.startBeat);
        noteComp->setBounds(boundsAt(played.value_or(note.startBeat)));
        std::vector<juce::Rectangle<int>> further;
        for (const auto& repeat : strikes.repeats)
            if (repeat.noteIndex == noteIndex)
                further.push_back(boundsAt(repeat.startBeat));
        bentMarks_.place(*noteComp, writtenBounds, further);

        // Determine note colour based on editability and state
        noteComp->setGhost(!isClipSelected(clipId));
        noteComp->setHasNoChannel(channels_ != nullptr &&
                                  channels_->rowOf(note) == PianoRollChannels::kNoChannel);
        noteComp->updateFromNote(note, colourForNote(clipId, note));
        // A note the clip does not play, or its time bend holds over, is dimmed.
        const bool dimmed = !played || !ClipOperations::midiNotePlays(*clip, note);
        noteComp->setAlpha(dimmed ? 0.35f : 1.0f);
        noteComp->setVisible(true);
    }

    fadedNotes_.clear();
    if (channels_ != nullptr && channels_->any()) {
        for (const auto clipId : clipIds_) {
            const auto* clip = clipManager.getClip(clipId);
            if (clip == nullptr || !clip->isMidi())
                continue;
            const auto& first = strikesByClip[clipId].first;
            for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
                const auto& note = clip->midiNotes[i];
                if (channels_->shown(note) != PianoRollChannels::Shown::Faded)
                    continue;
                // A folded axis has no row for a pitch only other channels use.
                if (foldMap_ && foldMap_->isActive() &&
                    foldMap_->noteForRow(foldMap_->rowForNote(note.noteNumber)) != note.noteNumber)
                    continue;
                const double played =
                    i < first.size() ? first[i].value_or(note.startBeat) : note.startBeat;
                const auto shift =
                    static_cast<int>(std::lround((played - note.startBeat) * pixelsPerBeat_));
                fadedNotes_.push_back({writtenNoteBounds(*clip, note).translated(shift, 0),
                                       colourForNote(clipId, note)});
            }
        }
    }
    rebuildSelectedPitchRows();
}

void PianoRollGridComponent::paintFadedNotes(juce::Graphics& g) const {
    const auto visibleArea = g.getClipBounds();
    for (const auto& note : fadedNotes_) {
        if (!visibleArea.intersects(note.bounds))
            continue;
        const auto rect = note.bounds.toFloat();
        g.setColour(note.colour.withAlpha(0.22f));
        g.fillRoundedRectangle(rect, 2.0f);
        g.setColour(note.colour.withAlpha(0.45f));
        g.drawRoundedRectangle(rect, 2.0f, 1.0f);
    }
}

bool PianoRollGridComponent::isEditable(const MidiNote& note) const {
    return channels_ == nullptr || channels_->isEditable(note);
}

juce::Colour PianoRollGridComponent::colourForNote(ClipId clipId, const MidiNote& note) const {
    const auto ofChannel =
        channels_ != nullptr ? channels_->colourOf(note) : std::optional<juce::Colour>();
    return ofChannel ? *ofChannel : getColourForClip(clipId);
}

void PianoRollGridComponent::rebuildSelectedPitchRows() {
    std::set<int> pitches;
    for (const auto& noteComp : noteComponents_) {
        if (noteComp->isSelected() && noteComp->isVisible()) {
            pitches.insert(yToNoteNumber(noteComp->getY()));
        }
    }

    if (selectedPitchRows_ != pitches) {
        selectedPitchRows_ = std::move(pitches);
        if (onSelectedPitchRowsChanged)
            onSelectedPitchRowsChanged(selectedPitchRows_);
        repaint();
    }
}

bool PianoRollGridComponent::isBlackKey(int noteNumber) {
    int note = noteNumber % 12;
    return note == 1 || note == 3 || note == 6 || note == 8 || note == 10;
}

juce::Colour PianoRollGridComponent::getClipColour() const {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    return clip ? clip->colour : ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_PITCH_HIGHLIGHT);
}

juce::Colour PianoRollGridComponent::getColourForClip(ClipId clipId) const {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip) {
        return ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_FALLBACK_CLIP);
    }

    // Notes are the clip's ink, as on its arrangement clip, so several clips stay distinct.
    // Chord clips follow the chord track's colour live (rather than the colour
    // snapshotted onto clip->colour at creation), so their notes match the
    // chord-lane blocks even after the track colour changes.
    const auto* track = TrackManager::getInstance().getTrack(clip->trackId);
    const bool chordTrack = track != nullptr && track->type == TrackType::Chord;
    return deriveClipInk(chordTrack ? track->colour : clip->colour);
}

bool PianoRollGridComponent::isClipSelected(ClipId clipId) const {
    return std::ranges::contains(selectedClipIds_, clipId);
}

void PianoRollGridComponent::setLoopRegion(double offsetBeats, double lengthBeats, bool enabled) {
    loopOffsetBeats_ = offsetBeats;
    loopLengthBeats_ = lengthBeats;
    loopEnabled_ = enabled;
    repaint();
}

void PianoRollGridComponent::setPhasePreview(double beats, bool active) {
    phasePreviewBeats_ = beats;
    phasePreviewActive_ = active;
    repaint();
}

void PianoRollGridComponent::setPlayheadBeat(double timelineBeat) {
    // A session clip's playhead moves with the clip, so the beat given can be unchanged.
    playheadBeat_ = timelineBeat;
    int x = 0;
    daw::ui::repaintPlayheadMove(*this, drawnPlayheadX_,
                                 getPlayheadDisplayX(x) ? std::optional<int>(x) : std::nullopt);
}

bool PianoRollGridComponent::getPlayheadDisplayX(int& gridLocalX) const {
    if (playheadBeat_ < 0.0)
        return false;

    double bpm = 120.0;
    if (auto* controller = TimelineController::getCurrent())
        bpm = controller->getState().tempo.bpm;

    // Drawn where the note being heard is drawn, in whichever selected clip is sounding.
    auto& clipManager = ClipManager::getInstance();
    for (const auto clipId : selectedClipIds_) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip)
            continue;
        const auto contentBeat =
            clip->view == ClipView::Session
                ? ClipOperations::contentBeatAtSessionBeat(*clip, clip->sessionPlayheadBeats, bpm)
                : ClipOperations::contentBeatAtTimelineBeat(*clip, playheadBeat_, bpm);
        if (contentBeat) {
            gridLocalX = beatToPixel(displayBeatForClipBeat(clipId, *contentBeat));
            return true;
        }
    }
    return false;
}

void PianoRollGridComponent::setEditCursorPosition(double timelineBeat, bool blinkVisible) {
    editCursorPosition_ = timelineBeat;
    editCursorVisible_ = blinkVisible;
    repaint();
}

// ============================================================================
// DragAndDropTarget — chord block drops
// ============================================================================

bool PianoRollGridComponent::isInterestedInDragSource(const SourceDetails& details) {
    if (auto* obj = details.description.getDynamicObject())
        if (obj->getProperty("type").toString() == "chordBlock")
            return true;

    // .mid files dragged from inside MAGDA arrive as an internal {type:"files"}
    // payload rather than an OS file drag. See InternalFileDrag.hpp.
    return magda::dnd::acceptsFilesDrag(*this, details);
}

void PianoRollGridComponent::itemDragEnter(const SourceDetails& details) {
    if (magda::dnd::forwardFilesDragEnter(*this, details))
        return;

    double beat = pixelToBeat(details.localPosition.x);
    if (snapEnabled_)
        beat = snapBeatToGrid(beat);
    chordDropActive_ = true;
    chordDropBeat_ = beat;
    repaint();
}

void PianoRollGridComponent::itemDragMove(const SourceDetails& details) {
    if (magda::dnd::forwardFilesDragMove(*this, details))
        return;

    double beat = pixelToBeat(details.localPosition.x);
    if (snapEnabled_)
        beat = snapBeatToGrid(beat);
    chordDropBeat_ = beat;
    repaint();
}

void PianoRollGridComponent::itemDragExit(const SourceDetails& details) {
    if (magda::dnd::forwardFilesDragExit(*this, details))
        return;

    chordDropActive_ = false;
    repaint();
}

void PianoRollGridComponent::itemDropped(const SourceDetails& details) {
    if (magda::dnd::forwardFilesDrop(*this, details))
        return;

    chordDropActive_ = false;

    auto* obj = details.description.getDynamicObject();
    if (!obj)
        return;

    if (clipId_ == INVALID_CLIP_ID && selectedClipIds_.empty())
        return;

    double dropBeat = pixelToBeat(details.localPosition.x);
    if (snapEnabled_)
        dropBeat = snapBeatToGrid(dropBeat);

    // Extract notes from drag data
    auto* notesVar = obj->getProperties().getVarPointer("notes");
    if (!notesVar || !notesVar->isArray())
        return;

    std::vector<std::pair<int, int>> notes;
    for (int i = 0; i < notesVar->size(); ++i) {
        auto& pair = (*notesVar)[i];
        if (pair.isArray() && pair.size() >= 2)
            notes.emplace_back(static_cast<int>(pair[0]), static_cast<int>(pair[1]));
    }

    if (notes.empty())
        return;

    juce::String chordName = obj->getProperty("chordName").toString();

    ClipId targetClipId = clipId_;
    if (targetClipId == INVALID_CLIP_ID && !selectedClipIds_.empty())
        targetClipId = selectedClipIds_.front();

    // Enter pending chord state — user must click to set length or press Enter for default
    pendingChord_.clipId = targetClipId;
    pendingChord_.startBeat = dropBeat;
    pendingChord_.previewEndBeat = dropBeat + gridResolutionBeats_;  // Default length preview
    pendingChord_.notes = std::move(notes);
    pendingChord_.chordName = std::move(chordName);
    pendingChord_.active = true;
    pendingChord_.blinkOn = true;

    grabKeyboardFocus();
    startTimerHz(3);  // Blink at ~3Hz
    repaint();
}

bool PianoRollGridComponent::isInterestedInFileDrag(const juce::StringArray& files) {
    return std::ranges::any_of(files, isMidiFile);
}

void PianoRollGridComponent::filesDropped(const juce::StringArray& files, int x, int /*y*/) {
    if (clipId_ == INVALID_CLIP_ID && selectedClipIds_.empty())
        return;

    const auto first = std::ranges::find_if(files, isMidiFile);
    if (first == files.end())
        return;

    const juce::File midiFile(*first);
    if (!midiFile.existsAsFile())
        return;

    // Parse MIDI file
    juce::FileInputStream fis(midiFile);
    if (!fis.openedOk())
        return;

    juce::MidiFile midi;
    if (!midi.readFrom(fis))
        return;

    int ticksPerQN = midi.getTimeFormat();
    if (ticksPerQN <= 0)
        return;

    // Extract embedded chord markers (the reverse of MidiFileWriter's marker
    // writing). Parsed up front; note linkage to each chord happens below.
    const auto chordMarkers = magda::daw::readChordMarkers(midi);

    // Extract full note data (with timing) and simple note list
    struct NoteData {
        int noteNumber;
        int velocity;
        double startBeat;
        double lengthBeats;
    };
    std::vector<NoteData> fullNotes;
    std::vector<std::pair<int, int>> simpleNotes;

    for (int t = 0; t < midi.getNumTracks(); ++t) {
        const auto* track = midi.getTrack(t);
        if (!track)
            continue;
        for (int i = 0; i < track->getNumEvents(); ++i) {
            auto& msg = track->getEventPointer(i)->message;
            if (msg.isNoteOn()) {
                simpleNotes.emplace_back(msg.getNoteNumber(), msg.getVelocity());

                double startBeat = msg.getTimeStamp() / ticksPerQN;
                double lengthBeats = 1.0;
                // Find matching note-off by scanning forward
                for (int j = i + 1; j < track->getNumEvents(); ++j) {
                    auto& offMsg = track->getEventPointer(j)->message;
                    if ((offMsg.isNoteOff() || (offMsg.isNoteOn() && offMsg.getVelocity() == 0)) &&
                        offMsg.getNoteNumber() == msg.getNoteNumber()) {
                        lengthBeats = (offMsg.getTimeStamp() - msg.getTimeStamp()) / ticksPerQN;
                        break;
                    }
                }
                fullNotes.push_back(
                    {msg.getNoteNumber(), msg.getVelocity(), startBeat, lengthBeats});
            }
        }
    }

    if (simpleNotes.empty())
        return;

    double dropBeat = pixelToBeat(x);
    if (snapEnabled_)
        dropBeat = snapBeatToGrid(dropBeat);

    ClipId targetClipId = clipId_;
    if (targetClipId == INVALID_CLIP_ID && !selectedClipIds_.empty())
        targetClipId = selectedClipIds_.front();

    // If chord markers are present, insert the full progression directly
    if (!chordMarkers.empty() && onChordDropped) {
        auto* clipData = ClipManager::getInstance().getClip(targetClipId);
        if (!clipData)
            return;

        CompoundOperationScope scope("Add Chord Progression");

        for (const auto& marker : chordMarkers) {
            int groupId = clipData->nextChordGroupId++;

            // Collect notes belonging to this chord (within its beat range)
            std::vector<MidiNote> chordNotes;
            for (const auto& n : fullNotes) {
                if (n.startBeat >= marker.beatPosition &&
                    n.startBeat < marker.beatPosition + marker.lengthBeats) {
                    MidiNote mn;
                    mn.noteNumber = n.noteNumber;
                    mn.velocity = n.velocity;
                    mn.startBeat = dropBeat + n.startBeat;
                    mn.lengthBeats = n.lengthBeats;
                    mn.chordGroup = groupId;
                    mn.rackChannel = channels_ != nullptr ? channels_->forNewNotes() : 0;
                    chordNotes.push_back(mn);
                }
            }

            if (!chordNotes.empty()) {
                auto noteCmd = std::make_unique<AddMultipleMidiNotesCommand>(
                    targetClipId, std::move(chordNotes), "Add chord notes");
                UndoManager::getInstance().executeCommand(std::move(noteCmd));
            }

            ClipInfo::ChordAnnotation annotation;
            annotation.beatPosition = dropBeat + marker.beatPosition;
            annotation.lengthBeats = marker.lengthBeats;
            annotation.chordName = marker.chordName;
            annotation.chordGroup = groupId;
            auto chordCmd = std::make_unique<AddChordAnnotationCommand>(targetClipId, annotation);
            UndoManager::getInstance().executeCommand(std::move(chordCmd));
        }

        repaint();
        return;
    }

    // No chord markers — single chord, use pending chord flow
    pendingChord_.clipId = targetClipId;
    pendingChord_.startBeat = dropBeat;
    pendingChord_.previewEndBeat = dropBeat + gridResolutionBeats_;
    pendingChord_.notes = std::move(simpleNotes);
    pendingChord_.chordName = midiFile.getFileNameWithoutExtension();
    pendingChord_.active = true;
    pendingChord_.blinkOn = true;

    grabKeyboardFocus();
    startTimerHz(3);
    repaint();
}

void PianoRollGridComponent::timerCallback() {
    if (!pendingChord_.active) {
        stopTimer();
        return;
    }
    pendingChord_.blinkOn = !pendingChord_.blinkOn;
    repaint();
}

void PianoRollGridComponent::confirmPendingChord(double endBeat) {
    if (!pendingChord_.active)
        return;

    double length = endBeat - pendingChord_.startBeat;
    length = std::max(length, gridResolutionBeats_);

    if (onChordDropped) {
        rememberAddedNoteLength(length);
        onChordDropped(pendingChord_.clipId, pendingChord_.startBeat, length,
                       std::move(pendingChord_.notes), pendingChord_.chordName);
    }

    cancelPendingChord();
}

void PianoRollGridComponent::cancelPendingChord() {
    pendingChord_.active = false;
    pendingChord_.notes.clear();
    stopTimer();
    repaint();
}

// ============================================================================
// Pitch glide (MPE pitch expression) overlay
// ============================================================================

void PianoRollGridComponent::setPitchExpressionMode(bool enabled) {
    if (pitchExpressionMode_ == enabled)
        return;

    pitchExpressionMode_ = enabled;

    // In expression mode the grid handles all mouse interaction; note
    // components must not swallow clicks.
    for (auto& nc : noteComponents_)
        nc->setInterceptsMouseClicks(!enabled, !enabled);

    if (!enabled && isExpressionDragging_) {
        isExpressionDragging_ = false;
        expressionDragPointIndex_ = -1;
        expressionClipId_ = INVALID_CLIP_ID;
        expressionWorkingPoints_.clear();
    }

    repaint();
}

double PianoRollGridComponent::evaluatePitchExpression(
    const std::vector<MidiPitchExpressionPoint>& points, double relBeat) {
    // The shape lives in core (#2198) so the compiler and the editor
    // share one, and a curve the editor renders
    // differently from what plays is not an editor.
    return evaluatePitchExpressionCurve(points, relBeat);
}

double PianoRollGridComponent::expressionRelBeatForX(ClipId clipId, const MidiNote& note,
                                                     int x) const {
    const double noteStartDisplayBeat = noteDisplayBeat(clipId, note);
    const double relBeat = pixelToBeat(x) - noteStartDisplayBeat;
    return juce::jlimit(0.0, note.lengthBeats, relBeat);
}

juce::Point<float> PianoRollGridComponent::expressionPointToScreen(
    ClipId clipId, const MidiNote& note, const MidiPitchExpressionPoint& point) const {
    const double noteStartDisplayBeat = noteDisplayBeat(clipId, note);
    const auto x = static_cast<float>(beatToPixel(noteStartDisplayBeat + point.beat));
    const float centerY =
        static_cast<float>(noteNumberToY(note.noteNumber)) + static_cast<float>(noteHeight_) * 0.5f;
    const float y = centerY - static_cast<float>(point.semitones * noteHeight_);
    return {x, y};
}

std::optional<PianoRollGridComponent::ExpressionHit> PianoRollGridComponent::hitTestExpressionPoint(
    juce::Point<int> pos) const {
    auto& clipManager = ClipManager::getInstance();

    for (ClipId clipId : selectedClipIds_) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip || !clip->isMidi())
            continue;

        for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
            const auto& note = clip->midiNotes[i];
            if (!isEditable(note))
                continue;
            if (!note.hasPitchExpression())
                continue;

            for (size_t p = 0; p < note.pitchExpression.size(); ++p) {
                auto screen = expressionPointToScreen(clipId, note, note.pitchExpression[p]);
                if (screen.getDistanceFrom(pos.toFloat()) <=
                    static_cast<float>(EXPRESSION_POINT_HIT_RADIUS)) {
                    return ExpressionHit{clipId, i, static_cast<int>(p)};
                }
            }
        }
    }
    return std::nullopt;
}

std::optional<PianoRollGridComponent::ExpressionHit>
PianoRollGridComponent::hitTestExpressionSegment(juce::Point<int> pos) const {
    auto& clipManager = ClipManager::getInstance();

    std::optional<ExpressionHit> best;
    double bestDistance = std::numeric_limits<double>::max();

    for (ClipId clipId : selectedClipIds_) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip || !clip->isMidi() || !isClipSelected(clipId))
            continue;

        for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
            const auto& note = clip->midiNotes[i];
            if (!isEditable(note))
                continue;
            const auto& points = note.pitchExpression;
            if (points.size() < 2)
                continue;

            const double noteStartDisplayBeat = noteDisplayBeat(clipId, note);
            const double centerY = noteNumberToY(note.noteNumber) + noteHeight_ * 0.5;

            for (size_t p = 0; p + 1 < points.size(); ++p) {
                // Segments that cannot be bent are not offered: the cursor is a
                // promise, and a drag that starts here would end in a commit
                // that changed nothing.
                if (!pitchExpressionSegmentCanBend(points, p))
                    continue;

                const int segStartX = beatToPixel(noteStartDisplayBeat + points[p].beat);
                const int segEndX = beatToPixel(noteStartDisplayBeat + points[p + 1].beat);
                if (pos.x < segStartX || pos.x > segEndX || segEndX <= segStartX)
                    continue;

                // Distance to the curve as it is drawn, not to the straight
                // line between the endpoints: a segment already bent has to be
                // grabbable where it actually is.
                const double relBeat = expressionRelBeatForX(clipId, note, pos.x);
                const double curveY =
                    centerY - evaluatePitchExpression(points, relBeat) * noteHeight_;
                const double distance = std::abs(pos.y - curveY);

                if (distance <= noteHeight_ && distance < bestDistance) {
                    bestDistance = distance;
                    best = ExpressionHit{clipId, i, static_cast<int>(p)};
                }
            }
        }
    }
    return best;
}

std::optional<PianoRollGridComponent::ExpressionHit> PianoRollGridComponent::hitTestExpressionNote(
    juce::Point<int> pos) const {
    auto& clipManager = ClipManager::getInstance();

    std::optional<ExpressionHit> best;
    double bestDistance = std::numeric_limits<double>::max();

    for (ClipId clipId : selectedClipIds_) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip || !clip->isMidi())
            continue;

        for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
            const auto& note = clip->midiNotes[i];
            if (!isEditable(note))
                continue;
            const double noteStartDisplayBeat = noteDisplayBeat(clipId, note);
            const int startX = beatToPixel(noteStartDisplayBeat);
            const int endX = beatToPixel(noteStartDisplayBeat + note.lengthBeats);
            if (pos.x < startX || pos.x >= endX)
                continue;

            // Vertical proximity to the curve at this x (flat center line when
            // the note has no expression yet). Generous capture range so a
            // glide can be grabbed away from the note row, but bounded so
            // clicks far above/below fall through to other notes.
            const double relBeat = expressionRelBeatForX(clipId, note, pos.x);
            const double curveSemitones = evaluatePitchExpression(note.pitchExpression, relBeat);
            const double centerY = noteNumberToY(note.noteNumber) + noteHeight_ * 0.5;
            const double curveY = centerY - curveSemitones * noteHeight_;
            const double distance = std::abs(pos.y - curveY);

            if (distance <= noteHeight_ * 2.0 && distance < bestDistance) {
                bestDistance = distance;
                best = ExpressionHit{clipId, i, -1};
            }
        }
    }
    return best;
}

bool PianoRollGridComponent::handleExpressionMouseDown(const juce::MouseEvent& e) {
    auto& clipManager = ClipManager::getInstance();

    // Right-click: clear glide on the note under the mouse
    if (e.mods.isPopupMenu()) {
        auto hit = hitTestExpressionPoint(e.getPosition());
        if (!hit)
            hit = hitTestExpressionNote(e.getPosition());
        if (!hit)
            return false;

        const auto* clip = clipManager.getClip(hit->clipId);
        if (!clip || hit->noteIndex >= clip->midiNotes.size() ||
            !clip->midiNotes[hit->noteIndex].hasPitchExpression())
            return false;

        juce::PopupMenu menu;
        menu.addItem(1, "Clear Pitch Glide");
        menu.showMenuAsync(juce::PopupMenu::Options(),
                           [this, clipId = hit->clipId, noteIndex = hit->noteIndex](int result) {
                               if (result == 1 && onPitchExpressionChanged)
                                   onPitchExpressionChanged(clipId, noteIndex, {});
                           });
        return true;
    }

    // Block edits on frozen tracks
    {
        const auto* clip = clipManager.getClip(clipId_);
        if (clip) {
            auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
            if (trackInfo && trackInfo->frozen)
                return true;
        }
    }

    // Bend the segment under the cursor (#2198). Ahead of the point grab
    // because the gesture is deliberately usable near a point, and behind the
    // frozen guard because bending is an edit like any other.
    //
    // Alt is the modifier Bitwig uses for this and the one free here: Shift
    // already means "do not snap to semitones" on both of the other gestures.
    if (isBendExpressionGesture(e.mods)) {
        if (auto hit = hitTestExpressionSegment(e.getPosition())) {
            const auto* clip = clipManager.getClip(hit->clipId);
            if (!clip || hit->noteIndex >= clip->midiNotes.size())
                return true;

            expressionClipId_ = hit->clipId;
            expressionNoteIndex_ = hit->noteIndex;
            expressionWorkingPoints_ = clip->midiNotes[hit->noteIndex].pitchExpression;
            expressionTensionSegmentIndex_ = hit->pointIndex;
            expressionDragPointIndex_ = -1;
            isExpressionDragging_ = true;
            repaint();
            return true;
        }
        // Alt with no segment under the cursor does nothing rather than falling
        // through to adding a point: the user asked to bend something.
        return true;
    }

    // Grab an existing point
    if (auto hit = hitTestExpressionPoint(e.getPosition())) {
        const auto* clip = clipManager.getClip(hit->clipId);
        if (!clip || hit->noteIndex >= clip->midiNotes.size())
            return true;

        expressionClipId_ = hit->clipId;
        expressionNoteIndex_ = hit->noteIndex;
        expressionWorkingPoints_ = clip->midiNotes[hit->noteIndex].pitchExpression;
        expressionDragPointIndex_ = hit->pointIndex;
        isExpressionDragging_ = true;
        repaint();
        return true;
    }

    // Add a new point on the note under the mouse
    if (auto hit = hitTestExpressionNote(e.getPosition())) {
        const auto* clip = clipManager.getClip(hit->clipId);
        if (!clip || hit->noteIndex >= clip->midiNotes.size())
            return true;

        const auto& note = clip->midiNotes[hit->noteIndex];

        MidiPitchExpressionPoint newPoint;
        newPoint.beat = expressionRelBeatForX(hit->clipId, note, e.x);
        const double centerY = noteNumberToY(note.noteNumber) + noteHeight_ * 0.5;
        double semitones = (centerY - e.y) / noteHeight_;
        if (!e.mods.isShiftDown())
            semitones = std::round(semitones);
        newPoint.semitones = juce::jlimit(-MAX_PITCH_EXPRESSION_SEMITONES,
                                          MAX_PITCH_EXPRESSION_SEMITONES, semitones);

        expressionClipId_ = hit->clipId;
        expressionNoteIndex_ = hit->noteIndex;
        expressionWorkingPoints_ = note.pitchExpression;

        auto insertIt = std::upper_bound(
            expressionWorkingPoints_.begin(), expressionWorkingPoints_.end(), newPoint,
            [](const auto& a, const auto& b) { return a.beat < b.beat; });
        expressionDragPointIndex_ =
            static_cast<int>(std::distance(expressionWorkingPoints_.begin(), insertIt));
        expressionWorkingPoints_.insert(insertIt, newPoint);
        isExpressionDragging_ = true;
        repaint();
        return true;
    }

    return false;
}

void PianoRollGridComponent::handleExpressionMouseDrag(const juce::MouseEvent& e) {
    if (!isExpressionDragging_)
        return;

    const auto* clip = ClipManager::getInstance().getClip(expressionClipId_);
    if (!clip || expressionNoteIndex_ >= clip->midiNotes.size())
        return;

    const auto& note = clip->midiNotes[expressionNoteIndex_];

    if (expressionTensionSegmentIndex_ >= 0) {
        bendExpressionSegment(note, e);
        return;
    }

    if (expressionDragPointIndex_ < 0 ||
        expressionDragPointIndex_ >= static_cast<int>(expressionWorkingPoints_.size()))
        return;

    auto& point = expressionWorkingPoints_[static_cast<size_t>(expressionDragPointIndex_)];

    // Horizontal: clamp between neighbouring points so ordering is stable
    double minBeat = 0.0;
    double maxBeat = note.lengthBeats;
    if (expressionDragPointIndex_ > 0)
        minBeat = expressionWorkingPoints_[static_cast<size_t>(expressionDragPointIndex_ - 1)].beat;
    if (expressionDragPointIndex_ + 1 < static_cast<int>(expressionWorkingPoints_.size()))
        maxBeat = expressionWorkingPoints_[static_cast<size_t>(expressionDragPointIndex_) + 1].beat;

    const double noteStartDisplayBeat = noteDisplayBeat(expressionClipId_, note);
    point.beat = juce::jlimit(minBeat, maxBeat, pixelToBeat(e.x) - noteStartDisplayBeat);

    // Vertical: semitone offset from the note row, snapped unless Shift
    const double centerY = noteNumberToY(note.noteNumber) + noteHeight_ * 0.5;
    double semitones = (centerY - e.y) / noteHeight_;
    if (!e.mods.isShiftDown())
        semitones = std::round(semitones);
    point.semitones =
        juce::jlimit(-MAX_PITCH_EXPRESSION_SEMITONES, MAX_PITCH_EXPRESSION_SEMITONES, semitones);

    repaint();
}

void PianoRollGridComponent::bendExpressionSegment(const MidiNote& note,
                                                   const juce::MouseEvent& e) {
    const auto index = static_cast<size_t>(expressionTensionSegmentIndex_);

    // The same question the hit test asked before offering the gesture, asked
    // again because the points can move under a live drag.
    if (!pitchExpressionSegmentCanBend(expressionWorkingPoints_, index))
        return;

    auto& left = expressionWorkingPoints_[index];
    const auto& right = expressionWorkingPoints_[index + 1];

    const double span = right.beat - left.beat;
    const double rise = right.semitones - left.semitones;

    const double noteStartDisplayBeat = noteDisplayBeat(expressionClipId_, note);
    const double relBeat = pixelToBeat(e.x) - noteStartDisplayBeat;
    const double t = juce::jlimit(0.0, 1.0, (relBeat - left.beat) / span);

    const double centerY = noteNumberToY(note.noteNumber) + noteHeight_ * 0.5;
    const double semitones = (centerY - e.y) / noteHeight_;

    left.tension = pitchExpressionTensionThrough(t, (semitones - left.semitones) / rise);
    repaint();
}

void PianoRollGridComponent::handleExpressionMouseUp(const juce::MouseEvent& /*e*/) {
    if (!isExpressionDragging_)
        return;

    commitExpressionEdit();

    isExpressionDragging_ = false;
    expressionDragPointIndex_ = -1;
    expressionTensionSegmentIndex_ = -1;
    expressionClipId_ = INVALID_CLIP_ID;
    expressionWorkingPoints_.clear();
    repaint();
}

bool PianoRollGridComponent::handleExpressionDoubleClick(const juce::MouseEvent& e) {
    auto hit = hitTestExpressionPoint(e.getPosition());
    if (!hit)
        return false;

    const auto* clip = ClipManager::getInstance().getClip(hit->clipId);
    if (!clip || hit->noteIndex >= clip->midiNotes.size())
        return true;

    auto points = clip->midiNotes[hit->noteIndex].pitchExpression;
    if (hit->pointIndex >= 0 && hit->pointIndex < static_cast<int>(points.size())) {
        points.erase(points.begin() + hit->pointIndex);
        if (onPitchExpressionChanged)
            onPitchExpressionChanged(hit->clipId, hit->noteIndex, std::move(points));
    }
    return true;
}

void PianoRollGridComponent::commitExpressionEdit() {
    if (expressionClipId_ == INVALID_CLIP_ID || !onPitchExpressionChanged)
        return;

    auto points = expressionWorkingPoints_;
    const auto beatOf = [](const auto& point) { return point.beat; };
    std::ranges::sort(points, {}, beatOf);

    onPitchExpressionChanged(expressionClipId_, expressionNoteIndex_, std::move(points));
}

void PianoRollGridComponent::paintExpressionPointLabel(juce::Graphics& g, const MidiNote& note,
                                                       const MidiPitchExpressionPoint& point,
                                                       juce::Point<float> screen) {
    // Resulting pitch at this point: base note + glide offset
    const double totalPitch = note.noteNumber + point.semitones;
    const int nearestNote = juce::jlimit(0, 127, static_cast<int>(std::round(totalPitch)));
    const int cents = static_cast<int>(std::round((totalPitch - nearestNote) * 100.0));

    juce::String text = juce::MidiMessage::getMidiNoteName(nearestNote, true, true, 3);
    if (cents != 0)
        text << (cents > 0 ? " +" : " ") << cents << "c";

    const auto font = FontManager::getInstance().getUIFont(11.0f);
    const float textWidth = juce::GlyphArrangement::getStringWidth(font, text);
    const float w = textWidth + 10.0f;
    const float h = 16.0f;

    // Above the point, clamped to the visible component bounds
    float x = screen.x - w * 0.5f;
    float y = screen.y - h - 8.0f;
    x = juce::jlimit(0.0f, static_cast<float>(getWidth()) - w, x);
    if (y < 0.0f)
        y = screen.y + 8.0f;

    juce::Rectangle<float> bubble(x, y, w, h);
    g.setColour(ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_TOOLTIP_BACKGROUND)
                    .withAlpha(0xEE / 255.0f));
    g.fillRoundedRectangle(bubble, 3.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::PIANO_ROLL_GRID_SUBDIVISION));
    g.drawRoundedRectangle(bubble, 3.0f, 1.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT));
    g.setFont(font);
    g.drawText(text, bubble, juce::Justification::centred, false);
}

void PianoRollGridComponent::paintPitchExpression(juce::Graphics& g) {
    auto& clipManager = ClipManager::getInstance();

    for (ClipId clipId : clipIds_) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip || !clip->isMidi())
            continue;

        const bool editable = pitchExpressionMode_ && isClipSelected(clipId);
        const juce::Colour curveColour = getColourForClip(clipId).brighter(0.6f);

        for (size_t i = 0; i < clip->midiNotes.size(); ++i) {
            const auto& note = clip->midiNotes[i];
            if (!isEditable(note))
                continue;

            // Use the in-progress working copy for the note being edited
            const bool isEditing =
                isExpressionDragging_ && clipId == expressionClipId_ && i == expressionNoteIndex_;
            const auto& points = isEditing ? expressionWorkingPoints_ : note.pitchExpression;

            if (points.empty() && !editable)
                continue;

            const double noteStartDisplayBeat = noteDisplayBeat(clipId, note);
            const auto startX = static_cast<float>(beatToPixel(noteStartDisplayBeat));
            const auto endX =
                static_cast<float>(beatToPixel(noteStartDisplayBeat + note.lengthBeats));
            const float centerY = static_cast<float>(noteNumberToY(note.noteNumber)) +
                                  static_cast<float>(noteHeight_) * 0.5f;

            auto yForSemitones = [&](double semitones) {
                return centerY - static_cast<float>(semitones * noteHeight_);
            };

            juce::Path path;
            path.startNewSubPath(startX, yForSemitones(evaluatePitchExpression(points, 0.0)));
            for (size_t p = 0; p < points.size(); ++p) {
                const auto px =
                    static_cast<float>(beatToPixel(noteStartDisplayBeat + points[p].beat));
                const float clampedX = juce::jlimit(startX, endX, px);

                // A bent segment is sampled rather than drawn as one line
                // (#2198). Sample count follows the segment's width on screen so
                // a steep bend stays smooth when zoomed in and costs nothing
                // when the note is a few pixels wide.
                const bool bent = p > 0 && std::abs(points[p - 1].tension) >= 0.001;
                if (bent) {
                    const float prevX = juce::jlimit(
                        startX, endX,
                        static_cast<float>(beatToPixel(noteStartDisplayBeat + points[p - 1].beat)));
                    const int samples =
                        juce::jlimit(8, 96, static_cast<int>(std::abs(clampedX - prevX) * 0.5f));
                    for (int sIdx = 1; sIdx < samples; ++sIdx) {
                        const double u = static_cast<double>(sIdx) / samples;
                        const double beat =
                            points[p - 1].beat + (points[p].beat - points[p - 1].beat) * u;
                        path.lineTo(prevX + (clampedX - prevX) * static_cast<float>(u),
                                    yForSemitones(evaluatePitchExpression(points, beat)));
                    }
                }

                path.lineTo(clampedX, yForSemitones(points[p].semitones));
            }
            path.lineTo(endX, yForSemitones(evaluatePitchExpression(points, note.lengthBeats)));

            if (pitchExpressionMode_) {
                const bool flat = points.empty();
                g.setColour(curveColour.withAlpha(flat ? 0.25f : 0.9f));
                g.strokePath(path, juce::PathStrokeType(flat ? 1.0f : 2.0f));

                if (editable) {
                    for (size_t p = 0; p < points.size(); ++p) {
                        auto screen = expressionPointToScreen(clipId, note, points[p]);
                        const float r = 3.5f;
                        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT));
                        g.fillEllipse(screen.x - r, screen.y - r, r * 2.0f, r * 2.0f);
                        g.setColour(curveColour.darker(0.6f));
                        g.drawEllipse(screen.x - r, screen.y - r, r * 2.0f, r * 2.0f, 1.0f);

                        // Pitch value label on the dragged or hovered point
                        const bool isDraggedPoint =
                            isEditing && static_cast<int>(p) == expressionDragPointIndex_;
                        const bool isHoveredPoint =
                            !isExpressionDragging_ && hoveredExpressionPoint_ &&
                            *hoveredExpressionPoint_ ==
                                ExpressionHit{clipId, i, static_cast<int>(p)};
                        if (isDraggedPoint || isHoveredPoint)
                            paintExpressionPointLabel(g, note, points[p], screen);
                    }
                }
            } else if (!points.empty()) {
                // Subtle reminder that this note carries a glide
                g.setColour(curveColour.withAlpha(0.35f));
                g.strokePath(path, juce::PathStrokeType(1.5f));
            }
        }
    }
}

}  // namespace magda
