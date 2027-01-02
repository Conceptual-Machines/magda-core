// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <vector>

#include "AutomationStateCapture.hpp"
#include "ClipInfo.hpp"
#include "ReferenceImpact.hpp"
#include "RestoreCommands.hpp"
#include "TrackManager.hpp"
#include "UndoManager.hpp"

namespace magda {

/**
 * @brief Command for creating a new track
 */
class CreateTrackCommand : public UndoableCommand {
  public:
    /// @p trackId, when given, is the new track's id; a taken id creates nothing.
    explicit CreateTrackCommand(TrackType type = TrackType::Media,
                                juce::String name = juce::String(),
                                TrackId afterTrackId = INVALID_TRACK_ID,
                                TrackId trackId = INVALID_TRACK_ID);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override;
    std::optional<EditForm> editForm() const override;

    TrackId getCreatedTrackId() const {
        return createdTrackId_;
    }

  private:
    TrackType type_;
    juce::String name_;
    TrackId afterTrackId_ = INVALID_TRACK_ID;
    TrackId requestedTrackId_ = INVALID_TRACK_ID;
    TrackId createdTrackId_ = INVALID_TRACK_ID;
    juce::String createdName_;
    /// The track went after afterTrackId_; a master or missing anchor leaves it appended.
    bool placedAfter_ = false;
    bool executed_ = false;
};

/** Replace a preflighted set of track routes as one undoable graph edit. */
class SetTrackRoutingCommand : public UndoableCommand {
  public:
    SetTrackRoutingCommand(std::vector<TrackRoutingState> before,
                           std::vector<TrackRoutingState> after);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Track Routing";
    }
    std::optional<EditForm> editForm() const override;

    bool didApply() const {
        return applied_;
    }

  private:
    std::vector<TrackRoutingState> before_;
    std::vector<TrackRoutingState> after_;
    bool applied_ = false;
};

/** Replace one track's complete send set as a single undoable graph edit. */
class SetTrackSendsCommand : public UndoableCommand {
  public:
    SetTrackSendsCommand(TrackId trackId, std::vector<SendInfo> before,
                         std::vector<SendInfo> after);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Track Sends";
    }
    std::optional<EditForm> editForm() const override;

    bool didApply() const {
        return applied_;
    }

  private:
    void remapTargets(const std::vector<SendInfo>& from, const std::vector<SendInfo>& to);

    TrackId trackId_ = INVALID_TRACK_ID;
    std::vector<SendInfo> before_;
    std::vector<SendInfo> after_;
    bool applied_ = false;
};

/** Create the singleton chord track when it is absent. */
class EnsureChordTrackCommand : public UndoableCommand {
  public:
    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Ensure Chord Track";
    }

    TrackId getChordTrackId() const {
        return chordTrackId_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    TrackId chordTrackId_ = INVALID_TRACK_ID;
    bool created_ = false;
    /// The track the first run made, so a redo restores it with its id (#3540).
    std::optional<TrackRestore> made_;
};

/** Create and fully populate one track from a saved track-chain preset. */
class CreateTrackFromPresetCommand : public UndoableCommand {
  public:
    CreateTrackFromPresetCommand(TrackInfo presetTrack, juce::String name);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Create Track from Preset";
    }

    TrackId getCreatedTrackId() const {
        return createdTrackId_;
    }
    /// The track it made, restored whole on a copy (#3524).
    std::optional<EditForm> editForm() const override;

  private:
    TrackInfo presetTrack_;
    juce::String name_;
    TrackId createdTrackId_ = INVALID_TRACK_ID;
    TrackInfo materialisedTrack_;
    TrackRestorePosition materialisedPosition_;
    bool hasMaterialisedTrack_ = false;
    bool executed_ = false;
};

/// Delete @p trackIds as one undo step. The master is skipped.
void deleteTracks(const std::vector<TrackId>& trackIds);

/**
 * @brief Delete Track from a context menu opened on @p clicked.
 *
 * Deletes the whole selection when @p clicked is part of it (#2904), otherwise
 * @p clicked alone.
 */
void deleteTracksFromMenu(TrackId clicked);

