// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackPropertyCommands.hpp"

#include "../project/serialization/ProjectSerializer.hpp"
#include "StringTable.hpp"
#include "TrackAvailability.hpp"

namespace magda {

juce::String switchTrackEnabled(TrackId trackId, bool enabled) {
    auto& tracks = TrackManager::getInstance();
    if (enabled)
        if (const auto missing = tracks.getUnavailableDeviceNames(trackId); !missing.isEmpty())
            return tr("tracks.enable_refused").replace("{0}", unavailableDevicesText(missing));

    UndoManager::getInstance().executeCommand(
        std::make_unique<SetTrackEnabledCommand>(trackId, enabled));
    return {};
}

EditForm trackSendsForm(TrackId trackId, const std::vector<SendInfo>& before,
                        const std::vector<SendInfo>& after) {
    const auto written = [trackId](const std::vector<SendInfo>& sends) {
        juce::Array<juce::var> out;
        for (const auto& send : sends)
            out.add(ProjectSerializer::serializeSendInfo(send));
        return editParams({{"trackId", trackId}, {"sends", out}});
    };
    return setterForm("sends.setAll", written(after), written(before));
}

SetSendLevelCommand::SetSendLevelCommand(TrackId trackId, int busIndex, float newLevel)
    : trackId_(trackId), busIndex_(busIndex), newLevel_(newLevel) {
    if (const auto* track = TrackManager::getInstance().getTrack(trackId)) {
        before_ = track->sends;
        for (const auto& send : track->sends) {
            if (send.busIndex == busIndex) {
                oldLevel_ = send.level;
                break;
            }
        }
    }
}

std::optional<EditForm> SetSendLevelCommand::editForm() const {
    auto after = before_;
    const auto send = std::ranges::find(after, busIndex_, &SendInfo::busIndex);
    if (send == after.end())
        return EditForm{};
    send->level = newLevel_;
    return trackSendsForm(trackId_, before_, after);
}

void AddSendCommand::execute() {
    auto& tm = TrackManager::getInstance();
    if (const auto* source = tm.getTrack(sourceTrackId_))
        before_ = source->sends;
    tm.addSend(sourceTrackId_, destTrackId_);
    // Capture the bus index that addSend assigned so undo can remove exactly
    // this send (addSend auto-allocates the dest's aux bus index).
    busIndex_ = -1;
    if (const auto* source = tm.getTrack(sourceTrackId_)) {
        after_ = source->sends;
        if (after_.size() > before_.size())
            busIndex_ = after_.back().busIndex;
    }
}

std::optional<EditForm> AddSendCommand::editForm() const {
    if (busIndex_ < 0)
        return EditForm{};
    return trackSendsForm(sourceTrackId_, before_, after_);
}

RemoveSendCommand::RemoveSendCommand(TrackId sourceTrackId, int busIndex)
    : sourceTrackId_(sourceTrackId), busIndex_(busIndex) {
    if (const auto* source = TrackManager::getInstance().getTrack(sourceTrackId)) {
        before_ = source->sends;
        hasSaved_ = std::ranges::contains(before_, busIndex, &SendInfo::busIndex);
    }
}

void RemoveSendCommand::execute() {
    auto& tm = TrackManager::getInstance();
    tm.removeSend(sourceTrackId_, busIndex_);
    if (const auto* source = tm.getTrack(sourceTrackId_))
        after_ = source->sends;
}

void RemoveSendCommand::undo() {
    if (!hasSaved_)
        return;
    // The whole list, so the send comes back where it stood with its settings.
    auto sends = before_;
    TrackManager::getInstance().applyTrackSends(sourceTrackId_, sends);
}

std::optional<EditForm> RemoveSendCommand::editForm() const {
    if (!hasSaved_)
        return EditForm{};
    return trackSendsForm(sourceTrackId_, before_, after_);
}

}  // namespace magda
