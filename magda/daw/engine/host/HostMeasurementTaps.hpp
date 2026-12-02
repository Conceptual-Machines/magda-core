// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <map>
#include <memory>

#include "../../audio/analysis/TrackMeasurementTap.hpp"
#include "../../core/TypeIds.hpp"

namespace magda::engine {
class MeasureTap;
}  // namespace magda::engine

namespace magda::daw::engine_host {

/**
 * @brief The app's TrackMeasurementTap for each track, over the engine's MeasureTap (#3502).
 *
 * The engine's tap is good until the next publish, so each call looks it up again and re-arms
 * one a publish or a rate change replaced. Message thread.
 */
class HostMeasurementTaps {
  public:
    using Lookup = std::function<engine::MeasureTap*(TrackId)>;
    using RunningRate = std::function<double()>;

    HostMeasurementTaps(Lookup lookup, RunningRate rate);
    ~HostMeasurementTaps();

    audio::TrackMeasurementTap* ensure(TrackId trackId);
    audio::TrackMeasurementTap* find(TrackId trackId) const;
    void remove(TrackId trackId);

  private:
    class Tap;

    Lookup lookup_;
    RunningRate rate_;
    std::map<TrackId, std::unique_ptr<Tap>> taps_;
};

}  // namespace magda::daw::engine_host