/**
 * @brief Moves @p trackIds, as one undo step, to sit before @p beforeId under @p parentId.
 *
 * An invalid parent is the top level and an invalid before is the parent's end.
 * @p beforeId must not be one of the tracks moving.
 */
void moveTracksToPlace(const std::vector<TrackId>& trackIds, TrackId parentId, TrackId beforeId);

/**
 * @brief Add Chord Track from a menu, as one undo step with the separator after it
 * when Config::getSeparatorAfterChordTrack() asks for one (#3228).
 */
void addChordTrackFromMenu();

/** @brief ensureChordTrack() for a gesture that needs one, with the same separator. */
TrackId ensureChordTrackWithSeparator();

/**
 * @brief Command for deleting a track
 */
class DeleteTrackCommand : public UndoableCommand {
  public:
    explicit DeleteTrackCommand(TrackId trackId);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Delete Track";
    }
    std::optional<EditForm> editForm() const override;

  private:
    TrackId trackId_;
    /// The whole subtree, in the order it stood in the project, and what the deletion cleared
    /// on the tracks that outlived it: their sends into the subtree, their inputs listening to
    /// it, their sidechains on it (#2229).
    TrackRestore stored_;
    bool executed_ = false;
};

/**
 * @brief Command for duplicating a track
 */
class DuplicateTrackCommand : public UndoableCommand {
  public:
    explicit DuplicateTrackCommand(TrackId sourceTrackId, bool duplicateContent = true,
                                   bool duplicateDevices = true);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        if (duplicateContent_ && duplicateDevices_)
            return "Duplicate Track";
        if (!duplicateContent_ && duplicateDevices_)
            return "Duplicate Track Without Content";
        if (duplicateContent_ && !duplicateDevices_)
            return "Duplicate Track Content Only";
        return "Duplicate Track (Empty)";
    }

    TrackId getDuplicatedTrackId() const {
        return duplicatedTrackId_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    TrackId sourceTrackId_;
    bool duplicateContent_;
    bool duplicateDevices_;
    TrackId duplicatedTrackId_ = INVALID_TRACK_ID;
    /// What the first run actually made, ids and position included.
    ///
    /// A redo restores this rather than duplicating again. Duplicating again
    /// allocates a fresh TrackId and fresh device, rack and chain ids, so an
    /// undo followed by a redo would orphan every link, automation lane and
    /// alias made against the first duplicate -- the same reason a paste
    /// replays what it materialised and a wrap reuses its rack's id (#2229).
    TrackInfo storedTrack_;
    std::vector<ClipInfo> storedClips_;
    /// The source's automation lanes as the duplicate got them, ids included (#3752).
    std::vector<AutomationLaneState> storedLanes_;
    TrackRestorePosition storedPosition_;
    bool executed_ = false;
};

/**
 * @brief Command for adding a device to an existing track
 */
class AddDeviceToTrackCommand : public UndoableCommand {
  public:
    AddDeviceToTrackCommand(TrackId trackId, DeviceInfo device);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add Device to Track";
    }
    std::optional<EditForm> editForm() const override;

    DeviceId getCreatedDeviceId() const {
        return createdDeviceId_;
    }

  private:
    TrackId trackId_;
    DeviceInfo device_;
    DeviceId createdDeviceId_ = INVALID_DEVICE_ID;
    /// Set instead of createdDeviceId_ when device_ is a rack device.
    RackId createdRackId_ = INVALID_RACK_ID;
    /// What the add made and where, published as its restore (#3525).
    ChainElement materialised_;
    int index_ = -1;
    bool executed_ = false;
};

/**
 * @brief Command for moving a chain element within/between track and rack chains.
 */
