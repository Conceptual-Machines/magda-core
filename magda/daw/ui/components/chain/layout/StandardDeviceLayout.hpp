// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "layout/DeviceParamLayout.hpp"

namespace magda::daw::ui {

/**
 * @brief The default grid layout: device.parameters laid out
 *        contiguously in encounter order, with `[gate:N]` resolving
 *        against the same array index.
 *
 * Honours `device.visibleParameters` (user-side parameter filtering).
 * Used by every device that doesn't override with a custom layout.
 */
class StandardDeviceLayout final : public DeviceParamLayout {
  public:
    static constexpr int kCellsPerRow = 4;
    /// A hosted plug-in starts with no knobs, so its grid is half as wide (#3827).
    static constexpr int kPluginCellsPerRow = 2;
    static constexpr int kRows = 4;

    explicit StandardDeviceLayout(int columns = kCellsPerRow)
        : columns_(columns), cellsPerRow_(columns) {}

    int cellCount() const override {
        return cellsPerRow_ * rows_;
    }
    int cellsPerRow() const override {
        return cellsPerRow_;
    }
    int maxCellCount() const override {
        return columns_ * kRows;
    }
    int slotColumns() const override {
        return columns_;
    }
    bool setShape(int cellsPerRow, int rows) override {
        cellsPerRow_ = juce::jlimit(1, columns_, cellsPerRow);
        rows_ = juce::jlimit(1, kRows, rows);
        return true;
    }
    bool wantsPagination() const override {
        return true;
    }

    int totalPages(const magda::DeviceInfo& device) const override;
    ParamCell cellFor(const magda::DeviceInfo& device, int cellIndex,
                      int currentPage) const override;

  private:
    int columns_;
    int cellsPerRow_;
    int rows_ = kRows;
};

}  // namespace magda::daw::ui
