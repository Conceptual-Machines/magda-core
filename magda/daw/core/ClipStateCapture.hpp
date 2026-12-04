// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <vector>

#include "ClipInfo.hpp"
#include "EditOperation.hpp"
#include "UndoManager.hpp"

namespace magda {

/**
 * @brief The clips a command can touch, as they were before it and after it.
 *
 * Its form is one clips.applyStates call each way: the clips that changed or appeared at their
 * new state and the ones that went away removed, and the reverse (#3522). A watched clip brings
 * its link-group siblings, which share its content.
 */
class ClipStateCapture {
  public:
    ClipStateCapture() = default;
    explicit ClipStateCapture(ClipId clipId);

    void watchClip(ClipId clipId);
    /// Every clip on the track, so a clip that a move trims, splits off or deletes is seen.
    void watchTrack(TrackId trackId);
    /// The clips on @p trackIds, or every clip when it is empty, as a timeline edit takes them.
    void watchTracks(const std::vector<TrackId>& trackIds);
    void watchAll();

    /// The first call records the clips; later ones, on redo, keep that record.
    void captureBefore();
    void captureAfter();
    /// A merged command's after-state replaces this one's.
    void adoptAfter(const ClipStateCapture& later);

    /// Empty until captureBefore() ran.
    std::optional<EditForm> form() const;
    /// Whether the clips differ between the two captures.
    bool changed() const;
    bool hasAfter() const {
        return before_.has_value() && afterCaptured_;
    }
    /// Put the clips back as captureBefore() or captureAfter() found them, ids included.
    void restoreBefore() const;
    void restoreAfter() const;
    /// form(), led by sources.restore for the files the clips after it play (#3543).
    std::optional<EditForm> formWithSources() const;

  private:
    std::vector<ClipInfo> read() const;

    std::vector<ClipId> clipIds_;
    std::vector<TrackId> trackIds_;
    bool all_ = false;
    std::optional<std::vector<ClipInfo>> before_;
    std::vector<ClipInfo> after_;
    bool afterCaptured_ = false;
};

/// The clips.applyStates calls taking @p before to @p after and back.
EditForm clipStatesForm(const std::vector<ClipInfo>& before, const std::vector<ClipInfo>& after);
/// clipStatesForm(), led by sources.restore for the files the changed clips play (#3543).
EditForm clipStatesWithSourcesForm(const std::vector<ClipInfo>& before,
                                   const std::vector<ClipInfo>& after);

/// Set each of @p states as its clip, creating the ones missing, and delete @p remove.
void applyClipStates(const std::vector<ClipInfo>& states, const std::vector<ClipId>& remove);

/**
 * @brief A clip edit whose form is the state of its clip before and after.
 *
 * Subclasses implement apply() and mergeFrom() in place of execute() and mergeWith().
 */
class ClipEditCommand : public UndoableCommand {
  public:
    void execute() final {
        states_.captureBefore();
        apply();
        states_.captureAfter();
    }
    void mergeWith(const UndoableCommand* other) final {
        mergeFrom(other);
        states_.adoptAfter(static_cast<const ClipEditCommand*>(other)->states_);
    }
    std::optional<EditForm> editForm() const override {
        return states_.form();
    }

  protected:
    explicit ClipEditCommand(ClipId clipId) : states_(clipId) {}

    virtual void apply() = 0;
    virtual void mergeFrom(const UndoableCommand* /*other*/) {}

    ClipStateCapture& states() {
        return states_;
    }
    bool changedClips() const {
        return states_.changed();
    }

  private:
    ClipStateCapture states_;
};

/**
 * @brief The MIDI events of the clips a command edits, before it and after it.
 *
 * Its form is one clips.setMidiEvents call per clip that changed, events keeping their ids
 * (#3523). Link-group siblings follow their clip on both copies, so they are not watched.
 */
class MidiEventCapture {
  public:
    void watch(ClipId clipId);
    /// The first call records the events; later ones, on redo, keep that record.
    void captureBefore();
    void captureAfter();
    void adoptAfter(const MidiEventCapture& later);
    /// Empty until captureBefore() ran.
    std::optional<EditForm> form() const;

  private:
    using States = std::vector<std::pair<ClipId, MidiEventState>>;
    States read() const;

    std::vector<ClipId> clipIds_;
    std::optional<States> before_;
    States after_;
};

/// The clips.setMidiEvents call that gives @p clipId the events of @p state.
EditOperation setMidiEventsOperation(ClipId clipId, const MidiEventState& state);

/** @brief A MIDI event edit whose form is its clip's events before and after (#3523). */
class MidiEditCommand : public UndoableCommand {
  public:
    void execute() final {
        events_.captureBefore();
        apply();
        events_.captureAfter();
    }
    void mergeWith(const UndoableCommand* other) final {
        mergeFrom(other);
        events_.adoptAfter(static_cast<const MidiEditCommand*>(other)->events_);
    }
    std::optional<EditForm> editForm() const override {
        return events_.form();
    }

  protected:
    explicit MidiEditCommand(ClipId clipId) {
        events_.watch(clipId);
    }

    virtual void apply() = 0;
    virtual void mergeFrom(const UndoableCommand* /*other*/) {}

    MidiEventCapture& events() {
        return events_;
    }

  private:
    MidiEventCapture events_;
};

/** @brief Sets clips to given states and deletes others, as one undo step (#3522). */
class ApplyClipStatesCommand : public UndoableCommand {
  public:
    ApplyClipStatesCommand(std::vector<ClipInfo> states, std::vector<ClipId> remove);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Apply Clip States";
    }
    std::optional<EditForm> editForm() const override {
        return capture_.form();
    }

  private:
    std::vector<ClipInfo> states_;
    std::vector<ClipId> remove_;
    std::vector<ClipInfo> before_;
    std::vector<ClipId> created_;
    ClipStateCapture capture_;
};

}  // namespace magda