class MoveChainElementCommand : public UndoableCommand {
  public:
    MoveChainElementCommand(ChainNodePath sourceElementPath, ChainNodePath destinationChainPath,
                            int insertIndex);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Move Chain Element";
    }
    std::optional<EditForm> editForm() const override;

    bool didMove() const {
        return executed_;
    }

  private:
    ChainNodePath buildMovedPath(const ChainNodePath& destinationChainPath) const;

    /// Where undo puts the element, taken while the model is as the move left it.
    int undoDropIndex_ = -1;

    ChainNodePath sourceElementPath_;
    ChainNodePath destinationChainPath_;
    ChainNodePath undoChainPath_;
    ChainNodePath movedElementPath_;
    int insertIndex_ = 0;
    int undoIndex_ = -1;
    ChainStepType sourceType_ = ChainStepType::Device;
    int sourceId_ = INVALID_DEVICE_ID;
    bool executed_ = false;
};

/**
 * @brief Command for moving multiple chain elements as one undoable step.
 */
class MoveChainElementsCommand : public UndoableCommand {
  public:
    MoveChainElementsCommand(std::vector<ChainNodePath> sourceElementPaths,
                             ChainNodePath destinationChainPath, int insertIndex);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Move Chain Elements";
    }
    /// Each move in turn; the inverse undoes them last to first.
    std::optional<EditForm> editForm() const override;

    bool didMove() const {
        return executed_;
    }

  private:
    struct MovedElementRecord {
        ChainNodePath originalPath;
        ChainNodePath originalParentPath;
        int originalIndex = -1;
        ChainStepType type = ChainStepType::Device;
        int id = INVALID_DEVICE_ID;
    };

    std::vector<ChainNodePath> sourceElementPaths_;
    ChainNodePath destinationChainPath_;
    int insertIndex_ = 0;
    std::vector<std::unique_ptr<MoveChainElementCommand>> commands_;
    std::vector<MovedElementRecord> movedElements_;
    bool executed_ = false;
};

class PasteChainElementsCommand : public UndoableCommand {
  public:
    PasteChainElementsCommand(ChainNodePath destinationChainPath,
                              std::vector<ChainElement> elements, int insertIndex);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Paste Chain Elements";
    }
    std::optional<EditForm> editForm() const override;

    bool didPaste() const {
        return executed_;
    }

  private:
    ChainNodePath destinationChainPath_;
    std::vector<ChainElement> templateElements_;
    /// What the first execute actually produced, ids included.
    ///
    /// A redo replays this rather than re-copying the template: the template is
    /// re-keyed on the way in, so re-deriving it would give every pasted device
    /// a fresh id and orphan the links, automation lanes and aliases made
    /// against the first paste (#2221).
    std::vector<ChainElement> materialised_;
    std::vector<ChainNodePath> insertedPaths_;
    int insertIndex_ = 0;
    /// The index the elements actually went in at.
    int insertedAt_ = 0;
    bool executed_ = false;
};

class WrapChainElementsInRackCommand : public UndoableCommand {
  public:
    /// @p rackId and @p chainId, when valid, are the new rack's and its chain's ids.
    explicit WrapChainElementsInRackCommand(std::vector<ChainNodePath> sourceElementPaths,
                                            juce::String rackName = "Rack",
                                            RackId rackId = INVALID_RACK_ID,
                                            ChainId chainId = INVALID_CHAIN_ID);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add Devices to New Rack";
    }
    std::optional<EditForm> editForm() const override;

    bool didWrap() const {
        return executed_;
    }

  private:
    std::vector<ChainNodePath> sourceElementPaths_;
    juce::String rackName_;
    ChainNodePath sourceChainPath_;
    RackId rackId_ = INVALID_RACK_ID;
    ChainId chainId_ = INVALID_CHAIN_ID;
    int sourceIndex_ = -1;
    /// Where each wrapped element stood, ascending.
    ///
    /// A selection need not be contiguous. Remembering only the lowest index and
    /// reinserting everything from there closed the gaps, so wrapping the first
    /// and third of three and undoing reordered the chain (#2221).
    std::vector<int> sourceIndices_;
    /// What undo does, as operations: each child back to its index, then the rack removed.
    std::optional<std::vector<EditOperation>> unwrap_;
    bool executed_ = false;
};

class SetMacroNameCommand : public UndoableCommand {
  public:
    SetMacroNameCommand(ChainNodePath path, int macroIndex, juce::String newName);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Rename Macro";
    }
    std::optional<EditForm> editForm() const override;

  private:
    void applyName(const juce::String& name);

    ChainNodePath path_;
    int macroIndex_ = -1;
    juce::String oldName_;
    juce::String newName_;
    bool valid_ = false;
};

