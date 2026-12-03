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
