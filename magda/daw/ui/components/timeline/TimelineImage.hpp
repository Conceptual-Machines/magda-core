// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>

#include "../../../api/view_api.hpp"

namespace magda {

struct TimelineState;

/**
 * @brief The arrangement as an image for timeline.image (#3699), drawn from the model with the
 *        arrangement's own clip painters, so it does not depend on scroll, zoom or window size.
 */
TimelineImage drawTimelineImage(const TimelineImageRequest& request, const TimelineState& state);

}  // namespace magda
