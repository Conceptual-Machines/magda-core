// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "../common/SvgButton.hpp"
#include "core/ChainNodePath.hpp"
#include "core/TrackManager.hpp"

namespace magda {

/**
 * @brief The mixer's and inspector's bypass for the master's Monitor Correction device (#3831).
 *
 * Lit while the monitors are corrected. It is the device's own bypass, so it follows one set
 * anywhere else.
 */
class MonitorCorrectionButton final : public SvgButton, private TrackManagerListener {
  public:
    /// With no device on the master: hidden, or there to add it.
    enum class WithoutDevice { Hide, Add };

    explicit MonitorCorrectionButton(WithoutDevice withoutDevice = WithoutDevice::Hide);
    ~MonitorCorrectionButton() override;

    /// The button was shown or hidden: the owner lays out again.
    std::function<void()> onShownChanged;

  private:
    void tracksChanged() override;
    void trackDevicesChanged(TrackId trackId) override;
    void devicePropertyChanged(const ChainNodePath& devicePath) override;

    static ChainNodePath devicePath();
    void clickedByUser();
    void sync();

    const WithoutDevice withoutDevice_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MonitorCorrectionButton)
};

}  // namespace magda
