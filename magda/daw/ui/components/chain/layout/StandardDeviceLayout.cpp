// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "layout/StandardDeviceLayout.hpp"

#include <algorithm>

namespace magda::daw::ui {

namespace {

int visibleCountFor(const magda::DeviceInfo& device) {
    return device.showsEveryParameter() ? static_cast<int>(device.parameters.size())
                                        : static_cast<int>(device.visibleParameters.size());
}

/// Where @p slot sits in the device's parameter array, or -1.
int positionOfSlot(const magda::DeviceInfo& device, int slot) {
    const auto found =
        std::ranges::find(device.parameters, slot, &magda::ParameterInfo::paramIndex);
    return found == device.parameters.end()
               ? -1
               : static_cast<int>(std::distance(device.parameters.begin(), found));
}

int paramArrayIndexFor(const magda::DeviceInfo& device, int slotIndex) {
    if (device.showsEveryParameter())
        return slotIndex;
    if (slotIndex < 0 || slotIndex >= static_cast<int>(device.visibleParameters.size()))
        return -1;

    // The selections name slots (#2638); the grid draws from array positions.
    return positionOfSlot(device, device.visibleParameters[static_cast<size_t>(slotIndex)]);
}

bool gateEnabled(const magda::DeviceInfo& device, const magda::ParameterInfo& param) {
    if (param.gateSlotIndex < 0)
        return true;
    if (param.gateSlotIndex >= static_cast<int>(device.parameters.size()))
        return true;
    const float gateValue =
        device.parameters[static_cast<size_t>(param.gateSlotIndex)].currentValue;
    const bool gateTruth = (gateValue >= 0.5f);
    // [gate:N]  → active when gate slot is ON
    // [gate:!N] → active when gate slot is OFF
    return param.gateNegated ? !gateTruth : gateTruth;
}

}  // namespace

bool StandardDeviceLayout::fitColumns(const magda::DeviceInfo& device, bool fit) {
    const bool narrow =
        widensWhenFull_ && fit && visibleCountFor(device) <= kNarrowCellsPerRow * rows_;
    const int columns = narrow ? kNarrowCellsPerRow : kCellsPerRow;
    if (columns == columns_)
        return false;
    columns_ = columns;
    cellsPerRow_ = std::min(columns_, styleColumns_);
    return true;
}

int StandardDeviceLayout::totalPages(const magda::DeviceInfo& device) const {
    const int perPage = cellCount();
    const int total = std::max(1, (visibleCountFor(device) + perPage - 1) / perPage);
    return total;
}

ParamCell StandardDeviceLayout::cellFor(const magda::DeviceInfo& device, int cellIndex,
                                        int currentPage) const {
    const int slotIndex = currentPage * cellCount() + cellIndex;
    const int visCount = visibleCountFor(device);

    ParamCell cell;
    if (slotIndex >= visCount) {
        cell.mode = ParamCell::Mode::Placeholder;
        return cell;
    }

    const int paramArrayIdx = paramArrayIndexFor(device, slotIndex);
    if (paramArrayIdx < 0 || paramArrayIdx >= static_cast<int>(device.parameters.size())) {
        cell.mode = ParamCell::Mode::Placeholder;
        return cell;
    }

    const auto& param = device.parameters[static_cast<size_t>(paramArrayIdx)];
    cell.mode = ParamCell::Mode::Filled;
    cell.paramArrayIndex = paramArrayIdx;
    cell.targetParamIndex = param.paramIndex >= 0 ? param.paramIndex : paramArrayIdx;
    cell.enabled = gateEnabled(device, param);
    return cell;
}

}  // namespace magda::daw::ui