/** @brief A modulator's curve, put back as it was on undo. */
class SetModCurveCommand : public UndoableCommand {
  public:
    SetModCurveCommand(ChainNodePath ownerPath, int modIndex, CurvePreset beforePreset,
                       std::vector<CurvePointData> beforePoints, CurvePreset afterPreset,
                       std::vector<CurvePointData> afterPoints, juce::String description);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return description_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath ownerPath_;
    int modIndex_ = -1;
    CurvePreset beforePreset_ = CurvePreset::Custom;
    std::vector<CurvePointData> beforePoints_;
    CurvePreset afterPreset_ = CurvePreset::Custom;
    std::vector<CurvePointData> afterPoints_;
    juce::String description_;
};

/** @brief An edit of an Articulations modulator's keys, names or states (#3922). */
class EditModArticulationsCommand : public UndoableCommand {
  public:
    using Change = std::function<void(ModInfo&)>;

    /// @p change and @p undo each take the modulator as it is then, so a target set in between
    /// by turning a knob stays.
    EditModArticulationsCommand(ChainNodePath ownerPath, int modIndex, Change change, Change undo,
                                juce::String description);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return description_;
    }

  private:
    ChainNodePath ownerPath_;
    int modIndex_ = -1;
    Change change_;
    Change undo_;
    juce::String description_;
};

class SetModNameCommand : public UndoableCommand {
  public:
    SetModNameCommand(ChainNodePath path, int modIndex, juce::String newName);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Rename Modulator";
    }
    std::optional<EditForm> editForm() const override;

  private:
    void applyName(const juce::String& name);

    ChainNodePath path_;
    int modIndex_ = -1;
    juce::String oldName_;
    juce::String newName_;
    bool valid_ = false;
};

/**
 * @brief Command for creating a new track with a device (single undo step)
 */
class CreateTrackWithDeviceCommand : public UndoableCommand {
  public:
    CreateTrackWithDeviceCommand(juce::String trackName, TrackType type, DeviceInfo device);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Create Track with Plugin";
    }

    TrackId getCreatedTrackId() const {
        return createdTrackId_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    juce::String trackName_;
    TrackType type_;
    DeviceInfo device_;
    TrackId createdTrackId_ = INVALID_TRACK_ID;
    DeviceId createdDeviceId_ = INVALID_DEVICE_ID;
    bool executed_ = false;
    /// The track the first run made, so a redo restores it with its ids (#3540).
    std::optional<TrackRestore> made_;
};

/**
 * @brief Add a device anywhere in the chain tree, addressed by path.
 *
 * The track-level `AddDeviceToTrackCommand` above cannot reach into a rack, and
 * a `(trackId, rackId, chainId)` triple stops at one level of nesting. This
 * takes the parent path — track-level for the main FX chain, a chain path at
 * any depth, or one of the two flat sections — so anything the model can
 * express is reachable (#2232).
 */
class AddDeviceByPathCommand : public UndoableCommand {
  public:
    AddDeviceByPathCommand(ChainNodePath parentPath, DeviceInfo device, int insertIndex = -1);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add Device";
    }
    std::optional<EditForm> editForm() const override;

    DeviceId getCreatedDeviceId() const {
        return createdDeviceId_;
    }

    /** Path of the device this command created, invalid until it has run. */
    const ChainNodePath& getCreatedDevicePath() const {
        return createdDevicePath_;
    }

  private:
    ChainNodePath parentPath_;
    DeviceInfo device_;
    int insertIndex_ = -1;
    DeviceId createdDeviceId_ = INVALID_DEVICE_ID;
    ChainNodePath createdDevicePath_;
    /// What the first run actually made, replayed by a redo rather than added
    /// again. The add path stamps a fresh DeviceId, so re-adding would give the
    /// device a different identity each time round the stack and orphan
    /// everything named against the first one -- the reason paste and wrap
    /// replay what they materialised (#2228).
    DeviceInfo materialised_;
    bool executed_ = false;
};

