// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "../common/SvgButton.hpp"
#include "core/ChainNodePath.hpp"
#include "core/TrackManager.hpp"

namespace magda {

/**
 * @brief The mixer's bypass for the master's Monitor Correction device (#3831).
 *
 * Lit while the monitors are corrected, and visible only while the master's post-FX holds the
 * device. It is the device's own bypass, so it follows one set anywhere else.
 */
class MonitorCorrectionButton final : public SvgButton, private TrackManagerListener {
  public:
    MonitorCorrectionButton();
    ~MonitorCorrectionButton() override;

    /// The device was added or removed: the owner lays out again.
    std::function<void()> onShownChanged;

  private:
    void tracksChanged() override;
    void trackDevicesChanged(TrackId trackId) override;
    void devicePropertyChanged(const ChainNodePath& devicePath) override;

    static ChainNodePath devicePath();
    void toggleBypass();
    void sync();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MonitorCorrectionButton)
};

}  // namespace magda
