// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "osc_fader_gestures.hpp"

#include <algorithm>

#include "../core/TrackInfo.hpp"
#include "../core/TrackPropertyCommands.hpp"
#include "magda_api.hpp"
#include "project_api.hpp"
#include "remote_project_commands.hpp"
#include "track_api.hpp"
#include "undo_api.hpp"

namespace magda {

namespace {
constexpr int kCheckIntervalMs = 100;
}

class OscFaderGestures::Ticker : public juce::Timer {
  public:
    explicit Ticker(OscFaderGestures& owner) : owner_(owner) {}
    ~Ticker() override {
        stopTimer();
    }

    void timerCallback() override {
        owner_.finishQuiet(juce::Time::getMillisecondCounter());
        if (owner_.gestures_.empty())
            stopTimer();
    }

  private:
    OscFaderGestures& owner_;
};

OscFaderGestures::OscFaderGestures(MagdaApi& api, remote::ChangeSource& changes)
    : api_(api), changes_(changes) {
    // Another project's tracks can carry the same ids.
    changeToken_ = changes_.addListener([this](const auto& changed) {
        if (std::ranges::any_of(changed, &remote::ChangeSource::Change::reset))
            gestures_.clear();
    });
}

OscFaderGestures::~OscFaderGestures() {
    changes_.removeListener(changeToken_);
}

void OscFaderGestures::aboutToWrite(const ControlTarget& target) {
    const auto now = juce::Time::getMillisecondCounter();
    const auto open = std::ranges::find(gestures_, target, &Gesture::target);
    if (open != gestures_.end()) {
        open->lastWriteMs = now;
        return;
    }

    const auto value = currentValue(target);
    if (!value)
        return;
    gestures_.push_back({target, *value, commandTo(target, *value), now});

    if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
        return;
    if (ticker_ == nullptr)
        ticker_ = std::make_unique<Ticker>(*this);
    if (!ticker_->isTimerRunning())
        ticker_->startTimer(kCheckIntervalMs);
}

void OscFaderGestures::finishQuiet(juce::uint32 nowMs) {
    // Moved out first: recording a step notifies listeners, which may write again.
    std::vector<Gesture> finished;
    std::erase_if(gestures_, [&](Gesture& gesture) {
        if (nowMs - gesture.lastWriteMs < kQuietMs)
            return false;
        finished.push_back(std::move(gesture));
        return true;
    });
    for (auto& gesture : finished)
        record(gesture);
}

void OscFaderGestures::record(Gesture& gesture) {
    const auto value = currentValue(gesture.target);
    if (!value || *value == gesture.startValue)
        return;
    gesture.step->mergeWith(commandTo(gesture.target, *value).get());
    api_.undo().executeCommand(std::move(gesture.step));
}

std::optional<float> OscFaderGestures::currentValue(const ControlTarget& target) const {
    if (target.kind == ControlTarget::Kind::Tempo)
        return static_cast<float>(api_.project().getCurrentProjectInfo().tempo);

    const auto* track = api_.tracks().getTrack(target.devicePath.trackId);
    if (track == nullptr)
        return std::nullopt;
    if (target.kind == ControlTarget::Kind::TrackVolume)
        return track->volume;
    if (target.kind == ControlTarget::Kind::TrackPan)
        return track->pan;

    jassert(target.kind == ControlTarget::Kind::SendLevel);
    const auto send = std::ranges::find(track->sends, target.sendBusIndex, &SendInfo::busIndex);
    return send != track->sends.end() ? std::optional(send->level) : std::nullopt;
}

std::unique_ptr<UndoableCommand> OscFaderGestures::commandTo(const ControlTarget& target,
                                                             float value) const {
    const auto trackId = target.devicePath.trackId;
    const bool master = trackId == MASTER_TRACK_ID;
    switch (target.kind) {
        case ControlTarget::Kind::Tempo: {
            // The project's own number, which a float would round.
            const auto meter = remote::SetProjectMeterCommand::read(api_.project());
            return std::make_unique<remote::SetProjectMeterCommand>(api_.project(), meter);
        }
        case ControlTarget::Kind::TrackVolume:
            if (master)
                return std::make_unique<SetMasterVolumeCommand>(value);
            return std::make_unique<SetTrackVolumeCommand>(trackId, value);
        case ControlTarget::Kind::TrackPan:
            if (master)
                return std::make_unique<SetMasterPanCommand>(value);
            return std::make_unique<SetTrackPanCommand>(trackId, value);
        default:
            return std::make_unique<SetSendLevelCommand>(trackId, target.sendBusIndex, value);
    }
}

}  // namespace magda