/** Stage a replacement, then atomically exchange it with a device in the same slot. */
class ReplaceDeviceByPathCommand : public UndoableCommand {
  public:
    ReplaceDeviceByPathCommand(ChainNodePath devicePath, DeviceInfo replacement,
                               std::vector<ReferenceTargetMapping> referenceRemaps = {},
                               std::optional<DeviceInfo> presetState = std::nullopt,
                               std::optional<juce::File> pluginPresetFile = std::nullopt);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Replace Device";
    }
    bool didMutate() const override {
        return executed_;
    }
    std::optional<EditForm> editForm() const override;

    const ChainNodePath& getReplacementPath() const {
        return replacementPath_;
    }

    /// Puts @p replacement, as it was materialised, at @p replacementPath in place of the
    /// device at @p devicePath, with @p referenceRemaps already naming it (#3525).
    static std::unique_ptr<ReplaceDeviceByPathCommand> replaying(
        ChainNodePath devicePath, ChainNodePath replacementPath, DeviceInfo replacement, int index,
        std::vector<ReferenceTargetMapping> referenceRemaps);

  private:
    ChainNodePath devicePath_;
    ChainNodePath parentPath_;
    ChainNodePath replacementPath_;
    DeviceInfo replacement_;
    DeviceInfo previousDevice_;
    DeviceInfo materialisedReplacement_;
    std::vector<ReferenceTargetMapping> referenceRemaps_;
    std::optional<DeviceInfo> presetState_;
    std::optional<juce::File> pluginPresetFile_;
    int insertIndex_ = -1;
    bool captured_ = false;
    /// A replay takes the replaced device's state when it first runs.
    bool needsPrevious_ = false;
    bool executed_ = false;
};

/** Set one device's bypass state while preserving delta-solo across undo. */
class SetDeviceBypassedCommand : public UndoableCommand {
  public:
    /// @p deltaSolo, when given, is set after the bypass, which clears it.
    SetDeviceBypassedCommand(ChainNodePath devicePath, bool bypassed,
                             std::optional<bool> deltaSolo = std::nullopt);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return bypassed_ ? "Bypass Device" : "Enable Device";
    }
    std::optional<EditForm> editForm() const override;

    bool didSet() const {
        return executed_;
    }

  private:
    ChainNodePath devicePath_;
    bool bypassed_ = false;
    std::optional<bool> deltaSolo_;
    bool deltaSoloAfter_ = false;
    bool previousBypassed_ = false;
    bool previousDeltaSolo_ = false;
    bool captured_ = false;
    bool executed_ = false;
};

/** Atomically replace one path-addressed device or rack sidechain configuration. */
class SetSidechainConfigCommand : public UndoableCommand {
  public:
    SetSidechainConfigCommand(ChainNodePath ownerPath, SidechainConfig sidechain);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Sidechain";
    }
    bool didMutate() const override {
        return executed_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath ownerPath_;
    SidechainConfig sidechain_;
    SidechainConfig previous_;
    bool captured_ = false;
    bool executed_ = false;
};

/** Replace one device's state while keeping its identity and slot. */
class ApplyDevicePresetCommand : public UndoableCommand {
  public:
    ApplyDevicePresetCommand(ChainNodePath devicePath, DeviceInfo presetState,
                             std::vector<std::pair<int, int>> parameterRemaps = {});

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Apply Device Preset";
    }
    std::optional<EditForm> editForm() const override;

    bool didApply() const {
        return executed_;
    }

  private:
    ChainNodePath devicePath_;
    DeviceInfo presetState_;
    DeviceInfo previousState_;
    std::vector<std::pair<int, int>> parameterRemaps_;
    bool captured_ = false;
    bool applied_ = false;
    bool executed_ = false;
};

/** An edit to an External Insert: its routing, its CC knobs and the parameters holding their
 *  values, which undo puts back as they were (#3164). */
class EditInsertCommand : public UndoableCommand {
  public:
    EditInsertCommand(ChainNodePath devicePath, juce::String description,
                      std::function<void(DeviceInfo&)> edit);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return description_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    void apply(const DeviceInfo& state);

