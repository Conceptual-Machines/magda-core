// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_data_structures/juce_data_structures.h>

#include <algorithm>
#include <magda/sdk/device/Device.hpp>
#include <ranges>

#include "core/CurveClock.hpp"
#include "core/ParameterDescriptorAdapter.hpp"
#include "core/ParameterInfo.hpp"
#include "core/SidechainPort.hpp"
#include "plugins/DeviceJuceInterop.hpp"

/**
 * @file MagdaDevice.hpp
 * @brief MAGDA's device base: the JUCE-free SDK contract, plus what the app describes it with.
 *
 * Everything a host needs to run a device is sdk::Device (docs/device-interface.md in the
 * SDK). What is added here is the model's view of a device's parameters: ParameterInfo is
 * built from the described parameter, so a device describes each one once (#2939).
 */

namespace magda::daw::audio {

using DeviceProperties = sdk::DeviceProperties;
using DevicePrepareContext = sdk::PrepareContext;
using DeviceProcessContext = sdk::ProcessContext;
using sdk::DeviceTelemetry;
using sdk::midiEventPosition;
using sdk::MidiEventPosition;

class MagdaDevice : public sdk::Device {
  public:
    void setHost(sdk::DeviceHost* host) override {
        host_ = host;
    }

    /// @p slot as the model and the UI hold it: parameterDescriptor() plus the host-only fields.
    virtual ParameterInfo parameterInfo(int slot) const {
        return toParameterInfo(parameterDescriptor(slot));
    }

    /// Every parameter this device describes, in slot order. The view yields values,
    /// because parameterInfo() builds one per call.
    auto parameters() const {
        return std::views::iota(0, std::max(0, parameterCount())) |
               std::views::transform([this](int slot) { return parameterInfo(slot); });
    }

    /**
     * @brief Whether the slot is bypassed, told before every block to a device that bypasses
     *        itself because it is part of the output stage (#3831). Audio thread.
     */
    virtual void setBypassed(bool /*bypassed*/) {}

    /// Where the device's own level curve is over the next block. Audio thread.
    virtual void setCurveClock(const CurveClock& /*clock*/) {}

    /// Whether latencySamples() may move between prepares, and is safe to read at any time.
    virtual bool latencyMovesWhilePrepared() const {
        return false;
    }

    /**
     * @brief State that playing has moved and the model's document does not hold yet, as a patch
     *        in the form sdk::DeviceHost::stateChanged takes; empty when there is none.
     *
     * Asked before the document is saved or copied, rather than reported at each change, so
     * playback does not dirty the project. Message thread.
     */
    virtual sdk::StateNode takePerformedState() {
        return {};
    }

  protected:
    /// The host this device reports to, or null when it runs detached. Control thread.
    sdk::DeviceHost* host() const {
        return host_;
    }

  private:
    sdk::DeviceHost* host_ = nullptr;
};

}  // namespace magda::daw::audio
