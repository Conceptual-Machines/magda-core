// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "magda/daw/core/TempoMap.hpp"

namespace magda::test {

/** @brief 120 BPM for the first eight beats, 60 after: a round trip at one tempo misses beat 8+. */
class TwoTempoMap final : public magda::TempoMap {
  public:
    double beatToTime(double beat) const override {
        return beat <= 8.0 ? beat * 0.5 : 4.0 + (beat - 8.0);
    }
    double timeToBeat(double seconds) const override {
        return seconds <= 4.0 ? seconds * 2.0 : 8.0 + (seconds - 4.0);
    }
    double bpmAt(double beat) const override {
        return beat < 8.0 ? 120.0 : 60.0;
    }
};

}  // namespace magda::test