    ChainNodePath devicePath_;
    juce::String description_;
    std::function<void(DeviceInfo&)> edit_;
    DeviceInfo previousState_;
    DeviceInfo editedState_;
    bool captured_ = false;
    bool executed_ = false;
};

/** Replace a track's preset-owned chain state while preserving the track itself. */
class ApplyTrackPresetCommand : public UndoableCommand {
  public:
    ApplyTrackPresetCommand(TrackId trackId, TrackInfo presetState,
                            std::vector<ReferenceTargetMapping> referenceRemaps = {});

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Apply Track Preset";
    }
    std::optional<EditForm> editForm() const override;

    bool didApply() const {
        return executed_;
    }

  private:
    TrackId trackId_ = INVALID_TRACK_ID;
    TrackInfo presetState_;
    TrackInfo previousState_;
    std::vector<ReferenceTargetMapping> referenceRemaps_;
    bool captured_ = false;
    bool applied_ = false;
    bool executed_ = false;
};

/** Add a rack to the track FX chain or to a rack chain at any depth. */
class AddRackByPathCommand : public UndoableCommand {
  public:
    AddRackByPathCommand(ChainNodePath parentPath, juce::String name);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add Rack";
    }
    std::optional<EditForm> editForm() const override;

    RackId getCreatedRackId() const {
        return createdRackId_;
    }

  private:
    ChainNodePath parentPath_;
    ChainNodePath createdRackPath_;
    juce::String name_;
    RackId createdRackId_ = INVALID_RACK_ID;
    RackInfo materialisedRack_;
    int insertIndex_ = -1;
    bool hasMaterialisedRack_ = false;
    bool executed_ = false;
};

/** Add a chain to a rack at any depth. */
class AddChainByPathCommand : public UndoableCommand {
  public:
    AddChainByPathCommand(ChainNodePath rackPath, juce::String name);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add Rack Chain";
    }
    std::optional<EditForm> editForm() const override;

    ChainId getCreatedChainId() const {
        return createdChainId_;
    }

  private:
    ChainNodePath rackPath_;
    ChainNodePath createdChainPath_;
    juce::String name_;
    ChainId createdChainId_ = INVALID_CHAIN_ID;
    ChainInfo materialisedChain_;
    int insertIndex_ = -1;
    bool hasMaterialisedChain_ = false;
    /// The rack's bands before and after, which a chain added to a multiband rack splits.
    std::vector<Crossover> crossoversBefore_;
    std::vector<Crossover> crossoversAfter_;
    bool executed_ = false;
};

/** Split one band of a multiband rack at its centre; the upper half is a new, empty band. */
class SplitRackBandCommand : public UndoableCommand {
  public:
    SplitRackBandCommand(ChainNodePath rackPath, int band);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Split Band";
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath rackPath_;
    int band_ = 0;
    ChainInfo createdChain_;
    bool hasCreatedChain_ = false;
    std::vector<Crossover> crossoversBefore_;
    std::vector<Crossover> crossoversAfter_;
    bool executed_ = false;
};

struct RackPropertyPatch {
    std::optional<bool> bypassed;
    /// Set after bypassed, which clears it.
    std::optional<bool> deltaSolo;
    std::optional<float> volumeDb;
    std::optional<float> chainSelector;
    std::optional<std::vector<Crossover>> crossovers;
    std::optional<VariationOrder> variationOrder;
    std::optional<bool> cutRepeats;
    std::optional<bool> variationKeys;
    std::optional<int> variationKey;
    std::optional<bool> multichannel;
    std::optional<int> liveChannel;
    std::optional<bool> liveByMidiChannel;
};

