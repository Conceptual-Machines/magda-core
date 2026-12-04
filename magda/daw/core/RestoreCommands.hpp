// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <optional>
#include <vector>

#include "ClipInfo.hpp"
#include "DeviceInfo.hpp"
#include "EditOperation.hpp"
#include "TrackManager.hpp"
#include "UndoManager.hpp"

namespace magda {

/// How an operation names a device path; the Remote API installs its wire form (#3524).
void setDevicePathWriter(std::function<juce::var(const ChainNodePath&)> writer);
/// Void until a writer is installed.
juce::var devicePathParam(const ChainNodePath& path);

/** @brief A track that was deleted, with where it stood and the clips it held. */
struct RestoredTrack {
    TrackInfo track;
    /// Where it stood in the project and among its group's children.
    TrackRestorePosition position;
    std::vector<ClipInfo> clips;
};

/** @brief A deleted track subtree and the routing the deletion cleared outside it. */
struct TrackRestore {
    TrackId rootId = INVALID_TRACK_ID;
    std::vector<RestoredTrack> tracks;
    ExternalTrackRouting routing;
};

/// @p trackId and everything under it, ordered by their places in the project.
std::vector<RestoredTrack> collectTrackSubtree(TrackId trackId);
/// Put the tracks back where they stood, then the routing that named them.
void restoreTracks(const TrackRestore& restore);

/// The tracks.restore call that puts @p restore back.
EditOperation tracksRestoreOperation(const TrackRestore& restore);
/// Restore @p restore forward, delete its root back: the form of an edit that made the tracks.
EditForm trackCreationForm(const TrackRestore& restore);
/// Reads tracks.restore params; nullopt with @p error set when a part does not decode.
std::optional<TrackRestore> readTrackRestore(const juce::var& params, juce::String& error);

/** @brief Recreates deleted tracks with their ids, as one undo step (#3524). */
class RestoreTracksCommand : public UndoableCommand {
  public:
    explicit RestoreTracksCommand(TrackRestore restore);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Restore Track";
    }
    std::optional<EditForm> editForm() const override;

  private:
    TrackRestore restore_;
    bool executed_ = false;
};

/// Put @p device back at @p devicePath, as element @p index of its chain, under its own id.
bool restoreDeviceAt(const ChainNodePath& devicePath, const DeviceInfo& device, int index);

/// devices.remove at @p devicePath, and the devices.restore that undoes it; nullopt without a
/// path writer.
std::optional<EditForm> deviceRemovalForm(const ChainNodePath& devicePath, int index,
                                          const DeviceInfo& device);

/// Put @p rack back as element @p index of its parent chain, under its own ids.
bool restoreRackAt(const ChainNodePath& rackPath, const RackInfo& rack, int index);

/// @p form with its two directions swapped.
std::optional<EditForm> reversedForm(std::optional<EditForm> form);

/// racks.remove at @p rackPath, and the racks.restore that undoes it (#3525).
std::optional<EditForm> rackRemovalForm(const ChainNodePath& rackPath, int index,
                                        const RackInfo& rack);
/// chains.remove at @p chainPath, and the chains.restore that undoes it with @p crossovers.
std::optional<EditForm> chainRemovalForm(const ChainNodePath& chainPath, int index,
                                         const ChainInfo& chain,
                                         const std::vector<Crossover>& crossovers);

/// The path of @p element as an element of @p chainPath.
ChainNodePath elementPathIn(const ChainNodePath& chainPath, const ChainElement& element);
/// The restore that puts @p element back as element @p index of @p chainPath.
std::optional<EditOperation> elementRestoreOperation(const ChainNodePath& chainPath,
                                                     const ChainElement& element, int index);
/// The removal of the device or rack at @p elementPath.
std::optional<EditOperation> elementRemovalOperation(const ChainNodePath& elementPath);
/// chains.placeElement: the element at @p elementPath to @p index of @p chainPath.
std::optional<EditOperation> placeElementOperation(const ChainNodePath& elementPath,
                                                   const ChainNodePath& chainPath, int index);
/// racks.setState with only @p crossovers, for an edit that changed a rack's bands.
std::optional<EditOperation> crossoversOperation(const ChainNodePath& rackPath,
                                                 const std::vector<Crossover>& crossovers);

/** @brief Recreates a removed rack with its ids and contents, as one undo step (#3525). */
class RestoreRackCommand : public UndoableCommand {
  public:
    RestoreRackCommand(ChainNodePath rackPath, RackInfo rack, int index);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Restore Rack";
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath rackPath_;
    RackInfo rack_;
    int index_;
    bool executed_ = false;
};

/**
 * @brief Recreates a removed rack chain with its ids, as one undo step (#3525).
 *
 * @p crossovers, when given, are the rack's bands once the chain is back; undo puts back the
 * ones it had.
 */
class RestoreChainCommand : public UndoableCommand {
  public:
    RestoreChainCommand(ChainNodePath chainPath, ChainInfo chain, int index,
                        std::optional<std::vector<Crossover>> crossovers);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Restore Chain";
    }
    std::optional<EditForm> editForm() const override;

  private:
    ChainNodePath chainPath_;
    ChainInfo chain_;
    int index_;
    std::optional<std::vector<Crossover>> crossovers_;
    std::vector<Crossover> previousCrossovers_;
    bool executed_ = false;
};

/** @brief Recreates a removed device with its id and state, as one undo step (#3524). */
class RestoreDeviceCommand : public UndoableCommand {
  public:
    RestoreDeviceCommand(ChainNodePath devicePath, DeviceInfo device, int index);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Restore Device";
    }
    std::optional<EditForm> editForm() const override;

    bool didRestore() const {
        return executed_;
    }

  private:
    ChainNodePath devicePath_;
    DeviceInfo device_;
    int index_;
    bool executed_ = false;
};

}  // namespace magda
