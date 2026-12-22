// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "core/ChainNodePath.hpp"
#include "core/TrackInfo.hpp"
#include "param/ParamKey.hpp"

namespace magda {
class TrackManager;
}

namespace magda::engine {
class EngineSession;
}

namespace magda::daw::engine_host {

/**
 * @brief The envelopes and followers whose displays follow the engine (#2122).
 *
 * An envelope's gate and a follower's source are only known on the audio thread, so the model
 * cannot animate them as it does an LFO. The engine writes each to a ValueTap and the host's
 * metering tick copies them into ModInfo, which is what the displays draw. Publishing thread only.
 */
class ModifierReadouts {
  public:
    /// Take the modifiers of the model as it stands: tracks, racks, devices and pad devices.
    void collect(const std::vector<TrackInfo>& tracks, const TrackInfo& master);

    /// The values to tap for them (RuntimeStateFactory::valuesToTap).
    std::vector<engine::ParamKey> keys() const;

    /// Copy what @p session last wrote into @p model. A modifier it does not run reads zero.
    void publish(const engine::EngineSession& session, TrackManager& model) const;

    void clear() {
        readouts_.clear();
    }

  private:
    struct Readout {
        ChainNodePath path;
        ModId modId = INVALID_MOD_ID;
        ModType type = ModType::Envelope;
        engine::ParamKey value;
        /// Read for an envelope only.
        engine::ParamKey stage;
    };

    std::vector<Readout> readouts_;
};

}  // namespace magda::daw::engine_host