/** Apply one atomic rack property patch at any nesting depth. */
class SetRackPropertiesByPathCommand : public UndoableCommand {
  public:
    SetRackPropertiesByPathCommand(ChainNodePath rackPath, RackPropertyPatch patch);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Update Rack";
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath rackPath_;
    RackPropertyPatch patch_;
    bool deltaSoloAfter_ = false;
    bool previousBypassed_ = false;
    bool previousDeltaSolo_ = false;
    float previousVolumeDb_ = 0.0f;
    float previousChainSelector_ = 0.0f;
    std::vector<Crossover> previousCrossovers_;
    VariationOrder previousVariationOrder_ = VariationOrder::Forward;
    bool previousCutRepeats_ = false;
    bool previousVariationKeys_ = false;
    int previousVariationKey_ = 0;
    bool previousMultichannel_ = false;
    int previousLiveChannel_ = 0;
    bool previousLiveByMidiChannel_ = false;
    bool captured_ = false;
    bool executed_ = false;
};

struct ChainPropertyPatch {
    std::optional<juce::String> name;
    std::optional<int> outputIndex;
    std::optional<bool> muted;
    std::optional<bool> solo;
    std::optional<bool> bypassed;
    std::optional<float> volumeDb;
    std::optional<float> pan;
    std::optional<ChainZones> zones;
    std::optional<ChainNoteDelay> noteDelay;
    std::optional<int> variation;
    std::optional<std::uint32_t> colour;
};

/** Apply one atomic chain property patch at any nesting depth. */
class SetChainPropertiesByPathCommand : public UndoableCommand {
  public:
    SetChainPropertiesByPathCommand(ChainNodePath chainPath, ChainPropertyPatch patch);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Update Rack Chain";
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath chainPath_;
    ChainPropertyPatch patch_;
    ChainInfo previous_;
    /// The clips that called an articulation by the chain's old name (#3921).
    std::vector<std::unique_ptr<UndoableCommand>> clipRenames_;
    bool captured_ = false;
    bool executed_ = false;
};

/// Records a note delay drag, already applied step by step, as one undo step back to @p starts.
void recordChainNoteDelayDrag(const std::vector<std::pair<ChainNodePath, ChainNoteDelay>>& starts);

/**
 * @brief Remove a device addressed by path, restoring it in place on undo.
 *
 * Captures the plugin's live state before removal so undo restores the device
 * as it sounded, not as it was first added.
 */
class RemoveDeviceByPathCommand : public UndoableCommand {
  public:
    explicit RemoveDeviceByPathCommand(const ChainNodePath& devicePath);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Remove Device";
    }

    bool didRemove() const {
        return executed_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath devicePath_;
    ChainNodePath parentPath_;
    DeviceInfo savedDevice_;
    int savedIndex_ = -1;
    bool executed_ = false;
};

/**
 * @brief Remove a rack addressed by path, restoring the whole subtree on undo.
 *
 * The chain view used to call `removeRackFromChainByPath()` straight off the
 * model, so deleting a rack -- with every device, nested rack, macro and mod it
 * held -- could not be undone at all. It was the one operation the structural
 * matrix had to exclude by name rather than assert (#2232).
 *
 * Captures the live plugin state of every device beneath the rack first, so
 * undo restores them as they sounded, and restores under the ids they had so
 * the links naming them still resolve.
 */
class RemoveRackByPathCommand : public UndoableCommand {
  public:
    explicit RemoveRackByPathCommand(const ChainNodePath& rackPath);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Remove Rack";
    }

    bool didRemove() const {
        return executed_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath rackPath_;
    ChainNodePath parentPath_;
    RackInfo savedRack_;
    int savedIndex_ = -1;
    bool executed_ = false;
};

/**
 * @brief Remove one chain from a rack, restoring it in place on undo.
 *
 * Same gap as the rack above, one level down: the chain row's X went straight
 * to `removeChainByPath()`, and a chain carries devices (#2232).
 */
class RemoveChainByPathCommand : public UndoableCommand {
  public:
    explicit RemoveChainByPathCommand(const ChainNodePath& chainPath);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Remove Chain";
    }

    bool didRemove() const {
        return executed_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath chainPath_;
    ChainNodePath rackPath_;
    ChainInfo savedChain_;
    int savedIndex_ = -1;
    /// A multiband rack's crossovers, which the removal merged one of away.
    std::vector<Crossover> savedCrossovers_;
    bool executed_ = false;
};

}  // namespace magda
