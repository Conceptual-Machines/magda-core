// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>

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
    /// A hosted plug-in keeps this many columns until they are full, then takes them all.
    static constexpr int kNarrowCellsPerRow = 2;
    static constexpr int kRows = 4;

    explicit StandardDeviceLayout(bool widensWhenFull = false)
        : widensWhenFull_(widensWhenFull),
          columns_(widensWhenFull ? kNarrowCellsPerRow : kCellsPerRow),
          cellsPerRow_(columns_) {}

    int cellCount() const override {
        return cellsPerRow_ * rows_;
    }
    int cellsPerRow() const override {
        return cellsPerRow_;
    }
    int maxCellCount() const override {
        return kCellsPerRow * kRows;
    }
    int slotColumns() const override {
        return columns_;
    }
    /// A widened plug-in's cells are too narrow for full-size names.
    bool compactText() const override {
        return widensWhenFull_ && columns_ == kCellsPerRow;
    }
    bool setShape(int cellsPerRow, int rows) override {
        styleColumns_ = juce::jlimit(1, kCellsPerRow, cellsPerRow);
        cellsPerRow_ = std::min(columns_, styleColumns_);
        rows_ = juce::jlimit(1, kRows, rows);
        return true;
    }
    bool fitColumns(const magda::DeviceInfo& device, bool fit) override;
    bool wantsPagination() const override {
        return true;
    }

    int totalPages(const magda::DeviceInfo& device) const override;
    ParamCell cellFor(const magda::DeviceInfo& device, int cellIndex,
                      int currentPage) const override;

  private:
    bool widensWhenFull_;
    int columns_;
    int cellsPerRow_;
    int styleColumns_ = kCellsPerRow;
    int rows_ = kRows;
};

}  // namespace magda::daw::ui
