// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../../../api/view_api.hpp"

namespace magda {

struct TimelineState;

/**
 * @brief One audio clip as an image for clips.waveformImage and clips.spectrogramImage (#3750),
 *        under a bar ruler: its waveform through the arrangement's painter, or its spectrogram
 *        from the audio editor's cache.
 */
ClipImage drawClipImage(const ClipImageRequest& request, const TimelineState& state);

}  // namespace magda
